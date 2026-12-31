// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-in of //tools/parser_proof says of UpsertRoot
// (dcfs/metadata_cache.cc), over the real SQLite, while any one system call
// fails with EIO, or none. If it says OK, the root's row is that of the object
// that was given, with its handle and what its statx says; with NO_TIME, of
// which a time is no time, its attributes are not known. With REUSED the object
// has the number that inode 2 had, whose row and name are then gone. An error
// is of a call that failed, and leaves all as it was. With OVERLAPPED the root
// may have been mutated since the fill began: it is an internal error, and
// leaves all as it was.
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

#ifdef REUSED
constexpr bool kReused = true;
#else
constexpr bool kReused = false;
#endif
#ifdef NO_TIME
constexpr bool kNoTime = true;
#else
constexpr bool kNoTime = false;
#endif

#ifdef OVERLAPPED
constexpr bool kOverlapped = true;
#else
constexpr bool kOverlapped = false;
#endif

constexpr WorldRow kBefore = kWorldRows.front();
constexpr WorldRow kOther = kWorldRows[1];
constexpr int kHandleType = 1;

#ifdef REUSED
// One run of all the calls that may fail takes 28 GB: so one is of those before
// this one, and one of the others, and of no failure.
constexpr int64_t kFirstLateCall = 10;
#endif

// What the root's row is to say then.
constexpr WorldRow kNow = {.id = kRootInode,
                           .valid = true,
                           .backing_ino = kReused ? kOther.backing_ino : 70,
                           .backing_gen = 71,
                           .mode = 040750,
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
                                     .btime = {.tv_sec = 87, .tv_nsec = 88}},
                           .handle = 9};

// Whether `attr` is of the object, whose attributes are not known but for its
// kind and its links.
bool IsNotKnown(const CachedAttr &attr) {
  return !attr.valid && attr.backing_ino == kNow.backing_ino &&
         attr.backing_gen == kNow.backing_gen &&
         attr.fuse_gen == kBefore.fuse_gen && attr.st.st_mode == kNow.mode &&
         attr.st.st_nlink == kNow.nlink;
}

// Checks the root's row, after it, or if not `done`, before.
void CheckRoot(const AttrAndHandle &root, bool done) {
  const WorldRow &says = done ? kNow : kBefore;
  Check(done && kNoTime ? IsNotKnown(root.attr)
                        : Is(root.attr, says, /*marked=*/false),
        "what-the-root-is");
  Check(root.handle.handle_type == kHandleType &&
            root.handle.bytes.size() == 1 &&
            root.handle.bytes.front() == says.handle,
        "the-roots-handle");
}

// Checks what `ctx` says then.
void CheckRowsOf(Context &ctx, bool done) {
  absl::StatusOr<AttrAndHandle> root = GetAttrAndHandle(ctx, kRootInode);
  Check(root.ok(), "the-roots-row");
  if (root.ok()) CheckRoot(*root, done);
  absl::StatusOr<LookupResult> known =
      CachedLookup(ctx, kRootInode, kOther.name);
  LookupResult::Kind kind = done && kReused ? LookupResult::Kind::kUnknown
                                            : LookupResult::Kind::kFound;
  Check(known.ok() && known->kind == kind, "another-name");
  Check(done && kReused ? HasNoRow(ctx, kOther.id)
                        : Says(ctx, kOther, /*marked=*/false),
        "another-row");
}

// Not covered: what harness_get_row.cc does not; a statx of other numbers, or
// with no time of birth; a root whose times are known, of which a later access
// time stays (harness_update_attr.cc); a handle of another length; two rows
// with the number of the object; a call in an open transaction; and the rules
// for mountpoint names.
void Prove() {
  struct statx stx = StatxOf(kNow);
  if (kNoTime) stx.stx_mtime.tv_nsec = UINT32_MAX;
  FileHandle handle = {.handle_type = kHandleType, .bytes = {kNow.handle}};
  g_os.fail_at = CrucibleInt64("the call that fails");
#ifdef EARLY_CALLS
  CrucibleAssume(g_os.fail_at >= 0 && g_os.fail_at < kFirstLateCall ? 1 : 0,
                 "one of the early calls", 0);
#elif defined(REUSED)
  CrucibleAssume(g_os.fail_at >= kFirstLateCall ? 1 : 0,
                 "one of the late calls", 0);
#endif
  CacheFill snapshot = BeginFill(World());
  // As after a prune of FillGuards::touched: every older fill is refused.
  if (kOverlapped) World().fills.floor = snapshot.seq + 1;
  g_os.armed = true;
  absl::Status recorded =
      UpsertRoot(World(), snapshot, handle, stx, kNow.backing_gen);
  g_os.armed = false;
  Check(!World().db.InTransaction(), "left-open");
  if (kOverlapped) {
    Check(absl::IsInternal(recorded), "recorded-though-mutated");
  } else if (!recorded.ok()) {
    Check(g_os.failed && !absl::IsNotFound(recorded),
          "an-error-with-no-failure");
  }
  CheckRowsOf(World(), recorded.ok());
  CheckRowsOf(Reader(), recorded.ok());
#ifdef VACUITY_ACCEPT
  Check(!recorded.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(recorded.ok(), "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
