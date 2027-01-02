// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A close of one of a file's opens (dcfs/dir_cache_fs_data.cc: Flush, as it is,
// with dcfs/open_files.cc), for crux-llvm, over the stubs of the server's
// answer, of the untold write errors and of the reply (flush_stubs.cc,
// open_stubs.cc).
//
// Proved, for a close of any one of any number of opens, of which any number
// may write:
// - the server is asked exactly if the open may write and the filesystem tells
//   write errors at a close (Filesystem::flushes_at_close), and then once,
//   through the descriptor that the writes go through;
// - the close is answered with the server's error if it told one, or else with
//   that of a failed write that a sync point was told of first and no program
//   was; if there is neither it is answered once, with 0;
// - it changes nothing that dcfs holds of the file: its counts, its handle, its
//   descriptors, its registration, its rows, and that it is held.
//
// Assumed: the cache's invariant (cache_invariant.h), which so holds after it
// too.
//
// Not covered: a close of a handle that there is none of (a RET_CHECK); other
// files' opens in the same tables; another id than this one, whose hash crux
// would have to follow; that each stub is what its function does.

#include <cstdint>

#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/flush_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {
namespace {

constexpr uint64_t kHandle = 3;

void CheckNothingChanged(DirCacheFS &fs, const Before &before,
                         const SharedFd &was) {
  SharedFd now = SharedFdOf(fs, kId);
  Check(now.held && now.refs == before.refs &&
            now.writable_refs == before.writable_refs &&
            now.write_fd == was.write_fd,
        "counts");
  Check(Opens(fs).contains(kHandle), "handle");
  Check(g_open.kernel.open == before.kernel.open &&
            g_open.kernel.registered == before.kernel.registered,
        "descriptors");
  Check(g_open.exists == before.exists && g_open.held == before.held &&
            !g_open.recorded.store && !g_open.recorded.attrs,
        "rows");
  Check(OpenFilesHeld(fs).contains(kId) == before.held_on &&
            Written(fs).Contains(kId) == before.written &&
            RemovedObjects(fs).Contains(kId) == before.removed,
        "holds");
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  World world;
  DirCacheFS &fs = world.fs();
  Before before = AnyFile(world.ctx(), fs, world.device(), /*others=*/true);
  bool writable = Either("writable");
  Assume(writable ? before.writable_refs > 0
                  : before.refs > before.writable_refs);
  Opens(fs).emplace(kHandle, OpenFile{.ino = kId, .writable = writable});
  BackingFile &file = *BackingFiles(fs).find(kId)->second;
  const FileDescriptor *written_through =
      file.write_fd.has_value() ? &*file.write_fd : &*file.fd;
  SharedFd was = SharedFdOf(fs, kId);
  g_open.failed = false;

  Storage<FuseRequest> request;
  absl::Status answer = fs.Flush(state, request.value, kId, {.fh = kHandle});

  bool asks = writable && world.ctx().filesystem.flushes_at_close;
  Check(g_flush.flushes == (asks ? 1 : 0), "server-asked");
  if (asks) Check(g_flush.through == written_through, "asked-through");
  int error =
      g_flush.server_error != 0 ? g_flush.server_error : g_flush.untold_error;
  bool told = error != 0;
  Check(!told || (!answer.ok() && g_open.replies == 0), "error-not-told");
  if (told) Check(*GetErrnoFromStatus(answer) == error, "another-error");
  Check(!asks || g_flush.server_error != 0 || g_flush.asked_untold,
        "untold-error-not-looked-for");
  Check(told || g_open.replies == 1, "no-reply");
  Check(answer.ok() || told || g_open.failed, "answer-of-an-error");
  CheckNothingChanged(fs, before, was);
  CheckTheInvariant(fs, before);
#ifdef VACUITY_ACCEPT
  if (answer.ok() && asks) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (g_flush.untold_error != 0) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
