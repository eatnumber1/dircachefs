// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The open that an O_TMPFILE makes, and its undo (dcfs/dir_cache_fs_opens.cc:
// Tmpfile, as it is, with BeginWriting, EndWriting, ForgetRemoved and
// dcfs/open_files.cc), for crux-llvm, over the stubs of the file's making, of
// the descriptors, of the registration for passthrough, of the metadata cache
// and of the reply (make_stubs.cc, open_stubs.cc).
//
// Proved, whatever fails, for any flags:
// - an O_TMPFILE that is replied has one open, which may write, with its
//   handle's entry; the reply names the file and the registration there is; it
//   is marked as written to before the reply, and is held, with its hold's row,
//   a written file and an unnamed one; the kernel's lookup is counted if the
//   reply was sent; it syncs as O_SYNC or O_DSYNC asks, and what it is
//   told of and its FLUSH are as an open's (harness_open_file.cc);
// - of a failed one nothing is left: no open, no handle, no registration, no
//   descriptor, no hold, no written and no unnamed file, and no row, unless the
//   delete of that is refused, which is then tried again
//   (DirCacheFS::deletes_) if the row is still of the generation that
//   dcfs read of it then;
// - dcfs has open the descriptor that the opens share and at most one to write
//   with, and nothing else: none is lost and none is closed twice;
// - the cache's invariant (cache_invariant.h) holds of the file after it, and
//   at each commit what the next start relies on.
//
// Assumed: the file's id is new, so dcfs has nothing of it before.
//
// Not covered: a commit that fails but is durable; another id than this one,
// whose hash crux would have to follow; that each stub is what its function
// does.

#include <cstdint>

#include "absl/status/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/make_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {
namespace {

void CheckReplied(const Context &ctx, DirCacheFS &fs, const SharedFd &now,
                  uint32_t flags) {
  Check(now.held && now.refs == 1 && now.writable_refs == 1, "refs");
  auto entry = Opens(fs).find(g_open.handle);
  Check(entry != Opens(fs).end(), "no-handle");
  if (entry != Opens(fs).end()) {
    Check(entry->second.ino == kId && entry->second.writable,
          "the-handles-file");
    CheckWhatItKeeps(ctx, entry->second);
    CheckItsSyncFlags(entry->second, flags);
  }
  Check(g_open.with_backing_id == g_open.kernel.registered,
        "reply-registration");
  Check(g_open.exists && g_open.held && OpenFilesHeld(fs).contains(kId),
        "replied-with-no-hold");
  Check(OpenForWrite(fs).contains(kId), "open-for-write");
  Check(Written(fs).Contains(kId), "not-a-written-file");
  Check(fs.IsUnnamedTmpfile(kId), "not-an-unnamed-file");
  Check(!RefusedDeletes(fs).contains(kId), "to-be-deleted");
}

void CheckFailed(DirCacheFS &fs, const SharedFd &now) {
  Check(!now.held && !g_open.kernel.registered, "failed-ones-open");
  Check(Opens(fs).empty(), "failed-ones-handle");
  Check(!OpenFilesHeld(fs).contains(kId) && !OpenForWrite(fs).contains(kId),
        "failed-ones-hold");
  Check(!Written(fs).Contains(kId), "failed-ones-written-file");
  Check(!fs.IsUnnamedTmpfile(kId), "failed-ones-unnamed-file");
  Check(!g_open.exists || g_make.delete_refused, "failed-ones-row");
  Check(RefusedDeletes(fs).contains(kId) == g_open.exists,
        "refused-delete-not-kept");
  if (auto refused = RefusedDeletes(fs).find(kId);
      refused != RefusedDeletes(fs).end()) {
    Check(refused->second.fuse_gen == g_make.generation, "refused-generation");
  }
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  World world;
  DirCacheFS &fs = world.fs();

  NamedRequest request;
  uint32_t flags = Any32("open-flags");
  absl::Status answer =
      fs.Tmpfile(state, request.value(), kParent, {.flags = flags});

  SharedFd now = SharedFdOf(fs, kId);
  bool replied = g_open.replies > 0;
  Check(g_open.replies == 1 || !answer.ok(), "no-reply");
  if (replied) {
    CheckReplied(world.ctx(), fs, now, flags);
  } else {
    CheckFailed(fs, now);
  }
  Check(LookupCounts(fs).contains(kId) == answer.ok(), "lookup");
  bool has_write_fd = now.write_fd != SharedFd::WriteFd::kNone;
  Check(g_open.kernel.open == (now.held ? 1 : 0) + (has_write_fd ? 1 : 0),
        "descriptors");
  Before before;
  before.invariant = true;
  CheckTheInvariant(fs, before);
#ifdef VACUITY_ACCEPT
  if (answer.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!replied && g_open.marked && g_make.deleted) {
    Check(false, "vacuity-refuse");
  }
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
