// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/invariant_checker.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/types/optional_ref.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/cache_mark.h"
#include "dcfs/context.h"
#include "dcfs/fixed_string.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sorted_keys.h"
#include "dcfs/testonly/fake_bookkeeping.h"
#include "dcfs/testonly/invariant_rules.h"
#include "sqlite3.h"

namespace dcfs {

uint64_t LookupsHeld(const Bookkeeping &fs, Ino id) {
  return fs.Lookups(id).value_or(0);
}

namespace {

// Whether an inode row's nlink, NULL when unknown, is a count of at least 1.
bool HasLinks(std::optional<int64_t> nlink) {
  return nlink.has_value() && *nlink > 0;
}

std::string NlinkText(std::optional<int64_t> nlink) {
  return nlink.has_value() ? absl::StrCat(*nlink) : "NULL";
}

// The prefix of every statement the checker runs (InvariantChecker::
// kSqlMarker, which the cost counter leaves out).
inline constexpr auto kCheckerSql = FixedString("/*invariant-checker*/ ");
// A dirty row's reason as dirty_counts_'s index: 0 a mutation's, 1 an
// access time's, 2 an unseen store's (schema.sql's CHECK allows no other);
// or 3, whatever its reason, one whose fsync failed.
inline constexpr auto kDirtyKind = FixedString(
    "CASE WHEN needs = 3 THEN 3 WHEN reason = 'mutation' THEN 0 "
    "WHEN reason = 'atime' THEN 1 ELSE 2 END");

// The ids that `for_all` passes to its argument, in ascending order: the
// bookkeeping's own walks follow its hash tables, which are not in order.
template <typename ForAll>
std::vector<InodeId> CollectSorted(ForAll for_all) {
  std::vector<InodeId> ids;
  for_all([&](InodeId id) { ids.push_back(id); });
  absl::c_sort(ids);
  return ids;
}

// The invariants' names, as a violation reports them (see the header).
constexpr std::string_view kNoTransactionAtBackingCall =
    "no-transaction-at-backing-call";
constexpr std::string_view kNoTransactionAtRequestEnd =
    "no-transaction-at-request-end";
constexpr std::string_view kTriState = "tri-state";
constexpr std::string_view kIdentity = "identity";
constexpr std::string_view kDirtySet = "dirty-set";
constexpr std::string_view kAnswerMarks = "answer-marks";
constexpr std::string_view kWritableOpen = "writable-open";
constexpr std::string_view kOpenCount = "open-count";
constexpr std::string_view kHeldUnknown = "held-unknown";
constexpr std::string_view kDeadConnUnknown = "dead-conn-unknown";
constexpr std::string_view kKnownCopyOnlyWhenHeld = "known-copy-only-when-held";
constexpr std::string_view kHeldRow = "held-row";
constexpr std::string_view kWrittenKind = "written-kind";
constexpr std::string_view kLookupCount = "lookup-count";
constexpr std::string_view kHeldFds = "held-fds";
constexpr std::string_view kRemovedRecord = "removed-record";
constexpr std::string_view kNoPhase1Refusal = "no-phase-1-refusal";

// The directories whose entries `request` changes: its parents.
std::vector<InodeId> ParentsOf(const ProtocolRequest &request) {
  auto ino = static_cast<InodeId>(request.ino);
  auto newparent = static_cast<InodeId>(request.newparent);
  switch (request.op) {
    case Op::kMknod:
    case Op::kMkdir:
    case Op::kSymlink:
    case Op::kCreate:
    case Op::kUnlink:
    case Op::kRmdir:
      return {ino};
    case Op::kRename:
      return ino == newparent ? std::vector<InodeId>{ino}
                              : std::vector<InodeId>{ino, newparent};
    case Op::kLink:
    case Op::kLinkTmpfile:
      return {newparent};
    case Op::kOther:
    case Op::kLookup:
    case Op::kGetattr:
    case Op::kSetattr:
    case Op::kReadlink:
    case Op::kOpen:
    case Op::kRead:
    case Op::kWrite:
    case Op::kFlush:
    case Op::kRelease:
    case Op::kFsync:
    case Op::kOpendir:
    case Op::kReaddir:
    case Op::kReaddirplus:
    case Op::kReleasedir:
    case Op::kFsyncdir:
    case Op::kStatfs:
    case Op::kSetxattr:
    case Op::kGetxattr:
    case Op::kListxattr:
    case Op::kRemovexattr:
    case Op::kAccess:
    case Op::kFallocate:
    case Op::kCopyFileRange:
    case Op::kLseek:
    case Op::kIoctl:
    case Op::kTmpfile:
    case Op::kForget:
    case Op::kBatchForget:
    case Op::kCount:
      break;
  }
  return {};
}

// Whether no-phase-1-refusal checks the phase 1 of an `op`.
bool ChecksPhase1(Op op) {
  return op == Op::kUnlink || op == Op::kRmdir || op == Op::kRename;
}

// A mutation's inodes, sorted, each once.
std::vector<InodeId> SortedIds(IdsFn ids) {
  std::vector<InodeId> out;
  ids([&](Ino id) { out.push_back(static_cast<InodeId>(id)); });
  std::ranges::sort(out);
  out.erase(std::ranges::unique(out).begin(), out.end());
  return out;
}

// "Some attribute column is NULL", for an inodes row. Not the birth time,
// whose columns are NULL when the backing reported none (schema v7); see
// kHalfBtime.
inline constexpr auto kAttrMissing = FixedString(
    "(mode IS NULL OR nlink IS NULL OR uid IS NULL OR gid IS NULL OR "
    "rdev IS NULL OR size IS NULL OR blocks IS NULL OR blksize IS NULL OR "
    "atime_s IS NULL OR atime_ns IS NULL OR mtime_s IS NULL OR "
    "mtime_ns IS NULL OR ctime_s IS NULL OR ctime_ns IS NULL)");

// "Exactly one of the birth-time columns is NULL", for an inodes row: an
// unknown birth time is both NULL, a known one both set.
inline constexpr auto kHalfBtime =
    FixedString("((btime_s IS NULL) != (btime_ns IS NULL))");

// A violation of `invariant`: its name, then what was found.
template <typename... Args>
absl::Status Violation(std::string_view invariant, const Args &...what) {
  return FailedPreconditionErrorBuilder()
         << absl::StrCat(invariant, ": ", what...);
}

// The subvolume row `rowid`, if it still exists: its dentry is refused or
// unknown, and its birth time both NULL or both set.
absl::Status CheckSubvolume(Context &ctx, int64_t rowid) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(
          kCheckerSql +
          FixedString("SELECT s.id, s.name, d.state, s.parent, "
                      "((s.btime_s IS NULL) != (s.btime_ns IS NULL)) "
                      "FROM subvolumes AS s "
                      "LEFT JOIN dentries AS d ON d.parent = s.parent AND "
                      "d.name = s.name WHERE s.rowid = ?")));
  RETURN_IF_ERROR(stmt->Bind(1, rowid));
  // The columns, in the order selected.
  enum Column : int { kId, kName, kState, kParent, kHalfBtimeSet };
  return stmt->ForEachRow([](sqlite3::Statement &row) -> absl::Status {
    std::optional<std::string> state =
        row.Column<std::optional<std::string>>(kState);
    auto nodeid = static_cast<uint64_t>(row.Column<int64_t>(kId));
    ASSIGN_OR_RETURN(bool half_btime, row.ColumnInRange<bool>(kHalfBtimeSet));
    if (half_btime) {
      return Violation(kTriState, "stub ", nodeid,
                       ": btime_s and btime_ns are not both NULL or both set");
    }
    if (state != "refused" && state != "unknown") {
      return Violation(kTriState, "stub ", nodeid, " of dentry \"",
                       EscapeBytes(row.Column<std::string>(kName)),
                       "\" of inode ", row.Column<int64_t>(kParent),
                       " whose dentry is ",
                       state.has_value() ? *state : "missing");
    }
    return absl::OkStatus();
  });
}

absl::StatusOr<bool> HasDirtyRow(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(kCheckerSql +
                      FixedString("SELECT 1 FROM dirty WHERE inode = ?")));
  RETURN_IF_ERROR(stmt->Bind(1, id));
  bool found = false;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &) {
    found = true;
    return absl::OkStatus();
  }));
  return found;
}

// Whether `id` has an inodes row.
absl::StatusOr<bool> HasInodeRow(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(kCheckerSql +
                      FixedString("SELECT 1 FROM inodes WHERE id = ?")));
  RETURN_IF_ERROR(stmt->Bind(1, id));
  absl::Cleanup reset_when_done = [stmt] { stmt->Reset().IgnoreError(); };
  return stmt->Step();
}

// Whether `id`'s held_inodes row is there and a written hold.
absl::StatusOr<bool> HasWrittenHold(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   ctx.db.Prepared(kCheckerSql +
                                   FixedString("SELECT 1 FROM held_inodes "
                                               "WHERE inode = ? AND written")));
  RETURN_IF_ERROR(stmt->Bind(1, id));
  absl::Cleanup reset_when_done = [stmt] { stmt->Reset().IgnoreError(); };
  return stmt->Step();
}

// Whether `id`'s held_inodes row is a written hold of a removed record:
// the one a resolve's reinstatement wrote with the row, before the settle
// puts the object in written_.
absl::StatusOr<bool> IsReinstatedWrittenHold(Context &ctx,
                                             const Bookkeeping *fs,
                                             InodeId id) {
  if (fs == nullptr || !fs->IsRemoved(id)) return false;
  return HasWrittenHold(ctx, id);
}

// held-row for a held_inodes row of `id`, which no open of this run holds:
// it stands for a written hold (Context::written: to the kernel's last
// FORGET, row F3014), or for the written hold a reinstatement wrote with
// the row of an inode still a removed record, until the settle puts it in
// written_ (written-kind's one excess): a written hold only, as
// ReinstateInode writes no other kind and an open's HoldInode keeps a
// row's kind. `allowed` says whether it passed by that allowance, which
// ends with the record's settle or its removal, in no set the checker
// compares (InvariantChecker::allowed_).
absl::Status CheckUnheldRow(Context &ctx, const Bookkeeping *fs, InodeId id,
                            bool *allowed) {
  if (ctx.written != nullptr && ctx.written->Contains(id)) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(bool reinstated, IsReinstatedWrittenHold(ctx, fs, id));
  if (reinstated) {
    if (allowed != nullptr) *allowed = true;
    return absl::OkStatus();
  }
  return Violation(kHeldRow, "held_inodes row of inode ", id,
                   ", which no open of this run holds");
}

// Every held_inodes row's inode and whether it is a written hold, in
// inode order.
absl::StatusOr<std::vector<std::pair<InodeId, bool>>> ReadHeldRows(
    Context &ctx) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(kCheckerSql + FixedString("SELECT inode, written FROM "
                                                "held_inodes ORDER BY inode")));
  std::vector<std::pair<InodeId, bool>> rows;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    rows.emplace_back(row.Column<int64_t>(0), row.Column<int64_t>(1) != 0);
    return absl::OkStatus();
  }));
  return rows;
}

// Whether `id` may be held with no row that says so, and with attributes that
// its own row says are known: its open for reading could not be recorded, and
// either no read moves an access time, or the cache's mark is gone, durably, so
// that the next start knows (FileHolds::HoldForReading;
// formal/full_cache.tla, UnrecordedHasNoMark).
bool HeldWithoutItsRow(const Context &ctx, InodeId id) {
  return ctx.unmarked_holds != nullptr && ctx.unmarked_holds->contains(id) &&
         (ReadsMoveNoAtime(ctx) || (ctx.mark != nullptr && ctx.mark->IsGone()));
}

// Whether `id` has a mutation's dirty row.
absl::StatusOr<bool> HasMutationRow(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(kCheckerSql +
                      FixedString("SELECT 1 FROM dirty "
                                  "WHERE inode = ? AND reason = 'mutation'")));
  RETURN_IF_ERROR(stmt->Bind(1, id));
  bool found = false;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &) {
    found = true;
    return absl::OkStatus();
  }));
  return found;
}

// dirty-set (step 23.11): a row a fill inserted under a directory with a
// mutation's mark was born dirty.
absl::Status FillBornDirty(Context &ctx, InodeId dir, InodeId child) {
  ASSIGN_OR_RETURN(bool dir_marked, HasMutationRow(ctx, dir));
  if (!dir_marked) return absl::OkStatus();
  ASSIGN_OR_RETURN(bool child_marked, HasMutationRow(ctx, child));
  if (!child_marked) {
    return Violation(kDirtySet, "inode ", child,
                     " was inserted by a fill of directory ", dir,
                     ", which has a mutation's dirty row, but has none");
  }
  return absl::OkStatus();
}

// No transaction open, and no statement part way through its rows (a read
// cursor holds a read transaction: a snapshot of the database).
absl::Status NoTransaction(Context &ctx, std::string_view invariant) {
  if (ctx.db.InTransaction()) {
    return Violation(invariant, "a transaction is open");
  }
  ::sqlite3 *db = ctx.db.Get();
  for (sqlite3_stmt *stmt = sqlite3_next_stmt(db, nullptr); stmt != nullptr;
       stmt = sqlite3_next_stmt(db, stmt)) {
    if (sqlite3_stmt_busy(stmt) != 0) {
      return Violation(invariant, "a statement is part way through its rows: ",
                       sqlite3_sql(stmt));
    }
  }
  return absl::OkStatus();
}

// dirty-set: every inode with a mutation in flight that had a phase 1 has its
// dirty row.
absl::Status InFlightAreDirty(Context &ctx) {
  const FillGuards &fills = ctx.fills;
  for (InodeId id : SortedKeys(fills.inflight)) {
    auto only = fills.guards_only.find(id);
    if (only != fills.guards_only.end() &&
        only->second == fills.inflight.at(id)) {
      continue;
    }
    ASSIGN_OR_RETURN(bool dirty, HasDirtyRow(ctx, id));
    if (!dirty) {
      return Violation(kDirtySet, "inode ", id,
                       " has a mutation in flight but no dirty row");
    }
  }
  return absl::OkStatus();
}

// answer-marks: no mark outlives the request that made it.
absl::Status NoneMarked(const Context &ctx) {
  if (ctx.answers.all_inflight != 0) {
    return Violation(kAnswerMarks, "all files are marked between requests");
  }
  if (ctx.answers.inflight.empty()) return absl::OkStatus();
  return Violation(kAnswerMarks, "inode ",
                   SortedKeys(ctx.answers.inflight).front(),
                   " is marked for the answers between requests");
}

}  // namespace

std::string_view OpName(Op op) {
  switch (op) {
    case Op::kOther:
      return "OTHER";
    case Op::kLookup:
      return "LOOKUP";
    case Op::kGetattr:
      return "GETATTR";
    case Op::kSetattr:
      return "SETATTR";
    case Op::kReadlink:
      return "READLINK";
    case Op::kMknod:
      return "MKNOD";
    case Op::kMkdir:
      return "MKDIR";
    case Op::kUnlink:
      return "UNLINK";
    case Op::kRmdir:
      return "RMDIR";
    case Op::kSymlink:
      return "SYMLINK";
    case Op::kRename:
      return "RENAME";
    case Op::kLink:
      return "LINK";
    case Op::kOpen:
      return "OPEN";
    case Op::kRead:
      return "READ";
    case Op::kWrite:
      return "WRITE";
    case Op::kFlush:
      return "FLUSH";
    case Op::kRelease:
      return "RELEASE";
    case Op::kFsync:
      return "FSYNC";
    case Op::kOpendir:
      return "OPENDIR";
    case Op::kReaddir:
      return "READDIR";
    case Op::kReaddirplus:
      return "READDIRPLUS";
    case Op::kReleasedir:
      return "RELEASEDIR";
    case Op::kFsyncdir:
      return "FSYNCDIR";
    case Op::kStatfs:
      return "STATFS";
    case Op::kSetxattr:
      return "SETXATTR";
    case Op::kGetxattr:
      return "GETXATTR";
    case Op::kListxattr:
      return "LISTXATTR";
    case Op::kRemovexattr:
      return "REMOVEXATTR";
    case Op::kAccess:
      return "ACCESS";
    case Op::kCreate:
      return "CREATE";
    case Op::kFallocate:
      return "FALLOCATE";
    case Op::kCopyFileRange:
      return "COPY_FILE_RANGE";
    case Op::kLseek:
      return "LSEEK";
    case Op::kIoctl:
      return "IOCTL";
    case Op::kTmpfile:
      return "TMPFILE";
    case Op::kLinkTmpfile:
      return "LINK";
    case Op::kForget:
      return "FORGET";
    case Op::kBatchForget:
      return "BATCH_FORGET";
    case Op::kCount:
      break;
  }
  return "?";
}

InvariantChecker::InvariantChecker(
    absl::optional_ref<const FileDescriptor> console_fd)
    : console_fd_(console_fd) {}

InvariantChecker::~InvariantChecker() {
  if (db_ != nullptr) sqlite3_update_hook(db_, nullptr, nullptr);
}

void InvariantChecker::Attach(Context &ctx) {
  ::sqlite3 *db = ctx.db.Get();
  if (db == db_ || db == nullptr) return;
  // Another connection has its own table, and its own TEMP triggers.
  dirty_rows_known_ = false;
  held_rows_known_ = false;
  no_truncate_ = false;
  if (db_ != nullptr) sqlite3_update_hook(db_, nullptr, nullptr);
  db_ = db;
  sqlite3_update_hook(db_, &InvariantChecker::OnUpdate, this);
}

void InvariantChecker::OnUpdate(void *self, int /*op*/, const char *db,
                                const char *table, sqlite3_int64 rowid) {
  auto *checker = static_cast<InvariantChecker *>(self);
  if (std::string_view(db) != "main") return;
  const std::string_view name(table);
  if (name == "inodes") {
    checker->inodes_.insert(rowid);
  } else if (name == "dentries") {
    checker->dentries_.insert(rowid);
  } else if (name == "subvolumes") {
    checker->subvolumes_.insert(rowid);
  } else if (name == "dirty") {
    checker->dirty_.insert(rowid);
  } else if (name == "xattrs") {
    checker->xattrs_.insert(rowid);
  } else if (name == "directories") {
    checker->directories_.insert(rowid);
  } else if (name == "symlinks") {
    checker->symlinks_.insert(rowid);
  } else if (name == "held_inodes") {
    // Its rowid is its inode (INTEGER PRIMARY KEY).
    checker->held_.insert(rowid);
  }
}

// A mutation's row (`kind` 0) of a file the kernel may store to with no
// request says that a write may have grown it (schema.sql's dirty.needs;
// formal/writeback.tla, UnseenHasBit).
absl::Status InvariantChecker::CheckDirtyNeeds(const Context &ctx,
                                               int64_t inode, size_t kind,
                                               int64_t needs) {
  if (kind != 0 || needs >= static_cast<int64_t>(DirtyNeeds::kWritten)) {
    return absl::OkStatus();
  }
  if (!OpenForWrite(ctx, inode) && !MayBePunched(ctx, inode) &&
      !ctx.dead_held.contains(inode)) {
    return absl::OkStatus();
  }
  return Violation(kDirtySet, "inode ", inode,
                   " may grow with no request, but its dirty row says it "
                   "needs no more than ",
                   needs);
}

void InvariantChecker::NoteDirtyRow(int64_t inode, size_t kind) {
  dirty_rows_[inode] = kind;
  ++dirty_counts_[kind];
}

void InvariantChecker::ForgetDirtyRow(int64_t inode) {
  auto row = dirty_rows_.find(inode);
  if (row == dirty_rows_.end()) return;
  --dirty_counts_[row->second];
  dirty_rows_.erase(row);
}

absl::Status InvariantChecker::ReadDirtyRows(Context &ctx) {
  // Known again only once every row is read: a read that fails part way
  // leaves the view short, and the next request's end reads it again.
  dirty_rows_known_ = false;
  dirty_rows_.clear();
  dirty_counts_ = {};
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(kCheckerSql + FixedString("SELECT inode, ") + kDirtyKind +
                      FixedString(", needs FROM dirty")));
  absl::Cleanup reset_when_done = [stmt] { stmt->Reset().IgnoreError(); };
  while (true) {
    ASSIGN_OR_RETURN(bool has_row, stmt->Step());
    if (!has_row) break;
    NoteDirtyRow(stmt->Column<int64_t>(0),
                 static_cast<size_t>(stmt->Column<int64_t>(1)));
    RETURN_IF_ERROR(
        CheckDirtyNeeds(ctx, stmt->Column<int64_t>(0),
                        static_cast<size_t>(stmt->Column<int64_t>(1)),
                        stmt->Column<int64_t>(2)));
  }
  dirty_rows_known_ = true;
  return absl::OkStatus();
}

absl::Status InvariantChecker::SeeDirtyChanges(
    Context &ctx, const absl::flat_hash_set<int64_t> &changed) {
  if (!dirty_rows_known_) return ReadDirtyRows(ctx);
  // Known again only once every changed row is read again (the rowids are
  // out of dirty_ already): a failure part way forces a full read.
  dirty_rows_known_ = false;
  for (int64_t inode : SortedKeys(changed)) {
    ForgetDirtyRow(inode);
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        ctx.db.Prepared(kCheckerSql + FixedString("SELECT ") + kDirtyKind +
                        FixedString(", needs FROM dirty WHERE rowid = ?")));
    absl::Cleanup reset_when_done = [stmt] { stmt->Reset().IgnoreError(); };
    RETURN_IF_ERROR(stmt->Bind(1, inode));
    ASSIGN_OR_RETURN(bool has_row, stmt->Step());
    if (has_row) {
      NoteDirtyRow(inode, static_cast<size_t>(stmt->Column<int64_t>(0)));
      RETURN_IF_ERROR(CheckDirtyNeeds(
          ctx, inode, static_cast<size_t>(stmt->Column<int64_t>(0)),
          stmt->Column<int64_t>(1)));
    }
  }
  dirty_rows_known_ = true;
  return absl::OkStatus();
}

absl::Status InvariantChecker::SeeHeldChanges(
    Context &ctx, const absl::flat_hash_set<int64_t> &changed, bool *read_all) {
  *read_all = !held_rows_known_;
  if (!held_rows_known_) {
    // Known again only once every row is read, as ReadDirtyRows.
    held_rows_.clear();
    ASSIGN_OR_RETURN(auto rows, ReadHeldRows(ctx));
    for (const auto &[inode, written] : rows) held_rows_[inode] = written;
    held_rows_known_ = true;
    return absl::OkStatus();
  }
  // Read again by inode, whatever the hook saw done (a change that was
  // rolled back, with its savepoint, is named too: the row is then what it
  // was). Not known until every changed row is: a failure part way forces
  // a full read.
  held_rows_known_ = false;
  for (int64_t inode : SortedKeys(changed)) {
    held_rows_.erase(inode);
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        ctx.db.Prepared(kCheckerSql +
                        FixedString("SELECT written FROM held_inodes "
                                    "WHERE inode = ?")));
    absl::Cleanup reset_when_done = [stmt] { stmt->Reset().IgnoreError(); };
    RETURN_IF_ERROR(stmt->Bind(1, inode));
    ASSIGN_OR_RETURN(bool has_row, stmt->Step());
    if (has_row) held_rows_[inode] = stmt->Column<int64_t>(0) != 0;
  }
  held_rows_known_ = true;
  return absl::OkStatus();
}

// dirty-set: Context::dirty.any false means the table has no mutation's row
// but failed ones and those of the files that are kept (cache::IsKept; row
// F3020), and Context::dirty.atime false that it has no access time's row. (An
// unseen store's row has no flag: it drives nothing.)
absl::Status InvariantChecker::DirtyFlagsHold(const Context &ctx) const {
  bool drives = false;
  if (ctx.dirty.some_left_out) return absl::OkStatus();
  if (!ctx.dirty.any) {
    for (int64_t id : SortedKeys(dirty_rows_)) {
      drives = drives || (dirty_rows_.at(id) == 0 && !IsKept(ctx, id));
    }
  }
  if (drives) {
    return Violation(kDirtySet, "Context::dirty.",
                     "any is false but the dirty table has rows");
  }
  if (!ctx.dirty.atime && dirty_counts_[1] > 0) {
    return Violation(kDirtySet, "Context::dirty.",
                     "atime is false but the dirty table has atime-only rows");
  }
  return absl::OkStatus();
}

std::string InvariantChecker::Where() const {
  if (frames_.empty()) return "outside any request";
  std::string where;
  for (const auto &frame : std::views::reverse(frames_)) {
    absl::StrAppend(&where, where.empty() ? "in " : ", inside ");
    if (!frame.label.empty()) {
      absl::StrAppend(&where, frame.label);
    } else {
      absl::StrAppend(&where, "request ", OpName(frame.op), " nodeid ",
                      frame.nodeid);
    }
  }
  return where;
}

void InvariantChecker::Fail(const absl::Status &violation) {
  // A check that could not run because the cache database's storage failed
  // (a read its filesystem refused, as an ext4 shut down by an error does)
  // found nothing either way; the daemon's own requests answer that failure
  // with EIO. A violation here would end a run that the shipped build goes
  // on serving. Any other check that could not run is still a violation.
  if (sqlite3::IsStorageFailure(violation)) {
    LOG(WARNING) << "invariant-checker: a check could not run, the cache "
                    "database's storage failed: "
                 << violation << " (" << Where() << ")";
    return;
  }
  // ToString, not the stringification: that one adds the source location
  // trace on lines of its own, and this is one line, which the run's verdict
  // reads (@bedrock//test/qemu:run_qemu).
  const std::string what =
      absl::StrCat(violation.code() == absl::StatusCode::kFailedPrecondition
                       ? ""
                       : "invariant-checker: a check could not run: ",
                   violation.ToString(), " (", Where(), ")");
  if (console_fd_.has_value()) {
    const std::string line =
        // A newline first: the console may be part way through a line.
        absl::StrCat("\nDCFS-INVARIANT-VIOLATION ", what, "\n");
    // Best effort: the abort below says it all again on stderr.
    (void)BackingWrite(*console_fd_, line.data(), line.size());
  }
  if (recording_) {
    violations_.push_back(what);
    return;
  }
  LOG(FATAL) << "invariant violated: " << what;
}

void InvariantChecker::BackingCall(Context &ctx, std::string_view what,
                                   absl::SourceLocation site) {
  Attach(ctx);
  absl::Status status = CheckBackingCall(ctx);
  if (!status.ok()) {
    Fail(absl::StatusBuilder(status) << "at " << what);
  }
  if (on_backing_call_) on_backing_call_(site);
}

const Bookkeeping &InvariantChecker::Seen(
    const Bookkeeping &real, std::optional<FakeBookkeeping> &storage) {
  if (!tamper_) return real;
  storage.emplace(FakeBookkeeping::CopyOf(real));
  tamper_(*storage);
  return *storage;
}

void InvariantChecker::CheckRequestBegin(Context &ctx,
                                         const Bookkeeping & /*fs*/,
                                         const ProtocolRequest &request) {
  Attach(ctx);
  Frame frame{.op = request.op, .nodeid = static_cast<uint64_t>(request.ino)};
  if (request.ino != 0) frame.ids.push_back(request.ino);
  if (request.newparent != 0) frame.ids.push_back(request.newparent);
  frame.parents = ParentsOf(request);
  if (ChecksPhase1(request.op)) {
    for (InodeId dir : frame.parents) {
      frame.resolved.emplace_back(dir, entries_[dir].clock);
    }
  }
  frames_.push_back(std::move(frame));
}

void InvariantChecker::CheckRequestEnd(Context &ctx, const Bookkeeping &fs,
                                       const ProtocolRequest & /*request*/) {
  Attach(ctx);
  std::optional<FakeBookkeeping> tampered;
  FailIfNotOk(CheckChanged(ctx, &Seen(fs, tampered), frames_.back().ids));
  frames_.pop_back();
}

void InvariantChecker::CheckForgetting(Context &ctx, const Bookkeeping &fs,
                                       uint64_t ino, uint64_t nlookup) {
  Attach(ctx);
  const InodeId id = static_cast<InodeId>(ino);
  // What this request forgets of `id` so far (a BATCH_FORGET could name it
  // twice), before DirCacheFS counts any of it down.
  uint64_t forgotten = nlookup;
  if (!frames_.empty()) {
    frames_.back().ids.push_back(id);
    forgotten = frames_.back().forgotten[id] += nlookup;
  }
  // lookup-count: the count never goes below 0. DirCacheFS logs such a
  // FORGET and drops the count (DropLookups); here it is a violation: some
  // reply that handed out the nodeid was not counted.
  std::optional<FakeBookkeeping> tampered;
  const uint64_t counted = LookupsHeld(Seen(fs, tampered), id);
  if (counted < forgotten) {
    Fail(Violation(kLookupCount, "FORGET of ", forgotten, " lookups of nodeid ",
                   ino, ", but ", counted, " counted"));
  }
}

void InvariantChecker::ChildRowRecorded(Context &ctx, Ino dir, Ino child,
                                        bool /*filled*/, bool created) {
  if (!created) return;
  Attach(ctx);
  absl::Status status = FillBornDirty(ctx, dir, child);
  if (!status.ok()) Fail(status);
}

std::vector<InodeId> InvariantChecker::EntriesDirs(
    std::span<const InodeId> ids) const {
  if (frames_.empty()) return {ids.begin(), ids.end()};
  std::vector<InodeId> dirs;
  for (InodeId dir : frames_.back().parents) {
    if (std::ranges::binary_search(ids, dir)) dirs.push_back(dir);
  }
  return dirs;
}

absl::Status InvariantChecker::CheckPhase1(const Frame &frame) const {
  for (const auto &[dir, clock] : frame.resolved) {
    auto it = entries_.find(dir);
    if (it == entries_.end()) continue;
    const Entries &now = it->second;
    if (now.in_flight != 0) {
      return Violation(kNoPhase1Refusal, "the entries of directory ", dir,
                       " are changing (", now.in_flight,
                       " in flight) at the phase 1");
    }
    if (now.clock != clock) {
      return Violation(kNoPhase1Refusal, "the entries of directory ", dir,
                       " changed between the request's start and its phase 1 (",
                       now.clock - clock, " changes began or ended)");
    }
  }
  return absl::OkStatus();
}

void InvariantChecker::MutationBegun(Context &ctx, IdsFn ids, bool /*synced*/) {
  Attach(ctx);
  std::vector<InodeId> sorted = SortedIds(ids);
  std::vector<InodeId> dirs = EntriesDirs(sorted);
  if (!frames_.empty()) {
    Frame &frame = frames_.back();
    if (!frame.resolved.empty()) {
      FailIfNotOk(CheckPhase1(frame));
      frame.resolved.clear();
    }
    frame.parents.clear();
  }
  for (InodeId dir : dirs) {
    Entries &entries = entries_[dir];
    ++entries.clock;
    ++entries.in_flight;
  }
  in_flight_.push_back(
      InFlight{.ids = std::move(sorted), .dirs = std::move(dirs)});
}

void InvariantChecker::MutationEnded(Context &ctx, IdsFn ids) {
  Attach(ctx);
  std::vector<InodeId> sorted = SortedIds(ids);
  // The latest begun of those with these inodes: mutations nest as the
  // requests they begin in do. None is a crashed run's (CheckRunStarting).
  auto it = std::ranges::find(std::views::reverse(in_flight_), sorted,
                              &InFlight::ids);
  if (it == std::views::reverse(in_flight_).end()) return;
  for (InodeId dir : it->dirs) {
    Entries &entries = entries_[dir];
    ++entries.clock;
    --entries.in_flight;
  }
  in_flight_.erase(std::next(it).base());
}

void InvariantChecker::CheckRunStarting(Context &ctx) {
  Attach(ctx);
  // A run starts with no open file: main.cc makes the DirCacheFS after
  // Startup. The harness calls StartRun under a live DirCacheFS to stand
  // for a crash, whose opens are the crashed run's, not this one's: they
  // are left out until they are released.
  stale_opens_.clear();
  // Nor any mutation: the crashed run's never end in this one.
  entries_.clear();
  in_flight_.clear();
  if (ctx.open_for_write != nullptr) {
    for (InodeId id : *ctx.open_for_write) stale_opens_.insert(id);
  }
  if (ctx.open_files != nullptr) {
    for (InodeId id : *ctx.open_files) stale_opens_.insert(id);
  }
  // Likewise the crashed run's written files: the start's late close ended
  // their written holds (they are this run's no more), until they leave
  // written_. Only a harness that starts a run under a DirCacheFS still
  // alive has any (the DirCacheFS tests' StartRun calls, e.g.
  // OpenOlderThanTheRunIsLeftOutUntilReleased): a real start's DirCacheFS
  // is a new one, whose written_ is empty.
  stale_written_.clear();
  if (ctx.written != nullptr) {
    ctx.written->ForEach([&](int64_t id, bool) { stale_written_.insert(id); });
  }
}

void InvariantChecker::CheckRunStarted(Context &ctx) {
  Attach(ctx);
  frames_.push_back(Frame{.label = "Startup"});
  FailIfNotOk(CheckAll(ctx, nullptr));
  frames_.pop_back();
}

bool InvariantChecker::OpenForWrite(const Context &ctx, InodeId id) const {
  return ctx.open_for_write != nullptr && ctx.open_for_write->contains(id) &&
         !stale_opens_.contains(id);
}

bool InvariantChecker::Held(const Context &ctx, InodeId id) const {
  return ctx.open_files != nullptr && ctx.open_files->contains(id) &&
         !stale_opens_.contains(id);
}

void InvariantChecker::ForgetReleasedStaleOpens(const Context &ctx) {
  absl::erase_if(stale_opens_, [&](InodeId id) {
    return (ctx.open_for_write == nullptr ||
            !ctx.open_for_write->contains(id)) &&
           (ctx.open_files == nullptr || !ctx.open_files->contains(id));
  });
}

void InvariantChecker::CheckDestroying(Context &ctx, const Bookkeeping &fs) {
  Attach(ctx);
  frames_.push_back(Frame{.label = "DESTROY"});
  std::optional<FakeBookkeeping> tampered;
  // The whole bookkeeping, counted again: after Destroy it is empty.
  FailIfNotOk(CheckBookkeeping(ctx, Seen(fs, tampered), nullptr,
                               /*destroyed=*/false));
  frames_.pop_back();
}

void InvariantChecker::CheckDestroyed(Context &ctx, const Bookkeeping &fs) {
  Attach(ctx);
  frames_.push_back(Frame{.label = "DESTROY"});
  std::optional<FakeBookkeeping> tampered;
  FailIfNotOk(CheckEverything(ctx, &Seen(fs, tampered), /*destroyed=*/true));
  frames_.pop_back();
}

absl::Status InvariantChecker::SeeEveryDirtyDelete(Context &ctx) {
  if (no_truncate_) return absl::OkStatus();
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(kCheckerSql +
                      FixedString("SELECT 1 FROM sqlite_master "
                                  "WHERE type = 'table' AND name = 'dirty'")));
  bool exists = false;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &) {
    exists = true;
    return absl::OkStatus();
  }));
  if (!exists) return absl::OkStatus();  // Before Migrate.
  RETURN_IF_ERROR(ctx.db.Exec(
      kCheckerSql +
      FixedString(
          "CREATE TEMP TRIGGER IF NOT EXISTS dcfs_invariant_checks_no_truncate "
          "AFTER DELETE ON main.dirty BEGIN SELECT 1; END")));
  // The same for held_inodes, whose rows the held-row checks keep in step
  // from the hook (SeeHeldChanges): a DELETE with no WHERE would hide its
  // rows from it.
  RETURN_IF_ERROR(ctx.db.Exec(
      kCheckerSql +
      FixedString("CREATE TEMP TRIGGER IF NOT EXISTS "
                  "dcfs_invariant_checks_no_truncate_held "
                  "AFTER DELETE ON main.held_inodes BEGIN SELECT 1; END")));
  no_truncate_ = true;
  return absl::OkStatus();
}

absl::Status InvariantChecker::CheckBackingCall(Context &ctx) {
  RETURN_IF_ERROR(NoTransaction(ctx, kNoTransactionAtBackingCall));
  RETURN_IF_ERROR(SeeEveryDirtyDelete(ctx));
  return InFlightAreDirty(ctx);
}

absl::Status InvariantChecker::CheckChanged(Context &ctx, const Bookkeeping *fs,
                                            std::span<const InodeId> ids) {
  RETURN_IF_ERROR(NoTransaction(ctx, kNoTransactionAtRequestEnd));
  RETURN_IF_ERROR(SeeEveryDirtyDelete(ctx));
  // Taken (and forgotten) first: the checker's own queries only read, but
  // a violation must not leave rows behind for the next check either.
  absl::flat_hash_set<int64_t> inodes = std::exchange(inodes_, {});
  absl::flat_hash_set<int64_t> dentries = std::exchange(dentries_, {});
  absl::flat_hash_set<int64_t> subvolumes = std::exchange(subvolumes_, {});
  absl::flat_hash_set<int64_t> dirty = std::exchange(dirty_, {});
  absl::flat_hash_set<int64_t> xattrs = std::exchange(xattrs_, {});
  absl::flat_hash_set<int64_t> directories = std::exchange(directories_, {});
  absl::flat_hash_set<int64_t> symlinks = std::exchange(symlinks_, {});
  absl::flat_hash_set<int64_t> held = std::exchange(held_, {});
  // A check that ends early, with a violation or an injected error, has not
  // looked at every changed hold: the next one looks at all of them.
  absl::Cleanup look_at_all = [this] { held_rows_known_ = false; };
  RETURN_IF_ERROR(SeeDirtyChanges(ctx, dirty));

  ForgetReleasedStaleOpens(ctx);
  RETURN_IF_ERROR(InFlightAreDirty(ctx));
  // (A request that a test makes during another one's may find that one's.)
  if (frames_.size() <= 1) RETURN_IF_ERROR(NoneMarked(ctx));
  RETURN_IF_ERROR(DirtyFlagsHold(ctx));
  RETURN_IF_ERROR(CheckHoldsChanged(ctx, fs, held, inodes, dirty));
  std::move(look_at_all).Cancel();

  // The inodes to look at: those the request named, and every inode whose
  // rows (its own, a dentry in it or naming it, its xattrs, directory,
  // symlink, dirty or held_inodes rows) it changed.
  absl::flat_hash_set<InodeId> interest;
  for (InodeId id : ids) interest.insert(id);
  for (const auto *rows : {&inodes, &dirty, &directories, &symlinks, &held}) {
    for (int64_t id : *rows) interest.insert(id);
  }
  for (int64_t rowid : SortedKeys(dentries)) {
    RETURN_IF_ERROR(CheckDentry(ctx, rowid, interest));
  }
  for (int64_t rowid : SortedKeys(subvolumes)) {
    RETURN_IF_ERROR(CheckSubvolume(ctx, rowid));
  }
  for (int64_t rowid : SortedKeys(xattrs)) {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        ctx.db.Prepared(kCheckerSql + FixedString("SELECT inode FROM xattrs "
                                                  "WHERE rowid = ?")));
    RETURN_IF_ERROR(stmt->Bind(1, rowid));
    RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
      interest.insert(row.Column<int64_t>(0));
      return absl::OkStatus();
    }));
  }
  for (InodeId id : SortedKeys(interest)) {
    RETURN_IF_ERROR(CheckInode(ctx, fs, id, inodes.contains(id)));
  }
  if (fs != nullptr) {
    RETURN_IF_ERROR(CheckBookkeeping(ctx, *fs, &interest, /*destroyed=*/false));
  }
  return absl::OkStatus();
}

absl::Status InvariantChecker::HeldRowsAreTheTable(
    std::span<const std::pair<InodeId, bool>> rows) const {
  absl::btree_map<InodeId, bool> table(rows.begin(), rows.end());
  // The smallest inode in one and not as it is in the other.
  std::optional<InodeId> differs;
  for (const auto &[id, written] : table) {
    auto kept = held_rows_.find(id);
    if (kept == held_rows_.end() || kept->second != written) {
      differs = id;
      break;
    }
  }
  for (const auto &[id, written] : held_rows_) {
    if (differs.has_value() && *differs < id) break;
    auto row = table.find(id);
    if (row == table.end() || row->second != written) {
      differs = id;
      break;
    }
  }
  if (!differs.has_value()) return absl::OkStatus();
  return Violation(kHeldRow, "the checker's copy of the held_inodes rows, ",
                   "kept from the update hook, differs from the table at ",
                   "inode ", *differs);
}

absl::Status InvariantChecker::CheckHoldsChanged(
    Context &ctx, const Bookkeeping *fs,
    const absl::flat_hash_set<int64_t> &held,
    const absl::flat_hash_set<int64_t> &inodes,
    const absl::flat_hash_set<int64_t> &dirty) {
  bool read_all = false;
  RETURN_IF_ERROR(SeeHeldChanges(ctx, held, &read_all));
  for (int64_t id : SortedKeys(held)) RETURN_IF_ERROR(CheckHeldRow(ctx, id));
  // held-row and written-kind, for the inodes that may have changed since
  // the last check, from the hook's rows and the sets' differences, not
  // from the request's own handlers, so that what comes with no request (a
  // sync point, the clock) is seen at the next request's end: the held
  // rows named, the inodes whose own row came or went, the holds, writers,
  // unopened holds, dead_held and written_ entries that came or went, a
  // dead_held inode whose dirty row changed (its dheld clause asks for a
  // mutation's), and those that passed by an allowance, which ends with
  // what no set shows.
  absl::btree_set<InodeId> touched = std::move(allowed_);
  allowed_.clear();
  HoldsChanged(ctx, fs, &touched);
  for (int64_t id : SortedKeys(held)) touched.insert(id);
  for (int64_t id : SortedKeys(inodes)) touched.insert(id);
  for (int64_t id : SortedKeys(dirty)) {
    if (absl::c_binary_search(last_dead_held_, id)) touched.insert(id);
  }
  if (read_all) {
    // The first look at the table (or after a failed one): every row.
    for (const auto &[id, written] : held_rows_) touched.insert(id);
    touched.insert(last_holds_.begin(), last_holds_.end());
    touched.insert(last_dead_held_.begin(), last_dead_held_.end());
    touched.insert(last_written_.begin(), last_written_.end());
  }
  return CheckHoldsOf(ctx, fs, touched);
}

absl::Status InvariantChecker::CheckAll(Context &ctx, const Bookkeeping *fs) {
  return CheckEverything(ctx, fs, /*destroyed=*/false);
}

absl::Status InvariantChecker::CheckEverything(Context &ctx,
                                               const Bookkeeping *fs,
                                               bool destroyed) {
  RETURN_IF_ERROR(NoTransaction(ctx, kNoTransactionAtRequestEnd));
  RETURN_IF_ERROR(SeeEveryDirtyDelete(ctx));
  // The held rows the hook named since the last check, folded in before
  // the table is read again to compare with them.
  absl::flat_hash_set<int64_t> held_named = std::exchange(held_, {});
  inodes_.clear();
  dentries_.clear();
  subvolumes_.clear();
  dirty_.clear();
  xattrs_.clear();
  directories_.clear();
  symlinks_.clear();
  ForgetReleasedStaleOpens(ctx);
  RETURN_IF_ERROR(InFlightAreDirty(ctx));
  // (A request that a test makes during another one's may find that one's.)
  if (frames_.size() <= 1) RETURN_IF_ERROR(NoneMarked(ctx));
  RETURN_IF_ERROR(ReadDirtyRows(ctx));
  RETURN_IF_ERROR(DirtyFlagsHold(ctx));
  // Every held_inodes row, in inode order, and the holds.
  {
    bool known = held_rows_known_;
    bool read_all = false;
    RETURN_IF_ERROR(SeeHeldChanges(ctx, held_named, &read_all));
    ASSIGN_OR_RETURN(auto rows, ReadHeldRows(ctx));
    // The full pass is the check of the incremental one: what the hook
    // kept (held_rows_) is the table.
    if (known) RETURN_IF_ERROR(HeldRowsAreTheTable(rows));
    held_rows_.clear();
    std::vector<InodeId> held;
    held.reserve(rows.size());
    for (const auto &[id, written] : rows) {
      held_rows_[id] = written;
      held.push_back(id);
    }
    held_rows_known_ = true;
    allowed_.clear();
    for (InodeId id : held) RETURN_IF_ERROR(CheckHeldRow(ctx, id));
    RETURN_IF_ERROR(CheckHolds(ctx, fs, held, destroyed));
  }

  // Every inode row's own columns.
  {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        ctx.db.Prepared(
            kCheckerSql +
            FixedString("SELECT id, attrs_valid, fuse_gen, nlink, ") +
            kAttrMissing + FixedString(", ") + kHalfBtime +
            FixedString(", COALESCE(mode & 0xf000, 0) = 0x8000 FROM inodes")));
    absl::Status found;
    RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
      if (found.ok()) found = CheckInodeRow(ctx, fs, row);
      return absl::OkStatus();
    }));
    RETURN_IF_ERROR(found);
  }
  // Every dentry that is refused without a subvolume row, or present or
  // absent with one; every subvolume row whose dentry is not refused or
  // unknown.
  {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     ctx.db.Prepared(kCheckerSql + kSqlStubRuleViolations));
    std::vector<int64_t> rowids;
    std::vector<int64_t> stub_rowids;
    RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
      (row.Column<std::string>(0) == "dentries" ? rowids : stub_rowids)
          .push_back(row.Column<int64_t>(1));
      return absl::OkStatus();
    }));
    absl::flat_hash_set<InodeId> unused;
    for (int64_t rowid : rowids) {
      RETURN_IF_ERROR(CheckDentry(ctx, rowid, unused));
    }
    for (int64_t rowid : stub_rowids) {
      RETURN_IF_ERROR(CheckSubvolume(ctx, rowid));
    }
  }
  {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        ctx.db.Prepared(kCheckerSql +
                        FixedString("SELECT rowid FROM subvolumes")));
    std::vector<int64_t> rowids;
    RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
      rowids.push_back(row.Column<int64_t>(0));
      return absl::OkStatus();
    }));
    for (int64_t rowid : rowids) {
      RETURN_IF_ERROR(CheckSubvolume(ctx, rowid));
    }
  }
  // Every inode with in-memory state about it.
  absl::flat_hash_set<InodeId> interest;
  for (const auto &[id, needs] : ctx.dirty.durable) interest.insert(id);
  if (ctx.open_for_write != nullptr) {
    for (InodeId id : *ctx.open_for_write) interest.insert(id);
  }
  // (Every row's columns were checked above.)
  for (InodeId id : SortedKeys(interest)) {
    RETURN_IF_ERROR(CheckInode(ctx, fs, id, /*row_changed=*/false));
  }
  if (fs != nullptr) {
    RETURN_IF_ERROR(CheckBookkeeping(ctx, *fs, nullptr, destroyed));
  }
  return absl::OkStatus();
}

absl::Status InvariantChecker::CheckInode(Context &ctx, const Bookkeeping *fs,
                                          InodeId id, bool row_changed) {
  // A row's own columns can only have broken their rules when it changed
  // (the update hook saw it, or the full check reads it); what else needs
  // the row is being open for writing.
  bool exists = false;
  if (row_changed || OpenForWrite(ctx, id) || Held(ctx, id)) {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        ctx.db.Prepared(
            kCheckerSql +
            FixedString("SELECT id, attrs_valid, fuse_gen, nlink, ") +
            kAttrMissing + FixedString(", ") + kHalfBtime +
            FixedString(", COALESCE(mode & 0xf000, 0) = 0x8000 FROM inodes "
                        "WHERE id = ?")));
    RETURN_IF_ERROR(stmt->Bind(1, id));
    absl::Status found;
    RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
      exists = true;
      found = CheckInodeRow(ctx, fs, row);
      return absl::OkStatus();
    }));
    RETURN_IF_ERROR(found);
  }
  const bool removed = fs != nullptr && fs->IsRemoved(id);
  if (exists && !removed && OpenForWrite(ctx, id)) {
    ASSIGN_OR_RETURN(bool dirty, HasDirtyRow(ctx, id));
    if (!dirty) {
      return Violation(kWritableOpen, "inode ", id,
                       " is open for writing but has no dirty row");
    }
  }
  if (ctx.dirty.durable.contains(id)) {
    ASSIGN_OR_RETURN(bool dirty, HasDirtyRow(ctx, id));
    if (!dirty) {
      return Violation(kDirtySet, "inode ", id,
                       " is in Context::dirty.durable but has no dirty row");
    }
  }
  return absl::OkStatus();
}

namespace {

// docs/design.md, "Generations": a non-root node's generation is a 32-bit
// value, and not 0 unless it is the source's own (as that of mkfs.ext4's
// lost+found).
bool MayHaveGeneration(InodeId id, int64_t fuse_gen) {
  if (id == kRootInode) return true;
  return std::in_range<uint32_t>(fuse_gen) &&
         (fuse_gen != 0 || IsDerivedNodeid(id));
}

}  // namespace

absl::Status InvariantChecker::CheckInodeRow(const Context &ctx,
                                             const Bookkeeping *fs,
                                             sqlite3::Statement &row) {
  const InodeId id = row.Column<int64_t>(0);
  ASSIGN_OR_RETURN(bool valid, row.ColumnInRange<bool>(1));
  const int64_t fuse_gen = row.Column<int64_t>(2);
  const std::optional<int64_t> nlink = row.Column<std::optional<int64_t>>(3);
  ASSIGN_OR_RETURN(bool missing, row.ColumnInRange<bool>(4));
  constexpr int kHalfBtimeColumn = 5;  // After kAttrMissing's.
  ASSIGN_OR_RETURN(bool half_btime, row.ColumnInRange<bool>(kHalfBtimeColumn));
  if (half_btime) {
    return Violation(kTriState, "inode ", id,
                     ": btime_s and btime_ns are not both NULL or both set");
  }
  if (valid && missing) {
    return Violation(kTriState, "inode ", id,
                     ": attributes recorded as current with a column NULL");
  }
  if (valid && !HasLinks(nlink)) {
    return Violation(kTriState, "inode ", id,
                     ": attributes recorded as current with nlink ",
                     NlinkText(nlink));
  }
  if (!MayHaveGeneration(id, fuse_gen)) {
    return Violation(kIdentity, "inode ", id, " has FUSE generation ", fuse_gen,
                     " (only the root's is 0; others are 1 to "
                     "2^32-1)");
  }
  const bool removed = fs != nullptr && fs->IsRemoved(id);
  if (valid && !removed && OpenForWrite(ctx, id)) {
    return Violation(kWritableOpen, "inode ", id,
                     " is open for writing but its attributes are recorded "
                     "as current");
  }
  // held-unknown (formal/dcfs.tla, HeldUnknown): the kernel may read a held
  // file at any moment, which moves its access time on the backing
  // filesystem alone, so its attributes are unknown from its cold open to
  // its last release.
  if (valid && !removed && Held(ctx, id) && !HeldWithoutItsRow(ctx, id)) {
    return Violation(kHeldUnknown, "inode ", id,
                     " is held but its attributes are recorded as current");
  }
  constexpr int kIsFileColumn = 6;  // S_ISREG, in the statement.
  ASSIGN_OR_RETURN(bool is_file, row.ColumnInRange<bool>(kIsFileColumn));
  return valid ? CheckDeadMounts(ctx, id, is_file) : absl::OkStatus();
}

absl::Status InvariantChecker::CheckDeadMounts(const Context &ctx, InodeId id,
                                               bool is_file) {
  // dead-conn-unknown (formal/dcfs.tla, DeadConnUnknown, HeldUnknown's
  // `dheld`): a file kept for a dead connection may be read or written
  // through its dead mount at any moment, so its attributes are unknown
  // until DeadGone.
  if (ctx.dead_held.contains(id)) {
    return Violation(kDeadConnUnknown, "inode ", id,
                     " is kept for a dead connection but its attributes are "
                     "recorded as current");
  }
  if (is_file && ctx.files_unseen) {
    return Violation(kDeadConnUnknown, "inode ", id,
                     " may be read through a dead connection, as any file may, "
                     "but its attributes are recorded as current");
  }
  return absl::OkStatus();
}

std::vector<InodeId> InvariantChecker::Holds(const Context &ctx) const {
  std::vector<InodeId> holds;
  if (ctx.open_files == nullptr) return holds;
  for (InodeId id : SortedKeys(*ctx.open_files)) {
    if (Held(ctx, id)) holds.push_back(id);
  }
  return holds;
}

namespace {

// Adds to `out` the ids in exactly one of `before` and `after` (sorted).
void AddSymmetricDifference(const std::vector<InodeId> &before,
                            const std::vector<InodeId> &after,
                            absl::btree_set<InodeId> &out) {
  std::ranges::set_symmetric_difference(before, after,
                                        std::inserter(out, out.end()));
}

}  // namespace

bool InvariantChecker::HoldsChanged(const Context &ctx, const Bookkeeping *fs,
                                    absl::btree_set<InodeId> *changed) {
  std::vector<InodeId> holds = Holds(ctx);
  // Which of them are open for writing (a writer's leaving changes what
  // the hold wants: WriterLeavesMarkCode), and which have no open left (a
  // last release whose record failed; an open joining it changes what it
  // wants), with no change of the holds.
  std::vector<InodeId> writing;
  std::vector<InodeId> unopened;
  for (InodeId id : holds) {
    if (OpenForWrite(ctx, id)) writing.push_back(id);
    if (fs != nullptr && !fs->SharedFileOf(id).has_value()) {
      unopened.push_back(id);
    }
  }
  // And the files kept for a dead connection (Context::dead_held), whose
  // rows the dheld clause below asks for.
  std::vector<InodeId> dead_held = SortedKeys(ctx.dead_held);
  // And the written-file set, whose entries written-kind asks a written
  // hold of (an entry put back with its row left, or taken with it left).
  std::vector<InodeId> written;
  if (ctx.written != nullptr) {
    written = CollectSorted([&](auto each) {
      ctx.written->ForEach([&](int64_t id, bool) { each(id); });
    });
  }
  if (holds == last_holds_ && writing == last_writing_ &&
      unopened == last_unopened_ && dead_held == last_dead_held_ &&
      written == last_written_) {
    return false;
  }
  if (changed != nullptr) {
    AddSymmetricDifference(last_holds_, holds, *changed);
    AddSymmetricDifference(last_writing_, writing, *changed);
    AddSymmetricDifference(last_unopened_, unopened, *changed);
    AddSymmetricDifference(last_dead_held_, dead_held, *changed);
    AddSymmetricDifference(last_written_, written, *changed);
  }
  last_holds_ = std::move(holds);
  last_writing_ = std::move(writing);
  last_unopened_ = std::move(unopened);
  last_dead_held_ = std::move(dead_held);
  last_written_ = std::move(written);
  return true;
}

namespace {

// held-row's dheld clause (formal/dcfs_steps.tla, DeadOpenRow; kept by
// HeldFillMark's LastHold and SyncKeepsWriting until DeadGone): a file kept
// for a dead connection that has a row has its held_inodes row (`row`) and
// a mutation's dirty row, which its late close and the next start need
// (known_bugs/dead_open_unmarked, sync_clears_dead_held,
// stop_clears_writer_row).
absl::Status CheckDeadHeld(Context &ctx, InodeId id, bool row) {
  ASSIGN_OR_RETURN(bool has_inode, HasInodeRow(ctx, id));
  if (!has_inode) return absl::OkStatus();
  if (!row) {
    return Violation(kHeldRow, "inode ", id,
                     " is kept for a dead connection but has no held_inodes "
                     "row");
  }
  ASSIGN_OR_RETURN(bool mutation, HasMutationRow(ctx, id));
  if (!mutation) {
    return Violation(kHeldRow, "inode ", id,
                     " is kept for a dead connection but has no mutation's "
                     "dirty row");
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status InvariantChecker::CheckHolds(Context &ctx, const Bookkeeping *fs,
                                          std::span<const InodeId> rows,
                                          bool destroyed) {
  HoldsChanged(ctx, fs);
  // In inode order over both: the smallest id at fault is the one named.
  absl::btree_set<InodeId> ids(rows.begin(), rows.end());
  ids.insert(last_holds_.begin(), last_holds_.end());
  ids.insert(last_dead_held_.begin(), last_dead_held_.end());
  for (InodeId id : ids) {
    bool row = absl::c_binary_search(rows, id);
    bool held = absl::c_binary_search(last_holds_, id);
    bool dead_held = absl::c_binary_search(last_dead_held_, id);
    if (dead_held) {
      RETURN_IF_ERROR(CheckDeadHeld(ctx, id, row));
      continue;
    }
    // DESTROY ends the run's holds and leaves their rows for the next
    // start's late close (StartRun).
    if (row && !held && !destroyed) {
      RETURN_IF_ERROR(CheckUnheldRow(ctx, fs, id, nullptr));
    }
    // A hold has its row unless by design it has none: its inode has no
    // inodes row (removed, or invalidated meanwhile); it is open for
    // writing (WriterLeavesMarkCode); or no open is left, a last release
    // whose record (or end of the hold) failed keeping it with whatever row
    // it had: HeldMarkExact's exemption while fm.held # fm.opens. At a
    // request boundary that is the only release "in flight": a RELEASE
    // reads and records before its reply.
    if (held && !row && !OpenForWrite(ctx, id) &&
        !absl::c_binary_search(last_unopened_, id)) {
      ASSIGN_OR_RETURN(bool has_inode, HasInodeRow(ctx, id));
      if (has_inode && !HeldWithoutItsRow(ctx, id)) {
        return Violation(kHeldRow, "inode ", id,
                         " is held for reading but has no held_inodes row");
      }
    }
  }
  if (destroyed) return absl::OkStatus();
  return CheckWrittenKind(ctx, fs, last_written_);
}

absl::Status InvariantChecker::CheckWrittenKind(
    Context &ctx, const Bookkeeping *fs, std::span<const InodeId> written) {
  // Every written hold's inode, in order (a held_inodes row has an inodes
  // row: the foreign key).
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(kCheckerSql +
                      FixedString("SELECT inode FROM held_inodes "
                                  "WHERE written ORDER BY inode")));
  std::vector<InodeId> kind;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    kind.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  absl::btree_set<InodeId> ids(kind.begin(), kind.end());
  ids.insert(written.begin(), written.end());
  for (InodeId id : SortedKeys(stale_written_)) {
    if (!absl::c_binary_search(written, id)) stale_written_.erase(id);
  }
  for (InodeId id : ids) {
    if (stale_written_.contains(id)) continue;  // The crashed run's.
    RETURN_IF_ERROR(WrittenKindOf(ctx, fs, id, absl::c_binary_search(kind, id),
                                  absl::c_binary_search(written, id), nullptr));
  }
  return absl::OkStatus();
}

absl::Status InvariantChecker::CheckHeldRowOf(Context &ctx,
                                              const Bookkeeping *fs,
                                              InodeId id) {
  auto row = held_rows_.find(id);
  bool has_row = row != held_rows_.end();
  bool held = absl::c_binary_search(last_holds_, id);
  bool dead_held = absl::c_binary_search(last_dead_held_, id);
  if (!has_row && !held && !dead_held) return absl::OkStatus();
  if (dead_held) return CheckDeadHeld(ctx, id, has_row);
  if (has_row && !held) {
    bool allowed = false;
    RETURN_IF_ERROR(CheckUnheldRow(ctx, fs, id, &allowed));
    if (allowed) allowed_.insert(id);
  }
  if (held && !has_row && !OpenForWrite(ctx, id) &&
      !absl::c_binary_search(last_unopened_, id)) {
    ASSIGN_OR_RETURN(bool has_inode, HasInodeRow(ctx, id));
    if (has_inode && !HeldWithoutItsRow(ctx, id)) {
      return Violation(kHeldRow, "inode ", id,
                       " is held for reading but has no held_inodes row");
    }
    if (has_inode) allowed_.insert(id);
  }
  return absl::OkStatus();
}

absl::Status InvariantChecker::CheckHoldsOf(
    Context &ctx, const Bookkeeping *fs, const absl::btree_set<InodeId> &ids) {
  // CheckHolds' checks for these inodes alone, from the rows the hook kept
  // (held_rows_) and the sets as HoldsChanged last saw them, in the same
  // two passes in inode order, so that the same violation is named.
  for (InodeId id : ids) {
    allowed_.erase(id);
    RETURN_IF_ERROR(CheckHeldRowOf(ctx, fs, id));
  }
  for (InodeId id : SortedKeys(stale_written_)) {
    if (!absl::c_binary_search(last_written_, id)) stale_written_.erase(id);
  }
  for (InodeId id : ids) {
    if (stale_written_.contains(id)) continue;  // The crashed run's.
    auto row = held_rows_.find(id);
    bool row_written = row != held_rows_.end() && row->second;
    bool in_set = absl::c_binary_search(last_written_, id);
    if (!row_written && !in_set) continue;
    bool allowed = false;
    RETURN_IF_ERROR(WrittenKindOf(ctx, fs, id, row_written, in_set, &allowed));
    if (allowed) allowed_.insert(id);
  }
  return absl::OkStatus();
}

absl::Status InvariantChecker::WrittenKindOf(Context &ctx,
                                             const Bookkeeping *fs, InodeId id,
                                             bool row_written, bool in_set,
                                             bool *allowed) {
  // The one allowance (the other, the crashed run's entries, is
  // CheckWrittenKind's stale_written_): a resolve's reinstatement
  // (UpsertInode's holder) writes the written hold in its own transaction;
  // the settle that adds the inode to written_ comes at the request's end,
  // or at a later request's if it could not read the row
  // (SettleReinstated): meanwhile the inode is a removed record.
  bool reinstated = fs != nullptr && fs->IsRemoved(id);
  if (row_written && !in_set && !reinstated) {
    return Violation(kWrittenKind, "inode ", id,
                     " has a written hold but is not in written_");
  }
  if (row_written && !in_set && allowed != nullptr) *allowed = true;
  if (!in_set || row_written) return absl::OkStatus();
  ASSIGN_OR_RETURN(bool has_inode, HasInodeRow(ctx, id));
  if (!has_inode) return absl::OkStatus();
  return Violation(kWrittenKind, "inode ", id,
                   " is in written_ but has no written hold");
}

absl::Status InvariantChecker::CheckHeldRow(Context &ctx, InodeId id) const {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(kCheckerSql +
                      FixedString("SELECT h.copied, i.id IS NULL "
                                  "FROM held_inodes AS h LEFT JOIN inodes AS "
                                  "i ON i.id = h.inode WHERE h.inode = ?")));
  RETURN_IF_ERROR(stmt->Bind(1, id));
  return stmt->ForEachRow([&](sqlite3::Statement &row) -> absl::Status {
    // known-copy-only-when-held (formal/dcfs.tla, KnownCopyOnlyWhenHeld): a
    // copy of F's attributes exists only in a row with F's held mark (the
    // schema keeps it nowhere else), that row only for an inode with a row
    // (the foreign key's cascade: this catches a cascade turned off), and
    // never while F is open for writing (formal/dcfs_atime.tla, FOpenW and
    // WriterLeavesMarkCode: a writer's last release is never clean; this
    // catches a writable open that does not forget the copy).
    ASSIGN_OR_RETURN(bool no_inode, row.ColumnInRange<bool>(1));
    if (no_inode) {
      return Violation(kKnownCopyOnlyWhenHeld, "held_inodes row of inode ", id,
                       ", which has no row");
    }
    ASSIGN_OR_RETURN(bool copied, row.ColumnInRange<bool>(0));
    if (copied && OpenForWrite(ctx, id)) {
      return Violation(kKnownCopyOnlyWhenHeld, "inode ", id,
                       " is open for writing but its held_inodes row keeps "
                       "a copy of its attributes");
    }
    return absl::OkStatus();
  });
}

absl::Status InvariantChecker::CheckDentry(
    Context &ctx, int64_t rowid, absl::flat_hash_set<InodeId> &interest) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(
          kCheckerSql +
          FixedString(
              "SELECT d.parent, d.name, d.state, d.inode, EXISTS "
              "(SELECT 1 FROM subvolumes AS s WHERE s.parent = d.parent "
              "AND s.name = d.name) FROM dentries AS d "
              "WHERE d.rowid = ?")));
  RETURN_IF_ERROR(stmt->Bind(1, rowid));
  absl::Status found;
  absl::Status read =
      stmt->ForEachRow([&](sqlite3::Statement &row) -> absl::Status {
        const InodeId parent = row.Column<int64_t>(0);
        const std::string name = row.Column<std::string>(1);
        const std::string state = row.Column<std::string>(2);
        const std::optional<int64_t> inode =
            row.Column<std::optional<int64_t>>(3);
        ASSIGN_OR_RETURN(bool stub, row.ColumnInRange<bool>(4));
        interest.insert(parent);
        if (inode.has_value()) interest.insert(*inode);
        if (state == "refused" && !stub) {
          found = Violation(kTriState, "dentry \"", EscapeBytes(name),
                            "\" of inode ", parent,
                            " is refused but has no subvolume row");
        } else if ((state == "present" || state == "absent") && stub) {
          // A subvolume row outlives its refusal only while the name is unknown
          // (forgotten, so that a kernel holding the stub is answered
          // meanwhile).
          found = Violation(kTriState, "dentry \"", EscapeBytes(name),
                            "\" of inode ", parent, " is ", state,
                            " but has a stub");
        }
        return absl::OkStatus();
      });
  if (!read.ok()) found = std::move(read);
  return found;
}

absl::Status InvariantChecker::CheckBookkeeping(
    const Context &ctx, const Bookkeeping &fs,
    const absl::flat_hash_set<InodeId> *interest, bool destroyed) {
  // Calls `each` for every id of a collection that is to be looked at: all
  // of them if there are at most `limit` entries (or nothing is of
  // interest), else those in `interest` that `contains` says it has.
  // `for_all` calls its argument with each id.
  auto for_each_id = [&](size_t entries, size_t limit, auto for_all,
                         auto contains, auto each) -> absl::Status {
    if (interest == nullptr || entries <= limit) {
      absl::Status found;
      for (InodeId id : CollectSorted(for_all)) {
        if (found.ok()) found = each(id);
      }
      return found;
    }
    for (InodeId id : SortedKeys(*interest)) {
      if (contains(id)) {
        RETURN_IF_ERROR(each(id));
      }
    }
    return absl::OkStatus();
  };

  // lookup-count: a count of 0 is erased (DropLookups), never kept.
  RETURN_IF_ERROR(for_each_id(
      fs.LookupEntries(), 0,
      [&](auto each) { fs.ForEachLookup([&](Ino id, uint64_t) { each(id); }); },
      [&](InodeId id) { return fs.Lookups(id).has_value(); },
      [&](InodeId id) {
        if (LookupsHeld(fs, id) > 0) return absl::OkStatus();
        return Violation(kLookupCount, "nodeid ", static_cast<uint64_t>(id),
                         " has a lookup count of 0");
      }));

  // held-fds.
  const size_t held = fs.HeldFdCount();
  if (held > fs.HeldFdLimit()) {
    return Violation(kHeldFds, "held_fds_ is ", held, ", above max_held_fds_ ",
                     fs.HeldFdLimit());
  }
  // A property of WrittenFiles (the count and the entries change together:
  // its own tests prove it), counted again only by the whole check.
  if (interest == nullptr) {
    size_t holding = 0;
    fs.ForEachWritten([&](Ino, bool holds) { holding += holds ? 1 : 0; });
    if (holding != held) {
      return Violation(kHeldFds, "held_fds_ is ", held, " but ", holding,
                       " entries of written_ hold a descriptor");
    }
  }

  // removed-record.
  if (interest == nullptr || fs.RemovedEntries() <= kRecountLimit) {
    absl::Status found;
    for (InodeId id :
         CollectSorted([&](auto each) { fs.ForEachRemoved(each); })) {
      if (found.ok()) found = CheckRemoved(fs, id);
    }
    RETURN_IF_ERROR(found);
  } else {
    for (InodeId id : SortedKeys(*interest)) {
      if (fs.IsRemoved(id)) {
        RETURN_IF_ERROR(CheckRemoved(fs, id));
      }
    }
  }

  // writable-open.
  if (static_cast<const void *>(ctx.open_for_write) != fs.OpenForWriteSet()) {
    return Violation(kWritableOpen,
                     "Context::open_for_write is not DirCacheFS's set");
  }
  RETURN_IF_ERROR(for_each_id(
      fs.OpenForWriteEntries(), kRecountLimit,
      [&](auto each) { fs.ForEachOpenForWrite([&](Ino id) { each(id); }); },
      [&](InodeId id) { return fs.IsOpenForWrite(id); },
      [&](InodeId id) {
        // DirCacheFS::Destroy empties written_ and ends the writes of the
        // files still open for writing.
        if (destroyed || fs.IsRemoved(id) || fs.IsWritten(id)) {
          return absl::OkStatus();
        }
        return Violation(kWritableOpen, "inode ", id,
                         " is open for writing but not in written_");
      }));
  auto check_shared = [&](InodeId id) -> absl::Status {
    std::optional<Bookkeeping::SharedFile> shared = fs.SharedFileOf(id);
    if (!shared.has_value()) return absl::OkStatus();
    if (shared->refs <= 0 || shared->writable_refs < 0 ||
        shared->writable_refs > shared->refs) {
      return Violation(kWritableOpen, "inode ", id,
                       "'s shared backing file has refs ", shared->refs,
                       " and writable_refs ", shared->writable_refs);
    }
    // DirCacheFS::Destroy ends the writes of a file still open for writing
    // (F1555): its opens stay counted, but no request follows.
    if (shared->writable_refs > 0 && !destroyed && !fs.IsOpenForWrite(id)) {
      return Violation(kWritableOpen, "inode ", id,
                       " has writable opens but is not open for writing");
    }
    return absl::OkStatus();
  };
  if (interest == nullptr) {
    absl::Status found;
    for (InodeId id : CollectSorted([&](auto each) {
           fs.ForEachSharedFile(
               [&](InodeId id, const Bookkeeping::SharedFile &) { each(id); });
         })) {
      if (found.ok()) found = check_shared(id);
    }
    RETURN_IF_ERROR(found);
  } else {
    for (InodeId id : SortedKeys(*interest)) {
      RETURN_IF_ERROR(check_shared(id));
    }
  }
  return CheckOpenCount(fs);
}

namespace {

// The open files the kernel holds of an inode (open-count).
struct OpenFiles {
  int all = 0;
  int writable = 0;
};

// Whether a request of `op` adds an open file at its reply.
bool OpensAFile(Op op) {
  return op == Op::kOpen || op == Op::kCreate || op == Op::kTmpfile;
}

// Each inode's open files (Bookkeeping::ForEachOpenFile).
absl::flat_hash_map<InodeId, OpenFiles> OpenFilesOf(const Bookkeeping &fs) {
  absl::flat_hash_map<InodeId, OpenFiles> opens;
  for (InodeId id : CollectSorted([&](auto each) {
         fs.ForEachOpenFile(
             [&](Ino ino, bool) { each(static_cast<InodeId>(ino)); });
       })) {
    ++opens[id].all;
  }
  for (InodeId id : CollectSorted([&](auto each) {
         fs.ForEachOpenFile([&](Ino ino, bool writable) {
           if (writable) each(static_cast<InodeId>(ino));
         });
       })) {
    ++opens[id].writable;
  }
  return opens;
}

// The inodes with a shared backing file, in order.
std::vector<InodeId> SharedFileIds(const Bookkeeping &fs) {
  return CollectSorted([&](auto each) {
    fs.ForEachSharedFile([&](Ino ino, const Bookkeeping::SharedFile &) {
      each(static_cast<InodeId>(ino));
    });
  });
}

// open-count for `id`: `shared` counts its open files `counted`, and up to
// `opening` more (the opens in flight).
absl::Status CheckCounted(InodeId id, const OpenFiles &counted,
                          const Bookkeeping::SharedFile &shared, int opening) {
  if (shared.refs < counted.all || shared.refs > counted.all + opening ||
      shared.writable_refs < counted.writable ||
      shared.writable_refs > counted.writable + opening) {
    return Violation(kOpenCount, "inode ", id, "'s shared backing file has ",
                     "refs ", shared.refs, " and writable_refs ",
                     shared.writable_refs, " but the kernel holds ",
                     counted.all, " open files, ", counted.writable,
                     " writable, ", opening, " more opening");
  }
  return absl::OkStatus();
}

}  // namespace

namespace {

// Whether open-count holds, in one pass over the open files and one over
// the shared backing files, with no table kept in order: exactly the states
// FirstOpenCountViolation rejects, without saying which (it names the
// first in inode order, which costs more than a state that holds needs).
bool OpenCountHolds(const Bookkeeping &fs, int opening) {
  absl::flat_hash_map<InodeId, OpenFiles> opens;
  fs.ForEachOpenFile([&](Ino ino, bool writable) {
    OpenFiles &counted = opens[static_cast<InodeId>(ino)];
    ++counted.all;
    if (writable) ++counted.writable;
  });
  // Each shared backing file takes its inode's open files out of `opens`;
  // what is left has no shared backing file.
  std::vector<InodeId> faulty;
  fs.ForEachSharedFile([&](Ino ino, const Bookkeeping::SharedFile &shared) {
    InodeId id = static_cast<InodeId>(ino);
    OpenFiles counted;
    if (auto it = opens.find(id); it != opens.end()) {
      counted = it->second;
      opens.erase(it);
    }
    if (!CheckCounted(id, counted, shared, opening).ok()) faulty.push_back(id);
  });
  return faulty.empty() && opens.empty();
}

// The first violation of open-count in inode order, so that its message
// does not depend on the hash maps' order.
absl::Status FirstOpenCountViolation(const Bookkeeping &fs, int opening) {
  absl::flat_hash_map<InodeId, OpenFiles> opens = OpenFilesOf(fs);
  for (InodeId id : SortedKeys(opens)) {
    std::optional<Bookkeeping::SharedFile> shared = fs.SharedFileOf(id);
    if (!shared.has_value()) {
      return Violation(kOpenCount, "inode ", id, " has ", opens[id].all,
                       " open files but no shared backing file");
    }
    RETURN_IF_ERROR(CheckCounted(id, opens[id], *shared, opening));
  }
  for (InodeId id : SharedFileIds(fs)) {
    std::optional<Bookkeeping::SharedFile> shared = fs.SharedFileOf(id);
    if (!opens.contains(id) && shared.has_value()) {
      RETURN_IF_ERROR(CheckCounted(id, OpenFiles{}, *shared, opening));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status InvariantChecker::CheckOpenCount(const Bookkeeping &fs) {
  // Every request's end, not only the interest's inodes: a request may
  // count an open in another inode's entry (a CREATE that joins, row
  // F3013), so every open file is looked at, in one pass.
  //
  // An OPEN, CREATE or TMPFILE counts its reference before its waits (its
  // BeginWriting, its hold) and adds its open file only at its reply, so a
  // request that ends inside one (the harness runs requests inside others'
  // syscalls) may see an entry count one open more than the open files:
  // at most one more per such request in flight around the one ending (the
  // innermost frame; none at a full check with no request in flight).
  int opening = 0;
  for (size_t i = 0; i + 1 < frames_.size(); ++i) {
    if (OpensAFile(frames_[i].op)) ++opening;
  }
  if (OpenCountHolds(fs, opening)) return absl::OkStatus();
  RETURN_IF_ERROR(FirstOpenCountViolation(fs, opening));
  // The pass over the shared backing files found one that the walk by
  // inode did not: the view's two ways of reading them disagree.
  return Violation(kOpenCount,
                   "the one-pass check found a violation the ordered walk "
                   "could not name");
}

absl::Status InvariantChecker::CheckRemoved(const Bookkeeping &fs, InodeId id) {
  if (LookupsHeld(fs, id) == 0) {
    return Violation(kRemovedRecord, "nodeid ", static_cast<uint64_t>(id),
                     " has a removed record but the kernel holds no lookup "
                     "of it");
  }
  if (fs.IsWritten(id)) {
    return Violation(kRemovedRecord, "nodeid ", static_cast<uint64_t>(id),
                     " has both a removed record and a written_ entry");
  }
  return absl::OkStatus();
}

}  // namespace dcfs
