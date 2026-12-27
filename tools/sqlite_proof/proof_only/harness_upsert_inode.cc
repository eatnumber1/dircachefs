// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-in of //tools/parser_proof says of UpsertInode
// (dcfs/metadata_cache.cc), over the real SQLite, while any one system call
// fails with EIO, or none. If it says OK, the row that it names is that of the
// object that was given, with its handle and what its statx says. That is the
// file's row, whose nodeid and generation stay, if the object is the file. If
// not, it is a new one: with REUSED the object has the file's number, but
// another generation, and the file's row and name are gone. An error is of a
// call that failed, and leaves no new row, and inodes 2 and 4 as they were.
#include <linux/stat.h>

#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

constexpr WorldRow kFile = kWorldRows.back();
constexpr WorldRow kOther = kWorldRows[1];
constexpr int kHandleType = 1;

// The nodeid of a new row: the setup made and deleted inode 5.
constexpr InodeId kNewRow = 6;

// MADE: an object that the cache has no row of; REUSED: above; or the file.
#ifdef MADE
constexpr bool kFound = false;
constexpr bool kFileStays = true;
#elif defined(REUSED)
constexpr bool kFound = false;
constexpr bool kFileStays = false;
#else
constexpr bool kFound = true;
constexpr bool kFileStays = true;
#endif

// The calls that may fail, from the first to before the end: with one past the
// end none does.
#ifdef EARLY_CALLS
constexpr int64_t kFirstCall = 0;
constexpr int64_t kEndOfCalls = 10;
#elif defined(REUSED)
constexpr int64_t kFirstCall = 10;
constexpr int64_t kEndOfCalls = INT64_MAX;
#else
constexpr int64_t kFirstCall = 0;
constexpr int64_t kEndOfCalls = INT64_MAX;
#endif

// What the row is to say, but its nodeid and generation. The file's time of
// birth is its own, by which it is known.
constexpr WorldRow kNow = {
    .valid = true,
    .backing_ino = kFileStays && !kFound ? 70 : kFile.backing_ino,
    .backing_gen = kFound ? kFile.backing_gen : 71,
    .mode = 0100640,
    .nlink = 72,
    .uid = 73,
    .gid = 74,
    .rdev = 75,
    .size = 76,
    .blocks = 77,
    .blksize = 78,
    .times = {.atime = {.tv_sec = 81, .tv_nsec = 82},
              .mtime = {.tv_sec = 83, .tv_nsec = 84},
              .ctime = {.tv_sec = 85, .tv_nsec = 86},
              .btime = kFile.times.btime},
    .handle = kFile.handle};

// Checks the row of the object, but its nodeid.
void CheckRow(const AttrAndHandle &row, uint32_t fuse_gen) {
  WorldRow now = kNow;
  now.fuse_gen = fuse_gen;
  Check(Is(row.attr, now, /*marked=*/false), "what-it-is");
  Check(row.handle.handle_type == kHandleType && row.handle.bytes.size() == 1 &&
            row.handle.bytes.front() == now.handle,
        "its-handle");
}

// Checks what `ctx` says of the row that was `recorded`.
void CheckObject(Context &ctx, const UpsertResult &recorded) {
  absl::StatusOr<AttrAndHandle> row = GetAttrAndHandle(ctx, recorded.id);
  Check(row.ok(), "its-row");
  if (row.ok()) CheckRow(*row, recorded.fuse_gen);
}

// Checks the file's row and name, which `stay` or are gone, and inode 2's.
void CheckOthers(Context &ctx, bool same, bool stay) {
  Check(Says(ctx, kOther, /*marked=*/false), "another-row");
  if (same) Check(Says(ctx, kFile, /*marked=*/false), "the-files-row");
  if (!stay) Check(HasNoRow(ctx, kFile.id), "the-files-row-stays");
  absl::StatusOr<LookupResult> known =
      CachedLookup(ctx, kFile.parent, kFile.name);
  Check(known.ok() && known->kind == (stay ? LookupResult::Kind::kFound
                                           : LookupResult::Kind::kUnknown),
        "the-files-name");
}

// Not covered: what harness_get_row.cc does not; a statx of other numbers, with
// a time that is no time, or without one of birth; an object that another
// handle or time of birth tells from the row with its number, or a row without
// either; a generation that is not known; two rows with one number; an object
// that a removed record holds (Context::removed); a call in an open
// transaction, as it is made; and the rules for mountpoint names, without which
// it is one whether the object was born here (Born::kHere).
void Prove() {
  struct statx stx = StatxOf(kNow);
  FileHandle handle = {.handle_type = kHandleType, .bytes = {kNow.handle}};
  g_os.fail_at = CrucibleInt64("the call that fails");
  CrucibleAssume(
      g_os.fail_at >= kFirstCall && g_os.fail_at < kEndOfCalls ? 1 : 0,
      "one of the calls of this run", 0);
  g_os.armed = true;
  absl::StatusOr<UpsertResult> recorded =
      UpsertInode(World(), handle, stx, kNow.backing_gen);
  g_os.armed = false;
  Check(!World().db.InTransaction(), "left-open");
  if (!recorded.ok()) {
    Check(g_os.failed && !absl::IsNotFound(recorded.status()),
          "an-error-with-no-failure");
    CheckOthers(World(), /*same=*/true, /*stay=*/true);
    CheckOthers(Reader(), /*same=*/true, /*stay=*/true);
    // That both are read is checked above.
    Check(!GetAttr(World(), kNewRow).ok() && !GetAttr(Reader(), kNewRow).ok(),
          "a-row-left-behind");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(recorded->created != kFound, "whether-it-is-made");
  Check(kFound
            ? recorded->id == kFile.id && recorded->fuse_gen == kFile.fuse_gen
            : recorded->id == kNewRow && recorded->fuse_gen != 0,
        "which-row-it-is");
  CheckObject(World(), *recorded);
  CheckObject(Reader(), *recorded);
  CheckOthers(World(), kFileStays && !kFound, kFileStays);
  CheckOthers(Reader(), kFileStays && !kFound, kFileStays);
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
