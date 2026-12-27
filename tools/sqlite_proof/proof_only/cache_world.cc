// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sqlite_proof/proof_only/cache_world.h"

#include <array>
#include <cstdint>
#include <optional>
#include <random>
#include <span>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/sqlite.h"

namespace dcfs {
namespace {

struct CacheWorld {
  sqlite3::Connection db;
  MountFds mounts;
  absl::BitGen rng{std::seed_seq{1}};
  Context ctx{.db = db, .mounts = mounts, .rng = rng};
};

// Two connections to the one database, each with its own cache of pages: what
// `g_reader` sees of a change of `g_world` it has from the files. `g_behind` is
// a third one, which has not seen the last change of the setup.
constinit CacheWorld *absl_nullable g_world = nullptr;
constinit CacheWorld *absl_nullable g_reader = nullptr;
constinit CacheWorld *absl_nullable g_behind = nullptr;

CacheWorld *absl_nonnull Opened() {
  auto *world = new CacheWorld;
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

// Whether both connections say of `row` what it says.
bool BothSay(const WorldRow &row) {
  absl::StatusOr<CachedAttr> writer = GetAttr(g_world->ctx, row.id);
  absl::StatusOr<CachedAttr> reader = GetAttr(g_reader->ctx, row.id);
  return writer.ok() && Is(*writer, row) && reader.ok() && Is(*reader, row);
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
    "4)";

}  // namespace

// Its statements are prepared here too, by their first use: SQLite's parser is
// not what is proved.
// NOLINTNEXTLINE(misc-use-internal-linkage): native_half.cc calls it.
void ProofPrefix() __asm__("proof_prefix");
void ProofPrefix() {
  g_world = Opened();
  Check(Migrate(g_world->db,
                RootIdentity{.backing_ino = 2,
                             .backing_gen = 0,
                             .btime = std::nullopt,
                             .handle = {.handle_type = 1, .bytes = {1}}})
            .ok(),
        "setup: migrate");
  Check(g_world->db.ExecScript(kRows).ok(), "setup: rows");
  g_behind = Opened();
  Context &behind = g_behind->ctx;
  Check(GetAttr(behind, 1).ok() && GetAttrAndHandle(behind, 1).ok() &&
            PresentName(behind, 1).ok(),
        "setup: a row");
  // The second is refused, so that what undoes a transaction is prepared too.
  Check(MarkAttrsUnknown(g_world->ctx, 2).ok() &&
            !g_world->db
                 .Transaction(
                     []() -> absl::Status { return InternalErrorBuilder(); })
                 .ok(),
        "setup: a mark and an undo");
  Check(SetNegative(g_world->ctx, 1, kAbsent).ok(), "setup: a negative");
  g_reader = Opened();
  for (std::string_view name : {kPresent, kAbsent, std::string_view("yy")}) {
    CheckLookup(name, KnownOf(name), "setup: lookup");
  }
  Check(GetAttr(g_world->ctx, 1).ok() && GetAttr(g_reader->ctx, 1).ok(),
        "setup: a row of each");
}

Context &World() { return g_world->ctx; }
Context &BehindWorld() { return g_behind->ctx; }

void Check(bool condition, const void *absl_nonnull what) {
  CrucibleAssert(static_cast<uint8_t>(condition), what, 0);
}

const WorldRow *absl_nullable RowOf(InodeId id) {
  const WorldRow *absl_nullable row = nullptr;
  for (const WorldRow &known : kWorldRows) {
    if (known.id == id) row = &known;
  }
  return row;
}

bool Is(const CachedAttr &attr, const WorldRow &row) {
  const StatFields &st = attr.st;
  return attr.valid == row.valid && attr.backing_ino == row.backing_ino &&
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
    if (row.id != unknown) Check(BothSay(row), "another-row");
  }
  for (WorldRow row : rows) {
    if (row.id != unknown) continue;
    row.valid = false;
    Check(BothSay(row), "its-row");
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
