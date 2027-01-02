// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The undo of a create's open, where nobody else has the file open
// (dcfs/dir_cache_fs_opens.cc: GiveBackFailedOpen, as it is, with
// EndFailedWriter, FileHolds::Reconcile and dcfs/open_files.cc), for crux-llvm,
// over the stubs of the descriptors, of the registration for passthrough and of
// the metadata cache (open_stubs.cc). The create is proved over what is proved
// here (harness_create.cc), as crux does not end on the two together.
//
// Proved, whatever fails, for an open to read or to write, whose phase 1 failed
// or not, in each state that the create's stub allows
// (failed_create_state.h):
// - the file has no open left, no registration, no descriptor and no writer;
// - its hold is as it was before the create, unless the hold's row could not
//   be put right: then it stays; no hold's row is left that nothing in dcfs
//   answers for;
// - the cache's invariant (cache_invariant.h) holds after it, and at each
//   commit what the next start relies on.
//
// Not covered: the undo beside other opens (create_beside_others), that of an
// OPEN (harness_open_file.cc), and that each stub is what its function does.

#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/failed_create_state.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {
namespace {

void Prove() {
  World world;
  Context &ctx = world.ctx();
  DirCacheFS &fs = world.fs();
  // The create's own open, and what dcfs has of the file beside it.
  Before before;
  OpenAlready(ctx, fs, world.device(), before);
  bool writes = before.writable_refs > 0;
  OpenFilesHeld(fs).insert(kId);
  if (Either("written")) Written(fs).Add(AnswerMark(ctx.answers, kId), kId);
  if (Either("unmarked")) UnmarkedHolds(fs).insert(kId);
  g_open.mark_gone = Either("mark-gone");
  g_open.phase_1_failed = writes && Either("phase-1-failed");
  before.reads_move_nothing =
      ctx.atime == AtimePolicy::kNever && ctx.filesystem.mount_flags_rule_atime;
  before.invariant = true;
  AnyRowsAtAll();
  AllClauses clauses;
  EachClauseOfAFailedCreate(fs, writes, before.reads_move_nothing, clauses);
  Assume(clauses.hold());

  bool held_here = Either("held-here");
  BackingFiles(fs).find(kId)->second->held_before = !held_here;
  Request state;
  AssertMayWaitForDisk();
  GiveBackACreates(fs, state, AnswerMark(ctx.answers, kId), writes);

  SharedFd now = SharedFdOf(fs, kId);
  Check(!now.held && now.refs == 0 && now.writable_refs == 0,
        "failed-create-counted");
  Check(Opens(fs).empty(), "failed-creates-handle");
  Check(!g_open.kernel.registered, "failed-registration");
  Check(g_open.kernel.open == 0, "descriptors");
  Check(!OpenForWrite(fs).contains(kId), "open-for-write");
  bool held = OpenFilesHeld(fs).contains(kId);
  Check(held || held_here, "others-hold-ended");
  Check(!held || !held_here || g_open.reconcile_failed, "failed-creates-hold");
  Check(!g_open.held || held || Written(fs).Contains(kId),
        "hold-row-of-nothing");
  CheckTheInvariant(fs, before);
#ifdef VACUITY_ACCEPT
  if (!held && writes && !g_open.phase_1_failed) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (held && held_here) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
