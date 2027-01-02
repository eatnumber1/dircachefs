// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sqlite_proof/proof_only/cache_world.h"

#include <linux/stat.h>
#include <sys/sysmacros.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/base/attributes.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/sql_statements.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"

namespace dcfs {
namespace {

// For what dcfs draws at random, modulo 2^64. (absl's own generator finds its
// state by the bits of its address, which crux cannot do.)
constexpr uint64_t kMultiplier = 0x5851f42d4c957f2d;
constexpr uint64_t kIncrement = 0x14057b7ef767814f;
using Numbers =
    std::linear_congruential_engine<uint64_t, kMultiplier, kIncrement, 0>;

// The setup runs three times and must do the same each time, so the seed of
// `rng` is the engine's own.
// NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed)
struct CacheWorld {
  sqlite3::Connection db;
  MountFds mounts;
  Numbers rng;
  Context ctx{.db = db, .mounts = mounts, .rng = rng};
};

// Two connections to the one database, each with its own cache of pages: what
// `g_reader` sees of a change of `g_world` it has from the files. `g_behind` is
// a third one, which has not seen the last change of the setup.
constinit CacheWorld *absl_nullable g_world = nullptr;
constinit CacheWorld *absl_nullable g_reader = nullptr;
constinit CacheWorld *absl_nullable g_behind = nullptr;

// Where the three are: variables, as the `new` of a type that is aligned as
// Context is, to a cache line, goes past the setup's allocator
// (native_half.cc). Never destroyed.
using Place = std::array<std::byte, sizeof(CacheWorld)>;
alignas(CacheWorld) constinit Place g_world_place = {};
alignas(CacheWorld) constinit Place g_reader_place = {};
alignas(CacheWorld) constinit Place g_behind_place = {};

CacheWorld *absl_nonnull Opened(Place &place ABSL_ATTRIBUTE_LIFETIME_BOUND) {
  // Each run of the setup fills its new memory with another byte, and what
  // differs was never written: for the proof it has no value. A variable starts
  // as zero, which would hide that. Volatile, or the compiler knows that the
  // byte has no value and fills nothing.
  auto unwritten = std::make_unique_for_overwrite<std::byte>();
  const volatile std::byte *read = unwritten.get();
  std::byte fill = *read;
  place.fill(fill);
  auto *world = new (place.data()) CacheWorld;
  absl::StatusOr<sqlite3::Connection> db =
      sqlite3::ConnectionFactory{.path = "/c.db"}.Open();
  Check(db.ok(), "setup: open");
  world->db = *std::move(db);
  return world;
}

bool Answers(Context &ctx, std::string_view name, LookupResult::Kind kind) {
  absl::StatusOr<LookupResult> known = CachedLookup(ctx, 1, name);
  return known.ok() && known->kind == kind &&
         known->id == (kind == LookupResult::Kind::kFound ? 2 : 0);
}

// Marks inode 2, whose attributes are not known, in a transaction in which
// another one is refused, and has one refused that is in none: so that all that
// makes and undoes one is prepared.
bool MarksAndUndoes(Context &ctx) {
  auto refuse = []() -> absl::Status { return InternalErrorBuilder(); };
  absl::Status marked = ctx.db.Transaction([&]() -> absl::Status {
    if (ctx.db.Transaction([&] { return ctx.db.Exec(kSqlOfARowThatIs); })
            .ok()) {
      return absl::OkStatus();
    }
    return ctx.db.Transaction([&] { return MarkAttrsUnknown(ctx, 2); });
  });
  return marked.ok() && !ctx.db.Transaction(refuse).ok();
}

// A row that the setup deletes again, so that what deletes one is prepared.
constexpr InodeId kGoneAgain = 5;

// Whether inode kHeld is held in the end, for writing, and all that makes and
// ends a hold is prepared.
bool Holds(Context &ctx) {
  return HoldInode(ctx, kHeld).ok() && MarkHeld(ctx, kHeld).ok() &&
         EndHold(ctx, kHeld).ok() && MarkWrittenHeld(ctx, kHeld).ok();
}

// Prepares what reads the holds.
bool ReadsHolds(Context &ctx) {
  return IsHeld(ctx, kHeld).ok() && HeldCopy(ctx, kHeld).ok() &&
         ListHeld(ctx).ok();
}

// Prepares what begins the writes of a file: of one that is not dirty, and of
// one that is.
bool BeginsWrites(Context &ctx) {
  AssertMayWaitForDisk();
  constexpr std::array<InodeId, 1> kIds = {kGoneAgain};
  auto nothing = [] { return absl::OkStatus(); };
  return BeginMutation(ctx, kIds, nothing).ok() &&
         BeginWrites(ctx, kGoneAgain,
                     {.changed = kChangedByWrites, .removed = {}})
             .ok() &&
         HasCapability(ctx, kGoneAgain, /*has=*/false);
}

// For KnowRootTimes.
constexpr std::string_view kSqlKnowRootTimes =
    "UPDATE inodes SET attrs_valid = 1, ctime_s = 41, ctime_ns = 42,"
    " btime_s = 43, btime_ns = 44 WHERE id = 1";

// Whether the row of cache_state is kLastStart then, and all that writes it is
// prepared.
bool StartsOnce(Context &ctx) {
  sqlite3::Connection &db = ctx.db;
  return db.Prepared(kSqlKnowRootTimes).ok() && SetSource(ctx, kSource).ok() &&
         ForgetLastStart(ctx).ok() && ForgetSourceIdMap(db).ok() &&
         SetCleanShutdown(db, kLastStart.clean).ok() &&
         SetBootId(db, kLastStart.boot.value_or("")).ok() &&
         SetMountId(db, kLastStart.mount.value_or(0)).ok() &&
         SetSyncOwed(db, kLastStart.owed).ok() &&
         SetSourceIdMap(db, kLastStart.id_map.value_or("")).ok() &&
         SetClosedMountpoints(db, kLastStart.closed).ok();
}

// Prepares what reads the row of cache_state. (That it is right is what a
// planted break may change.)
bool ReadsLastStart(Context &ctx) {
  sqlite3::Connection &db = ctx.db;
  return GetSchemaVersion(db).ok() && GetSourceIdentity(db).ok() &&
         GetCleanShutdown(db).ok() && GetBootId(db).ok() &&
         GetMountId(db).ok() && GetSyncOwed(db).ok() &&
         GetSourceIdMap(db).ok() && GetClosedMountpoints(db).ok();
}

// Prepares what a start over an existing cache reads before it changes any. (A
// start itself logs, which the setup cannot.)
bool ReadsAStart(Context &ctx) {
  return absl::c_all_of(
      std::array{kSqlTableExists, kSqlListHeldMounts, kSqlRootStoredValues,
                 kSqlRootRow, kSqlRowsToTry},
      [&](std::string_view sql) { return ctx.db.Prepared(sql).ok(); });
}

// Prepares what ends a sync of the whole file system.
bool EndsASync(Context &ctx) {
  return absl::c_all_of(
      std::array{kSqlKeepDirtyRow, kSqlClearSyncedDirty, kSqlOldestDirty,
                 kSqlMarkWrittenFailed, kSqlMarkHeldFailed},
      [&](std::string_view sql) { return ctx.db.Prepared(sql).ok(); });
}

constexpr std::string_view kSqlAddStub =
    "INSERT INTO subvolumes (id, fuse_gen, mode, nlink, uid, gid, rdev, size,"
    " blocks, blksize, atime_s, atime_ns, mtime_s, mtime_ns, ctime_s,"
    " ctime_ns, btime_s, btime_ns, parent, name) VALUES (-5, 50, 16841, 1, 51,"
    " 52, 53, 54, 55, 56, 61, 62, 63, 64, 65, 66, 67, 68, 3,"
    " x'612d737475622d6f662d7477656e74792d74776f2d62')";

constexpr std::string_view kSqlDirtySeq =
    "SELECT seq FROM dirty WHERE inode = ?";
constexpr std::string_view kSqlDirectoryRow =
    "SELECT children_complete FROM directories WHERE inode = ?";

// Prepares what reads the row of a directory, and in Reader() the number of a
// dirty one, and what writes the first.
bool HasDirectories(Context &ctx, Context &reader) {
  return ctx.db.Prepared(kSqlEnsureDirectory).ok() &&
         ctx.db.Prepared(kSqlMarkDirComplete).ok() &&
         ctx.db.Prepared(kSqlDirectoryRow).ok() &&
         reader.db.Prepared(kSqlDirectoryRow).ok() &&
         reader.db.Prepared(kSqlDirtySeq).ok();
}

// Prepares what records an object.
bool RecordsObjects(Context &ctx) {
  return absl::c_all_of(
      std::array{kSqlFindMatchingInodes, kSqlUpdateMatchingRow,
                 kSqlUpdateMatchingHandle, kSqlInsertNewRow,
                 kSqlReinstateInode},
      [&](std::string_view sql) { return ctx.db.Prepared(sql).ok(); });
}

// Prepares what records the root.
bool RecordsTheRoot(Context &ctx) {
  return absl::c_all_of(
      std::array{kSqlFindStaleRootInodes, kSqlUpdateRootIdentity,
                 kSqlUpdateRoot},
      [&](std::string_view sql) { return ctx.db.Prepared(sql).ok(); });
}

// Prepares what records the xattrs of a file, what counts a link off, and what
// marks an access time.
bool Records(Context &ctx) {
  return absl::c_all_of(
      std::array{kSqlPutXattr, kSqlDeleteAllXattrs, kSqlSetXattrsComplete,
                 kSqlCountLinkOff, kSqlAddStub, kSqlMarkAtimeDirty},
      [&](std::string_view sql) { return ctx.db.Prepared(sql).ok(); });
}

// Leaves inode kGoneAgain, which has a row that needs what no sync gives, none
// that is dirty, and prepares what clears one and reads one.
bool Clears(Context &ctx) {
  absl::StatusOr<bool> cleared =
      ClearSynced(ctx, BeginObjectSync(ctx), kGoneAgain);
  return cleared.ok() && *cleared &&
         ctx.db.Exec("DELETE FROM dirty WHERE inode = 5").ok();
}

bool TimesAre(const CachedAttr &attr, const WorldRow &row) {
  if (row.nlink == UINT32_MAX) {
    return !attr.times.has_value() && !attr.btime.has_value();
  }
  return attr.times.has_value() && attr.btime.has_value() &&
         attr.times->atime == absl::TimeFromTimespec(row.times.atime) &&
         attr.times->mtime == absl::TimeFromTimespec(row.times.mtime) &&
         attr.times->ctime == absl::TimeFromTimespec(row.times.ctime) &&
         *attr.btime == absl::TimeFromTimespec(row.times.btime);
}

constexpr std::string_view kRows =
    "INSERT INTO inodes (id, backing_ino, backing_gen, handle_type, handle,"
    " fuse_gen, attrs_valid) VALUES (5, 40, 41, 1, x'05', 42, 0);"
    "INSERT INTO inodes (id, backing_ino, backing_gen, handle_type, handle,"
    " fuse_gen, attrs_valid) VALUES (2, 7, 8, 1, x'02', 9, 0);"
    "INSERT INTO dentries (parent, name, state, inode)"
    " VALUES (1, x'6162', 'present', 2);"
    "INSERT INTO inodes (id, backing_ino, backing_gen, handle_type, handle,"
    " fuse_gen, attrs_valid, mode, nlink, uid, gid, rdev, size, blocks,"
    " blksize, atime_s, atime_ns, mtime_s, mtime_ns, ctime_s, ctime_ns,"
    " btime_s, btime_ns) VALUES"
    " (3, 10, 11, NULL, NULL, 12, 1, 16877, 2, 16, 17, 18, 4096, 8, 512,"
    "  21, 22, 23, 24, 25, 26, 27, 28),"
    " (4, 13, 14, 1, x'03', 15, 1, 33188, 1, 19, 20, 29, 1099511627776, 30,"
    "  1024, 31, 32, 33, 34, 35, 36, 37, 38);"
    "INSERT INTO dentries (parent, name, state, inode)"
    " VALUES (3, x'612d66696c652d6f662d7477656e74792d74776f2d62', 'present', "
    "4);"
    // security.capability.
    "INSERT INTO xattrs (inode, name, state, value) VALUES"
    " (2, x'73656375726974792e6361706162696c697479', 'present', x'01'),"
    " (4, x'73656375726974792e6361706162696c697479', 'present', x'01');"
    "UPDATE inodes SET xattrs_complete = 1 WHERE id = 3";

}  // namespace

// Its statements are prepared here too, by their first use: SQLite's parser is
// not what is proved.
// NOLINTNEXTLINE(misc-use-internal-linkage): native_half.cc calls it.
void ProofPrefix() __asm__("proof_prefix");
void ProofPrefix() {
  AssertMayWaitForDisk();
  // With asserts absl looks for deadlocks at each lock, in memory that it maps
  // itself, which the setup has none of.
  absl::SetMutexDeadlockDetectionMode(absl::OnDeadlockCycle::kIgnore);
  g_world = Opened(g_world_place);
  Check(Migrate(g_world->db, RootOf(kSource)).ok(), "setup: migrate");
  Check(g_world->db.ExecScript(kRows).ok(), "setup: rows");
  Check(StartsOnce(g_world->ctx), "setup: a start");
  // Room for all inodes, as after a while: a table that grows takes its seed
  // from an address, which crux has no number for.
  DirtyState &dirty = g_world->ctx.dirty;
  FillGuards &fills = g_world->ctx.fills;
  dirty.durable.reserve(kGoneAgain);
  fills.touched.reserve(kGoneAgain);
  fills.inflight.reserve(kGoneAgain);
  dirty.write_errors.reserve(kGoneAgain);
  g_world->ctx.dead_held.reserve(kGoneAgain);
  Check(BeginsWrites(g_world->ctx), "setup: writes");
  Check(InvalidateInode(g_world->ctx, kGoneAgain).ok(), "setup: a row less");
  // It changes nothing that is known. (Its name is not in the root: there one
  // of two unknown bytes may be it, which doubles what set_negative takes.)
  Check(BeginRemove(g_world->ctx, 2, "xx", 1).ok(), "setup: a mutation");
  g_behind = Opened(g_behind_place);
  Context &behind = g_behind->ctx;
  Check(GetAttr(behind, 1).ok() && GetAttrAndHandle(behind, 1).ok() &&
            PresentName(behind, 1).ok() && ReadsHolds(behind) &&
            behind.db.Prepared(kSqlGetXattr).ok() &&
            behind.db.Prepared(kSqlXattrsComplete).ok() &&
            behind.db.Prepared(kSqlXattrsRecordedWhole).ok() &&
            behind.db.Prepared(kSqlGetSubvolume).ok() &&
            behind.db.Prepared(kSqlHolders).ok() &&
            behind.db.Prepared(kSqlDirtySince).ok() &&
            behind.db.Prepared(kSqlParentOf).ok(),
        "setup: a row");
  Check(ReadsLastStart(behind) && ReadsAStart(behind), "setup: a last start");
  Check(behind.db.ReadTransaction([&] { return ReadFirstOfRows(behind); }).ok(),
        "setup: a read transaction");
  Check(MarksAndUndoes(g_world->ctx) && MarksAndUndoes(behind),
        "setup: a mark and an undo");
  Check(g_world->ctx.db.Prepared(kSqlUpdateAttr).ok(), "setup: an update");
  Check(EndsASync(g_world->ctx), "setup: the end of a sync");
  Check(Records(g_world->ctx), "setup: a record");
  Check(RecordsTheRoot(g_world->ctx), "setup: a record of the root");
  Check(RecordsObjects(g_world->ctx), "setup: a record of an object");
  Check(Holds(g_world->ctx), "setup: a hold");
  Check(SetNegative(g_world->ctx, 1, kAbsent).ok(), "setup: a negative");
  g_reader = Opened(g_reader_place);
  for (std::string_view name : {kPresent, kAbsent, std::string_view("yy")}) {
    CheckLookup(name, KnownOf(name), "setup: lookup");
  }
  Check(GetAttr(g_world->ctx, 1).ok() && GetAttr(g_reader->ctx, 1).ok(),
        "setup: a row of each");
  Check(GetAttrAndHandle(g_world->ctx, 1).ok() &&
            GetAttrAndHandle(g_reader->ctx, 1).ok(),
        "setup: a handle of each");
  Check(ReadsHolds(g_world->ctx) && ReadsHolds(g_reader->ctx),
        "setup: the holds");
  Check(MarkSyncFailed(g_world->ctx, kGoneAgain, 1).ok(), "setup: a failure");
  Check(Clears(g_world->ctx), "setup: a row cleared");
  g_world->ctx.dirty.durable.erase(kGoneAgain);
  g_world->ctx.dirty.write_errors.clear();
  Check(HasCapability(g_world->ctx, 2, /*has=*/true) &&
            HasCapability(g_reader->ctx, 2, /*has=*/true),
        "setup: a capability");
  Check(g_world->ctx.db.Prepared(kSqlMarkUnseenStore).ok() &&
            g_world->ctx.db.Prepared(kSqlUnmarkWritten).ok() &&
            HasMutationMark(g_world->ctx, 2).ok() &&
            HasMutationMark(g_reader->ctx, 2).ok(),
        "setup: an unseen store");
  Check(XattrsRecordedWhole(g_world->ctx, 2).ok() &&
            XattrsRecordedWhole(g_reader->ctx, 2).ok(),
        "setup: a whole set");
  Check(ReadsLastStart(g_world->ctx) && ReadsLastStart(g_reader->ctx),
        "setup: the last start of each");
  Check(HasDirectories(g_world->ctx, g_reader->ctx), "setup: directories");
  absl::StatusOr<bool> dirty_row = IsDirty(g_reader->ctx, 2);
  Check(dirty_row.ok() && *dirty_row, "setup: a dirty row");
  Check(DirtyRowIs(g_world->ctx, kGoneAgain, nullptr) &&
            DirtyRowIs(g_reader->ctx, kGoneAgain, nullptr),
        "setup: no dirty row");
  EndOfSetup();
  // A connection's first read after a write moves a read mark of the log.
  Check(GetAttr(g_world->ctx, 1).ok() && GetAttr(g_reader->ctx, 1).ok(),
        "setup: the read marks");
}

[[gnu::weak]] void EndOfSetup() {}

Context &World() { return g_world->ctx; }
Context &BehindWorld() { return g_behind->ctx; }
Context &Reader() { return g_reader->ctx; }

absl::Status ReadFirstOfRows(Context &ctx) {
  ASSIGN_OR_RETURN(sqlite3::Statement * rows,
                   ctx.db.Prepared("SELECT id FROM inodes ORDER BY id"));
  ASSIGN_OR_RETURN(bool found, rows->Step());
  Check(found && rows->Column<int64_t>(0) == kWorldRows.front().id,
        "the-first-row");
  return absl::OkStatus();
}

bool Says(Context &ctx, const WorldRow &row, bool marked) {
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx, row.id);
  return attr.ok() && Is(*attr, row, marked);
}

void Check(bool condition, const void *absl_nonnull what) {
  CrucibleAssert(static_cast<uint8_t>(condition), what, 0);
}

bool DirtyRowIs(Context &ctx, InodeId id, const DirtySays *absl_nullable row) {
  absl::StatusOr<sqlite3::Statement *> prepared =
      ctx.db.Prepared("SELECT needs, untold FROM dirty WHERE inode = ?");
  if (!prepared.ok() || !(*prepared)->Bind(1, id).ok()) return false;
  sqlite3::Statement &read = **prepared;
  absl::StatusOr<bool> found = read.Step();
  bool is = found.ok() && *found == (row != nullptr);
  if (is && row != nullptr) {
    is = read.Column<int64_t>(0) == row->needs &&
         read.Column<int64_t>(1) == row->untold;
  }
  return read.Reset().ok() && is;
}

struct statx StatxOf(const WorldRow &row) {
  auto time = [](timespec at) {
    struct statx_timestamp stamp = {};
    stamp.tv_sec = at.tv_sec;
    stamp.tv_nsec = static_cast<uint32_t>(at.tv_nsec);
    return stamp;
  };
  struct statx stx = {};
  stx.stx_mask = STATX_BASIC_STATS | STATX_BTIME;
  stx.stx_ino = row.backing_ino;
  stx.stx_mode = static_cast<uint16_t>(row.mode);
  stx.stx_nlink = row.nlink;
  stx.stx_uid = row.uid;
  stx.stx_gid = row.gid;
  stx.stx_rdev_major = gnu_dev_major(row.rdev);
  stx.stx_rdev_minor = gnu_dev_minor(row.rdev);
  stx.stx_size = static_cast<uint64_t>(row.size);
  stx.stx_blocks = static_cast<uint64_t>(row.blocks);
  stx.stx_blksize = static_cast<uint32_t>(row.blksize);
  stx.stx_atime = time(row.times.atime);
  stx.stx_mtime = time(row.times.mtime);
  stx.stx_ctime = time(row.times.ctime);
  stx.stx_btime = time(row.times.btime);
  return stx;
}

uint64_t DirtySeqOf(InodeId id) {
  absl::StatusOr<sqlite3::Statement *> prepared =
      Reader().db.Prepared(kSqlDirtySeq);
  Check(prepared.ok() && (*prepared)->Bind(1, id).ok(), "ask-for-its-number");
  absl::StatusOr<bool> found = (*prepared)->Step();
  Check(found.ok() && *found, "its-number");
  auto seq = (*prepared)->Column<uint64_t>(0);
  Check((*prepared)->Reset().ok(), "asked-for-its-number");
  return seq;
}

bool DirectoryRowIs(Context &ctx, InodeId id, std::optional<bool> complete) {
  absl::StatusOr<sqlite3::Statement *> prepared =
      ctx.db.Prepared(kSqlDirectoryRow);
  if (!prepared.ok() || !(*prepared)->Bind(1, id).ok()) return false;
  sqlite3::Statement &read = **prepared;
  absl::StatusOr<bool> found = read.Step();
  bool is = found.ok() && *found == complete.has_value();
  if (is && complete.has_value()) {
    is = (read.Column<int64_t>(0) != 0) == *complete;
  }
  return read.Reset().ok() && is;
}

RootIdentity RootOf(const SourceIdentity &source) {
  return {.source = source,
          .backing_ino = kWorldRows.front().backing_ino,
          .backing_gen = 0,
          .btime = std::nullopt,
          .handle = {.handle_type = 1, .bytes = {kWorldRows.front().handle}}};
}

absl::Status SetSource(Context &ctx, const SourceIdentity &source) {
  absl::StatusOr<sqlite3::Statement *> prepared =
      ctx.db.Prepared("UPDATE cache_state SET source_identity = ?");
  if (!prepared.ok()) return prepared.status();
  std::string bytes = source.Serialize();
  absl::Status bound = (*prepared)->Bind(1, BlobOf(bytes));
  if (!bound.ok()) return bound;
  return (*prepared)->ExecuteOnce();
}

absl::Status KnowRootTimes(Context &ctx) {
  absl::StatusOr<sqlite3::Statement *> prepared =
      ctx.db.Prepared(kSqlKnowRootTimes);
  if (!prepared.ok()) return prepared.status();
  return (*prepared)->ExecuteOnce();
}

absl::Status AddStub(Context &ctx) {
  absl::StatusOr<sqlite3::Statement *> prepared = ctx.db.Prepared(kSqlAddStub);
  if (!prepared.ok()) return prepared.status();
  return (*prepared)->ExecuteOnce();
}

absl::Status ForgetLastStart(Context &ctx) {
  absl::StatusOr<sqlite3::Statement *> prepared = ctx.db.Prepared(
      "UPDATE cache_state SET boot_id = NULL, mount_id = NULL,"
      " source_id_map = NULL WHERE id = 1");
  if (!prepared.ok()) return prepared.status();
  return (*prepared)->ExecuteOnce();
}

bool LastStartIs(Context &ctx, const LastStart &last) {
  sqlite3::Connection &db = ctx.db;
  auto is = [](const auto &read, auto expected) {
    return read.ok() && *read == expected;
  };
  return is(GetSchemaVersion(db), kSchemaVersion) &&
         is(GetSourceIdentity(db), kSource) &&
         is(GetCleanShutdown(db), last.clean) && is(GetBootId(db), last.boot) &&
         is(GetMountId(db), last.mount) && is(GetSyncOwed(db), last.owed) &&
         is(GetSourceIdMap(db), last.id_map) &&
         is(GetClosedMountpoints(db), last.closed);
}

bool HasCapability(Context &ctx, InodeId id, bool has) {
  absl::StatusOr<std::optional<std::string>> value =
      GetXattr(ctx, id, kChangedByWrites.front());
  return value.ok() && value->has_value() == has;
}

bool HasNoRow(Context &ctx, InodeId id) {
  return absl::IsNotFound(GetAttr(ctx, id).status());
}

const WorldRow *absl_nullable RowOf(InodeId id) {
  const WorldRow *absl_nullable row = nullptr;
  for (const WorldRow &known : kWorldRows) {
    if (known.id == id) row = &known;
  }
  return row;
}

bool Is(const CachedAttr &attr, const WorldRow &row, bool marked) {
  const StatFields &st = attr.st;
  return attr.valid == (row.valid && !marked) &&
         attr.backing_ino == row.backing_ino &&
         attr.backing_gen == row.backing_gen && attr.fuse_gen == row.fuse_gen &&
         st.st_ino == row.backing_ino && st.st_mode == row.mode &&
         st.st_nlink == row.nlink && st.st_uid == row.uid &&
         st.st_gid == row.gid && st.st_rdev == row.rdev &&
         st.st_size == row.size && st.st_blocks == row.blocks &&
         st.st_blksize == row.blksize && TimesAre(attr, row);
}

void CheckRows(std::span<const WorldRow> rows, InodeId unknown) {
  // Two loops: the compiler makes one check of two that differ in their name
  // alone, whose name crux then cannot read.
  for (const WorldRow &row : rows) {
    if (row.id == unknown) continue;
    Check(Says(World(), row, /*marked=*/false) &&
              Says(Reader(), row, /*marked=*/false),
          "another-row");
  }
  for (const WorldRow &row : rows) {
    if (row.id != unknown) continue;
    Check(Says(World(), row, /*marked=*/true) &&
              Says(Reader(), row, /*marked=*/true),
          "its-row");
  }
}

std::array<char, 2> AnyName() {
  return {static_cast<char>(CrucibleInt8("first")),
          static_cast<char>(CrucibleInt8("second"))};
}

LookupResult::Kind KnownOf(std::string_view name) {
  if (name == kPresent) return LookupResult::Kind::kFound;
  return name == kAbsent ? LookupResult::Kind::kNegative
                         : LookupResult::Kind::kUnknown;
}

void CheckLookup(std::string_view name, LookupResult::Kind kind,
                 const void *absl_nonnull what) {
  Check(Answers(g_world->ctx, name, kind) && Answers(g_reader->ctx, name, kind),
        what);
}

}  // namespace dcfs
