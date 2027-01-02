// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The open that a create makes, and its undo (dcfs/dir_cache_fs_opens.cc:
// Create, as it is, with CountCreatedOpen, HoldCreatedOpen, MakeBackingFile,
// ReopenToWrite, BeginWriting, GiveBackFailedOpen, FileHolds::Reconcile and
// dcfs/open_files.cc), for crux-llvm, over the stubs of the file's making, of
// the descriptors, of the registration for passthrough, of the metadata cache
// and of the reply (make_stubs.cc, open_stubs.cc). Of a file that nobody else
// has open GiveBackFailedOpen is a stub too (give_back_stub.cc): what it finds
// is checked, and what it leaves, which is then not looked at here, is proved
// by harness_give_back.cc.
//
// Proved, whatever fails, for any flags, for a file that dcfs has not open and
// for one that has any number of opens already (a link that was made behind
// dcfs has the name), of which any number may write:
// - a create that is replied is counted once as an open, among the writers
//   exactly if it may write; it has its handle's entry, and the reply names the
//   file and the registration there is; the kernel's lookup is counted if the
//   reply was sent; what it is told of and its FLUSH are as an open's
//   (harness_open_file.cc), and the first open syncs as O_SYNC or O_DSYNC asks;
// - a failed one is counted nowhere, its handle has no entry, the registration
//   is as it was, and the file is held only if it was or if its hold's row
//   could not be put right; no hold's row is left that nothing in dcfs answers
//   for;
// - dcfs has open the descriptor that the opens share and at most one to write
//   with, the latter only while there is a writer, and nothing else: none is
//   lost and none is closed twice;
// - the file is in Context::open_for_write exactly while an open may write;
// - a replied create of a file has the hold's row; one that only reads may be
//   without it, but then dcfs keeps the hold as unmarked, and the cache's mark
//   is durably gone, or no read moves an access time, or the open joined others
//   and a mutation's row is there;
// - one that may write has marked the file before the reply, and made it a
//   written file;
// - the cache's invariant (cache_invariant.h) holds after it, if it did before,
//   for any rows of the file, of the database and of what a power cut leaves of
//   it, and also at each commit what the next start relies on.
//
// A create that fails after its phase 1 leaves the file among the written ones,
// with its hold's row, though the kernel may not know the inode. Its attributes
// are then asked of the backing until a lookup's FORGET or the next start
// (F3243).
//
// Assumed: the invariant, but that an open may lack its hold's row; dcfs has
// nothing of a file that has no row; the file is no removed object; fewer than
// 2^30 opens.
//
// Not covered: CreateChild itself; an id that is given again, where ids come
// from inode numbers, so that the disk may still have an older file's row of it
// (InsertNewRow); a commit that fails but is durable; a removed object that a
// link made behind dcfs gave the name (its row comes back with a hold:
// ReinstateInode); which error a failed create is answered with;
// Context::unmarked_holds after another create; the sync_flags of a create
// beside other opens (CheckItsSyncFlags says why); a dcfs without a
// mark (Context::mark is null), as a unit test has; another id than this one,
// whose hash crux would have to follow; that each stub is what its function
// does.

#include <fcntl.h>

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

// Where crux has three runs, for its time: which creates this one is for. 0:
// those that may write, of a file that is there already; 1: those that only
// read; 2: those that may write, of a new file. Else a run has all, and a
// writer is the rarer.
#ifdef PART
// One for each of these: with fewer `parts` (create_first, BUILD.bazel) a case
// would have no run.
constexpr int kRuns = 3;
static_assert(PARTS == kRuns);
constexpr bool kWrites = PART != 1;
#else
[[maybe_unused]] constexpr bool kWrites = true;
#endif

void CheckReplied(const Context &ctx, DirCacheFS &fs, const Before &before,
                  const SharedFd &now, uint32_t flags) {
  bool writes = (flags & O_ACCMODE) != O_RDONLY;
  Check(now.refs == before.refs + 1, "refs");
  Check(now.writable_refs == before.writable_refs + (writes ? 1 : 0),
        "writable-refs");
  auto entry = Opens(fs).find(g_open.handle);
  Check(entry != Opens(fs).end(), "no-handle");
  if (entry != Opens(fs).end()) {
    Check(entry->second.ino == kId && entry->second.writable == writes,
          "the-handles-file");
    CheckWhatItKeeps(ctx, entry->second);
    if (!OTHERS) CheckItsSyncFlags(entry->second, flags);
  }
  Check(g_open.with_backing_id == g_open.kernel.registered,
        "reply-registration");
  Check(OpenFilesHeld(fs).contains(kId), "replied-with-no-hold");
  if (!g_open.held) {
    Check(!writes && (g_open.mark_gone || g_make.needs_no_row),
          "replied-with-no-hold");
    Check(UnmarkedHolds(fs).contains(kId), "missing-hold-not-kept");
  }
  Check(!writes || Written(fs).Contains(kId), "not-a-written-file");
}

void CheckFailed(DirCacheFS &fs, const Before &before, const SharedFd &now) {
  Check(now.refs == before.refs && now.writable_refs == before.writable_refs,
        "failed-create-counted");
  Check(Opens(fs).empty(), "failed-creates-handle");
  Check(g_open.kernel.registered == before.kernel.registered,
        "failed-registration");
  bool held = OpenFilesHeld(fs).contains(kId);
  Check(held || !before.held_on, "others-hold-ended");
  Check(!held || before.held_on || g_open.reconcile_failed,
        "failed-creates-hold");
  Check(!g_open.held || before.held || held || Written(fs).Contains(kId),
        "hold-row-of-nothing");
}

// After the stub of the undo a create has only its answer to make.
void CheckGivenBack(DirCacheFS &fs, const absl::Status &answer) {
  Check(!answer.ok() && g_open.replies == 0, "replied-though-undone");
  Check(!LookupCounts(fs).contains(kId), "lookup");
  Check(Written(fs).Contains(kId) == g_make.was_written &&
            g_open.begins == g_make.begins,
        "changed-after-the-undo");
  Check(Opens(fs).empty() && OpenFilesHeld(fs).contains(kId),
        "changed-after-the-undo");
}

void CheckRefuseIsReached([[maybe_unused]] bool writes) {
#ifdef VACUITY_REFUSE
  bool found = g_open.replies == 0 && writes == kWrites &&
               (writes ? g_open.marked : g_make.given_back);
  Check(!found, "vacuity-refuse");
#endif
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  World world;
  DirCacheFS &fs = world.fs();
  // (An open that joins others also mends what a hold of theirs lacks.)
  Before before = AnyFile(world.ctx(), fs, world.device(), OTHERS,
                          /*without=*/"open-without-a-hold");
  Assume(!before.removed);
  // One that has a name has a link (so that no delete of its row is refused).
  Assume(!before.exists || g_open.links_there != 0);
  // Of a new file dcfs has nothing.
  Assume(before.exists ||
         !(before.refs > 0 || before.held_on || before.written ||
           before.refused || g_open.mutation_row || g_open.store_row ||
           g_open.on_disk.exists));

  NamedRequest request;
  uint32_t flags = Any32("open-flags");
  bool writes = (flags & O_ACCMODE) != O_RDONLY;
#ifdef PART
  Assume(writes == kWrites);
  Assume(!writes || before.exists == (PART == 0));
#endif
  g_make.only_reads = !writes;
  g_make.needs_no_row =
      before.reads_move_nothing || (before.refs > 0 && g_open.mutation_row);
  g_make.reads_move_nothing = before.reads_move_nothing;
  g_make.held_on = before.held_on;
  absl::Status answer =
      fs.Create(state, request.value(), kParent, {.name = "f", .flags = flags});
  CheckRefuseIsReached(writes);
  Check(!g_make.made || g_make.said_writable == writes, "made-for-writing");
  if (g_make.given_back) {
    CheckGivenBack(fs, answer);
    return;
  }

  SharedFd now = SharedFdOf(fs, kId);
  bool replied = g_open.replies > 0;
  Check(g_open.replies == 1 || !answer.ok(), "no-reply");
  if (replied) {
    CheckReplied(world.ctx(), fs, before, now, flags);
  } else {
    CheckFailed(fs, before, now);
  }
  Check(LookupCounts(fs).contains(kId) == answer.ok(), "lookup");
  Check(now.held == (now.refs > 0), "entry");
  bool has_write_fd = now.write_fd != SharedFd::WriteFd::kNone;
  Check(!has_write_fd || now.writable_refs > 0, "write-descriptor");
  Check(g_open.kernel.open == (now.held ? 1 : 0) + (has_write_fd ? 1 : 0),
        "descriptors");
  Check(OpenForWrite(fs).contains(kId) == (now.writable_refs > 0),
        "open-for-write");
  CheckTheInvariant(fs, before);
#ifdef VACUITY_ACCEPT
  bool found_accept = answer.ok() && writes == kWrites;
  Check(!found_accept, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
