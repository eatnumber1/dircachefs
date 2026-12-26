// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sqlite_proof/proof_only/cache_world.h"

#include <array>
#include <cstdint>
#include <optional>
#include <random>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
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
// `g_reader` sees of a change of `g_world` it has from the files.
constinit CacheWorld *absl_nullable g_world = nullptr;
constinit CacheWorld *absl_nullable g_reader = nullptr;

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

constexpr std::string_view kRows =
    "INSERT INTO inodes (id, backing_ino, backing_gen, handle_type, handle,"
    " fuse_gen, attrs_valid) VALUES (2, 7, 8, 1, x'02', 9, 0);"
    "INSERT INTO dentries (parent, name, state, inode)"
    " VALUES (1, x'6162', 'present', 2)";

}  // namespace

// Its statements are prepared here too, by their first use: SQLite's parser is
// not what is proved.
// NOLINTNEXTLINE(misc-use-internal-linkage): native_half.cc calls it.
void ProofPrefix() __asm__("proof_prefix");
void ProofPrefix() {
  g_world = Opened();
  Check(Migrate(g_world->db,
                RootIdentity{
                    .backing_ino = 2, .backing_gen = 0, .btime = std::nullopt})
            .ok(),
        "setup: migrate");
  Check(g_world->db.ExecScript(kRows).ok(), "setup: rows");
  Check(SetNegative(g_world->ctx, 1, kAbsent).ok(), "setup: a negative");
  g_reader = Opened();
  for (std::string_view name : {kPresent, kAbsent, std::string_view("yy")}) {
    CheckLookup(name, KnownOf(name), "setup: lookup");
  }
}

Context &World() { return g_world->ctx; }

void Check(bool condition, const void *absl_nonnull what) {
  CrucibleAssert(static_cast<uint8_t>(condition), what, 0);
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
