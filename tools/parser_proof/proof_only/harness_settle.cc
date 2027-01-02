// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs does with the note that a removed object may have its row again
// (dcfs/dir_cache_fs.cc: SettleReinstated, as it is, with SettleEachReinstated,
// NoteRowBack, WrittenFiles, RemovedFiles and RemovedIdentities), for
// crux-llvm, over the stubs of the descriptors and of the metadata cache
// (open_stubs.cc, forget_stubs.cc).
//
// Proved, for an object in any state that is noted or not, whatever fails:
// - the answer is false exactly if whether it has its row could not be read;
//   then the object is noted still, and its record answers for it;
// - with its row back the record goes, the object is a written file, and the
//   descriptor that is kept of it is the only one more;
// - with no row the note goes and the record stays;
// - an object that is not noted, or has no record, stays as it is, and nothing
//   is read of it;
// - no row is written, and the cache's invariant (cache_invariant.h) holds
//   after it, if it did before.
//
// Assumed: the invariant.
//
// Not covered: no room for a descriptor of a written file; an object that is
// noted twice, since crux can't look a second
// time in the table from which the first may have taken it; several objects;
// another id than this one, whose hash crux would have to follow; what is
// logged; who asks for it (harness_dispatch.cc, and
// NoteRemoved); that each stub is what its
// function does.

#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/removed_files.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/written_files.h"
#include "tools/parser_proof/forget_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {
namespace {

bool IsNoted(DirCacheFS &fs) {
  return RemovedObjects(fs).identities().Reinstated(kId);
}

void CheckAsAtFirst(DirCacheFS &fs, const Before &before) {
  Check(RemovedObjects(fs).Contains(kId) == before.removed, "record-gone");
  Check(Written(fs).Contains(kId) == before.written, "written-changed");
  Check(g_open.kernel.fds == before.kernel.fds, "descriptors");
}

void CheckTheRowIsBack(DirCacheFS &fs, const Before &before) {
  Check(!RemovedObjects(fs).Contains(kId), "record-left");
  Check(Written(fs).Contains(kId), "not-a-written-file");
  bool holds = Written(fs).Holds(kId);
  Check(holds || g_open.reopen_failed, "not-held");
  Check(g_open.kernel.open == before.kernel.open - 1 + (holds ? 1 : 0),
        "descriptors");
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  World world;
  DirCacheFS &fs = world.fs();
  Before before = AnyFile(world.ctx(), fs, world.device(), Either("open"));
  bool noted = IsNoted(fs);
  before.kernel = g_open.kernel;
  g_open.failed = g_open.reopen_failed = false;

  bool settled = fs.SettleReinstated(state);

  bool unread = g_forget.rows_unread[0] != 0;
  Check(settled == !unread, "answer");
  Check(unread == (noted && IsNoted(fs)), "not-asked-again");
  Check(g_forget.row_reads == (noted && before.removed ? 1U : 0U), "read");
  bool back = noted && before.removed && !unread && g_open.exists;
  if (back) {
    CheckTheRowIsBack(fs, before);
  } else {
    CheckAsAtFirst(fs, before);
  }
  Check(g_open.exists == before.exists && g_open.held == before.held &&
            g_open.begins == 0,
        "rows-changed");
  CheckTheInvariant(fs, before);
#ifdef VACUITY_ACCEPT
  if (back) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!settled) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
