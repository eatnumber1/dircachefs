// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// UpsertInode (dcfs/metadata_cache.cc) over the real SQLite, while any one
// system call fails or none: OK names the row of the given object, the file's
// or a new one, with its handle and statx. REUSED: the file's number, another
// generation. ON_EXT4: ext4's handle. OVERLAPPED (a fill that may not fill):
// unknown attributes, the file's row keeps its own, link count included. LOST:
// the disk has the file otherwise; only then is its new row dirty, as failed.
// REMOVED, on NFS: a directory whose number was removed since the fill began:
// ESTALE, unless dcfs made it just now (MADE_HERE).
// An error is of a failed call and leaves no new row, inodes 2 and 4 as before.
#include <asm-generic/errno.h>
#include <linux/stat.h>

#include <cstddef>
#include <cstdint>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/silly_renames.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

constexpr WorldRow kFile = kWorldRows.back();
constexpr WorldRow kOther = kWorldRows[1];
constexpr int kHandleType = 1;
// Our choice: room in guards_only for more than the one number.
constexpr size_t kRoom = 8;

#ifdef ON_EXT4
constexpr bool kOnExt4 = true;
#else
constexpr bool kOnExt4 = false;
#endif

#ifdef REMOVED
constexpr bool kRemoved = true;
#else
constexpr bool kRemoved = false;
#endif
#ifdef MADE_HERE
constexpr Born kBorn = Born::kHereBelow;
#else
constexpr Born kBorn = Born::kAnywhere;
#endif
constexpr bool kRefused = kRemoved && kBorn == Born::kAnywhere;

// The object's number and generation, but the file's own if it is the file.
constexpr uint8_t kNewIno = 70;
constexpr uint8_t kNewGen = 71;

// The generation in ext4's handle: not the one that dcfs is given beside it,
// which is 0 for an object that cannot be asked for its own (a symlink).
constexpr uint8_t kHandleGen = 79;

// The nodeid of a new row: made of the object's number, or the next one, for
// the setup made and deleted inode 5.
constexpr InodeId kNewRow =
    kOnExt4 ? static_cast<InodeId>(kDerivedNodeidBase + kNewIno) : 6;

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

#ifdef OVERLAPPED
constexpr bool kOverlapped = true;
#else
constexpr bool kOverlapped = false;
#endif

#ifdef LOST
constexpr StatOnDisk kOnDisk = StatOnDisk::kDiffers;
#else
constexpr StatOnDisk kOnDisk = StatOnDisk::kNotKnownToDiffer;
#endif
constexpr DirtySays kNotToBeBelieved = {
    .needs = static_cast<int64_t>(DirtyNeeds::kFailed)};

// The calls that may fail, from the first to before the end: with one past the
// end none does.
#ifdef EARLY_CALLS
constexpr int64_t kFirstCall = 0;
constexpr int64_t kEndOfCalls = 10;
#elif defined(REUSED) && (!defined(REMOVED) || defined(MADE_HERE))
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
    .backing_ino = kFileStays && !kFound ? kNewIno : kFile.backing_ino,
    .backing_gen = kFound ? kFile.backing_gen : kNewGen,
    .mode = kRemoved ? 040750 : 0100640,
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

// The object's handle: ext4's own, 32 bits each of the number and the
// generation (dcfs/handle_identity.cc), or one that says nothing of it.
FileHandle Handle() {
  if constexpr (kOnExt4) {
    return {.handle_type = kHandleType,
            .bytes = {kNewIno, 0, 0, 0, kHandleGen, 0, 0, 0}};
  }
  return {.handle_type = kHandleType, .bytes = {kNow.handle}};
}

bool IsHandle(const FileHandle &handle) {
  FileHandle want = Handle();
  if (handle.handle_type != want.handle_type ||
      handle.bytes.size() != want.bytes.size()) {
    return false;
  }
  for (size_t i = 0; i < want.bytes.size(); ++i) {
    if (handle.bytes[i] != want.bytes[i]) return false;
  }
  return true;
}

// Whether `recorded` names a new row with the generation that it is to have.
bool IsNewRow(const UpsertResult &recorded) {
  return recorded.id == kNewRow &&
         (kOnExt4 ? recorded.fuse_gen == kHandleGen : recorded.fuse_gen != 0);
}

// Checks the row of the object, but its nodeid.
void CheckRow(const AttrAndHandle &row, uint32_t fuse_gen) {
  WorldRow now = kOverlapped && kFound ? kFile : kNow;
  now.fuse_gen = fuse_gen;
  Check(Is(row.attr, now, /*marked=*/kOverlapped), "what-it-is");
  Check(IsHandle(row.handle), "its-handle");
}

// Checks what `ctx` says of the row that was `recorded`.
void CheckObject(Context &ctx, const UpsertResult &recorded) {
  absl::StatusOr<AttrAndHandle> row = GetAttrAndHandle(ctx, recorded.id);
  Check(row.ok(), "its-row");
  if (row.ok()) CheckRow(*row, recorded.fuse_gen);
  if (!recorded.created) return;
  Check(
      DirtyRowIs(ctx, recorded.id,
                 kOnDisk == StatOnDisk::kDiffers ? &kNotToBeBelieved : nullptr),
      "what-the-disk-has");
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

}  // namespace

// The hidden files of an NFS source, which no check asks for anything.
void EndOfSetup() {
  if (!kRemoved) return;
  AssertMayWaitForDisk();
  absl::StatusOr<HiddenNameNotes> notes =
      HiddenNameNotes::Open(World().cache, [] { return HiddenNameKey{}; });
  Check(notes.ok(), "setup: notes");
  auto *silly_renames = new Storage<SillyRenames>;
  World().hidden_files.emplace(*notes, "",
                               std::move(*Cleared(silly_renames->value)));
  // Room for the number (harness_guards_only.cc says why).
  World().fills.guards_only.reserve(kRoom);
}

namespace {

// Not covered: what harness_get_row.cc does not; a statx of other numbers, with
// a time that is no time, or without one of birth; an object that another
// handle or time of birth tells from the row with its number, or a row without
// either; a generation that is not known; two rows with one number, or one
// whose nodeid is made of it; an object that a removed record holds
// (Context::removed); xfs's and btrfs's handles; what StartClean drops of an
// earlier object of the nodeid; a call in an open transaction, as it is made;
// the handles that an NFS source notes (HiddenFiles::late); and the rules for
// mountpoint names, without which it is one whether the object was born here
// (Born::kHere).
void Prove() {
  struct statx stx = StatxOf(kNow);
  FileHandle handle = Handle();
  if (kOnExt4) World().filesystem.handle_format = HandleFormat::kExt4;
  g_os.fail_at = CrucibleInt64("the call that fails");
  CrucibleAssume(
      g_os.fail_at >= kFirstCall && g_os.fail_at < kEndOfCalls ? 1 : 0,
      "one of the calls of this run", 0);
  CacheFill snapshot = BeginFill(World());
  // As after a prune of FillGuards::touched: every older fill is refused.
  if (kOverlapped) World().fills.floor = snapshot.seq + 1;
  if (kRemoved) {
    BeginGuardsOnly(World(), {{GuardOfNumber(kNow.backing_ino)}}).End();
  }
  g_os.armed = true;
  absl::StatusOr<UpsertResult> recorded = UpsertInode(
      World(), snapshot, handle, stx, kNow.backing_gen, kOnDisk, kBorn);
  g_os.armed = false;
  Check(!World().db.InTransaction(), "left-open");
  Check(!kRefused || !recorded.ok(), "recorded-by-an-old-number");
  if (!recorded.ok()) {
    bool refused =
        kRefused && recorded.status().code() == absl::ErrnoToStatusCode(ESTALE);
    Check((g_os.failed || refused) && !absl::IsNotFound(recorded.status()),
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
            : IsNewRow(*recorded),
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
