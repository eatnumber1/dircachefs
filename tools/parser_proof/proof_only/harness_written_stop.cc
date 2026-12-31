// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a stop does with a file that is written and that the kernel may still
// have mapped (dcfs/dir_cache_fs.cc: EndHoldsNothingCanStoreTo, as it is, with
// SaysNoOpenFile, ReconcileWritten and WrittenFiles), for crux-llvm, over the
// stubs of the descriptors, of the question whether a file is open and of the
// metadata cache (open_stubs.cc, forget_stubs.cc, written_stop_stubs.cc).
//
// Proved, whatever fails, for a file in any state:
// - its hold ends only if nothing can store to it any more: the mount is gone,
//   or the kernel said that no open file of it is left; never of a file that is
//   held as open or kept for a dead connection, of one with no descriptor, over
//   a filesystem that stacks, or where an answer may wait for a server;
// - if nothing speaks against it, it does end, unless something failed;
// - the kernel is asked at most once, never once the mount is gone, and only
//   where its answer counts; that it could not be asked is said, once, and that
//   a program has the file open is not;
// - a file whose hold does not end is not read, and stays as it is: its rows,
//   its entry and its descriptor;
// - of one whose hold ends, all that a last FORGET does holds
//   (written_forgotten.h): it is read once, through its own descriptor, by a
//   snapshot taken after its guard advanced; one transaction records that and
//   ends the hold; its row is marked as one that may have been stored to
//   unseen, unless it is as its last release found it and has no capability;
//   and if something failed the file stays a written one, with its rows as they
//   were;
// - the cache's invariant (cache_invariant.h) holds after it, if it did before,
//   for any rows of the file, of the database and of what a power cut leaves of
//   it, and also at each commit what the next start relies on.
//
// Assumed: the invariant, and what harness_forget.cc does.
//
// Not covered: a commit that fails but is durable; a file of which more may
// change unseen on a server (Context::files_unseen); several files, which go in
// one transaction; another id than this one, whose hash crux would have to
// follow; the other steps of the stop (harness_stop.cc); that each stub is what
// its function does.

#include <cstddef>
#include <optional>

#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/mounts_below.h"
#include "dcfs/written_files.h"
#include "tools/parser_proof/forget_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/written_forgotten.h"
#include "tools/parser_proof/written_stop_ghost.h"

namespace dcfs {

// NOLINTNEXTLINE(misc-use-internal-linkage): Expose<> below befriends it here.
struct EndHoldsTag {};
constexpr auto MemberOf(EndHoldsTag);
template struct Expose<EndHoldsTag, &DirCacheFS::EndHoldsNothingCanStoreTo>;

namespace {

struct Stop {
  Before before;
  bool held_open = false;
  std::optional<WrittenFiles::StoreFields> released;
  bool mount_gone = false;
  // Whether nothing speaks against the hold's end but what the kernel may say.
  bool may_end = false;
};

Stop AnyStop(World &world) {
  DirCacheFS &fs = world.fs();
  Stop stop;
  stop.before = AnyFile(world.ctx(), fs, world.device(), Either("open"));
  if (stop.before.written) {
    stop.held_open = Either("held-since-a-close");
    if (stop.held_open) {
      Check(Written(fs)
                .Hold(AnswerMark(world.ctx().answers, kId), kId,
                      NewDescriptor(world.ctx()))
                .ok(),
            "no-room");
    }
    if (Either("released")) {
      stop.released = WrittenFiles::StoreFields::Of(AnyStatx());
      ReleasedBefore(fs, *stop.released);
    }
  }
  stop.mount_gone = Either("mount-gone");
  if (stop.mount_gone) fs.NoteMountGone();
  bool from_memory = Either("answers-from-memory");
  world.ctx().filesystem.inode_answers_from_memory = from_memory;
  bool dead = Either("kept-for-a-dead-connection");
  if (dead) world.ctx().dead_held.insert(kId);
  StackDepth depth{.at_least = static_cast<int>(Any32("depth")),
                   .exact = Either("exact")};
  OptionsOf(fs).backing_stack_depth = depth;
  stop.may_end = stop.held_open && !stop.before.held_on && !dead &&
                 from_memory && depth.exact && depth.at_least == 0;
  stop.before.kernel = g_open.kernel;
  g_open.failed = false;
  return stop;
}

void CheckAsAtFirst(DirCacheFS &fs, const Stop &stop) {
  Check(Written(fs).Contains(kId) == stop.before.written, "written-gone");
  Check(Written(fs).Holds(kId) == stop.held_open, "held-gone");
  Check(g_open.kernel.fds == stop.before.kernel.fds, "descriptors");
  Check(g_open.statxes == 0 && !g_forget.guard_advanced, "read-though-held");
  Check(g_open.exists == stop.before.exists &&
            g_open.held == stop.before.held && !g_open.recorded.store &&
            !g_open.recorded.attrs,
        "rows-changed");
}

void Prove() {
  World world;
  DirCacheFS &fs = world.fs();
  Stop stop = AnyStop(world);

  Request state;
  (fs.*MemberOf(EndHoldsTag()))(state);

  bool asks = stop.may_end && !stop.mount_gone;
  Check(g_written_stop.asked == (asks ? 1 : 0), "asked");
  Check(g_written_stop.warned == (g_written_stop.ask_failed ? 1 : 0), "said");
  if (stop.may_end && (stop.mount_gone || g_written_stop.none_left)) {
    CheckWrittenForgotten(fs, stop.before, stop.held_open, stop.released);
    Check(g_open.statxes <= 1, "read-twice");
    Check(!Written(fs).Holds(kId) &&
              g_open.kernel.open == stop.before.kernel.open - 1,
          "descriptor-left");
  } else {
    CheckAsAtFirst(fs, stop);
  }
  CheckTheInvariant(fs, stop.before);
#ifdef VACUITY_ACCEPT
  if (g_written_stop.none_left && g_open.recorded.attrs && !g_open.held) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (g_written_stop.asked == 1 && g_open.held) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
