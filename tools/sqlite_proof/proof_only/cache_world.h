// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_SQLITE_PROOF_PROOF_ONLY_CACHE_WORLD_H_
#define TOOLS_SQLITE_PROOF_PROOF_ONLY_CACHE_WORLD_H_

#include <array>
#include <cstdint>
#include <ctime>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/sqlite.h"

namespace dcfs {

// The setup of the proofs over the cache's database (cache_world.cc, which runs
// natively): a database that dcfs opened and gave its schema, in the files of
// os_stubs.cc. The root, inode 1, is a directory whose children are not all
// known. It has two names in the cache: kPresent, of inode 2, and kAbsent.
inline constexpr std::string_view kPresent = "ab";
inline constexpr std::string_view kAbsent = "zz";

// The times of a row that has attributes.
struct WorldTimes {
  timespec atime = {};
  timespec mtime = {};
  timespec ctime = {};
  timespec btime = {};
};

// What a row of the cache says, each attribute another than the rest of the
// row: its attributes are not known (`valid`), of the root and inode 2, or
// known. No handle is 0, and no name in the cache is one of no directory.
struct WorldRow {
  InodeId id = 0;
  bool valid = false;
  uint64_t backing_ino = 0;
  uint64_t backing_gen = 0;
  uint32_t fuse_gen = 0;
  uint32_t mode = 0;
  uint32_t nlink = UINT32_MAX;
  uint32_t uid = 0;
  uint32_t gid = 0;
  uint64_t rdev = 0;
  int64_t size = 0;
  int64_t blocks = 0;
  int64_t blksize = 0;
  WorldTimes times = {};
  uint8_t handle = 0;
  InodeId parent = 0;
  std::string_view name = {};
};
inline constexpr std::array<WorldRow, 4> kWorldRows = {{
    {.id = 1, .backing_ino = 2, .handle = 1},
    {.id = 2,
     .backing_ino = 7,
     .backing_gen = 8,
     .fuse_gen = 9,
     .handle = 2,
     .parent = 1,
     .name = kPresent},
    // A directory whose handle is not known, and a file in it. Its name fills a
    // string that has its bytes in itself: a move of a shorter one copies bytes
    // that were never written, which crux takes for a mistake.
    {.id = 3,
     .valid = true,
     .backing_ino = 10,
     .backing_gen = 11,
     .fuse_gen = 12,
     .mode = 040755,
     .nlink = 2,
     .uid = 16,
     .gid = 17,
     .rdev = 18,
     .size = 4096,
     .blocks = 8,
     .blksize = 512,
     .times = {.atime = {.tv_sec = 21, .tv_nsec = 22},
               .mtime = {.tv_sec = 23, .tv_nsec = 24},
               .ctime = {.tv_sec = 25, .tv_nsec = 26},
               .btime = {.tv_sec = 27, .tv_nsec = 28}}},
    {.id = 4,
     .valid = true,
     .backing_ino = 13,
     .backing_gen = 14,
     .fuse_gen = 15,
     .mode = 0100644,
     .nlink = 1,
     .uid = 19,
     .gid = 20,
     .rdev = 29,
     .size = int64_t{1} << 40,
     .blocks = 30,
     .blksize = 1024,
     .times = {.atime = {.tv_sec = 31, .tv_nsec = 32},
               .mtime = {.tv_sec = 33, .tv_nsec = 34},
               .ctime = {.tv_sec = 35, .tv_nsec = 36},
               .btime = {.tv_sec = 37, .tv_nsec = 38}},
     .handle = 3,
     .parent = 3,
     .name = "a-file-of-twenty-two-b"},
}};

// The one inode that is held: for writing, so with no copy of its attributes.
inline constexpr InodeId kHeld = 2;

// What a write changes of the xattrs of a file, as dcfs says it to BeginWrites.
// Inodes 2 and 4 have it.
inline constexpr std::array<std::string_view, 1> kChangedByWrites = {
    kCapabilityXattr};

// A statement that fails alone, for the root has its row. The setup prepares
// it.
inline constexpr std::string_view kSqlOfARowThatIs =
    "INSERT INTO inodes (id, backing_ino, backing_gen, fuse_gen, attrs_valid)"
    " VALUES (1, 1, 1, 1, 0)";

// The world of the setup, for `main`.
Context &World();

// The same through a connection that has read nothing since the last change, so
// that it reads the files.
Context &BehindWorld();

// Another connection, for what is in the files.
Context &Reader();

// Whether GetAttr says in `ctx` of `row` what it says, but that its attributes
// are not current if `marked`.
bool Says(Context &ctx, const WorldRow &row, bool marked);

void Check(bool condition, const void *absl_nonnull what);

// The row of `id`, or null if there is none.
const WorldRow *absl_nullable RowOf(InodeId id);

// Whether `attr` is what `row` says, in every field, but that it is not current
// if `marked`.
bool Is(const CachedAttr &attr, const WorldRow &row, bool marked);

// Checks that `rows` are as they were, in World() and in another connection,
// which reads the files. Of the row of `unknown`, if it is one of them, the
// attributes are no longer current.
void CheckRows(std::span<const WorldRow> rows, InodeId unknown);

// What the dirty row of an inode says, but its number and reason: what has to
// be made durable before it goes (DirtyNeeds), and the errno of a failed write
// that no program has been told of.
struct DirtySays {
  int64_t needs = 0;
  int64_t untold = 0;
};

// Whether the dirty row of `id` in `ctx` is `row`, or there is none if null.
bool DirtyRowIs(Context &ctx, InodeId id, const DirtySays *absl_nullable row);

// Whether `ctx` knows a value of kChangedByWrites of `id`, or if not `has`,
// says that it does not know whether there is one.
bool HasCapability(Context &ctx, InodeId id, bool has);

// Whether GetAttr says in `ctx` that `id` has no row.
bool HasNoRow(Context &ctx, InodeId id);

// Any name of two bytes.
std::array<char, 2> AnyName();

// What the cache knows of `name` in the root, after the setup alone.
LookupResult::Kind KnownOf(std::string_view name);

// Checks that a lookup of `name` in the root answers `kind`, in World() and in
// another connection, which reads the files.
void CheckLookup(std::string_view name, LookupResult::Kind kind,
                 const void *absl_nonnull what);

}  // namespace dcfs

#endif  // TOOLS_SQLITE_PROOF_PROOF_ONLY_CACHE_WORLD_H_
