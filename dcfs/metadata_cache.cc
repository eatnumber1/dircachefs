// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/metadata_cache.h"

#include <asm-generic/errno.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/random/distributions.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/time.h"
#include "bedrock/escape.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/cache.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/migrate.h"
#include "dcfs/protocol_events.h"
#include "dcfs/rename_plan.h"
#include "dcfs/sql_statements.h"
#include "dcfs/subvolume.h"
#include "dcfs/time_convert.h"
#include "sqlite3.h"  // SQLITE_CORRUPT, for ReadTime's corrupt row

namespace dcfs {
namespace {

using sqlite3::Statement;

// Every BLOB column in schema.sql is in a STRICT table, which rejects a
// bound TEXT value outright, so byte strings must go through the
// span<uint8_t> Bind() overload rather than the string_view one.
std::span<const uint8_t> Blob(std::string_view s) { return BlobOf(s); }

// Returns ctx.db's cached statement for `sql` with `args` bound to its
// parameters in order.
template <typename... Args>
absl::StatusOr<Statement *> Query(Context &ctx, std::string_view sql,
                                  Args &&...args) {
  ASSIGN_OR_RETURN(Statement * stmt, ctx.db.Prepared(sql));
  RETURN_IF_ERROR(stmt->BindAll(std::forward<Args>(args)...));
  return stmt;
}

// Runs a row-less statement and returns how many rows it changed directly
// (not counting foreign-key cascades).
template <typename... Args>
absl::StatusOr<int64_t> Execute(Context &ctx, std::string_view sql,
                                Args &&...args) {
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, sql, std::forward<Args>(args)...));
  RETURN_IF_ERROR(stmt->ExecuteOnce());
  return ctx.db.Changes();
}

// What `read` makes of the row of `stmt`, a lookup that cannot produce more
// than one (a primary or unique key, an aggregate, or LIMIT 1); nullopt if
// there is none. Stops after the first row: no step to find the end of a
// result that cannot have more (it cost a statement step per lookup). A query
// that could return several and must check uses ForEachRow (ParentOf: LIMIT
// 2). Always leaves `stmt` reset, so no read cursor outlives the call.
template <typename T>
absl::StatusOr<std::optional<T>> ReadRow(
    Statement &stmt, absl::FunctionRef<absl::StatusOr<T>(Statement &)> read) {
  std::optional<T> value;
  absl::StatusOr<bool> has_row = stmt.Step();
  absl::Status status = has_row.status();
  if (has_row.ok() && *has_row) {
    absl::StatusOr<T> got = read(stmt);
    status = got.status();
    if (got.ok()) value = *std::move(got);
  }
  // A text read of a blob that SQLite has no memory to copy is NULL, which
  // Column makes "", and only the next step or the reset says so
  // (SQLITE_NOMEM). Update keeps the first failure.
  status.Update(stmt.Reset());
  RETURN_IF_ERROR(status);
  return value;
}

// As ReadRow, for a `fn` that keeps what it reads. Whether there was a row.
absl::StatusOr<bool> ReadOne(Statement &stmt,
                             absl::FunctionRef<absl::Status(Statement &)> fn) {
  ASSIGN_OR_RETURN(
      std::optional<std::monostate> row,
      ReadRow<std::monostate>(
          stmt, [&](Statement &at) -> absl::StatusOr<std::monostate> {
            RETURN_IF_ERROR(fn(at));
            return std::monostate();
          }));
  return row.has_value();
}

// The number that `sql` reads from the one row it always has: an aggregate with
// no GROUP BY, or a column of cache_state. Without that row the cache is
// damaged.
absl::StatusOr<int64_t> ReadNumber(Context &ctx, std::string_view sql,
                                   const auto &...args) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, sql, args...));
  ASSIGN_OR_RETURN(std::optional<int64_t> value,
                   ReadRow<int64_t>(*stmt, [](Statement &row) {
                     return row.Column<int64_t>(0);
                   }));
  RET_CHECK(value.has_value()) << "no row: " << sql;
  return *value;
}

absl::Status NoInode(InodeId id) {
  return NotFoundErrorBuilder() << "No cached inode " << id;
}

// NotFound unless `id` has a row. Write paths check this up front so that a
// stale id reports NotFound rather than a foreign-key constraint failure.
absl::Status RequireInode(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlRequireInode, id));
  ASSIGN_OR_RETURN(
      bool found, ReadOne(*stmt, [](Statement &) { return absl::OkStatus(); }));
  if (!found) return NoInode(id);
  return absl::OkStatus();
}

absl::Status MarkIncomplete(Context &ctx, InodeId dir) {
  return Execute(ctx, kSqlMarkIncomplete, dir).status();
}

// The attribute columns before the times (kAttrColumns): mode, nlink, uid,
// gid, rdev, size, blocks and blksize.
constexpr int kNumStatColumns = 8;

// The offsets in kAttrColumns of the seconds column of each time pair (its
// nanoseconds follow it): access, modification and change time, then birth
// time.
constexpr int kAtimeColumn = kNumStatColumns;
constexpr int kMtimeColumn = kAtimeColumn + 2;
constexpr int kCtimeColumn = kMtimeColumn + 2;
constexpr int kBtimeColumn = kCtimeColumn + 2;

// Binds `stx`'s attributes to parameters first..first+15, in
// kAttrColumns order. Everything is converted to int64 explicitly:
// SQLite integers are signed 64-bit, and the statx field types (__u32,
// __s64 = long long, ...) would otherwise be ambiguous among Bind()'s
// overloads. The unsigned 64-bit fields keep their bit pattern.
absl::Status BindAttrs(Statement &stmt, int first, const struct statx &stx) {
  // A statx time that is no time (a nanosecond field of a second or more)
  // is never stored: the three time pairs bind NULL, no time, and an inodes
  // writer leaves the row's attributes unknown (NoteUncachedTimes). A row
  // read back holds no times (CachedAttr::times is nullopt), so no reply
  // takes a stand-in for them (StatOf). The subvolumes' time columns
  // are NOT NULL: SetRefused binds a statx whose times are times.
  const std::array<int64_t, kNumStatColumns> fields = {
      static_cast<int64_t>(stx.stx_mode),
      static_cast<int64_t>(stx.stx_nlink),
      static_cast<int64_t>(stx.stx_uid),
      static_cast<int64_t>(stx.stx_gid),
      static_cast<int64_t>(makedev(stx.stx_rdev_major, stx.stx_rdev_minor)),
      static_cast<int64_t>(stx.stx_size),
      static_cast<int64_t>(stx.stx_blocks),
      static_cast<int64_t>(stx.stx_blksize),
  };
  int column = first;
  for (int64_t field : fields) {
    RETURN_IF_ERROR(stmt.Bind(column, field));
    ++column;
  }
  bool times_ok = StatxTimesAreTimes(stx);
  for (const struct statx_timestamp *time :
       {&stx.stx_atime, &stx.stx_mtime, &stx.stx_ctime}) {
    if (times_ok) {
      RETURN_IF_ERROR(stmt.Bind(column, static_cast<int64_t>(time->tv_sec)));
      RETURN_IF_ERROR(
          stmt.Bind(column + 1, static_cast<int64_t>(time->tv_nsec)));
    } else {
      RETURN_IF_ERROR(stmt.Bind(column, std::nullopt));
      RETURN_IF_ERROR(stmt.Bind(column + 1, std::nullopt));
    }
    column += 2;
  }
  // The birth time is P2's decision (KnownBtime): NULL unless the reply
  // sets STATX_BTIME, its field otherwise, a reported epoch included. The
  // statements that keep (kAttrAssignments) hold it with COALESCE, so this
  // NULL keeps the row's known one (R2) and a reported one overwrites; the
  // others (kAttrValues, kAttrPlaceholders) write it as it is.
  std::optional<absl::Time> btime = KnownBtime(stx);
  if (btime.has_value()) {
    // KnownBtime's time came from FromTimespec, so it is finite.
    struct timespec btime_ts = absl::ToTimespec(*btime);
    RETURN_IF_ERROR(stmt.Bind(first + kNumAttrColumns - 2,
                              static_cast<int64_t>(btime_ts.tv_sec)));
    return stmt.Bind(first + kNumAttrColumns - 1,
                     static_cast<int64_t>(btime_ts.tv_nsec));
  }
  RETURN_IF_ERROR(stmt.Bind(first + kNumAttrColumns - 2, std::nullopt));
  return stmt.Bind(first + kNumAttrColumns - 1, std::nullopt);
}

absl::Status BindHandle(Statement &stmt, int first, const FileHandle &handle) {
  RETURN_IF_ERROR(stmt.Bind(first, handle.handle_type));
  return stmt.Bind(first + 1, std::span<const uint8_t>(handle.bytes));
}

}  // namespace

// --- Reads ----------------------------------------------------------------

absl::StatusOr<LookupResult> CachedLookup(Context &ctx, InodeId parent,
                                          std::string_view name) {
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, kSqlLookup, parent, Blob(name)));
  LookupResult result;
  ASSIGN_OR_RETURN(
      bool found, ReadOne(*stmt, [&](Statement &row) -> absl::Status {
        const std::string state = row.Column<std::string>(0);
        if (state == "present") {
          result = {LookupResult::Kind::kFound, row.Column<int64_t>(1)};
        } else if (state == "absent") {
          result = {LookupResult::Kind::kNegative, 0};
        } else if (state == "refused") {
          // schema.sql: a refused dentry always has its subvolume's row.
          std::optional<int64_t> stub = row.Column<std::optional<int64_t>>(2);
          RET_CHECK(stub.has_value())
              << "refused dentry " << EscapeBytes(name) << " of " << parent
              << " has no subvolume row";
          result = {LookupResult::Kind::kRefused, *stub};
        } else {
          RET_CHECK_EQ(state, "unknown") << "bad dentries.state";
          result = {LookupResult::Kind::kUnknown, 0};
        }
        return absl::OkStatus();
      }));
  if (found) return result;
  // No row: the listing's completeness decides.
  ASSIGN_OR_RETURN(bool complete, ChildrenComplete(ctx, parent));
  return LookupResult{.kind = complete ? LookupResult::Kind::kNegative
                                       : LookupResult::Kind::kUnknown,
                      .id = 0};
}

// The birth time in columns `first` (seconds) and `first + 1` (nanoseconds)
// of `row`: nullopt when they are NULL (schema v7). The invariant checker
// rejects one NULL without the other, so the seconds decide. A pair that is
// no time (nanoseconds of a second or more) is an error: reading it as
// unknown would make it agree with any object (BtimesAgree).
namespace {
absl::StatusOr<std::optional<absl::Time>> ReadBtime(Statement &row, int first) {
  if (row.ColumnIsNull(first)) return std::optional<absl::Time>();
  ASSIGN_OR_RETURN(
      absl::Time time,
      FromTimespec(timespec{.tv_sec = row.Column<int64_t>(first),
                            .tv_nsec = row.Column<int64_t>(first + 1)}));
  return std::optional<absl::Time>(time);
}

// The access, modification or change time in columns `first` (seconds) and
// `first + 1` (nanoseconds) of `row`, which are not NULL (DecodeAttr reads
// none from a row whose time columns are). A stored pair that is no time (a
// nanosecond field of a second or more) is a corrupt row, as a row whose
// storage failed is: dcfs never writes one (a statx time that is no time is
// never recorded), and the row's corrupt status is EIO to the kernel.
absl::StatusOr<absl::Time> ReadTime(Statement &row, int first) {
  absl::StatusOr<absl::Time> time =
      FromTimespec(timespec{.tv_sec = row.Column<int64_t>(first),
                            .tv_nsec = row.Column<int64_t>(first + 1)});
  if (!time.ok()) {
    return absl::StatusBuilder(
               sqlite3::Sqlite3ErrorCodeToStatus(SQLITE_CORRUPT))
           << "columns " << first << " and " << first + 1
           << " hold no time: " << time.status();
  }
  return *time;
}

// The three times in the pairs of `row` from column `first` (kAtimeColumn's
// place): nullopt if any of the six columns is NULL. BindAttrs writes all
// three pairs together, NULL until first set and for a statx whose times
// were not times; the atime-only statements (kSqlDropAtimeStamp,
// kSqlRestoreAtimeStamp, kSqlUpdateAtime) write only into a row whose atime
// pair is already set.
// So a row holds all three or none.
absl::StatusOr<std::optional<StatxTimeSet>> ReadTimes(Statement &row,
                                                      int first) {
  constexpr int kTimeColumns = kBtimeColumn - kAtimeColumn;
  for (int column = first; column < first + kTimeColumns; ++column) {
    if (row.ColumnIsNull(column)) return std::nullopt;
  }
  StatxTimeSet times;
  ASSIGN_OR_RETURN(times.atime, ReadTime(row, first));
  ASSIGN_OR_RETURN(times.mtime,
                   ReadTime(row, first + kMtimeColumn - kAtimeColumn));
  ASSIGN_OR_RETURN(times.ctime,
                   ReadTime(row, first + kCtimeColumn - kAtimeColumn));
  return times;
}
}  // namespace

namespace {
// The columns DecodeAttr reads, in the order of kSqlGetAttr, from the column
// a caller names (its `base`); the attribute columns (kAttrColumns) are from
// kRowMode on.
enum RowColumn : int {
  kRowAttrsValid,
  kRowFuseGen,
  kRowBackingIno,
  kRowBackingGen,
  kRowMode,
  kRowNlink,
  kRowUid,
  kRowGid,
  kRowRdev,
  kRowSize,
  kRowBlocks,
  kRowBlksize,
};

// The columns of a row that are not narrower than SQLite's integers: the
// backing identity (kRowBackingIno and kRowBackingGen) and the times, into
// `attr`.
absl::Status DecodeIdentityAndTimes(Statement &row, int base,
                                    CachedAttr &attr) {
  attr.backing_ino = row.Column<uint64_t>(base + kRowBackingIno);
  attr.backing_gen = row.Column<uint64_t>(base + kRowBackingGen);
  // Each pair once, into the fields; the reply boundary builds the struct
  // stat from them (StatOf).
  ASSIGN_OR_RETURN(attr.times, ReadTimes(row, base + kRowMode + kAtimeColumn));
  ASSIGN_OR_RETURN(attr.btime, ReadBtime(row, base + kRowMode + kBtimeColumn));
  return absl::OkStatus();
}

// The links of a row whose nlink is NULL, of an object that is not known to be
// outside every mountpoint name (KnownOutside): more than any has.
constexpr nlink_t kLinksUnknown = UINT32_MAX;

// Decodes the columns RowColumn names and the times after them, starting at
// column `base` of `row`, into `attr`.
absl::Status DecodeAttr(Statement &row, int base, CachedAttr &attr) {
  RETURN_IF_ERROR(DecodeIdentityAndTimes(row, base, attr));
  ASSIGN_OR_RETURN(attr.valid, row.ColumnInRange<bool>(base + kRowAttrsValid));
  ASSIGN_OR_RETURN(attr.fuse_gen,
                   row.ColumnInRange<uint32_t>(base + kRowFuseGen));
  // Attribute columns are NULL until first set; NULL reads as 0, which is
  // what an unset `st` should hold anyway. The narrow ones are read as
  // uint32_t, the widest BindAttrs stores there (a statx's fields), whatever
  // struct stat's member holds.
  StatFields &st = attr.st;
  st.st_ino = attr.backing_ino;
  ASSIGN_OR_RETURN(st.st_mode, row.ColumnInRange<uint32_t>(base + kRowMode));
  ASSIGN_OR_RETURN(st.st_nlink, row.ColumnInRange<uint32_t>(base + kRowNlink));
  if (st.st_nlink == 0 && row.ColumnIsNull(base + kRowNlink)) {
    st.st_nlink = kLinksUnknown;
  }
  ASSIGN_OR_RETURN(st.st_uid, row.ColumnInRange<uint32_t>(base + kRowUid));
  ASSIGN_OR_RETURN(st.st_gid, row.ColumnInRange<uint32_t>(base + kRowGid));
  st.st_rdev = row.Column<uint64_t>(base + kRowRdev);
  st.st_size = row.Column<int64_t>(base + kRowSize);
  st.st_blocks = row.Column<int64_t>(base + kRowBlocks);
  ASSIGN_OR_RETURN(st.st_blksize,
                   row.ColumnInRange<uint32_t>(base + kRowBlksize));
  return absl::OkStatus();
}
}  // namespace

namespace {

// Whether `id` is held without the row that says so: its own may say that its
// attributes are known, and they are not (formal/full_cache.tla, FromRow).
bool IsHeldUnmarked(const Context &ctx, InodeId id) {
  return ctx.unmarked_holds != nullptr && ctx.unmarked_holds->contains(id);
}

}  // namespace

absl::StatusOr<CachedAttr> GetAttr(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlGetAttr, id));
  CachedAttr attr;
  ASSIGN_OR_RETURN(bool found,
                   ReadOne(*stmt, [&](Statement &row) -> absl::Status {
                     return DecodeAttr(row, 0, attr);
                   }));
  if (!found) return NoInode(id);
  if (IsHeldUnmarked(ctx, id)) attr.valid = false;
  return attr;
}

namespace {

// The columns of kSqlGetSubvolume and kSqlFindSubvolume, the attribute
// columns (kAttrColumns) from kSubvolumeMode on.
enum SubvolumeColumn : int {
  kSubvolumeParent,
  kSubvolumeName,
  kSubvolumeId,
  kSubvolumeFuseGen,
  kSubvolumeMode,
  kSubvolumeNlink,
  kSubvolumeUid,
  kSubvolumeGid,
  kSubvolumeRdev,
  kSubvolumeSize,
  kSubvolumeBlocks,
  kSubvolumeBlksize,
};

// A row of kSqlGetSubvolume or kSqlFindSubvolume.
absl::Status ReadSubvolumeRow(Statement &row, SubvolumeRow &subvolume) {
  subvolume.parent = row.Column<int64_t>(kSubvolumeParent);
  subvolume.name = row.Column<std::string>(kSubvolumeName);
  subvolume.id = row.Column<int64_t>(kSubvolumeId);
  CachedAttr &attr = subvolume.attr;
  attr.valid = true;
  ASSIGN_OR_RETURN(attr.fuse_gen,
                   row.ColumnInRange<uint32_t>(kSubvolumeFuseGen));
  attr.backing_ino = static_cast<uint64_t>(subvolume.id);
  StatFields &st = attr.st;
  st.st_ino = static_cast<ino_t>(static_cast<uint64_t>(subvolume.id));
  // uint32_t as in DecodeAttr.
  ASSIGN_OR_RETURN(st.st_mode, row.ColumnInRange<uint32_t>(kSubvolumeMode));
  ASSIGN_OR_RETURN(st.st_nlink, row.ColumnInRange<uint32_t>(kSubvolumeNlink));
  ASSIGN_OR_RETURN(st.st_uid, row.ColumnInRange<uint32_t>(kSubvolumeUid));
  ASSIGN_OR_RETURN(st.st_gid, row.ColumnInRange<uint32_t>(kSubvolumeGid));
  st.st_rdev = row.Column<uint64_t>(kSubvolumeRdev);
  st.st_size = row.Column<int64_t>(kSubvolumeSize);
  st.st_blocks = row.Column<int64_t>(kSubvolumeBlocks);
  ASSIGN_OR_RETURN(st.st_blksize,
                   row.ColumnInRange<uint32_t>(kSubvolumeBlksize));
  // The time columns are NOT NULL (schema.sql), so a row always holds times.
  ASSIGN_OR_RETURN(attr.times, ReadTimes(row, kSubvolumeMode + kAtimeColumn));
  RET_CHECK(attr.times.has_value()) << "subvolume row " << subvolume.id;
  ASSIGN_OR_RETURN(attr.btime, ReadBtime(row, kSubvolumeMode + kBtimeColumn));
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<SubvolumeRow> GetSubvolume(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlGetSubvolume, id));
  SubvolumeRow subvolume;
  ASSIGN_OR_RETURN(bool found, ReadOne(*stmt, [&](Statement &row) {
                     return ReadSubvolumeRow(row, subvolume);
                   }));
  if (!found) {
    return NotFoundErrorBuilder() << "No boundary stub " << id;
  }
  return subvolume;
}

absl::StatusOr<int64_t> GetSubvolumeRowsDropped(Context &ctx) {
  return ReadNumber(ctx, kSqlGetSubvolumeRowsDropped);
}

std::optional<absl::Time> KnownBtime(const struct statx &stx) {
  if ((stx.stx_mask & STATX_BTIME) == 0) return std::nullopt;
  absl::StatusOr<absl::Time> time = FromTimespec(timespec{
      .tv_sec = stx.stx_btime.tv_sec, .tv_nsec = stx.stx_btime.tv_nsec});
  if (!time.ok()) return std::nullopt;
  return *time;
}

namespace {

// A statx timestamp as the timespec FromTimespec reads: the field types
// differ (statx_timestamp's tv_nsec is unsigned 32-bit, timespec's is
// long). The kernel copies a file system's field unchecked, so the nanoseconds
// may be a second or more; FromTimespec refuses that.
struct timespec StatxTimespec(const struct statx_timestamp &ts) {
  return timespec{.tv_sec = ts.tv_sec, .tv_nsec = ts.tv_nsec};
}

// The reverse, for a time read from a row (FromTimespec's, so finite and
// its nanoseconds under a second).
struct statx_timestamp ToStatxTimestamp(absl::Time time) {
  struct timespec ts = absl::ToTimespec(time);
  return statx_timestamp{.tv_sec = ts.tv_sec,
                         .tv_nsec = static_cast<uint32_t>(ts.tv_nsec),
                         .__reserved = 0};
}

}  // namespace

std::optional<StatxTimeSet> StatxTimes(const struct statx &stx) {
  absl::StatusOr<absl::Time> atime = FromTimespec(StatxTimespec(stx.stx_atime));
  absl::StatusOr<absl::Time> mtime = FromTimespec(StatxTimespec(stx.stx_mtime));
  absl::StatusOr<absl::Time> ctime = FromTimespec(StatxTimespec(stx.stx_ctime));
  if (!atime.ok() || !mtime.ok() || !ctime.ok()) return std::nullopt;
  return StatxTimeSet{.atime = *atime, .mtime = *mtime, .ctime = *ctime};
}

bool StatxTimesAreTimes(const struct statx &stx) {
  return StatxTimes(stx).has_value();
}

namespace {

// The access time that a row holds once a statx with `mode` and `atime` is
// recorded over `row`: the rule of kKeepStamp, for the reply.
absl::Time KeptAtime(const CachedAttr &row, mode_t mode, absl::Time atime) {
  mode_t type = mode & S_IFMT;
  bool stamped = type == S_IFDIR || type == S_IFLNK;
  if (!stamped || (row.st.st_mode & S_IFMT) != type || !row.times.has_value() ||
      row.st.st_nlink == kLinksUnknown) {
    return atime;
  }
  return std::max(row.times->atime, atime);
}

}  // namespace

ReplyAttr WithStatx(CachedAttr attr, const struct statx &stx) {
  std::optional<StatxTimeSet> times = StatxTimes(stx);
  if (times.has_value()) {
    times->atime = KeptAtime(attr, stx.stx_mode, times->atime);
  }
  StatFields &st = attr.st;
  st.st_mode = stx.stx_mode;
  st.st_nlink = stx.stx_nlink;
  st.st_uid = stx.stx_uid;
  st.st_gid = stx.stx_gid;
  st.st_rdev = makedev(stx.stx_rdev_major, stx.stx_rdev_minor);
  st.st_size = static_cast<off_t>(stx.stx_size);
  st.st_blocks = static_cast<blkcnt_t>(stx.stx_blocks);
  st.st_blksize = static_cast<blksize_t>(stx.stx_blksize);
  // A birth time (the epoch included) the reply reports replaces the row's;
  // one it does not report keeps it (as the writers that keep bind only a
  // reported value over a known one), so SameAttrs calls such a reply no
  // difference and the held fill skips instead of writing NULL over it.
  if (std::optional<absl::Time> reported = KnownBtime(stx)) {
    attr.btime = reported;
  }
  if (times.has_value()) {
    attr.times = times;
    return ReplyAttr{.attr = attr};
  }
  // A time that is no time: the reply carries what the backing reported
  // (design.md, runtime invariant checks), and nothing of it is cached: the
  // fields keep the row's times. The caller logs it (FormatRawTimes).
  return ReplyAttr{.attr = attr, .raw_times = RawTimesOf(stx)};
}

RawTimes RawTimesOf(const struct statx &stx) {
  return RawTimes{.atime = StatxTimespec(stx.stx_atime),
                  .mtime = StatxTimespec(stx.stx_mtime),
                  .ctime = StatxTimespec(stx.stx_ctime)};
}

std::string FormatRawTimes(const RawTimes &t) {
  return absl::StrFormat("atime %d.%09d, mtime %d.%09d, ctime %d.%09d",
                         t.atime.tv_sec, t.atime.tv_nsec, t.mtime.tv_sec,
                         t.mtime.tv_nsec, t.ctime.tv_sec, t.ctime.tv_nsec);
}

struct timespec BtimeOrZero(std::optional<absl::Time> btime) {
  // A btime is finite: it came from FromTimespec, which never yields an
  // infinite time, so ToTimespec does not saturate.
  if (!btime.has_value()) return timespec{};
  return absl::ToTimespec(*btime);
}

struct timespec BtimeOrZero(const CachedAttr &attr) {
  return BtimeOrZero(attr.btime);
}

bool SameAttrs(const CachedAttr &attr, const struct statx &stx) {
  // A statx that is not cached is a difference: recording it leaves the row
  // unknown (UpdateAttr).
  if (!StatxTimesAreTimes(stx)) return false;
  CachedAttr fresh = WithStatx(attr, stx).attr;
  // The birth times as the rows hold them (nullopt unknown, a stored 0,0
  // the epoch): WithStatx has already applied the writers' rule, so exact
  // equality is what recording `stx` would store -- a reported one over an
  // unknown one is a change (it learns), an unreported one over a known one
  // is not (it keeps).
  auto same_btime = [](const std::optional<absl::Time> &a,
                       const std::optional<absl::Time> &b) { return a == b; };
  const StatFields &a = attr.st;
  const StatFields &b = fresh.st;
  // The three times as the fields hold them, like the birth time:
  // recording `stx` stores exactly what WithStatx put in them.
  return a.st_mode == b.st_mode && a.st_nlink == b.st_nlink &&
         a.st_uid == b.st_uid && a.st_gid == b.st_gid &&
         a.st_rdev == b.st_rdev && a.st_size == b.st_size &&
         a.st_blocks == b.st_blocks && a.st_blksize == b.st_blksize &&
         attr.times == fresh.times && same_btime(attr.btime, fresh.btime);
}

namespace {

// A struct stat with `fields` and every timespec 0.
struct stat StatWithoutTimes(const StatFields &fields) {
  struct stat st{};
  st.st_ino = fields.st_ino;
  st.st_mode = fields.st_mode;
  st.st_nlink = fields.st_nlink;
  st.st_uid = fields.st_uid;
  st.st_gid = fields.st_gid;
  st.st_rdev = fields.st_rdev;
  st.st_size = fields.st_size;
  st.st_blocks = fields.st_blocks;
  st.st_blksize = fields.st_blksize;
  return st;
}

}  // namespace

absl::StatusOr<struct stat> StatOf(const ReplyAttr &reply) {
  if (!reply.raw_times.has_value()) return StatOf(reply.attr);
  struct stat st = StatWithoutTimes(reply.attr.st);
  st.st_atim = reply.raw_times->atime;
  st.st_mtim = reply.raw_times->mtime;
  st.st_ctim = reply.raw_times->ctime;
  return st;
}

absl::StatusOr<struct stat> StatOf(const CachedAttr &attr) {
  // A row with no times has none to reply, and no stand-in is replied for
  // them: the callers reply an error instead (DirCacheFS::EntryAfterPhase2).
  RET_CHECK(attr.times.has_value())
      << "backing inode " << attr.backing_ino << " holds no times to reply";
  struct stat st = StatWithoutTimes(attr.st);
  // Times that came from FromTimespec or a row are finite.
  ASSIGN_OR_RETURN(st.st_atim, TimespecFromTime(attr.times->atime));
  ASSIGN_OR_RETURN(st.st_mtim, TimespecFromTime(attr.times->mtime));
  ASSIGN_OR_RETURN(st.st_ctim, TimespecFromTime(attr.times->ctime));
  return st;
}

absl::StatusOr<uint32_t> GetGeneration(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlGetGeneration, id));
  uint32_t gen = 0;
  ASSIGN_OR_RETURN(bool found,
                   ReadOne(*stmt, [&](Statement &row) -> absl::Status {
                     ASSIGN_OR_RETURN(gen, row.ColumnInRange<uint32_t>(0));
                     return absl::OkStatus();
                   }));
  if (!found) return NoInode(id);
  return gen;
}

absl::Status ListDir(Context &ctx, InodeId dir, int64_t cursor,
                     ListDirCallback cb) {
  return ListDir(ctx, dir, cursor,
                 [&](std::string_view name, InodeId child, int64_t next_cursor,
                     const CachedAttr *absl_nullable) {
                   return cb(name, child, next_cursor);
                 });
}

absl::Status ListDir(Context &ctx, InodeId dir, int64_t cursor,
                     ListDirAttrsCallback cb, int64_t batch_rows) {
  return ListEntries(
      ctx, dir, cursor, ListingOf::kObjects,
      [&](std::string_view name, InodeId child, int64_t next_cursor,
          const CachedAttr *absl_nullable attr,
          const ListedAs *absl_nullable /*listed*/) {
        return cb(name, child, next_cursor, attr);
      },
      batch_rows);
}

namespace {

// An entry of a listing, in memory.
struct Entry {
  int64_t rowid = 0;
  std::string name;
  InodeId child = 0;
  // Only when the row's attributes are valid.
  std::optional<CachedAttr> attr = std::nullopt;
  std::optional<ListedAs> listed = std::nullopt;
};

// Appends the first `limit` present names after `cursor` (with their inode
// rows' attributes: one join, not a GetAttr per entry) and stubs, merged in
// rowid order. Each half keeps the literal state of its partial index
// (dentries_present, dentries_refused; see schema.sql), so each is a range scan
// with no sort, and the merge reads only as far as the LIMIT. The attribute
// columns of a stub are NULL: its row is not an inode's.
absl::Status ReadEntries(Context &ctx, InodeId dir, int64_t cursor,
                         int64_t limit, std::vector<Entry> &entries) {
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, kSqlListDir, dir, cursor, limit));
  return stmt->ForEachRow([&](Statement &row) -> absl::Status {
    Entry entry = {.rowid = row.Column<int64_t>(0),
                   .name = row.Column<std::string>(1),
                   .child = row.Column<int64_t>(2)};
    // attrs_valid (NULL for a stub: false).
    ASSIGN_OR_RETURN(bool valid, row.ColumnInRange<bool>(3));
    if (valid && !IsHeldUnmarked(ctx, entry.child)) {
      CachedAttr attr;
      RETURN_IF_ERROR(DecodeAttr(row, 3, attr));
      entry.attr = attr;
    }
    entries.push_back(std::move(entry));
    return absl::OkStatus();
  });
}

// The same of the listed names.
absl::Status ReadListedEntries(Context &ctx, InodeId dir, int64_t cursor,
                               int64_t limit, std::vector<Entry> &entries) {
  constexpr int kType = 3;  // the column of kSqlListedRows
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, kSqlListedRows, dir, cursor, limit));
  return stmt->ForEachRow([&](Statement &row) {
    std::optional<int64_t> type = row.Column<std::optional<int64_t>>(kType);
    entries.push_back(
        {.rowid = row.Column<int64_t>(0),
         .name = row.Column<std::string>(1),
         .listed = ListedAs{.ino = row.Column<uint64_t>(2),
                            .type = static_cast<mode_t>(type.value_or(0))}});
    return absl::OkStatus();
  });
}

// Adds the listed names to `entries`, which has the others: the first `limit`
// of both, in the order of their rows.
absl::Status AddListedEntries(Context &ctx, InodeId dir, int64_t cursor,
                              int64_t limit, std::vector<Entry> &entries) {
  size_t others = entries.size();
  RETURN_IF_ERROR(ReadListedEntries(ctx, dir, cursor, limit, entries));
  if (entries.size() == others) return absl::OkStatus();
  // Each has its first ones, so the first of both are among these.
  absl::c_sort(entries, [](const Entry &a, const Entry &b) {
    return a.rowid < b.rowid;
  });
  if (std::ssize(entries) > limit) entries.resize(static_cast<size_t>(limit));
  return absl::OkStatus();
}

}  // namespace

absl::Status ListEntries(Context &ctx, InodeId dir, int64_t cursor,
                         ListingOf of, ListNamesCallback cb,
                         int64_t batch_rows) {
  int64_t limit = std::clamp<int64_t>(batch_rows, 1, kListDirBatch);
  std::vector<Entry> batch;
  while (true) {
    batch.clear();
    RETURN_IF_ERROR(ReadEntries(ctx, dir, cursor, limit, batch));
    if (of == ListingOf::kNames) {
      RETURN_IF_ERROR(AddListedEntries(ctx, dir, cursor, limit, batch));
    }
    // The statements are reset now, so callbacks may use the cache freely.
    for (const Entry &entry : batch) {
      ASSIGN_OR_RETURN(bool more,
                       cb(entry.name, entry.child, entry.rowid,
                          entry.attr.has_value() ? &*entry.attr : nullptr,
                          entry.listed.has_value() ? &*entry.listed : nullptr));
      if (!more) return absl::OkStatus();
    }
    if (std::ssize(batch) < limit) return absl::OkStatus();
    cursor = batch.back().rowid;
  }
}

absl::StatusOr<bool> ChildrenComplete(Context &ctx, InodeId dir) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlChildrenComplete, dir));
  bool complete = false;
  RETURN_IF_ERROR(ReadOne(*stmt, [&](Statement &row) -> absl::Status {
                    ASSIGN_OR_RETURN(complete, row.ColumnInRange<bool>(0));
                    return absl::OkStatus();
                  }).status());
  return complete;
}

absl::StatusOr<ListingState> GetListingState(Context &ctx, InodeId dir,
                                             int64_t cursor, ListingOf of) {
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx,
                         of == ListingOf::kNames ? kSqlGetListingState
                                                 : kSqlGetObjectListingState,
                         dir, cursor));
  ListingState state;
  RETURN_IF_ERROR(
      ReadOne(*stmt, [&](Statement &row) -> absl::Status {
        ASSIGN_OR_RETURN(state.complete, row.ColumnInRange<bool>(0));
        state.first_unknown = row.Column<std::optional<int64_t>>(1);
        auto listed = row.Column<std::optional<int64_t>>(2);
        if (listed.has_value()) {
          state.first_unknown =
              std::min(*listed, state.first_unknown.value_or(*listed));
        }
        return absl::OkStatus();
      }).status());
  return state;
}

absl::StatusOr<bool> IsDirComplete(Context &ctx, InodeId dir) {
  ASSIGN_OR_RETURN(ListingState state,
                   GetListingState(ctx, dir, 0, ListingOf::kNames));
  return state.complete && !state.first_unknown.has_value();
}

namespace {

// The access, modify and change times of `row`, in its columns from `first` on.
RawTimes TimesOf(Statement &row, int first) {
  constexpr int kColumnsOfATime = 2;  // seconds and nanoseconds
  auto time = [&](int column) {
    return timespec{.tv_sec = row.Column<int64_t>(column),
                    .tv_nsec = row.Column<int64_t>(column + 1)};
  };
  return {.atime = time(first),
          .mtime = time(first + kColumnsOfATime),
          .ctime = time(first + (2 * kColumnsOfATime))};
}

// Whether the access time is later than both changes, so that by relatime it is
// not due until it is a day old.
bool IsAfterTheChanges(const RawTimes &times) {
  auto is_after = [&](const timespec &change) {
    return std::pair(times.atime.tv_sec, times.atime.tv_nsec) >
           std::pair(change.tv_sec, change.tv_nsec);
  };
  return is_after(times.mtime) && is_after(times.ctime);
}

// Keeps for TouchAtime what it would find of `id`, whose known times are
// `times`, if that is that none is due.
void NoteTimes(Context &ctx, InodeId id, const RawTimes &times) {
  if (!IsAfterTheChanges(times)) return;
  ctx.atimes_not_due.Keep({.id = id, .changes = ctx.db.TotalChanges()},
                          times.atime.tv_sec);
}

}  // namespace

absl::StatusOr<std::string> CachedReadlink(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlReadLink, id));
  std::string target;
  ASSIGN_OR_RETURN(bool found, ReadOne(*stmt, [&](Statement &row) {
                     target = row.Column<std::string>(0);
                     // A value that is no bool is for TouchAtime to refuse.
                     if (row.Column<int64_t>(1) == 1) {
                       NoteTimes(ctx, id, TimesOf(row, 2));
                     }
                     return absl::OkStatus();
                   }));
  if (!found) {
    return NotFoundErrorBuilder() << "No cached symlink target for " << id;
  }
  return target;
}

namespace {

// nullopt if there is no row for `id`.
absl::StatusOr<std::optional<bool>> XattrsComplete(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlXattrsComplete, id));
  std::optional<bool> complete;
  RETURN_IF_ERROR(ReadOne(*stmt, [&](Statement &row) -> absl::Status {
                    ASSIGN_OR_RETURN(complete, row.ColumnInRange<bool>(0));
                    return absl::OkStatus();
                  }).status());
  return complete;
}

}  // namespace

absl::StatusOr<std::optional<std::vector<std::string>>> ListXattrs(Context &ctx,
                                                                   InodeId id) {
  ASSIGN_OR_RETURN(std::optional<bool> complete, XattrsComplete(ctx, id));
  if (!complete.has_value()) return NoInode(id);
  if (!*complete) return std::nullopt;
  // A listing must not leave out a name whose presence is unknown.
  ASSIGN_OR_RETURN(Statement * unknown_stmt,
                   Query(ctx, kSqlAnyXattrUnknown, id));
  ASSIGN_OR_RETURN(bool any_unknown, ReadOne(*unknown_stmt, [](Statement &) {
                     return absl::OkStatus();
                   }));
  if (any_unknown) return std::nullopt;
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlListPresentXattrs, id));
  std::vector<std::string> names;
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
    names.push_back(row.Column<std::string>(0));
    return absl::OkStatus();
  }));
  return names;
}

absl::StatusOr<std::optional<std::string>> GetXattr(Context &ctx, InodeId id,
                                                    std::string_view name) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlGetXattr, id, Blob(name)));
  std::optional<std::string> state;
  std::optional<std::string> value;
  RETURN_IF_ERROR(ReadOne(*stmt, [&](Statement &row) {
                    state = row.Column<std::string>(0);
                    value = row.Column<std::optional<std::string>>(1);
                    return absl::OkStatus();
                  }).status());
  auto absent = [&] {
    return NotFoundErrorBuilder()
           << "Inode " << id << " has no xattr " << EscapeBytes(name);
  };
  if (state.has_value()) {
    if (*state == "present") {
      RET_CHECK(value.has_value()) << "present xattr row without a value";
      return value;
    }
    if (*state == "absent") return absent();
    RET_CHECK_EQ(*state, "unknown") << "bad xattrs.state";
    return std::nullopt;
  }

  // No row: the set's completeness decides.
  ASSIGN_OR_RETURN(std::optional<bool> complete, XattrsComplete(ctx, id));
  if (!complete.has_value()) return NoInode(id);
  if (*complete) return absent();
  return std::nullopt;
}

absl::StatusOr<AttrAndHandle> GetAttrAndHandle(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlGetAttrAndHandle, id));
  AttrAndHandle result;
  ASSIGN_OR_RETURN(
      bool found, ReadOne(*stmt, [&](Statement &row) -> absl::Status {
        RETURN_IF_ERROR(DecodeAttr(row, 0, result.attr));
        // The handle's columns follow the attributes'.
        constexpr int handle_type = kRowMode + kNumAttrColumns;
        if (row.ColumnIsNull(handle_type + 1)) {
          return NotFoundErrorBuilder() << "No cached handle for inode " << id;
        }
        ASSIGN_OR_RETURN(result.handle.handle_type,
                         row.ColumnInRange<int>(handle_type));
        result.handle.bytes = row.Column<std::vector<uint8_t>>(handle_type + 1);
        return absl::OkStatus();
      }));
  if (!found) return NoInode(id);
  if (IsHeldUnmarked(ctx, id)) result.attr.valid = false;
  return result;
}

absl::StatusOr<FileHandle> GetHandle(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlGetHandle, id));
  std::optional<FileHandle> handle;
  ASSIGN_OR_RETURN(
      bool found, ReadOne(*stmt, [&](Statement &row) -> absl::Status {
        if (row.ColumnIsNull(1)) return absl::OkStatus();
        FileHandle fh;
        ASSIGN_OR_RETURN(fh.handle_type, row.ColumnInRange<int>(0));
        fh.bytes = row.Column<std::vector<uint8_t>>(1);
        handle = std::move(fh);
        return absl::OkStatus();
      }));
  if (!found) return NoInode(id);
  if (!handle.has_value()) {
    return NotFoundErrorBuilder() << "No cached handle for inode " << id;
  }
  return *std::move(handle);
}

absl::StatusOr<std::optional<NamedIn>> PresentName(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlPresentDentryByInode, id));
  return ReadRow<NamedIn>(*stmt, [](Statement &row) {
    return NamedIn{.parent = row.Column<int64_t>(0),
                   .name = row.Column<std::string>(1)};
  });
}

absl::StatusOr<std::optional<InodeId>> NextWithUnknownNames(Context &ctx,
                                                            InodeId after) {
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, kSqlNextWithUnknownNames, after));
  return ReadRow<InodeId>(
      *stmt, [](Statement &row) { return row.Column<int64_t>(0); });
}

absl::StatusOr<std::optional<InodeId>> CachedParentOf(Context &ctx,
                                                      InodeId dir) {
  if (dir == kRootInode) return kRootInode;
  // One statement for "is there such an inode" (NotFound if not, as
  // RequireInode says) and its parents: the LEFT JOIN gives one NULL row for
  // an inode with no present dentry and none for a missing inode. LIMIT 2 is
  // enough to tell "one" from "more than one".
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlParentOf, dir));
  bool inode_exists = false;
  std::vector<InodeId> parents;
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
    inode_exists = true;
    if (!row.ColumnIsNull(0)) parents.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  if (!inode_exists) return NoInode(dir);
  if (parents.empty()) return std::nullopt;
  // Directories cannot be hard linked, so two cached dentries for one
  // directory means the cache is inconsistent.
  RET_CHECK_EQ(parents.size(), 1u)
      << "directory " << dir << " has more than one cached dentry";
  return parents.front();
}

// --- Writes ---------------------------------------------------------------

absl::StatusOr<std::optional<mode_t>> ModeIfNotKnownOutside(Context &ctx,
                                                            InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlModeIfNotKnownOutside, id));
  std::optional<mode_t> mode;
  RETURN_IF_ERROR(ReadOne(*stmt, [&](Statement &row) {
                    mode.emplace(static_cast<mode_t>(row.Column<int64_t>(0)));
                    return absl::OkStatus();
                  }).status());
  return mode;
}

absl::StatusOr<bool> KnownOutside(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlKnownOutside, id));
  return ReadOne(*stmt, [](Statement &) { return absl::OkStatus(); });
}

absl::StatusOr<int64_t> CountNamesOf(Context &ctx, InodeId id) {
  return ReadNumber(ctx, kSqlCountNamesOf, id);
}

namespace {

// What rule C's mark needs (formal/README.md, "The names below model"): where a
// failed write of metadata stops the filesystem, an fsync that succeeds proves
// the object as it is; a file's covers its data too. (Of anything but a file
// that is all there is, and its fsync may have no answer: a symlink cannot be
// opened, a FIFO has none.) Elsewhere nothing proves it before the next boot,
// as a failed write is told to whoever asks first.
DirtyNeeds FirstRecordNeeds(const Context &ctx, mode_t mode) {
  if (ctx.filesystem.sync_scheme == SyncScheme::kEachObject) {
    return DirtyNeeds::kFailed;
  }
  return S_ISREG(mode) ? DirtyNeeds::kWritten : DirtyNeeds::kChanged;
}

// Whether what was read of `id` just now, `stx`, shows it to be outside every
// mountpoint name. Every present name that the cache has is in a directory that
// is (CanFill, Mutation::Owns): of a directory one is enough, of anything else
// there are as many as it has links. (Not asked of the root, which has no name:
// every start records its link count before all else (UpsertRoot), so it is
// known to be outside.)
absl::StatusOr<bool> ShownOutside(Context &ctx, InodeId id,
                                  const struct statx &stx) {
  const MountpointNames &mountpoints = ctx.mountpoints;
  if (!mountpoints.Guarded()) {
    // Of a file that a handle has reached, one name: SOURCE's own links are all
    // that the cache can know of.
    if (!ctx.unnamed_rows || S_ISDIR(stx.stx_mode)) return true;
    ASSIGN_OR_RETURN(int64_t names, CountNamesOf(ctx, id));
    return names > 0;
  }
  if (mountpoints.Below(id)) return false;
  if (mountpoints.outside.contains(id)) return true;
  ASSIGN_OR_RETURN(int64_t names, CountNamesOf(ctx, id));
  return names >= (S_ISDIR(stx.stx_mode) ? 1 : int64_t{stx.stx_nlink});
}

// After a record of `stx` for `id`, which was not known to be outside.
absl::Status JudgeRecord(Context &ctx, InodeId id, const struct statx &stx) {
  if (stx.stx_nlink == 0) {
    return ctx.unnamed_rows ? Execute(ctx, kSqlForgetSide, id).status()
                            : absl::OkStatus();
  }
  ASSIGN_OR_RETURN(bool outside, ShownOutside(ctx, id, stx));
  if (!outside) return Execute(ctx, kSqlForgetSide, id).status();
  return MarkDirty(ctx, {{id}}, FirstRecordNeeds(ctx, stx.stx_mode));
}

// The same of a row that was made of `stx` just now. (Where only
// Context::unnamed_rows matters, whoever makes one by a name gives it that name
// next, and RecordByNumber sees to its own.)
absl::Status JudgeNewRow(Context &ctx, InodeId id, const struct statx &stx) {
  if (!ctx.mountpoints.MarksFirstRecords() || stx.stx_nlink == 0) {
    return absl::OkStatus();
  }
  return JudgeRecord(ctx, id, stx);
}

// Runs `write`, which records `stx` as the attributes of `id`, in the caller's
// transaction, by the rules for mountpoint names: attributes of what is not
// known to be outside do not stay (A), and the first that show it to be so come
// with a dirty mark (C). What has no link has none below: nobody reaches it but
// dcfs, which keeps its attributes unknown.
absl::Status RecordAttrs(Context &ctx, InodeId id, const struct statx &stx,
                         absl::FunctionRef<absl::Status()> write) {
  if (!ctx.mountpoints.MarksFirstRecords() && !ctx.unnamed_rows) return write();
  ASSIGN_OR_RETURN(bool known, KnownOutside(ctx, id));
  RETURN_IF_ERROR(write());
  return known ? absl::OkStatus() : JudgeRecord(ctx, id, stx);
}

// Every row UpsertInode already has for this backing inode number, split
// into at most one match (`existing`) and the rest (`stale`, left over from
// before the number was recycled).
//
// A row is the same object only if its generation (when both are known:
// nonzero), its stored handle bytes and its birth time all match too. The
// generation alone is not enough: it is 0
// ("unknown") for symlinks and special files and on filesystems without
// FS_IOC_GETVERSION, yet the backing handle still encodes the real
// generation (audit F5); and btrfs can reissue an identical (ino,
// generation, handle) after its own power loss rolled back a transaction,
// which only the birth time tells apart (audit F6). The birth times compare
// as BtimesAgree (the model's BtAgree): unknown on either side agrees, and
// two known ones -- a reported epoch included -- only when equal. None of
// this costs a syscall: the handle and statx (with STATX_BTIME) are already
// in hand.
struct MatchingRows {
  struct Existing {
    InodeId id = 0;
    // An error if the stored one is out of range: for the caller that hands
    // it out (UpsertInode), not for one that asks only which row it is
    // (RowOfBackingObject, which a start calls). Which row matches does not
    // depend on it.
    absl::StatusOr<uint32_t> fuse_gen;
  };
  std::optional<Existing> existing;
  std::vector<InodeId> stale;
};

absl::StatusOr<MatchingRows> FindMatchingRows(Context &ctx, uint64_t ino,
                                              const FileHandle &handle,
                                              uint64_t backing_gen,
                                              const struct statx &stx) {
  ASSIGN_OR_RETURN(Statement * find, Query(ctx, kSqlFindMatchingInodes, ino));
  std::optional<absl::Time> probed_btime = KnownBtime(stx);
  MatchingRows rows;
  RETURN_IF_ERROR(find->ForEachRow([&](Statement &row) {
    InodeId id = row.Column<int64_t>(0);
    // A generation of 0 is "unknown" (ReadGeneration could not
    // read it), not a value, on either side: as VerifyBackingIdentity,
    // it does not tell objects apart by itself -- the handle below does.
    const uint64_t stored_gen = row.Column<uint64_t>(2);
    bool same =
        stored_gen == backing_gen || stored_gen == 0 || backing_gen == 0;
    if (same && !row.ColumnIsNull(4)) {
      // In 64 bits: a type out of an int's range is no object's, so the row
      // does not match, and goes with the stale ones.
      same = row.Column<int64_t>(3) == handle.handle_type &&
             row.Column<std::vector<uint8_t>>(4) == handle.bytes;
    }
    // Columns 5 and 6 are the row's birth time (NULL when unknown).
    if (same) {
      ASSIGN_OR_RETURN(std::optional<absl::Time> stored, ReadBtime(row, 5));
      same = BtimesAgree(stored, probed_btime);
    }
    if (same) {
      rows.existing = MatchingRows::Existing{
          .id = id, .fuse_gen = row.ColumnInRange<uint32_t>(1)};
    } else {
      rows.stale.push_back(id);
    }
    return absl::OkStatus();
  }));
  return rows;
}

// After an insert of a row from `stx`: one whose times are not times was
// bound with no times (BindAttrs), so the row's attributes are unknown and
// the next access reads the backing again (and replies what it reports; a
// mutation's reply whose read fails replies its probe's statx, or else the
// read's error: EntryAfterPhase2). A row that is updated instead keeps its
// attributes (UpdateAttr, UpdateMatchingRow, UpsertRoot).
absl::Status NoteUncachedTimes(Context &ctx, InodeId id,
                               const struct statx &stx) {
  if (StatxTimesAreTimes(stx)) return absl::OkStatus();
  return MarkAttrsUnknown(ctx, id);
}

// The handle already matches (or the row had none): update `id`'s row with
// the freshly probed handle and attributes.
absl::Status UpdateMatchingRow(Context &ctx, InodeId id,
                               const FileHandle &handle,
                               const struct statx &stx) {
  if (!StatxTimesAreTimes(stx)) {
    // The identity matched, so the handle is written; the attributes are
    // not taken, and stay unknown.
    ASSIGN_OR_RETURN(Statement * update,
                     ctx.db.Prepared(kSqlUpdateMatchingHandle));
    RETURN_IF_ERROR(BindHandle(*update, 1, handle));
    RETURN_IF_ERROR(update->Bind(3, static_cast<int64_t>(stx.stx_nlink)));
    RETURN_IF_ERROR(update->Bind(4, id));
    return update->ExecuteOnce();
  }
  ASSIGN_OR_RETURN(Statement * update, ctx.db.Prepared(kSqlUpdateMatchingRow));
  RETURN_IF_ERROR(BindHandle(*update, 1, handle));
  RETURN_IF_ERROR(BindAttrs(*update, 3, stx));
  RETURN_IF_ERROR(update->Bind(3 + kNumAttrColumns, id));
  return update->ExecuteOnce();
}

// UpdateMatchingRow for a fill that may not fill the row: the handle is
// written, and the attributes are left as they were and unknown.
absl::Status UpdateOverlappedRow(Context &ctx, InodeId id,
                                 const FileHandle &handle) {
  ASSIGN_OR_RETURN(Statement * handle_alone,
                   ctx.db.Prepared(kSqlUpdateOverlappedHandle));
  RETURN_IF_ERROR(BindHandle(*handle_alone, 1, handle));
  RETURN_IF_ERROR(handle_alone->Bind(3, id));
  return handle_alone->ExecuteOnce();
}

// No existing row matched: insert a fresh one. Its nodeid and generation are
// the backing's inode number and generation where the handle holds them
// (BackingFilesystem::handle_format), else the next one up and a random one.
absl::StatusOr<UpsertResult> InsertNewRow(Context &ctx, const AnswerMark &mark,
                                          uint64_t ino, uint64_t backing_gen,
                                          const FileHandle &handle,
                                          const struct statx &stx) {
  if (ctx.filesystem.handle_format.has_value()) {
    ASSIGN_OR_RETURN(HandleIdentity identity,
                     ReadHandle(*ctx.filesystem.handle_format, handle));
    InodeId id = static_cast<InodeId>(kDerivedNodeidBase + ino);
    RETURN_IF_ERROR(StartClean(ctx, mark, id, identity.generation));
    ASSIGN_OR_RETURN(Statement * insert, ctx.db.Prepared(kSqlReinstateInode));
    RETURN_IF_ERROR(
        insert->BindAll(id, ino, backing_gen, int64_t{identity.generation}));
    RETURN_IF_ERROR(BindHandle(*insert, 5, handle));
    RETURN_IF_ERROR(BindAttrs(*insert, 7, stx));
    RETURN_IF_ERROR(insert->ExecuteOnce());
    RETURN_IF_ERROR(NoteUncachedTimes(ctx, id, stx));
    return UpsertResult{
        .id = id, .fuse_gen = identity.generation, .created = true};
  }
  // Random, never 0 (the root's): see schema.sql's identity model.
  const uint32_t fuse_gen = absl::Uniform(absl::IntervalClosedClosed, ctx.rng,
                                          uint32_t{1}, UINT32_MAX);
  ASSIGN_OR_RETURN(Statement * insert, ctx.db.Prepared(kSqlInsertNewRow));
  RETURN_IF_ERROR(insert->BindAll(ino, backing_gen, int64_t{fuse_gen}));
  RETURN_IF_ERROR(BindHandle(*insert, 4, handle));
  RETURN_IF_ERROR(BindAttrs(*insert, 6, stx));
  RETURN_IF_ERROR(insert->ExecuteOnce());
  InodeId id = ctx.db.LastInsertRowId();
  RETURN_IF_ERROR(NoteUncachedTimes(ctx, id, stx));
  return UpsertResult{.id = id, .fuse_gen = fuse_gen, .created = true};
}

// Marks the new row of a file of which the kernel shows what the disk has not.
absl::Status NoteOnDisk(Context &ctx, InodeId id, StatOnDisk on_disk) {
  if (on_disk == StatOnDisk::kNotKnownToDiffer) return absl::OkStatus();
  return MarkDirty(ctx, {{id}}, DirtyNeeds::kFailed);
}

}  // namespace

absl::Status ReinstateInode(Context &ctx, const AnswerMark &mark, InodeId id,
                            uint32_t fuse_gen, const FileHandle &handle,
                            const struct statx &stx, uint64_t backing_gen,
                            ReinstatedHold hold) {
  ASSIGN_OR_RETURN(Statement * insert, ctx.db.Prepared(kSqlReinstateInode));
  RETURN_IF_ERROR(insert->BindAll(id, static_cast<uint64_t>(stx.stx_ino),
                                  backing_gen, static_cast<int64_t>(fuse_gen)));
  RETURN_IF_ERROR(BindHandle(*insert, 5, handle));
  RETURN_IF_ERROR(BindAttrs(*insert, 7, stx));
  RETURN_IF_ERROR(insert->ExecuteOnce());
  RETURN_IF_ERROR(JudgeNewRow(ctx, id, stx));
  // A relinked object is a written file, always (only an O_TMPFILE file,
  // born with a writable open, can get a name back: fs/namei.c:vfs_link's
  // I_LINKABLE; formal/kcache.tla, RelinkWritten): a writer of it, or a
  // mapping that outlived one, may store to it with no request, so its
  // attributes are unknown until its last FORGET reconciles them
  // (RelinkKeepsUnknown), and its row is a mutation's dirty row, as a
  // created object's is (formal/dcfs.tla's "frelink").
  // Pinned: RelinkFactsTest.AFileWhoseLastNameWentGetsNoOther
  // Pinned: RelinkFactsTest.ATmpfileGetsItsFirstNameAndNoneAfterIt
  RETURN_IF_ERROR(MarkAttrsUnknown(ctx, id));
  InodeId ids[] = {id};
  RETURN_IF_ERROR(MarkDirty(ctx, ids, DirtyNeeds::kWritten));
  // Its written hold, whoever holds it, nobody included (row F3014;
  // formal/dcfs_atime.tla, RelinkHeldMark's Mapping arm): a shared
  // mapping made through the O_TMPFILE file's writable open outlives
  // every open (fs/backing-file.c:backing_file_mmap), and an O_PATH open
  // of /proc/self/fd/N, which sends no OPEN, can link it. Committed with
  // the row, so no crash leaves one without the other; NoteRowBack puts
  // the inode in written_ once this commits.
  // Pinned: LeaseFactsTest.ASharedMappingIsRefusedUntilItGoes
  // Pinned: KernelFactsFuseRequestsTest.ATmpfileIsLinkedByAnOpenTheServerNeverSaw
  if (hold == ReinstatedHold::kNone) return absl::OkStatus();
  RETURN_IF_ERROR(MarkWrittenHeld(ctx, id));
  // Written from here on (MayBePunched), before written_ has it: so that
  // the caller's record of the probe's xattrs (RecordXattrs) leaves the
  // capability unrecorded, as it stays while the written hold stands. The
  // settle (DirCacheFS::SettleReinstated) takes the note.
  if (ctx.removed != nullptr) ctx.removed->NoteReinstated(mark, id);
  return absl::OkStatus();
}

absl::StatusOr<UpsertResult> UpsertInode(Context &ctx, CacheFill snapshot,
                                         const FileHandle &handle,
                                         const struct statx &stx,
                                         uint64_t backing_gen,
                                         StatOnDisk on_disk, Born born) {
  const uint64_t ino = stx.stx_ino;
  AnswerMark mountpoint_mark = ctx.MarkMountpointRow(ino);
  UpsertResult result;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    // Collected up front so the cursor is closed before we write.
    ASSIGN_OR_RETURN(MatchingRows rows,
                     FindMatchingRows(ctx, ino, handle, backing_gen, stx));

    if (rows.existing.has_value()) {
      InodeId id = rows.existing->id;
      ASSIGN_OR_RETURN(uint32_t fuse_gen, rows.existing->fuse_gen);
      if (CanFill(ctx, snapshot, id)) {
        RETURN_IF_ERROR(RecordAttrs(ctx, id, stx, [&] {
          return UpdateMatchingRow(ctx, id, handle, stx);
        }));
      } else {
        // `stx` may be older than the row: none of it is written.
        RETURN_IF_ERROR(UpdateOverlappedRow(ctx, id, handle));
      }
      result = UpsertResult{.id = id, .fuse_gen = fuse_gen, .created = false};
      return absl::OkStatus();
    }

    // Else the rows with the number may be of a newer directory. The kernel
    // sends a LOOKUP again, once, and then tells the program (fs/namei.c:
    // filename_lookup, Linux v7.3-rc7).
    // Pinned: FuseAbsentNameFactsTest.EstaleMakesTheKernelAskOnceMoreAndGiveThatError
    if (born == Born::kAnywhere && ctx.hidden_files.has_value() &&
        S_ISDIR(stx.stx_mode) &&
        !NoMutationSince(ctx, snapshot, GuardOfNumber(ino))) {
      return ErrnoToStatus(
          ESTALE, absl::StrCat("A directory with the inode number ", ino,
                               " was removed while this one was read"));
    }

    // The backing filesystem reused this inode number for a new object: the
    // old rows describe something that no longer exists. Invalidated before
    // the insert, which may reuse the old row's exact identity triple.
    for (InodeId id : rows.stale) {
      RETURN_IF_ERROR(InvalidateInode(ctx, id));
    }
    // Row F1632 (formal/ident.tla's Upsert, OneObjectOneNodeid): an object
    // a removed record holds has a nodeid the kernel holds already, and no
    // row (a LINK of it whose record failed after the linkat). Its row
    // comes back under that nodeid and generation, as RecordRelinked's
    // would have, and is new to the callers (born dirty under a marked
    // parent, as any row inserted here: RecordChild). The record goes once
    // the row is known to have committed (DirCacheFS::SettleReinstated).
    if (ctx.removed != nullptr) {
      if (std::optional<RemovedIdentities::Holder> holder =
              ctx.removed->Holding(ino)) {
        // The kernel holds the nodeid (the record answers for it until its
        // last FORGET): a written hold (which notes the reinstatement).
        AnswerMark mark(ctx.answers, holder->id);
        RETURN_IF_ERROR(ReinstateInode(ctx, mark, holder->id, holder->fuse_gen,
                                       handle, stx, backing_gen,
                                       ReinstatedHold::kWritten));
        // Until then, over calls on the source too, the record answers for the
        // nodeid from the object itself, as the unknown row does.
        ctx.removed->MarkUntilSettled(std::move(mark));
        result = UpsertResult{
            .id = holder->id, .fuse_gen = holder->fuse_gen, .created = true};
        return NoteOnDisk(ctx, holder->id, on_disk);
      }
    }
    ASSIGN_OR_RETURN(result, InsertNewRow(ctx, mountpoint_mark, ino,
                                          backing_gen, handle, stx));
    RETURN_IF_ERROR(NoteOnDisk(ctx, result.id, on_disk));
    if (!CanFill(ctx, snapshot, result.id)) {
      RETURN_IF_ERROR(MarkAttrsUnknown(ctx, result.id));
    }
    if (born == Born::kHere) return absl::OkStatus();
    return JudgeNewRow(ctx, result.id, stx);
  }));
  if (ctx.hidden_files.has_value() &&
      ctx.hidden_files->late().contains(handle)) {
    // While there are requests this is inside the caller's transaction, whose
    // commit the mark need not outlast: see AnswerMark.
    ctx.hidden_files->NoteHandle(AnswerMark(ctx.answers, result.id), result.id,
                                 handle);
  }
  return result;
}

absl::Status UpsertRoot(Context &ctx, CacheFill snapshot,
                        const FileHandle &handle, const struct statx &stx,
                        uint64_t backing_gen) {
  RET_CHECK(NoMutationSince(ctx, snapshot, kRootInode))
      << "the root was mutated while the start recorded it";
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, kRootInode));
    // Any other row claiming the root's backing inode number is a leftover
    // from before the number was recycled into the root; it would also
    // collide with the root's new identity.
    ASSIGN_OR_RETURN(Statement * find,
                     Query(ctx, kSqlFindStaleRootInodes,
                           static_cast<uint64_t>(stx.stx_ino), kRootInode));
    std::vector<InodeId> stale;
    RETURN_IF_ERROR(find->ForEachRow([&](Statement &row) {
      stale.push_back(row.Column<int64_t>(0));
      return absl::OkStatus();
    }));
    for (InodeId id : stale) {
      RETURN_IF_ERROR(InvalidateInode(ctx, id));
    }

    if (!StatxTimesAreTimes(stx)) {
      ASSIGN_OR_RETURN(Statement * update,
                       ctx.db.Prepared(kSqlUpdateRootIdentity));
      RETURN_IF_ERROR(
          update->BindAll(static_cast<uint64_t>(stx.stx_ino), backing_gen));
      RETURN_IF_ERROR(BindHandle(*update, 3, handle));
      RETURN_IF_ERROR(update->Bind(5, static_cast<int64_t>(stx.stx_mode)));
      RETURN_IF_ERROR(update->Bind(6, static_cast<int64_t>(stx.stx_nlink)));
      RETURN_IF_ERROR(update->Bind(7, kRootInode));
      return update->ExecuteOnce();
    }
    ASSIGN_OR_RETURN(Statement * update, ctx.db.Prepared(kSqlUpdateRoot));
    RETURN_IF_ERROR(
        update->BindAll(static_cast<uint64_t>(stx.stx_ino), backing_gen));
    RETURN_IF_ERROR(BindHandle(*update, 3, handle));
    RETURN_IF_ERROR(BindAttrs(*update, 5, stx));
    RETURN_IF_ERROR(update->Bind(5 + kNumAttrColumns, kRootInode));
    return update->ExecuteOnce();
  });
}

namespace {

// Sets (parent, name) to `state` (pointing at `child` iff 'present'), an
// unknown one as `listed` has it, if that is given. An
// upsert rather than INSERT OR REPLACE: REPLACE deletes and reinserts,
// giving the entry a new rowid, which would make an in-progress ListDir
// (whose cursor is a rowid) see a renamed-over name twice.
absl::Status PutDentry(Context &ctx, InodeId parent, std::string_view name,
                       std::string_view state, std::optional<InodeId> child,
                       std::optional<ListedAs> listed = std::nullopt) {
  std::optional<uint64_t> ino;
  std::optional<int64_t> type;
  if (listed.has_value()) {
    ino = listed->ino;
    if (listed->type != 0) type = int64_t{listed->type};
  }
  return Execute(ctx, kSqlPutDentry, parent, Blob(name), state, child, ino,
                 type)
      .status();
}

}  // namespace

absl::Status LinkDentry(Context &ctx, InodeId parent, std::string_view name,
                        InodeId child) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, parent));
    RETURN_IF_ERROR(RequireInode(ctx, child));
    return PutDentry(ctx, parent, name, "present", child);
  });
}

absl::Status RecordNamed(Context &ctx, CacheFill snapshot, InodeId id,
                         const struct statx &stx) {
  if (!ctx.MayLackSide()) return absl::OkStatus();
  if (!CanFill(ctx, snapshot, id)) return absl::OkStatus();
  ASSIGN_OR_RETURN(bool known, KnownOutside(ctx, id));
  return known ? absl::OkStatus() : UpdateAttr(ctx, id, stx);
}

absl::Status SetNegative(Context &ctx, InodeId parent, std::string_view name) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, parent));
    return PutDentry(ctx, parent, name, "absent", std::nullopt);
  });
}

namespace {

// A new placeholder's nodeid: the next up from the highest ever handed out
// (cache_state.last_placeholder_id), from kPlaceholderNodeidBase. A wipe
// resets the counter and a power loss may roll it back, so a nodeid may come
// again: its new generation is what tells it from the old (SetRefused).
absl::StatusOr<InodeId> NextPlaceholderId(Context &ctx) {
  ASSIGN_OR_RETURN(Statement * last, Query(ctx, kSqlGetLastPlaceholderId));
  ASSIGN_OR_RETURN(std::optional<std::optional<int64_t>> state,
                   ReadRow<std::optional<int64_t>>(*last, [](Statement &row) {
                     return row.Column<std::optional<int64_t>>(0);
                   }));
  RET_CHECK(state.has_value()) << "the cache_state row is missing";
  std::optional<int64_t> highest = *state;
  // 2^62 placeholders before the range ends: none reaches it.
  RET_CHECK(highest != -1) << "no placeholder nodeid left";
  InodeId id = highest.has_value() ? *highest + 1 : kFirstPlaceholderStub;
  RETURN_IF_ERROR(Execute(ctx, kSqlSetLastPlaceholderId, id).status());
  return id;
}

}  // namespace

absl::StatusOr<InodeId> SetRefused(Context &ctx, InodeId parent,
                                   std::string_view name,
                                   const struct statx &root,
                                   const BoundaryIdentity &boundary) {
  InodeId id = 0;
  bool kept = false;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, parent));
    RETURN_IF_ERROR(PutDentry(ctx, parent, name, "refused", std::nullopt));
    ASSIGN_OR_RETURN(Statement * existing,
                     Query(ctx, kSqlFindSubvolume, parent, Blob(name)));
    std::optional<SubvolumeRow> row;
    RETURN_IF_ERROR(ReadOne(*existing, [&](Statement &r) {
                      return ReadSubvolumeRow(r, row.emplace());
                    }).status());
    uint32_t generation = 0;
    if (const auto *subvolume = std::get_if<SubvolumeIdentity>(&boundary)) {
      id = StubId(*subvolume);
      generation = subvolume->generation;
    } else if (row.has_value() && IsPlaceholderStub(row->id)) {
      // The placeholder at this name already (refused, or forgotten since).
      id = row->id;
      generation = row->attr.fuse_gen;
    } else {
      // A random nonzero generation, as an inode row's (schema.sql's
      // identity model): its nodeid may have been handed out before.
      ASSIGN_OR_RETURN(id, NextPlaceholderId(ctx));
      generation = absl::Uniform(absl::IntervalClosedClosed, ctx.rng,
                                 uint32_t{1}, UINT32_MAX);
    }
    // A root whose statx times are not times keeps the good times the row
    // holds if the row is this stub's (refused, or forgotten since); a row of
    // another, or none, gets the epoch (its columns are NOT NULL). The reply
    // carries the row's times with the normal timeout, and nothing stats the
    // root again (russ, 2026-12-01, option (a) of row F1357).
    struct statx stored = root;
    kept = row.has_value() && row->id == id;
    if (!StatxTimesAreTimes(root)) {
      stored.stx_atime = {};
      stored.stx_mtime = {};
      stored.stx_ctime = {};
      if (kept) {
        stored.stx_atime = ToStatxTimestamp(row->attr.times->atime);
        stored.stx_mtime = ToStatxTimestamp(row->attr.times->mtime);
        stored.stx_ctime = ToStatxTimestamp(row->attr.times->ctime);
      }
    }
    ASSIGN_OR_RETURN(Statement * put, ctx.db.Prepared(kSqlPutSubvolume));
    RETURN_IF_ERROR(
        put->BindAll(parent, Blob(name), id, static_cast<int64_t>(generation)));
    RETURN_IF_ERROR(BindAttrs(*put, 5, stored));
    return put->ExecuteOnce();
  }));
  if (!StatxTimesAreTimes(root)) {
    LOG(WARNING) << "boundary stub " << static_cast<uint64_t>(id) << " ("
                 << EscapeBytes(name) << " in directory " << parent
                 << "): the backing root reports a time that is no time (a "
                    "nanosecond field of a second or more): "
                 << FormatRawTimes(RawTimesOf(root))
                 << (kept ? "; keeping the stub's times"
                          : "; the stub holds the epoch");
  }
  return id;
}

absl::Status MarkDirComplete(Context &ctx, InodeId dir, bool complete) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, dir));
    return Execute(ctx, kSqlMarkDirComplete, dir, complete).status();
  });
}

absl::StatusOr<int64_t> DirEpoch(Context &ctx, InodeId dir) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlDirEpoch, dir));
  int64_t epoch = 0;
  RETURN_IF_ERROR(ReadOne(*stmt, [&](Statement &row) {
                    epoch = row.Column<int64_t>(0);
                    return absl::OkStatus();
                  }).status());
  return epoch;
}

absl::Status EnsureDirectory(Context &ctx, InodeId dir) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, dir));
    return Execute(ctx, kSqlEnsureDirectory, dir).status();
  });
}

absl::Status PruneDentriesNotIn(Context &ctx, InodeId dir,
                                std::span<const std::string> names) {
  // The set difference is computed here rather than with NOT IN (...):
  // a directory can have more names than SQLite allows bound parameters,
  // and splitting a NOT IN into batches would not be a set difference.
  const absl::flat_hash_set<std::string_view> keep(names.begin(), names.end());
  return ctx.db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(Statement * stmt,
                     Query(ctx, kSqlSelectDentryNamesInParent, dir));
    std::vector<std::string> doomed;
    RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
      std::string name = row.Column<std::string>(0);
      if (!keep.contains(name)) doomed.push_back(std::move(name));
      return absl::OkStatus();
    }));
    for (const std::string &name : doomed) {
      RETURN_IF_ERROR(Execute(ctx, kSqlDeleteDentry, dir, Blob(name)).status());
    }
    return absl::OkStatus();
  });
}

absl::Status MarkUnknown(Context &ctx, InodeId parent,
                         std::span<const std::string> names) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, parent));
    for (const std::string &name : names) {
      ctx.interrupted_readings.Changed(parent, name);
      RETURN_IF_ERROR(PutDentry(ctx, parent, name, "unknown", std::nullopt));
    }
    return absl::OkStatus();
  });
}

absl::Status SetListed(Context &ctx, InodeId parent, std::string_view name,
                       const ListedAs &listed) {
  return PutDentry(ctx, parent, name, "unknown", std::nullopt, listed);
}

absl::Status EnsureDentry(Context &ctx, InodeId parent, std::string_view name) {
  return Execute(ctx, kSqlEnsureDentry, parent, Blob(name)).status();
}

absl::Status MoveDentryToTheEnd(Context &ctx, InodeId parent,
                                std::string_view name) {
  return Execute(ctx, kSqlMoveDentryToTheEnd, parent, Blob(name)).status();
}

absl::Status ForgetPositiveDentries(Context &ctx, InodeId dir) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, dir));
    return Execute(ctx, kSqlPositiveDentriesToUnknown, dir).status();
  });
}

absl::Status ForgetNegativeDentries(Context &ctx, InodeId dir) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, dir));
    // Not deleted. A deleted highest row's number, a reader's offset, would be
    // the next new row's (formal/listing.tla). And a refusal's subvolume row
    // stays with it (schema.sql), so that a kernel holding the stub's nodeid is
    // answered until the relisting finds what the name is now.
    RETURN_IF_ERROR(Execute(ctx, kSqlNegativeDentriesToUnknown, dir).status());
    return MarkIncomplete(ctx, dir);
  });
}

absl::Status MarkAttrsUnknown(Context &ctx, InodeId id) {
  return ctx.db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(int64_t changed, Execute(ctx, kSqlInvalidateAttr, id));
    if (changed == 0) return NoInode(id);
    return absl::OkStatus();
  });
}

absl::Status UpdateAttr(Context &ctx, InodeId id, const struct statx &stx) {
  return ctx.db.Transaction([&]() -> absl::Status {
    if (!StatxTimesAreTimes(stx)) {
      // Nothing of it is taken: the row keeps its attributes, unknown.
      return MarkAttrsUnknown(ctx, id);
    }
    return RecordAttrs(ctx, id, stx, [&]() -> absl::Status {
      ASSIGN_OR_RETURN(Statement * update, ctx.db.Prepared(kSqlUpdateAttr));
      RETURN_IF_ERROR(BindAttrs(*update, 1, stx));
      RETURN_IF_ERROR(update->Bind(1 + kNumAttrColumns, id));
      RETURN_IF_ERROR(update->ExecuteOnce());
      if (ctx.db.Changes() == 0) return NoInode(id);
      return absl::OkStatus();
    });
  });
}

absl::Status DropAtimeStamp(Context &ctx, InodeId id) {
  return Execute(ctx, kSqlDropAtimeStamp, std::numeric_limits<int64_t>::min(),
                 id, static_cast<int64_t>(S_IFMT),
                 static_cast<int64_t>(S_IFDIR), static_cast<int64_t>(S_IFLNK))
      .status();
}

absl::Status RestoreAtimeStamp(Context &ctx, InodeId id, absl::Time stamp) {
  timespec ts = absl::ToTimespec(stamp);
  int64_t sec = ts.tv_sec;
  int64_t nsec = ts.tv_nsec;
  // Only over the drop's marker. With one serving thread nothing writes an
  // unknown row's access time between the drop and this (TouchAtime skips
  // an unknown row, and every fill makes it known), so the condition is a
  // precondition, not a branch a test can take: it keeps the restore from
  // ever overwriting a time recorded since.
  return Execute(ctx, kSqlRestoreAtimeStamp, sec, nsec, id,
                 static_cast<int64_t>(S_IFMT), static_cast<int64_t>(S_IFDIR),
                 static_cast<int64_t>(S_IFLNK),
                 std::numeric_limits<int64_t>::min())
      .status();
}

namespace {

// The clock's `now` less a day cannot overflow. The difference of the two may:
// an access time can be any that a program has set.
bool IsADayOld(int64_t atime, int64_t now) {
  constexpr int64_t kDaySeconds = int64_t{24} * 60 * 60;
  return atime <= now - kDaySeconds;
}

}  // namespace

absl::StatusOr<std::optional<struct timespec>> DueAtime(const Context &ctx,
                                                        const RawTimes &times,
                                                        struct timespec now) {
  const auto &[atime, mtime, ctime] = times;
  if (std::pair(ctime.tv_sec, ctime.tv_nsec) >
      std::pair(now.tv_sec, now.tv_nsec)) {
    ASSIGN_OR_RETURN(absl::Time fine, ctx.fine_now().ToStatusOr());
    now = absl::ToTimespec(fine);
  }
  // An atime not after mtime or ctime is updated, equal included
  // (fs/inode.c:relatime_need_update, Linux v6.18).
  // Pinned: FileClockFactsTest.AnAccessTimeEqualToAChangesIsDue
  bool due = ctx.atime == AtimePolicy::kStrict || !IsAfterTheChanges(times);
  // And one 24 hours old or more (the same function).
  // Read, not pinned: of a directory unchanged for a day, a listing would show
  // an access time that is natively older, or newer.
  if (due || IsADayOld(atime.tv_sec, now.tv_sec)) return now;
  return std::nullopt;
}

absl::StatusOr<AtimeTouch> TouchAtime(
    Context &ctx, InodeId id, struct timespec now,
    DiskRef<absl::StatusOr<bool>()> source_stamps) {
  std::optional<int64_t> settled =
      ctx.atimes_not_due.Find({.id = id, .changes = ctx.db.TotalChanges()});
  if (ctx.atime == AtimePolicy::kRelative && settled.has_value() &&
      !IsADayOld(*settled, now.tv_sec)) {
    return AtimeTouch::kNotDue;
  }
  // Read first, outside any transaction: almost every listing or readlink
  // finds the atime recent (relatime), and a write transaction for each
  // would take the database's write lock for nothing (review L7).
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, kSqlSelectTimesForTouchAtime, id));
  bool valid = false;
  RawTimes times{};
  ASSIGN_OR_RETURN(bool found,
                   ReadOne(*stmt, [&](Statement &row) -> absl::Status {
                     ASSIGN_OR_RETURN(valid, row.ColumnInRange<bool>(0));
                     times = TimesOf(row, 1);
                     return absl::OkStatus();
                   }));
  if (!found) return NoInode(id);
  if (ctx.atime == AtimePolicy::kNever) return AtimeTouch::kNotDue;
  if (!valid) return AtimeTouch::kUnknownAttrs;
  const struct timespec &atime = times.atime;
  ASSIGN_OR_RETURN(std::optional<struct timespec> due,
                   DueAtime(ctx, times, now));
  if (!due.has_value()) {
    NoteTimes(ctx, id, times);
    return AtimeTouch::kNotDue;
  }
  now = *due;
  // But not one that is `now` already (fs/inode.c:atime_needs_update).
  // Read, not pinned: one write of the row too few or too many, of the same
  // time.
  bool is_now = atime.tv_sec == now.tv_sec && atime.tv_nsec == now.tv_nsec;
  if (is_now) return AtimeTouch::kNotDue;
  ASSIGN_OR_RETURN(bool stamps, source_stamps());
  if (!stamps) return AtimeTouch::kNotDue;
  // The write only if the row still holds what was read, which it does: nothing
  // runs in between, nor would under coroutines (no SQLite call suspends).
  RETURN_IF_ERROR(ctx.db.Transaction([&] {
    return Execute(ctx, kSqlUpdateAtime, static_cast<int64_t>(now.tv_sec),
                   static_cast<int64_t>(now.tv_nsec), id,
                   static_cast<int64_t>(atime.tv_sec),
                   static_cast<int64_t>(atime.tv_nsec))
        .status();
  }));
  return AtimeTouch::kMoved;
}

absl::Status SetSymlink(Context &ctx, InodeId id, std::string_view target) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, id));
    return Execute(ctx, kSqlUpsertSymlink, id, Blob(target)).status();
  });
}

namespace {

// Sets the state of `id`'s xattr `name`: present with `value`, or (value
// nullopt) `state` 'absent' or 'unknown'; `recorded` only for the unknown
// a whole-set record leaves (schema.sql's xattrs.recorded), every other
// write clearing it.
absl::Status PutXattr(Context &ctx, InodeId id, std::string_view name,
                      std::string_view state,
                      std::optional<std::string_view> value,
                      bool recorded = false) {
  std::optional<std::span<const uint8_t>> bytes;
  if (value.has_value()) bytes = Blob(*value);
  return Execute(ctx, kSqlPutXattr, id, Blob(name), state, recorded, bytes)
      .status();
}

absl::Status SetXattrsComplete(Context &ctx, InodeId id, bool complete) {
  return Execute(ctx, kSqlSetXattrsComplete, complete, id).status();
}

}  // namespace

namespace {

// Whether xattrs of `id` may be recorded: rule A for mountpoint names, and the
// same for Context::unnamed_rows.
absl::StatusOr<bool> MayRecordXattrs(Context &ctx, InodeId id) {
  if (!ctx.MayLackSide()) return true;
  return KnownOutside(ctx, id);
}

}  // namespace

absl::Status ReplaceXattrs(
    Context &ctx, InodeId id,
    std::span<const std::pair<std::string, std::string>> xattrs) {
  // Unguarded: a population must have checked CanFill in the same
  // transaction (FillXattrs does), so that it cannot overwrite a newer
  // mutation's result.
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, id));
    ASSIGN_OR_RETURN(bool may_record, MayRecordXattrs(ctx, id));
    if (!may_record) return MarkXattrsUnknown(ctx, id);
    RETURN_IF_ERROR(Execute(ctx, kSqlDeleteAllXattrs, id).status());
    for (const auto &[name, value] : xattrs) {
      RETURN_IF_ERROR(PutXattr(ctx, id, name, "present", value));
    }
    return SetXattrsComplete(ctx, id, true);
  });
}

absl::Status RecordXattrSet(
    Context &ctx, InodeId id,
    std::span<const std::pair<std::string, std::string>> xattrs) {
  // In the caller's transaction (FillXattrs's), so the two commit together;
  // ReplaceXattrs required the row.
  RETURN_IF_ERROR(ReplaceXattrs(ctx, id, xattrs));
  bool present = std::ranges::any_of(xattrs, [](const auto &xattr) {
    return xattr.first == kCapabilityXattr;
  });
  if (MayRecordCapability(ctx, id, present, CapabilityRecord::kFill)) {
    return absl::OkStatus();
  }
  // Unknown, the record's own (XattrsRecordedWhole): what was read of it is
  // not kept. An absent one needs the row too: with none, the complete set
  // would say absent.
  return PutXattr(ctx, id, kCapabilityXattr, "unknown", std::nullopt,
                  /*recorded=*/true);
}

absl::StatusOr<bool> XattrsRecordedWhole(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlXattrsRecordedWhole, id,
                                           Blob(kCapabilityXattr)));
  return ReadOne(*stmt, [](Statement &) { return absl::OkStatus(); });
}

absl::Status CachedSetXattr(Context &ctx, InodeId id, std::string_view name,
                            std::string_view value) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, id));
    ASSIGN_OR_RETURN(bool may_record, MayRecordXattrs(ctx, id));
    if (!may_record) return absl::OkStatus();
    return PutXattr(ctx, id, name, "present", value);
  });
}

absl::Status CachedRemoveXattr(Context &ctx, InodeId id,
                               std::string_view name) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, id));
    ASSIGN_OR_RETURN(bool may_record, MayRecordXattrs(ctx, id));
    if (!may_record) return absl::OkStatus();
    return PutXattr(ctx, id, name, "absent", std::nullopt);
  });
}

absl::Status ForgetXattr(Context &ctx, InodeId id, std::string_view name) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, id));
    RETURN_IF_ERROR(PutXattr(ctx, id, name, "unknown", std::nullopt));
    std::optional<std::string_view> other =
        OtherNameOfXattr(ctx.filesystem, name);
    if (!other.has_value()) return absl::OkStatus();
    return PutXattr(ctx, id, *other, "unknown", std::nullopt);
  });
}

absl::Status ForgetSide(Context &ctx, InodeId id) {
  RETURN_IF_ERROR(Execute(ctx, kSqlForgetSide, id).status());
  return MarkXattrsUnknown(ctx, id);
}

absl::Status MarkXattrsUnknown(Context &ctx, InodeId id) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, id));
    RETURN_IF_ERROR(Execute(ctx, kSqlDeleteAllXattrs, id).status());
    return SetXattrsComplete(ctx, id, false);
  });
}

namespace {

// InvalidateInode, running `deleted` between the delete's success and
// InodeForgotten (DeleteInode's second form).
absl::Status InvalidateInodeThen(Context &ctx, InodeId id,
                                 absl::FunctionRef<void()> deleted) {
  RET_CHECK_NE(id, kRootInode) << "the root inode cannot be invalidated";
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(RequireInode(ctx, id));
    ctx.events->InodeForgetting(ctx, id);
    // The schema's inodes_delete_unknowns trigger makes every dentry that
    // pointed at it unknown; its own dentries (if a directory) cascade.
    return Execute(ctx, kSqlDeleteInode, id).status();
  }));
  deleted();
  ctx.interrupted_readings.Drop(id);
  // Not a step of the protocol model: see ProtocolEvents::InodeForgotten.
  ctx.events->InodeForgotten(ctx, id);
  return absl::OkStatus();
}

}  // namespace

void NoteHeldGeneration(Context &ctx, const AnswerMark &mark, InodeId id,
                        uint32_t fuse_gen) {
  mark.ExpectNames(id);
  if (!ctx.filesystem.handle_format.has_value()) return;
  if (ctx.lookup_counts == nullptr || !ctx.lookup_counts->contains(id)) return;
  // The first one stays: the kernel has been told of none since.
  ctx.held_generations.try_emplace(id, fuse_gen);
}

void ForgetHeldGeneration(Context &ctx, const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  ctx.held_generations.erase(id);
}

absl::Status InvalidateInode(Context &ctx, InodeId id) {
  // Over the delete, before which the generation is noted. Where the delete is
  // part of a caller's transaction the mark ends before that commit, which
  // does no harm: until then the row has the noted generation, and a kept
  // generation that is the row's changes no answer.
  std::optional<AnswerMark> mark;
  if (ctx.lookup_counts != nullptr && ctx.lookup_counts->contains(id)) {
    mark.emplace(ctx.answers, id);
    absl::StatusOr<CachedAttr> row = GetAttr(ctx, id);
    if (row.ok()) NoteHeldGeneration(ctx, *mark, id, row->fuse_gen);
  }
  return InvalidateInodeThen(ctx, id, [] {});
}

absl::Status DeleteInode(Context &ctx, InodeId id) {
  return InvalidateInode(ctx, id);
}

absl::Status DeleteInode(Context &ctx, InodeId id,
                         absl::FunctionRef<void()> deleted) {
  return InvalidateInodeThen(ctx, id, deleted);
}

namespace {

// The directories that the cached names lead to from the root, past `names` of
// the root.
absl::StatusOr<absl::btree_set<InodeId>> DirectoriesOutside(
    Context &ctx, const absl::btree_set<std::string> &names) {
  absl::btree_set<InodeId> outside = {kRootInode};
  std::vector<InodeId> to_visit = {kRootInode};
  while (!to_visit.empty()) {
    InodeId at = to_visit.back();
    to_visit.pop_back();
    ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlDirectoriesIn, at));
    RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
      InodeId id = row.Column<int64_t>(0);
      if (at == kRootInode && names.contains(row.Column<std::string>(1))) {
        return absl::OkStatus();
      }
      if (outside.insert(id).second) to_visit.push_back(id);
      return absl::OkStatus();
    }));
  }
  return outside;
}

// Takes kSqlListNamesOfInodes' rows, which are one for each name of an inode,
// or one, and says of which inodes they do not show enough: of a directory that
// it is one of `outside`, of anything else a name there for each of its links.
class NotShownOutside {
 public:
  explicit NotShownOutside(absl::btree_set<InodeId> outside)
      : outside_(std::move(outside)) {}

  void Take(Statement &row) {
    constexpr int kParentColumn = 3;
    InodeId id = row.Column<int64_t>(0);
    if (id != id_) {
      EndInode();
      id_ = id;
      directory_ = S_ISDIR(static_cast<mode_t>(row.Column<int64_t>(1)));
      links_ = row.Column<std::optional<int64_t>>(2).value_or(
          std::numeric_limits<uint32_t>::max());
    }
    std::optional<int64_t> parent =
        row.Column<std::optional<int64_t>>(kParentColumn);
    if (parent.has_value() && outside_.contains(*parent)) --links_;
  }
  std::vector<InodeId> Finish() && {
    EndInode();
    return std::move(inodes_);
  }

 private:
  void EndInode() {
    bool shown = directory_ ? outside_.contains(id_) : links_ <= 0;
    if (!shown) inodes_.push_back(id_);
  }

  absl::btree_set<InodeId> outside_;
  std::vector<InodeId> inodes_;
  // The inode whose rows come, and its links that no row has shown yet.
  InodeId id_ = kRootInode;
  int64_t links_ = 0;
  bool directory_ = true;
};

}  // namespace

absl::StatusOr<std::vector<InodeId>> ListNotShownOutside(
    Context &ctx, const absl::btree_set<std::string> &names) {
  ASSIGN_OR_RETURN(absl::btree_set<InodeId> outside,
                   DirectoriesOutside(ctx, names));
  NotShownOutside inodes(std::move(outside));
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlListNamesOfInodes));
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
    inodes.Take(row);
    return absl::OkStatus();
  }));
  return std::move(inodes).Finish();
}

absl::StatusOr<bool> HasRowBelowRoot(Context &ctx) {
  ASSIGN_OR_RETURN(int64_t has, ReadNumber(ctx, kSqlHasRowBelowRoot));
  return has != 0;
}

absl::StatusOr<bool> HasDoubtedRow(Context &ctx) {
  ASSIGN_OR_RETURN(int64_t has, ReadNumber(ctx, kSqlHasDoubtedRow));
  return has != 0;
}

absl::Status ForgetSides(Context &ctx, std::span<const InodeId> ids) {
  return ctx.db.Transaction([&]() -> absl::Status {
    for (InodeId id : ids) {
      RETURN_IF_ERROR(ForgetSide(ctx, id));
      RETURN_IF_ERROR(Execute(ctx, kSqlDeleteDentriesOfParent, id).status());
      RETURN_IF_ERROR(Execute(ctx, kSqlMarkIncomplete, id).status());
    }
    return absl::OkStatus();
  });
}

absl::Status ForgetEverySide(Context &ctx) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(Execute(ctx, kSqlForgetAllSides).status());
    RETURN_IF_ERROR(Execute(ctx, kSqlForgetAllXattrs).status());
    RETURN_IF_ERROR(Execute(ctx, kSqlForgetAllListings).status());
    return Execute(ctx, kSqlForgetAllNames).status();
  });
}

absl::StatusOr<std::optional<InodeId>> RowOfBackingObject(
    Context &ctx, const FileHandle &handle, uint64_t backing_gen,
    const struct statx &stx) {
  ASSIGN_OR_RETURN(MatchingRows rows, FindMatchingRows(ctx, stx.stx_ino, handle,
                                                       backing_gen, stx));
  if (!rows.existing.has_value()) return std::nullopt;
  return rows.existing->id;
}

namespace {

// The rows of kSqlFindMatchingInodes: which has the handle.
struct HandleSearch {
  static constexpr int kTypeColumn = 3;
  static constexpr int kBytesColumn = 4;
  void Take(Statement &row) {
    if (row.Column<int64_t>(kTypeColumn) == handle.handle_type &&
        row.Column<std::vector<uint8_t>>(kBytesColumn) == handle.bytes) {
      found = row.Column<int64_t>(0);
    }
  }
  const FileHandle &handle;
  std::optional<InodeId> found = std::nullopt;
};

// The row of the object with that number and handle, which nothing has read
// again (compare RowOfBackingObject).
absl::StatusOr<std::optional<InodeId>> RowOfHandle(Context &ctx, uint64_t ino,
                                                   const FileHandle &handle) {
  ASSIGN_OR_RETURN(Statement * find, Query(ctx, kSqlFindMatchingInodes, ino));
  HandleSearch search{.handle = handle};
  RETURN_IF_ERROR(find->ForEachRow([&](Statement &row) {
    search.Take(row);
    return absl::OkStatus();
  }));
  return search.found;
}

}  // namespace

absl::Status NoteLateObjects(Context &ctx, HiddenFiles &hidden_files,
                             std::span<const InodeId> mutated) {
  std::vector<LateObject> late;
  for (InodeId id : mutated) {
    absl::StatusOr<AttrAndHandle> row = GetAttrAndHandle(ctx, id);
    // A mark outlives the row of what a removal took, which was then recorded.
    if (absl::IsNotFound(row.status())) continue;
    RETURN_IF_ERROR(row.status());
    if (row->attr.valid) continue;
    late.push_back({.object = std::move(row->handle),
                    .ino = row->attr.backing_ino,
                    .changed = true});
  }
  return hidden_files.AddLate(ctx.db, late);
}

absl::Status NoteNamedInLateDirectory(Context &ctx, InodeId dir, InodeId id) {
  if (!ctx.hidden_files.has_value()) return absl::OkStatus();
  HiddenFiles &hidden_files = *ctx.hidden_files;
  if (!hidden_files.MayGetLateName(dir)) return absl::OkStatus();
  // Also if it is late already: the note may have gone with a transaction that
  // failed.
  ASSIGN_OR_RETURN(AttrAndHandle row, GetAttrAndHandle(ctx, id));
  LateObject late[] = {{.object = row.handle, .ino = row.attr.backing_ino}};
  // It need not outlast the commit of a caller's transaction: see AnswerMark.
  AnswerMark mark(ctx.answers, id);
  RETURN_IF_ERROR(hidden_files.AddLate(ctx.db, late));
  hidden_files.NoteHandle(mark, id, row.handle);
  return absl::OkStatus();
}

absl::Status FindLateRows(Context &ctx, HiddenFiles &hidden_files) {
  for (const auto &[handle, late] : hidden_files.late()) {
    ASSIGN_OR_RETURN(std::optional<InodeId> id,
                     RowOfHandle(ctx, late.ino, handle));
    if (!id.has_value()) continue;
    hidden_files.NoteHandle(AnswerMark(ctx.answers, *id), *id, handle);
  }
  return absl::OkStatus();
}

absl::Status ForgetName(Context &ctx, InodeId parent, std::string_view name) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(PutDentry(ctx, parent, name, "unknown", std::nullopt));
    return Execute(ctx, kSqlMarkIncomplete, parent).status();
  });
}

// --- Fills vs. concurrent mutations ----------------------------------------

namespace {

// Phase 1 of a mutation of `ids` has committed: it is in flight on each.
void RegisterMutation(Context &ctx, std::span<const InodeId> ids,
                      std::vector<std::pair<InodeId, uint64_t>> &out) {
  FillGuards &fills = ctx.fills;
  for (InodeId id : ids) {
    bool seen = false;
    for (const auto &entry : out) seen = seen || entry.first == id;
    // (In flight twice, it would be owned by no one.)
    if (seen) continue;
    fills.Begin(id);
    out.emplace_back(id, fills.seq);
  }
}

}  // namespace

void NoteDirtyAges(Context &ctx) {
  DirtyState &dirty = ctx.dirty;
  dirty.ages.Note(dirty.moved_at, dirty.moved_seq, ctx.writeback.Wait());
  dirty.atime_ages.Note(dirty.moved_at, dirty.moved_seq,
                        ctx.writeback.AtimeWait());
}

DirtyBounds OldEnough(const Context &ctx, absl::Time now) {
  return {
      .mutation = ctx.dirty.ages.OldEnough(now, ctx.writeback.Wait()),
      .atime = ctx.dirty.atime_ages.OldEnough(now, ctx.writeback.AtimeWait())};
}

void NoteProof(Context &ctx, const Mutation &mutation) {
  ctx.dirty.proved_at = std::max(ctx.dirty.proved_at, mutation.BeganAt());
}

namespace {

bool HasHiddenNameMark(const Context &ctx, InodeId id) {
  return ctx.hidden_files.has_value() && ctx.hidden_files->IsMarked(id);
}

}  // namespace

bool IsKept(const Context &ctx, InodeId id) {
  return (ctx.open_for_write != nullptr && ctx.open_for_write->contains(id)) ||
         IsHeldUnmarked(ctx, id) || ctx.dead_held.contains(id) ||
         HasHiddenNameMark(ctx, id);
}

void NoteMutationRow(Context &ctx) {
  ++ctx.dirty.changes;
  ctx.dirty.any = true;
  // A new value: the row may be an old one, that a point has tried or that was
  // kept, and its object has changed now.
  if (ctx.dirty.any_seq == 0) ctx.dirty.any_seq = ++ctx.dirty.seq;
}

absl::Status MarkAtimeRow(Context &ctx, InodeId id) {
  // A mutation's row stays one (its reason is the stronger), and keeps its
  // seq: it is still the row a running sync point's snapshot saw, which
  // MarkAtimeDirty's touch keeps from that sync point. A new row takes the
  // next seq, past any running snapshot.
  RETURN_IF_ERROR(Execute(ctx, kSqlMarkAtimeDirty, id,
                          static_cast<int64_t>(++ctx.dirty.seq))
                      .status());
  ++ctx.dirty.changes;
  ctx.dirty.atime = true;
  if (ctx.dirty.atime_seq == 0) ctx.dirty.atime_seq = ctx.dirty.seq;
  return absl::OkStatus();
}

absl::Status MarkUnseenStore(Context &ctx, InodeId id) {
  // A mutation's row stays one, and an unseen store's stays as it is (its
  // seq too); an access time's becomes one (it forgets more), keeping its
  // seq as MarkAtimeRow's keep does; a new row takes the next seq.
  // No flag and no age: such rows drive no sync point (schema.sql's
  // dirty.reason).
  return Execute(ctx, kSqlMarkUnseenStore, id,
                 static_cast<int64_t>(++ctx.dirty.seq))
      .status();
}

void AdvanceGuard(Context &ctx, InodeId id) { ctx.fills.Move(id); }

absl::Status MarkAtimeDirty(Context &ctx, InodeId id) {
  RETURN_IF_ERROR(MarkAtimeRow(ctx, id));
  // A sync point whose BeginSync came before this record keeps the row
  // (ClearDirty: CanFill fails): the access time recorded may come from a
  // read after its syncfs began. With a mutation of `id` in flight too: its
  // phase 3 must not record attributes read before the reads seen here.
  ctx.fills.Move(id);
  return absl::OkStatus();
}

absl::Status HoldInode(Context &ctx, InodeId id) {
  return ctx.db.Transaction([&]() -> absl::Status {
    // The copy first, of the attributes as they are.
    ASSIGN_OR_RETURN(int64_t changed, Execute(ctx, kSqlHoldInode, id));
    if (changed == 0) return absl::OkStatus();
    return MarkAttrsUnknown(ctx, id);
  });
}

absl::Status MarkHeld(Context &ctx, InodeId id,
                      sqlite3::Durability durability) {
  return ctx.db.Transaction(
      [&] { return Execute(ctx, kSqlMarkHeld, id).status(); }, durability);
}

absl::Status MarkWrittenHeld(Context &ctx, InodeId id) {
  return Execute(ctx, kSqlMarkWrittenHeld, id).status();
}

absl::Status EndWrittenHold(Context &ctx, InodeId id) {
  if (ctx.dead_held.contains(id)) {
    return Execute(ctx, kSqlUnmarkWritten, id).status();
  }
  return EndHold(ctx, id);
}

absl::StatusOr<bool> IsHeld(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlIsHeld, id));
  return ReadOne(*stmt, [](Statement &) { return absl::OkStatus(); });
}

absl::StatusOr<std::optional<CachedAttr>> HeldCopy(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlHeldCopy, id));
  CachedAttr copy;
  ASSIGN_OR_RETURN(bool found,
                   ReadOne(*stmt, [&](Statement &row) -> absl::Status {
                     return DecodeAttr(row, 0, copy);
                   }));
  if (!found) return std::nullopt;
  return copy;
}

absl::Status EndHold(Context &ctx, InodeId id) {
  return Execute(ctx, kSqlEndHold, id).status();
}

CacheFill BeginFill(const Context &ctx) { return {.seq = ctx.fills.seq}; }

void EndWrites(Context &ctx, InodeId id) {
  ctx.fills.Move(id);
  // The guard event is done (no suspension point between it and the
  // caller's removal of `id` from ctx.open_for_write).
  ctx.events->WritesEnded(ctx, id);
}

bool IsNeverRecorded(const Context &ctx, InodeId id) {
  return ctx.mountpoints.Below(id) ||
         (ctx.hidden_files.has_value() && ctx.hidden_files->IsLate(id));
}

bool CanFill(const Context &ctx, CacheFill snapshot, InodeId id) {
  return !IsNeverRecorded(ctx, id) && NoMutationSince(ctx, snapshot, id);
}

bool NoMutationSince(const Context &ctx, CacheFill snapshot, InodeId id) {
  return ctx.fills.UnchangedSince(id, snapshot.seq);
}

Mutation::Mutation(Mutation &&other) noexcept
    : ctx_(other.ctx_), ids_(std::move(other.ids_)), phase1_(other.phase1_) {
  other.ids_.clear();
  other.phase1_ = false;
}

Mutation::~Mutation() { End(); }

bool Mutation::Owns(InodeId id) const {
  if (IsNeverRecorded(*ctx_, id)) return false;
  const FillGuards &fills = ctx_->fills;
  for (const auto &[mine, seq] : ids_) {
    if (mine != id) continue;
    auto inflight = fills.inflight.find(id);
    auto touched = fills.touched.find(id);
    return inflight != fills.inflight.end() && inflight->second == 1 &&
           touched != fills.touched.end() && touched->second == seq;
  }
  return false;
}

std::vector<InodeId> Mutation::Ids() const {
  std::vector<InodeId> ids;
  ids.reserve(ids_.size());
  for (const auto &[id, seq] : ids_) ids.push_back(id);
  return ids;
}

void Mutation::End() {
  if (ids_.empty()) return;
  auto each_id = [&](absl::FunctionRef<void(InodeId)> each) {
    for (const auto &entry : ids_) each(entry.first);
  };
  // Owns as the phase 3 the caller has just committed (if any) used it.
  if (phase1_) {
    ctx_->events->MutationEnding(*ctx_, each_id,
                                 [&](InodeId id) { return Owns(id); });
  }
  FillGuards &fills = ctx_->fills;
  for (const auto &[id, seq] : ids_) {
    if (!phase1_) {
      auto only = fills.guards_only.find(id);
      if (--only->second == 0) fills.guards_only.erase(only);
    }
    fills.End(id);
  }
  // Model: the phase-3 action (commit, End, the refresh's snapshot) or a
  // failure's End.
  if (phase1_) ctx_->events->MutationEnded(*ctx_, each_id);
  ids_.clear();
}

absl::StatusOr<bool> FillAttr(Context &ctx, CacheFill snapshot, InodeId id,
                              const struct statx &stx) {
  bool filled = false;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    if (!CanFill(ctx, snapshot, id)) return absl::OkStatus();
    RETURN_IF_ERROR(UpdateAttr(ctx, id, stx));
    // A statx whose times are not times leaves the row unknown: not a fill.
    filled = StatxTimesAreTimes(stx);
    return absl::OkStatus();
  }));
  return filled;
}

bool MayBePunched(const Context &ctx, InodeId id) {
  return (ctx.written != nullptr && ctx.written->Contains(id)) ||
         (ctx.removed != nullptr && ctx.removed->Reinstated(id));
}

bool MayRecordCapability(const Context &ctx, InodeId id, bool present,
                         CapabilityRecord record) {
  if (!MayBePunched(ctx, id)) return true;
  if (present) return false;
  return record == CapabilityRecord::kPhase3 ||
         (ctx.open_for_write != nullptr && ctx.open_for_write->contains(id));
}

namespace {

// CanFill, and no dead mount may write `id` on the backing alone: it is not
// kept for a dead connection (Context::dead_held; formal/dcfs_atime.tla,
// CapFillable).
bool CanFillXattrs(const Context &ctx, CacheFill snapshot, InodeId id) {
  if (ctx.dead_held.contains(id)) return false;
  return CanFill(ctx, snapshot, id);
}

}  // namespace

absl::StatusOr<bool> FillXattrs(
    Context &ctx, CacheFill snapshot, InodeId id,
    std::span<const std::pair<std::string, std::string>> xattrs) {
  bool filled = false;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    if (!CanFillXattrs(ctx, snapshot, id)) return absl::OkStatus();
    RETURN_IF_ERROR(RecordXattrSet(ctx, id, xattrs));
    filled = true;
    return absl::OkStatus();
  }));
  return filled;
}

absl::StatusOr<bool> FillXattr(Context &ctx, CacheFill snapshot, InodeId id,
                               std::string_view name,
                               std::optional<std::string_view> value) {
  bool filled = false;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    if (!CanFillXattrs(ctx, snapshot, id)) return absl::OkStatus();
    if (name == kCapabilityXattr &&
        !MayRecordCapability(ctx, id, value.has_value(),
                             CapabilityRecord::kFill)) {
      return absl::OkStatus();
    }
    if (value.has_value()) {
      RETURN_IF_ERROR(CachedSetXattr(ctx, id, name, *value));
    } else {
      RETURN_IF_ERROR(CachedRemoveXattr(ctx, id, name));
      // In a complete set no row says the same, and a row for each file ever
      // written (the kernel asks each for its capability) is read again by
      // every cold start.
      RETURN_IF_ERROR(
          Execute(ctx, kSqlDropImpliedAbsentXattr, id, Blob(name)).status());
    }
    filled = true;
    return absl::OkStatus();
  }));
  return filled;
}

absl::StatusOr<bool> FillSymlink(Context &ctx, CacheFill snapshot, InodeId id,
                                 std::string_view target) {
  bool filled = false;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    if (!CanFill(ctx, snapshot, id)) return absl::OkStatus();
    RETURN_IF_ERROR(SetSymlink(ctx, id, target));
    filled = true;
    return absl::OkStatus();
  }));
  return filled;
}

// --- The durable dirty set --------------------------------------------------

namespace {

// What a row of `id` needs, made for a change that needs `needs`: kWritten
// while stores to the file may come with no request (row F3025;
// formal/writeback.tla, UnseenMark).
DirtyNeeds NeedsOf(const Context &ctx, InodeId id, DirtyNeeds needs) {
  bool unseen =
      MayBePunched(ctx, id) || ctx.dead_held.contains(id) ||
      (ctx.open_for_write != nullptr && ctx.open_for_write->contains(id));
  return unseen ? DirtyNeeds::kWritten : needs;
}

absl::Status InsertDirty(Context &ctx, std::span<const InodeId> ids,
                         DirtyNeeds needs) {
  // A new row is newer than any snapshot taken: a sync point running now
  // keeps it (the 12.12 audit's G15: MarkDirty's insert, RecordTmpfile's or
  // a fill's born-dirty row, advances no fill guard). A row already there
  // keeps its seq, and a phase 1's fill guard keeps it from that sync
  // point (CanFill), but is no longer one the run carries (`carried`):
  // from this commit on its object may change. Advanced even if the transaction
  // then rolls back: a value skipped is unused.
  int64_t seq = static_cast<int64_t>(++ctx.dirty.seq);
  for (InodeId id : ids) {
    RETURN_IF_ERROR(Execute(ctx, kSqlInsertDirty, id, seq,
                            static_cast<int64_t>(NeedsOf(ctx, id, needs)))
                        .status());
  }
  return absl::OkStatus();
}

absl::Status ForgetEachSide(Context &ctx, std::span<const InodeId> ids) {
  for (InodeId id : ids) RETURN_IF_ERROR(ForgetSide(ctx, id));
  return absl::OkStatus();
}

}  // namespace

// BeginMutation under the caller's write lock, through its `db`: what is known
// of the marks holds until they are committed, and the mutation is in flight
// before another transaction asks CanFill.
absl::StatusOr<Mutation> BeginLocked(Context &ctx, sqlite3::Connection &db,
                                     std::span<const InodeId> ids,
                                     absl::FunctionRef<absl::Status()> body,
                                     DirtyNeeds needs = DirtyNeeds::kChanged,
                                     std::span<const InodeId> crossing = {}) {
  bool known = crossing.empty() && absl::c_all_of(ids, [&ctx](InodeId id) {
                 return ctx.dirty.durable.contains(id);
               });
  // Of rows known to be there: the ones that need more from now on.
  auto raise = [&]() -> absl::Status {
    for (InodeId id : ids) {
      DirtyNeeds now = NeedsOf(ctx, id, needs);
      auto durable = ctx.dirty.durable.find(id);
      if (durable != ctx.dirty.durable.end() && durable->second >= now) {
        continue;
      }
      RETURN_IF_ERROR(
          Execute(ctx, kSqlRaiseDirtyNeeds, static_cast<int64_t>(now), id)
              .status());
    }
    return absl::OkStatus();
  };
  auto each_id = [&](absl::FunctionRef<void(InodeId)> each) {
    for (InodeId id : ids) each(id);
  };
  absl::Status committed = db.Transaction(
      [&]() -> absl::Status {
        RETURN_IF_ERROR(body());
        RETURN_IF_ERROR(ForgetEachSide(ctx, crossing));
        return known ? raise() : InsertDirty(ctx, ids, needs);
      },
      known ? sqlite3::Durability::kNormal : sqlite3::Durability::kSync);
  RETURN_IF_ERROR(committed);
  // (No point clears a kept file's row: what ends its keeping says so.)
  bool kept =
      absl::c_all_of(ids, [&ctx](InodeId id) { return IsKept(ctx, id); });
  if (!kept) NoteMutationRow(ctx);
  for (InodeId id : ids) {
    DirtyNeeds now = NeedsOf(ctx, id, needs);
    DirtyNeeds &durable = ctx.dirty.durable.try_emplace(id, now).first->second;
    durable = std::max(durable, now);
  }
  Mutation mutation(&ctx);
  RegisterMutation(ctx, ids, mutation.ids_);
  mutation.phase1_ = true;
  // Model: the BeginMutation branch of the mutation's first step (after
  // RegisterMutation, as the model's BeginMutation moves the guards in the
  // same step).
  ctx.events->MutationBegun(ctx, each_id, !known);
  return mutation;
}

absl::StatusOr<Mutation> BeginMutation(Context &ctx,
                                       std::span<const InodeId> ids,
                                       absl::FunctionRef<absl::Status()> body,
                                       DirtyNeeds needs,
                                       std::span<const InodeId> crossing) {
  WriteLock lock(ctx.cache);
  return BeginLocked(ctx, lock.db(), ids, body, needs, crossing);
}

Mutation BeginGuardsOnly(Context &ctx, std::span<const InodeId> ids) {
  Mutation mutation(&ctx);
  RegisterMutation(ctx, ids, mutation.ids_);
  for (const auto &entry : mutation.ids_) ++ctx.fills.guards_only[entry.first];
  return mutation;
}

namespace {

// MarkAttrsUnknown in a phase 1's transaction, with no savepoint of its own.
// `invalidate` is kSqlInvalidateAttr, or for the object of a LINK
// kSqlInvalidateLinked, which counts the link before it happens. Only what
// reads the object after it lowers the count, so it is never below the links,
// whatever of the LINK fails.
absl::Status MarkMutated(Context &ctx, InodeId id,
                         std::string_view invalidate = kSqlInvalidateAttr) {
  ASSIGN_OR_RETURN(int64_t changed, Execute(ctx, invalidate, id));
  if (changed == 0) return NoInode(id);
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<Mutation> BeginCreate(Context &ctx, InodeId parent,
                                     std::string_view name) {
  const std::string names[] = {std::string(name)};
  const InodeId ids[] = {parent};
  return BeginMutation(ctx, ids, [&]() -> absl::Status {
    RETURN_IF_ERROR(MarkUnknown(ctx, parent, names));
    return MarkMutated(ctx, parent);
  });
}

absl::StatusOr<Mutation> BeginRemove(Context &ctx, InodeId parent,
                                     std::string_view name, InodeId child) {
  const std::string names[] = {std::string(name)};
  const InodeId ids[] = {parent, child};
  return BeginMutation(ctx, ids, [&]() -> absl::Status {
    RETURN_IF_ERROR(MarkUnknown(ctx, parent, names));
    RETURN_IF_ERROR(MarkMutated(ctx, parent));
    return MarkMutated(ctx, child);
  });
}

absl::StatusOr<Mutation> BeginRename(Context &ctx, InodeId parent,
                                     std::string_view name, InodeId newparent,
                                     std::string_view newname,
                                     const RenamePlan &plan,
                                     std::span<const InodeId> crossing) {
  const std::string names[] = {std::string(name)};
  const std::string newnames[] = {std::string(newname)};
  return BeginMutation(
      ctx, plan.changed.Span(),
      [&]() -> absl::Status {
        RETURN_IF_ERROR(MarkUnknown(ctx, parent, names));
        RETURN_IF_ERROR(MarkUnknown(ctx, newparent, newnames));
        for (InodeId id : plan.changed.Span()) {
          RETURN_IF_ERROR(MarkMutated(ctx, id));
        }
        return absl::OkStatus();
      },
      DirtyNeeds::kChanged, crossing);
}

absl::StatusOr<Mutation> BeginLink(Context &ctx, InodeId src, InodeId newparent,
                                   std::string_view newname,
                                   std::span<const InodeId> crossing) {
  const std::string names[] = {std::string(newname)};
  const InodeId ids[] = {newparent, src};
  return BeginMutation(
      ctx, ids,
      [&]() -> absl::Status {
        RETURN_IF_ERROR(MarkUnknown(ctx, newparent, names));
        RETURN_IF_ERROR(MarkMutated(ctx, newparent));
        return MarkMutated(ctx, src, kSqlInvalidateLinked);
      },
      DirtyNeeds::kChanged, crossing);
}

namespace {

// Inside phase 1's transaction: `xattrs` of `id` made unknown, as
// SideEffectXattrs says.
absl::Status ForgetSideEffects(Context &ctx, InodeId id,
                               const SideEffectXattrs &xattrs) {
  if (xattrs.forgotten != nullptr) xattrs.forgotten->clear();
  auto forget = [&](std::string_view name) -> absl::Status {
    RETURN_IF_ERROR(ForgetXattr(ctx, id, name));
    // Not for phase 3 to read back: the capability of a file a mapping may
    // punch is never recorded (RecordPhase3Xattr), so its read would be a
    // backing call for nothing.
    if (name == kCapabilityXattr && MayBePunched(ctx, id)) {
      return absl::OkStatus();
    }
    if (xattrs.forgotten == nullptr) return absl::OkStatus();
    xattrs.forgotten->push_back(name);
    if (auto other = OtherNameOfXattr(ctx.filesystem, name)) {
      xattrs.forgotten->push_back(*other);
    }
    return absl::OkStatus();
  };
  for (std::string_view name : xattrs.changed) RETURN_IF_ERROR(forget(name));
  for (std::string_view name : xattrs.removed) {
    // NotFound: absent, which the change cannot undo. (Or no row for `id`,
    // which the caller's MarkAttrsUnknown reports.)
    absl::Status held = GetXattr(ctx, id, name).status();
    if (absl::IsNotFound(held)) continue;
    RETURN_IF_ERROR(held);
    RETURN_IF_ERROR(forget(name));
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<Mutation> BeginAttrChange(Context &ctx, InodeId id,
                                         const SideEffectXattrs &xattrs) {
  const InodeId ids[] = {id};
  return BeginMutation(ctx, ids, [&]() -> absl::Status {
    RETURN_IF_ERROR(ForgetSideEffects(ctx, id, xattrs));
    return MarkAttrsUnknown(ctx, id);
  });
}

namespace {

// Those that the backing inode `ino` has, or had.
absl::StatusOr<std::vector<InodeId>> RowsOfNumber(Context &ctx, uint64_t ino) {
  std::vector<InodeId> ids;
  ASSIGN_OR_RETURN(Statement * find, Query(ctx, kSqlFindMatchingInodes, ino));
  RETURN_IF_ERROR(find->ForEachRow([&](Statement &row) -> absl::Status {
    ids.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return ids;
}

}  // namespace

absl::Status MarkHiddenNameFound(Context &ctx, InodeId directory,
                                 uint64_t ino) {
  WriteLock lock(ctx.cache);
  ASSIGN_OR_RETURN(std::vector<InodeId> ids, RowsOfNumber(ctx, ino));
  // (Over the transaction: the name is known already.)
  Mutation links_of_before = BeginGuardsOnly(ctx, ids);
  return lock.db().Transaction([&]() -> absl::Status {
    for (InodeId id : ids) RETURN_IF_ERROR(MarkAttrsUnknown(ctx, id));
    ids.push_back(directory);
    return MarkDirty(ctx, ids);
  });
}

absl::StatusOr<Mutation> BeginHiddenNameChange(
    Context &ctx, std::span<const InodeId> directories, uint64_t ino) {
  WriteLock lock(ctx.cache);
  ASSIGN_OR_RETURN(std::vector<InodeId> ids, RowsOfNumber(ctx, ino));
  ids.insert(ids.end(), directories.begin(), directories.end());
  return BeginLocked(ctx, lock.db(), ids, [&]() -> absl::Status {
    for (InodeId id : ids) RETURN_IF_ERROR(MarkAttrsUnknown(ctx, id));
    return absl::OkStatus();
  });
}

absl::StatusOr<Mutation> BeginWrites(Context &ctx, InodeId id,
                                     const SideEffectXattrs &xattrs) {
  InodeId ids[] = {id};
  return BeginMutation(
      ctx, ids,
      [&]() -> absl::Status {
        RETURN_IF_ERROR(ForgetSideEffects(ctx, id, xattrs));
        RETURN_IF_ERROR(MarkAttrsUnknown(ctx, id));
        return MarkWrittenHeld(ctx, id);
      },
      DirtyNeeds::kWritten);
}

absl::StatusOr<Mutation> BeginAtimeSet(Context &ctx, InodeId id,
                                       const SideEffectXattrs &xattrs) {
  InodeId ids[] = {id};
  return BeginMutation(ctx, ids, [&]() -> absl::Status {
    RETURN_IF_ERROR(ForgetSideEffects(ctx, id, xattrs));
    RETURN_IF_ERROR(MarkAttrsUnknown(ctx, id));
    return DropAtimeStamp(ctx, id);
  });
}

absl::StatusOr<Mutation> BeginXattrChange(Context &ctx, InodeId id,
                                          std::string_view name) {
  const InodeId ids[] = {id};
  return BeginMutation(ctx, ids, [&]() -> absl::Status {
    RETURN_IF_ERROR(ForgetXattr(ctx, id, name));
    return MarkAttrsUnknown(ctx, id);
  });
}

absl::Status MarkDirty(Context &ctx, std::span<const InodeId> ids,
                       DirtyNeeds needs) {
  RETURN_IF_ERROR(
      ctx.db.Transaction([&] { return InsertDirty(ctx, ids, needs); }));
  if (needs != DirtyNeeds::kFailed) {
    NoteMutationRow(ctx);
  } else if (!ctx.dirty.any) {
    // No sync point clears it, so it drives none.
    ctx.dirty.some_left_out = true;
  }
  return absl::OkStatus();
}

absl::StatusOr<bool> IsDirty(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlIsInodeDirty, id));
  return ReadOne(*stmt, [](Statement &) { return absl::OkStatus(); });
}

absl::StatusOr<bool> HasMutationMark(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlIsInodeMutationDirty, id));
  return ReadOne(*stmt, [](Statement &) { return absl::OkStatus(); });
}

absl::StatusOr<bool> IsCarried(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlIsCarried, id));
  return ReadOne(*stmt, [](Statement &) { return absl::OkStatus(); });
}

absl::StatusOr<RowsToRecover> ListRowsToRecover(Context &ctx) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlSelectRowsToRecover));
  RowsToRecover rows;
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) -> absl::Status {
    InodeId id = row.Column<int64_t>(0);
    // Refused if damaged: RecoverDirty would leave such a row out.
    ASSIGN_OR_RETURN(bool attrs_alone, row.ColumnInRange<bool>(1));
    if (attrs_alone) {
      rows.accessed.push_back(id);
      return absl::OkStatus();
    }
    rows.mutated.push_back(id);
    // Which listings to read again, no more: RecoverDirty makes each of these
    // rows' children_complete 0, so a damaged one is only not read again.
    if (row.Column<int64_t>(2) == 1) rows.listed.push_back(id);
    return absl::OkStatus();
  }));
  return rows;
}

absl::StatusOr<NamesByDirectory> ListNamesToForget(Context &ctx,
                                                   bool dead_open) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlNamesToForget,
                                           static_cast<int64_t>(dead_open)));
  NamesByDirectory names;
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
    names[row.Column<int64_t>(0)].push_back(row.Column<std::string>(1));
    return absl::OkStatus();
  }));
  return names;
}

SyncSnapshot BeginSync(Context &ctx) {
  SyncSnapshot snapshot{
      .fills = BeginFill(ctx), .seq = ctx.dirty.seq, .open_for_write = {}};
  if (ctx.open_for_write != nullptr) {
    snapshot.open_for_write.assign(ctx.open_for_write->begin(),
                                   ctx.open_for_write->end());
  }
  return snapshot;
}

namespace {

// The oldest rows a sync point can clear, for Context::dirty's any, atime and
// their seqs (in the caller's transaction, if any: assign them only once it
// committed, so that a rollback cannot leave them false over rows that came
// back). Not a failed row, nor one kept (IsKept): none clears it, so it would
// wake a sync point for ever (row F3020; formal/dcfs_sync.tla,
// DrivesWhileKept). What ends its keeping calls NoteMutationRow.
// The oldest row of `reason`, 'mutation' or 'atime', past `tried`, that a
// point may clear.
absl::StatusOr<uint64_t> OldestSeq(Context &ctx, std::string_view reason,
                                   uint64_t tried) {
  // One more than may be kept: one of them is not, if there is one.
  size_t kept = ctx.dead_held.size();
  if (ctx.open_for_write != nullptr) kept += ctx.open_for_write->size();
  if (ctx.unmarked_holds != nullptr) kept += ctx.unmarked_holds->size();
  if (ctx.hidden_files.has_value()) kept += ctx.hidden_files->Marked().size();
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, kSqlOldestDirty, reason,
                         static_cast<int64_t>(tried), kept + 1));
  std::vector<std::pair<InodeId, int64_t>> rows;
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
    rows.emplace_back(row.Column<int64_t>(0), row.Column<int64_t>(1));
    return absl::OkStatus();
  }));
  auto oldest = absl::c_find_if(
      rows, [&ctx](const auto &row) { return !IsKept(ctx, row.first); });
  return oldest == rows.end() ? 0 : static_cast<uint64_t>(oldest->second);
}

// Context::dirty's flags, with `there` the oldest rows there are.
void SetFlags(Context &ctx, const OldestDirty &there,
              const OldestDirty &driving) {
  ctx.dirty.any = driving.mutation != 0;
  ctx.dirty.any_seq = driving.mutation;
  ctx.dirty.atime = driving.atime != 0;
  ctx.dirty.atime_seq = driving.atime;
  ctx.dirty.some_left_out = (there.mutation != 0 && !ctx.dirty.any) ||
                            (there.atime != 0 && !ctx.dirty.atime);
}

// What still drives a point once rows have gone, with `there` the oldest left.
OldestDirty StillDriving(const Context &ctx, const OldestDirty &there) {
  return {
      .mutation = ctx.dirty.any && there.mutation != 0 ? ctx.dirty.any_seq : 0,
      .atime = ctx.dirty.atime && there.atime != 0 ? ctx.dirty.atime_seq : 0};
}

}  // namespace

absl::StatusOr<OldestDirty> FindOldestDirty(Context &ctx,
                                            const DirtyBounds &past) {
  OldestDirty oldest;
  ASSIGN_OR_RETURN(oldest.mutation, OldestSeq(ctx, "mutation", past.mutation));
  ASSIGN_OR_RETURN(oldest.atime, OldestSeq(ctx, "atime", past.atime));
  return oldest;
}

absl::Status SetDriving(Context &ctx, const OldestDirty &driving) {
  ASSIGN_OR_RETURN(OldestDirty there, FindOldestDirty(ctx));
  SetFlags(ctx, there, driving);
  return absl::OkStatus();
}

absl::Status RecountDirty(Context &ctx) {
  ASSIGN_OR_RETURN(OldestDirty there, FindOldestDirty(ctx));
  SetFlags(ctx, there, there);
  return absl::OkStatus();
}

absl::Status RecountUntried(Context &ctx, const DirtyBounds &tried) {
  ASSIGN_OR_RETURN(OldestDirty untried, FindOldestDirty(ctx, tried));
  return SetDriving(ctx, untried);
}

absl::Status RecountCleared(Context &ctx) {
  ASSIGN_OR_RETURN(OldestDirty there, FindOldestDirty(ctx));
  SetFlags(ctx, there, StillDriving(ctx, there));
  return absl::OkStatus();
}

absl::Time SyncTimerDue(Context &ctx, absl::Time now) {
  NoteDirtyAges(ctx);
  const WritebackSettings &kernel = ctx.writeback;
  absl::Time due = absl::InfiniteFuture();
  if (ctx.dirty.any) {
    due = ctx.dirty.ages.FirstSeen(ctx.dirty.any_seq).value_or(now) +
          kernel.Wait() + WritebackSettings::kAfterTheKernel;
  }
  if (ctx.dirty.atime) {
    absl::Time atime =
        ctx.dirty.atime_ages.FirstSeen(ctx.dirty.atime_seq).value_or(now) +
        kernel.AtimeWait() + WritebackSettings::kAfterTheKernel;
    due = std::min(due, atime);
  }
  return due;
}

absl::StatusOr<DirtyStretch> StretchPast(Context &ctx, InodeId after,
                                         int most) {
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, kSqlStretchEnd, after, most - 1));
  DirtyStretch stretch = {.after = after,
                          .last = std::numeric_limits<InodeId>::max()};
  ASSIGN_OR_RETURN(bool found, ReadOne(*stmt, [&](Statement &row) {
                     stretch.last = row.Column<int64_t>(0);
                     return absl::OkStatus();
                   }));
  stretch.is_the_rest = !found;
  return stretch;
}

namespace {

std::string_view StretchSql(DirtyKind kind) {
  switch (kind) {
    case DirtyKind::kChangedDirectories:
      return kSqlDirtyChangedDirectories;
    case DirtyKind::kDirectories:
      return kSqlDirtyDirectories;
    case DirtyKind::kOthers:
      return kSqlDirtyOthers;
    case DirtyKind::kWritten:
      return kSqlDirtyWritten;
    case DirtyKind::kAll:
      return kSqlDirtyAll;
  }
}

}  // namespace

absl::StatusOr<std::vector<DirtyRow>> NextDirty(Context &ctx,
                                                const DirtyStretch &stretch,
                                                DirtyKind kind) {
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, StretchSql(kind), stretch.after, stretch.last));
  std::vector<DirtyRow> rows;
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
    rows.push_back({
        .id = row.Column<int64_t>(0),
        .mode = static_cast<uint32_t>(row.Column<int64_t>(1)),
        .needs = static_cast<DirtyNeeds>(row.Column<int64_t>(2)),
        .seq = static_cast<uint64_t>(row.Column<int64_t>(3)),
        .reason = static_cast<DirtyReason>(row.Column<int64_t>(4)),
    });
    return absl::OkStatus();
  }));
  return rows;
}

absl::StatusOr<bool> HasNewObject(Context &ctx, const DirtyStretch &stretch) {
  ASSIGN_OR_RETURN(int64_t found, ReadNumber(ctx, kSqlHasNewObject,
                                             stretch.after, stretch.last));
  return found != 0;
}

absl::StatusOr<std::vector<InodeId>> ListCoveredNew(Context &ctx,
                                                    const DirtyStretch &stretch,
                                                    uint64_t before) {
  ASSIGN_OR_RETURN(Statement * stmt,
                   Query(ctx, kSqlListCoveredNew, stretch.after, stretch.last,
                         static_cast<int64_t>(before)));
  std::vector<InodeId> ids;
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
    ids.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return ids;
}

absl::Status ClearCoveredNew(Context &ctx, const DirtyStretch &stretch,
                             uint64_t before, std::span<const InodeId> found) {
  RETURN_IF_ERROR(ctx.db.Transaction([&] {
    return Execute(ctx, kSqlClearCoveredNew, stretch.after, stretch.last,
                   static_cast<int64_t>(before))
        .status();
  }));
  for (InodeId id : found) ctx.dirty.durable.erase(id);
  return absl::OkStatus();
}

absl::StatusOr<Holders> HoldersOf(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlHolders, id));
  Holders holders;
  RETURN_IF_ERROR(ReadOne(*stmt, [&](Statement &row) {
                    holders.known = row.Column<int64_t>(0) != 0;
                    holders.dirty_since =
                        static_cast<uint64_t>(row.Column<int64_t>(1));
                    return absl::OkStatus();
                  }).status());
  return holders;
}

ObjectSnapshot BeginObjectSync(const Context &ctx) {
  return {.fills = BeginFill(ctx), .seq = ctx.dirty.seq};
}

absl::StatusOr<bool> ClearSynced(Context &ctx, const ObjectSnapshot &before,
                                 InodeId id) {
  if (!NoMutationSince(ctx, before.fills, id)) return false;
  RETURN_IF_ERROR(ClearCovered(ctx, std::span(&id, 1)));
  return true;
}

absl::Status ClearCovered(Context &ctx, std::span<const InodeId> ids) {
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    for (InodeId id : ids) {
      if (HasHiddenNameMark(ctx, id)) {
        // It stays, as a row of now: what it was for is durable.
        int64_t before = static_cast<int64_t>(ctx.dirty.seq++);
        RETURN_IF_ERROR(
            Execute(ctx, kSqlKeepDirtyRow, before + 1, id, before).status());
        continue;
      }
      RETURN_IF_ERROR(Execute(ctx, kSqlClearSynced, id).status());
    }
    return absl::OkStatus();
  }));
  for (InodeId id : ids) ctx.dirty.durable.erase(id);
  return absl::OkStatus();
}

absl::Status MarkWrittenFailed(Context &ctx) {
  ctx.dirty.unrecorded_failed_syncfs = true;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(Execute(ctx, kSqlMarkWrittenFailed).status());
    return Execute(ctx, kSqlMarkHeldFailed,
                   static_cast<int64_t>(++ctx.dirty.seq))
        .status();
  }));
  ctx.dirty.unrecorded_failed_syncfs = false;
  return RecountDirty(ctx);
}

absl::Status MarkDirectoriesFailed(Context &ctx) {
  RETURN_IF_ERROR(ctx.db.Transaction([&] {
    return Execute(ctx, kSqlMarkDirectoriesFailed, static_cast<int64_t>(S_IFMT),
                   static_cast<int64_t>(S_IFDIR))
        .status();
  }));
  return RecountCleared(ctx);
}

uint64_t SampleWriteError(const Context &ctx, InodeId id) {
  auto error = ctx.dirty.write_errors.find(id);
  return error == ctx.dirty.write_errors.end() ? 0 : error->second.Sample();
}

int TellWriteError(Context &ctx, InodeId id, uint64_t &seen) {
  auto error = ctx.dirty.write_errors.find(id);
  if (error == ctx.dirty.write_errors.end()) return 0;
  bool first = error->second.Untold() != 0;
  int told = error->second.Tell(seen);
  if (told != 0 && first) {
    absl::Status recorded = ctx.db.Transaction(
        [&] { return Execute(ctx, kSqlFailureTold, id).status(); });
    LOG_IF(WARNING, !recorded.ok())
        << "inode " << id
        << ": after a restart its failed write will be told of once more: "
        << recorded;
  }
  return told;
}

absl::Status StartClean(Context &ctx, const AnswerMark &mark, InodeId id,
                        uint32_t fuse_gen) {
  // (What a rollback of the caller's transaction leaves dropped here is learnt
  // again, or belonged to an object that is gone.)
  ctx.keeps_atime.erase(id);
  ctx.owner_is_mapped.erase(id);
  MountpointNames &mountpoints = ctx.mountpoints;
  if (mountpoints.KnowsSideOrName(id)) {
    mark.ExpectNames(id);
    mountpoints.outside.erase(id);
    mountpoints.below.erase(id);
    if (auto at = mountpoints.ids.find(id);
        at != mountpoints.ids.end() && at->second.fuse_gen != fuse_gen) {
      mountpoints.ids.erase(at);
    }
  }
  DirtyState &dirty = ctx.dirty;
  if (!dirty.durable.contains(id) && !dirty.write_errors.contains(id) &&
      !dirty.unrecorded_failures.contains(id)) {
    return absl::OkStatus();  // the insert's trigger drops the row, if any
  }
  ASSIGN_OR_RETURN(int64_t dropped,
                   Execute(ctx, kSqlDropDirtyOfAnother, id, int64_t{fuse_gen}));
  if (dropped == 0) return absl::OkStatus();
  dirty.durable.erase(id);
  dirty.write_errors.erase(id);
  dirty.unrecorded_failures.erase(id);
  return absl::OkStatus();
}

absl::Status NoteInRoot(Context &ctx, std::string_view name, InodeId id) {
  if (!ctx.mountpoints.names.contains(name)) return absl::OkStatus();
  return NoteInRoot(ctx, AnswerMark(ctx.answers, id), name, id);
}

absl::Status NoteInRoot(Context &ctx, const AnswerMark &mark,
                        std::string_view name, InodeId id) {
  RET_CHECK(mark.Names(id));
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx, id);
  // (A stub has no row of an inode.)
  if (!attr.ok() && !absl::IsNotFound(attr.status())) return attr.status();
  ctx.mountpoints.ids.insert_or_assign(
      id, MountpointNames::AtName{
              .name = std::string(name),
              .fuse_gen = attr.ok() ? attr->fuse_gen : uint32_t{0}});
  return absl::OkStatus();
}

void EndWriteErrors(Context &ctx, InodeId id) {
  auto error = ctx.dirty.write_errors.find(id);
  if (error != ctx.dirty.write_errors.end() && error->second.Untold() == 0) {
    ctx.dirty.write_errors.erase(error);
  }
}

absl::Status MarkFailed(Context &ctx, InodeId id) {
  int untold = UntoldWriteError(ctx, id);
  ctx.dirty.unrecorded_failures.insert(id);
  RETURN_IF_ERROR(ctx.db.Transaction([&] {
    return Execute(ctx, kSqlMarkSyncFailed, id,
                   static_cast<int64_t>(++ctx.dirty.seq), untold)
        .status();
  }));
  ctx.dirty.unrecorded_failures.erase(id);
  // A later phase 1 that needs less must not take the row for a lower one.
  if (auto durable = ctx.dirty.durable.find(id);
      durable != ctx.dirty.durable.end()) {
    durable->second = DirtyNeeds::kFailed;
  }
  return absl::OkStatus();
}

void NoteWriteError(Context &ctx, InodeId id, int error) {
  ctx.dirty.write_errors[id].Fail(error);
}

int UntoldWriteError(const Context &ctx, InodeId id) {
  auto error = ctx.dirty.write_errors.find(id);
  return error == ctx.dirty.write_errors.end() ? 0 : error->second.Untold();
}

absl::Status MarkSyncFailed(Context &ctx, InodeId id, int error) {
  NoteWriteError(ctx, id, error);
  return MarkFailed(ctx, id);
}

absl::Status RecordFailures(Context &ctx) {
  if (ctx.dirty.unrecorded_failed_syncfs) {
    RETURN_IF_ERROR(MarkWrittenFailed(ctx));
  }
  absl::btree_set<int64_t> &files = ctx.dirty.unrecorded_failures;
  while (!files.empty()) {
    RETURN_IF_ERROR(MarkFailed(ctx, *files.begin()));
  }
  return absl::OkStatus();
}

absl::Status ClearDirty(Context &ctx, const SyncSnapshot &synced,
                        std::span<const InodeId> keep,
                        int64_t *absl_nullable cleared) {
  // The rows BeginSync saw are those with seq <= synced.seq (Context::
  // dirty.seq: every later insert, and every keep below, takes a later
  // value), the snapshot formal/dcfs_sync.tla's S1From takes (ddirty,
  // fdirty, a row's presence at that step). Of them, a row stays whole if
  // its inode is in `keep`, was open for writing at BeginSync, or fails
  // CanFill: a mutation of it began or ended since, or is in flight, or its
  // writable open ended since (the model's SyncClearsD, SyncKeepsWriting).
  // Those are known from memory without reading the table: CanFill fails
  // for every inode if the snapshot is older than the guards' floor, else
  // exactly for the ids in flight and those touched after the snapshot.
  // (CanFill itself is not asked: it answers for one id, and which to ask for
  // is what the comparisons here say. dcfs/fill_guards_test.cc holds them to
  // the same rule.) In inode order: a hash set's order follows the address the
  // binary was loaded at, and the cache database's writes must not.
  absl::btree_set<InodeId> whole(keep.begin(), keep.end());
  whole.insert(synced.open_for_write.begin(), synced.open_for_write.end());
  if (ctx.hidden_files.has_value()) whole.merge(ctx.hidden_files->Marked());
  bool guards_forgot = synced.fills.seq < ctx.fills.floor;
  for (const auto &[id, count] : ctx.fills.inflight) whole.insert(id);
  for (const auto &[id, at] : ctx.fills.touched) {
    if (at > synced.fills.seq) whole.insert(id);
  }
  // A file held only for reading needs nothing here: its attributes are
  // unknown while it is held (HeldUnknown), and its last release marks the
  // row again, touching it, unless its statx finds what the cold open
  // copied (formal/dcfs_sync.tla: a sync point clears a held file's row).
  int64_t removed = 0;
  OldestDirty oldest;
  // The stamp of the rows kept: the clock moves to it only once the clear
  // committed. A clear that fails (the cache disk full) leaves the clock
  // where it was, so it does not pass for a row added since the failed
  // sync point began (with no period and an expiry of zero, the next one waits
  // for such a row).
  uint64_t kept_at = ctx.dirty.seq + 1;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    // The guards forgot what moved since the snapshot (a prune): no row is
    // known to be covered, and every one stays.
    if (guards_forgot) {
      ASSIGN_OR_RETURN(oldest, FindOldestDirty(ctx));
      return absl::OkStatus();
    }
    // A kept row takes a value past the snapshot, so the delete below
    // spares it; a row of a kept inode not in the snapshot (seq past it, or
    // none: an inode that was not dirty) is left as it is.
    int64_t stamp = static_cast<int64_t>(kept_at);
    int64_t snapshot = static_cast<int64_t>(synced.seq);
    for (InodeId id : whole) {
      RETURN_IF_ERROR(
          Execute(ctx, kSqlKeepDirtyRow, stamp, id, snapshot).status());
    }
    ASSIGN_OR_RETURN(removed, Execute(ctx, kSqlClearSyncedDirty, snapshot));
    ASSIGN_OR_RETURN(oldest, FindOldestDirty(ctx));
    return absl::OkStatus();
  }));
  ctx.dirty.seq = kept_at;
  // This transaction only deleted rows and restamped kept ones (a crash
  // keeps it whole or not at all), so a kept row that was durable still
  // is; but ctx.dirty.durable is not tracked per row across a clear: start
  // over, which at worst costs a phase 1 a kSync commit it did not need.
  ctx.dirty.durable.clear();
  SetFlags(ctx, oldest, StillDriving(ctx, oldest));
  if (cleared != nullptr) *cleared = removed;
  return absl::OkStatus();
}

absl::Status CountLinkOff(Context &ctx, InodeId id) {
  return Execute(ctx, kSqlCountLinkOff, id).status();
}

absl::StatusOr<int64_t> ForgetUnnamedRows(Context &ctx) {
  int64_t count = 0;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(count, Execute(ctx, kSqlSweepUnlinkedInodes, kRootInode,
                                    static_cast<int64_t>(S_IFMT),
                                    static_cast<int64_t>(S_IFDIR)));
    return absl::OkStatus();
  }));
  return count;
}

absl::Status DoubtUnlinkedRows(Context &ctx) {
  return Execute(ctx, kSqlDoubtUnlinked).status();
}

absl::StatusOr<uint64_t> DirtySince(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(int64_t seq, ReadNumber(ctx, kSqlDirtySince, id));
  return static_cast<uint64_t>(seq);
}

absl::StatusOr<int64_t> CountDirtyRows(Context &ctx) {
  return ReadNumber(ctx, kSqlCountDirty);
}

absl::StatusOr<std::vector<HeldRow>> ListHeld(Context &ctx) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlListHeld));
  std::vector<HeldRow> held;
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) -> absl::Status {
    ASSIGN_OR_RETURN(bool written, row.ColumnInRange<bool>(1));
    held.push_back(HeldRow{.id = row.Column<int64_t>(0), .written = written});
    return absl::OkStatus();
  }));
  return held;
}

absl::StatusOr<std::vector<UnknownRow>> ListUnknownRows(
    Context &ctx, InodeId dir, int64_t cursor, int64_t limit, ListingOf of) {
  std::vector<UnknownRow> rows;
  auto read = [&](std::string_view sql) -> absl::Status {
    ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, sql, dir, cursor, limit));
    return stmt->ForEachRow([&](Statement &row) {
      rows.push_back(UnknownRow{.cursor = row.Column<int64_t>(0),
                                .name = row.Column<std::string>(1)});
      return absl::OkStatus();
    });
  };
  RETURN_IF_ERROR(read(kSqlUnknownRows));
  if (of == ListingOf::kNames) return rows;
  RETURN_IF_ERROR(read(kSqlListedRows));
  // Each has its first ones, so the first of both are among these.
  absl::c_sort(rows, [](const UnknownRow &a, const UnknownRow &b) {
    return a.cursor < b.cursor;
  });
  if (std::ssize(rows) > limit) rows.resize(static_cast<size_t>(limit));
  return rows;
}

absl::StatusOr<std::vector<InodeId>> ListHeldMutationRows(Context &ctx) {
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlHeldMutationRows));
  std::vector<InodeId> ids;
  RETURN_IF_ERROR(stmt->ForEachRow([&](Statement &row) {
    ids.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return ids;
}

namespace {

// The table's clock goes on from the last run's largest seq, so that no row
// it left is newer than a snapshot of this run (Context::dirty.seq). Read at
// every start, before anything is marked.
absl::Status ResumeDirtyClock(Context &ctx) {
  ASSIGN_OR_RETURN(int64_t max_seq, ReadNumber(ctx, kSqlMaxDirtySeq));
  ctx.dirty.seq = std::max(ctx.dirty.seq, static_cast<uint64_t>(max_seq));
  return absl::OkStatus();
}

// The flags of the rows the last run left, which the next sync point clears
// (the timer's for a mutation's; an atime-only row waits for one: step
// 23.8); their age counts from the start
// (formal/durability.tla's Restarted).
absl::Status ResumeDirtyFlags(Context &ctx) {
  ctx.dirty.durable.clear();
  ctx.dirty.ages = {};
  ctx.dirty.atime_ages = {};
  ctx.dirty.moved_seq = ctx.dirty.seq;
  ASSIGN_OR_RETURN(ctx.dirty.moved_at, ctx.now().ToStatusOr());
  NoteDirtyAges(ctx);
  return RecountDirty(ctx);
}

}  // namespace

absl::StatusOr<int64_t> CarryDirty(Context &ctx) {
  RETURN_IF_ERROR(ResumeDirtyClock(ctx));
  RETURN_IF_ERROR(Execute(ctx, kSqlCarryDirty).status());
  RETURN_IF_ERROR(ResumeDirtyFlags(ctx));
  return CountDirtyRows(ctx);
}

absl::Status UncarryDirty(Context &ctx) {
  return Execute(ctx, kSqlUncarryDirty).status();
}

absl::Status ReviseNeeds(Context &ctx, LastRun last, bool same_instance) {
  auto revise = [&ctx](std::string_view sql) {
    return ctx.db.Transaction([&] { return Execute(ctx, sql).status(); });
  };
  if (last != LastRun::kStopped) {
    RETURN_IF_ERROR(revise(last == LastRun::kDied ? kSqlMarkWrittenFailed
                                                  : kSqlRebootedNeeds));
    RETURN_IF_ERROR(RecountDirty(ctx));
  }
  if (!same_instance) RETURN_IF_ERROR(revise(kSqlForgetUntold));
  ctx.dirty.write_errors.clear();
  ASSIGN_OR_RETURN(Statement * stmt, Query(ctx, kSqlUntoldFailures));
  return stmt->ForEachRow([&](Statement &row) {
    ctx.dirty.write_errors[row.Column<int64_t>(0)].Fail(
        static_cast<int>(row.Column<int64_t>(1)));
    return absl::OkStatus();
  });
}

absl::Status ForgetEveryOwner(Context &ctx) {
  RETURN_IF_ERROR(Execute(ctx, kSqlForgetAllAttributes).status());
  RETURN_IF_ERROR(Execute(ctx, kSqlForgetAllRefused).status());
  return Execute(ctx, kSqlForgetAllXattrValues).status();
}

absl::Status ForgetEveryFilesAttrs(Context &ctx) {
  return Execute(ctx, kSqlForgetFilesAttributes, static_cast<int64_t>(S_IFMT),
                 static_cast<int64_t>(S_IFREG))
      .status();
}

absl::StatusOr<int64_t> RecoverDirty(Context &ctx, bool dead_open) {
  int64_t count = 0;
  auto recover = [&]() -> absl::Status {
    RETURN_IF_ERROR(ResumeDirtyClock(ctx));
    if (dead_open) {
      // The dead-open rows first (DeadOpenRow), so that the recovery below
      // forgets for them what it forgets for any mutation's row, their
      // xattrs among them (a dead mount's write removes
      // security.capability on the backing alone: CapPhase1 keeps only an
      // absence, and forgetting it too is the safe side). A regular file
      // alone: only a file is opened through passthrough.
      // The mark after the hold: every row it leaves held may still grow
      // (dirty.needs; formal/known_bugs/sync_dead_open_no_bit).
      RETURN_IF_ERROR(Execute(ctx, kSqlDeadOpenHold,
                              static_cast<int64_t>(S_IFMT),
                              static_cast<int64_t>(S_IFREG))
                          .status());
      ASSIGN_OR_RETURN(int64_t kept,
                       Execute(ctx, kSqlDeadOpenMark,
                               static_cast<int64_t>(++ctx.dirty.seq)));
      // A clean database has no such row (dcfs_steps.tla, DeadOpenRow;
      // known_bugs/dead_open_keeps_clean): a start that found one saying
      // clean would carry it.
      if (kept > 0) RETURN_IF_ERROR(SetCleanShutdown(ctx.db, false));
      RETURN_IF_ERROR(Execute(ctx, kSqlDeadOpenOpensHolds).status());
    }
    ASSIGN_OR_RETURN(count, ReadNumber(ctx, kSqlCountDirtyToRecover));
    if (count == 0) return absl::OkStatus();
    // A dirty directory's listing: any name may have changed, including
    // ones nothing cached (only a directory has dentries of its own). The rows
    // stay, unknown: an NFS client's listing goes on from its old offset, the
    // number of one (formal/listing.tla, Recover).
    RETURN_IF_ERROR(Execute(ctx, kSqlRecoverResetDirectories).status());
    RETURN_IF_ERROR(Execute(ctx, kSqlRecoverResetDentries).status());
    // A dirty inode's own names elsewhere (it may have been renamed or
    // unlinked): unknown.
    RETURN_IF_ERROR(Execute(ctx, kSqlRecoverResetDentriesUnknown).status());
    RETURN_IF_ERROR(Execute(ctx, kSqlRecoverInvalidateInodes).status());
    // An access time's row (step 23.8: a file that was only read, or held
    // open while recorded) stands for its attributes alone (the access time
    // the backing filesystem may have lost or kept): nothing else is
    // forgotten. An unseen store's (row F3014: a mapping's stores and
    // punches) for its attributes and kCapabilityXattr, which a punch
    // removes (formal/dcfs_steps.tla, RecoverF's CapForgetting).
    RETURN_IF_ERROR(Execute(ctx, kSqlRecoverInvalidateInodesAtime).status());
    RETURN_IF_ERROR(
        Execute(ctx, kSqlRecoverForgetStoredXattr, Blob(kCapabilityXattr))
            .status());
    // GetXattr serves a present or absent row even when the set is
    // incomplete, so the rows must go, not just the completeness flag.
    RETURN_IF_ERROR(Execute(ctx, kSqlRecoverResetXattrs).status());
    RETURN_IF_ERROR(Execute(ctx, kSqlRecoverResetSymlinks).status());
    // The dirty set itself stays until a sync point's syncfs and ClearDirty
    // (step 12.6b): the crashed run's backing changes may not be durable
    // yet, and the start's probe (Startup) reads the same rows.
    return absl::OkStatus();
  };
  // Durably with dead-open rows: a dead holder may write from now on, and
  // a power loss must not lose the marks that cover it (DeadOpenRow is
  // committed durably: dcfs_steps.tla's Recover, CommitAfter's DeadOpen).
  RETURN_IF_ERROR(
      ctx.db.Transaction(recover, dead_open ? sqlite3::Durability::kSync
                                            : sqlite3::Durability::kNormal));
  // Rows left: only a sync point's ClearDirty, which recomputes the flags,
  // takes them out.
  RETURN_IF_ERROR(ResumeDirtyFlags(ctx));
  return count;
}

absl::StatusOr<std::vector<InodeId>> RowsOfBackingNumber(Context &ctx,
                                                         uint64_t ino) {
  ASSIGN_OR_RETURN(Statement * find, Query(ctx, kSqlFindMatchingInodes, ino));
  std::vector<InodeId> rows;
  RETURN_IF_ERROR(find->ForEachRow([&](Statement &row) {
    rows.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return rows;
}

}  // namespace dcfs
