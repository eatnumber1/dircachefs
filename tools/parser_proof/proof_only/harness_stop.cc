// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The opens that are left at a stop (dcfs/dir_cache_fs.cc: Destroy, as it is,
// with EndPassthrough, EndOpensNoProgramHas, NoProgramHasOpen, HearWriteError,
// EndLastOpen, HoldUntilForget, KeepHolds, FileHolds::Reconcile and
// dcfs/open_files.cc), for crux-llvm, over the stubs of the descriptors, of the
// registration, of the metadata cache, of the question whether a file is open,
// and of the steps of DESTROY that are not about opens (open_stubs.cc,
// stop_stubs.cc).
//
// Proved, whatever fails, for a file with any number of opens, of which any
// number may write:
// - the opens are ended only if no program can have the file open: the mount is
//   gone, or the kernel said that no open file of it is left; never of a file
//   that is kept for a dead connection, nor where an answer may wait for a
//   server;
// - the kernel is asked only of a file whose opens were registered for
//   passthrough, with no filesystem stacked below, after the registration has
//   ended and after dcfs has closed the descriptors that the opens shared, so
//   that the answer is about programs alone; of such a file it is always asked,
//   unless the reopen of the descriptor or the open that asks failed;
// - a file that is kept for a dead connection, or where an answer may wait for
//   a server, is let be: nothing is reopened, heard of it or closed;
// - if no program can have the file open, its opens are ended, unless the last
//   record or the hold's row was refused: it has no entry, no handle and no
//   place in Context::open_files, and what the opens had is closed;
// - otherwise every open stays counted, with its handle, the file stays in
//   Context::open_files until the last step of DESTROY has recorded it, and its
//   hold has its row, an open's also if the file was open for writing, or is
//   among Context::unmarked_holds, which keeps the stop from being clean; also
//   if it is a removed object that a link named, which gets its row back in the
//   step before;
// - the file's writes end once (EndWrites), with a sync point due, before
//   anything is recorded of it and before the steps after the opens;
// - of a file open for writing whose opens may be ended, a failed write that no
//   program was told of is put in its row (none is put in a removed object's),
//   also one that failed until the last program closed it;
// - a written file whose opens are ended has a descriptor for the steps after,
//   unless the reopen for it failed or there is no room;
// - a file whose opens are ended has no open file of dcfs's left at the steps
//   after, one of which reads it: that end may give back blocks (xfs);
// - that the file stays open and this could not be recorded is said, once, at
//   ERROR, and that it could not be reopened at WARNING, both with its inode;
// - that the kernel could not be asked is said, once, and that a program has
//   the file open is not;
// - at the end dcfs has open the descriptors of the opens that stay, and
//   nothing else; no written file and no lookup is left;
// - what the next start relies on (cache_invariant.h, EachClauseOnDisk) holds
//   at each commit and at the end.
//
// And on NFS (the run with NFS), where dcfs keeps a removed file by a hidden
// name: all of that; and once, after the rest, dcfs comes to the hidden names,
// when it has nothing open of the file but its opens, if those stay
// (hidden_change_leave has what it does then).
//
// Assumed: the invariant, before; fewer than 2^30 opens. That a program's open
// is an open file of the backing file if it was registered is the kernel's
// (test/qemu/guest/kernel_facts_lease_test.cc).
//
// Not covered: a file whose row's delete was refused, and that is open again; a
// commit that fails but is durable; what the invariant says of a removed
// object's record, as no record is left at the end; other files' opens in the
// same tables, whose end a file that stays does not prevent
// (StopEndsHoldsTest.AnOpenWithNoRoomToAskStaysHeld); the end of the holds of
// files that are written and not open (EndHoldsNothingCanStoreTo), the refused
// deletes and the records of removed objects (ForgetEveryRecord), which are
// stubs here; a written file that lost a name (WrittenFiles::LostAName) or has
// a descriptor since an earlier close; another id than this one, whose hash
// crux would have to follow; that each stub is what its function does; and, on
// NFS, a delete that was refused and a removal that nobody could read
// (PendingDeletes), whose descriptors may be open yet when dcfs comes to the
// hidden names, and a late object (HiddenFiles::IsLate).

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/mounts_below.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/stop_ghost.h"
#ifdef NFS
#include "tools/parser_proof/nfs_file_ghost.h"
#endif

namespace dcfs {
namespace {

// Where crux has a run for each, for its time: whether the kernel may be asked
// who has the file open, and whether the first reopen succeeds. Else a run has
// all, and is asked for the ends of the first.
#ifdef PART
constexpr bool kAsks = PART % 2 == 1;
constexpr bool kReopens = PART < 2;
#else
[[maybe_unused]] constexpr bool kAsks = true;
[[maybe_unused]] constexpr bool kReopens = true;
#endif

constexpr uint64_t kHandle = 3;
// Those of DESTROY between the opens' end and KeepHolds.
constexpr int kStepsAfter = 3;

// What the stop finds, and which files it may let go of.
struct Stop {
  Before before;
  size_t max_held = 0;
  bool own_fd = false;
  bool has_write_fd = false;
  // A link gave the removed object a name: one of dcfs's, or one behind it that
  // a resolve found, which gave the row back.
  bool named = false;
  // Whether nothing speaks against an end of the opens, and whether the kernel
  // may be asked.
  bool may_end = false;
  bool may_ask = false;
  // The descriptors that are no O_PATH ones, a bit for each.
  uint32_t open_fds = 0;
};
Stop g_found;

// What a stop may log of a file that is open.
enum class Line : uint8_t { kUnrecorded, kNotReopened, kNotHeld };
using enum Line;
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kError,
     .begins = "Destroy: could not record that inode "},
    {.level = LogLevel::kWarning, .begins = "Destroy: could not reopen inode "},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not hold written inode "},
});

void CheckLog(bool held) {
  bool unrecorded = held && (g_open.hold_failed || g_open.reconcile_failed);
  Check(LineOf(kUnrecorded).times == (unrecorded ? 1 : 0),
        "unrecorded-hold-not-said");
  // The reopen of a file's descriptor, before the question who has it open or
  // for a written file.
  Check(LineOf(kNotReopened).times + LineOf(kNotHeld).times ==
            (g_open.reopen_failed ? 1 : 0),
        "failed-reopen-not-said");
  for (Line line : {kUnrecorded, kNotReopened, kNotHeld}) {
    Check(LineOf(line).times == 0 || LineOf(line).number == kId,
          "line-of-another-inode");
  }
}

void AnyStop(World &world) {
  DirCacheFS &fs = world.fs();
  g_found.max_held = Written(fs).max_held();
  g_found.before = AnyFile(world.ctx(), fs, world.device(), /*others=*/true);
  Assume(!g_found.before.refused);
  g_found.has_write_fd =
      SharedFdOf(fs, kId).write_fd != SharedFd::WriteFd::kNone;

  OpenFile open{.ino = kId, .writable = g_found.before.writable_refs > 0};
  g_found.own_fd = Either("own-descriptor");
  if (g_found.own_fd) {
    g_stop.own_fd = uint32_t{1} << static_cast<unsigned>(g_open.kernel.next_fd);
    open.own_fd = NewDescriptor(world.ctx());
  }
  Opens(fs).emplace(kHandle, std::move(open));
  if (Either("known-to-the-kernel")) LookupCounts(fs).emplace(kId, 1);

  if (g_found.before.removed) {
    bool by_dcfs = Either("named");
    RemovedObjects(fs).Find(kId)->second.named = by_dcfs;
    g_found.named = by_dcfs || RemovedObjects(fs).identities().Reinstated(kId);
  }

  g_stop.mount_gone = Either("mount-gone");
  if (g_stop.mount_gone) fs.NoteMountGone();
  bool from_memory = Either("answers-from-memory");
  world.ctx().filesystem.inode_answers_from_memory = from_memory;
  bool dead = Either("kept-for-a-dead-connection");
  if (dead) world.ctx().dead_held.insert(kId);
  StackDepth depth{.at_least = static_cast<int>(Any32("depth")),
                   .exact = Either("exact")};
  OptionsOf(fs).backing_stack_depth = depth;
  g_found.may_end = from_memory && !dead;
  g_found.may_ask = g_found.may_end && !g_stop.mount_gone &&
                    g_found.before.kernel.registered && depth.exact &&
                    depth.at_least == 0;
#ifdef PART
  Assume(g_found.may_ask == kAsks);
  g_open.first_reopen_fails = !kReopens;
#endif
  // (It begins true: Context.)
  world.ctx().dirty.any = false;
  g_open.failed = g_open.reopen_failed = false;
  g_open.reopens = 0;
  g_found.open_fds = g_open.kernel.fds & ~g_open.kernel.path_only;
}

void CheckEnded(DirCacheFS &fs) {
  Check(!Opens(fs).contains(kHandle), "handle-left");
  Check(!OpenFilesHeld(fs).contains(kId) && !g_stop.found.open_files,
        "open-files-left");
  bool writes = g_found.before.writable_refs > 0;
  Check(g_stop.records == (writes ? 0 : 1), "records");
  Check(g_stop.found.open_fds == 0, "open-at-its-last-read");
  if (!g_found.before.written) return;
  Check(g_stop.found.hold_row || !g_found.before.held, "written-hold-lost");
  Check(g_stop.found.written_holds || g_open.reopen_failed ||
            g_found.max_held == 0,
        "written-not-held");
}

void CheckKept(DirCacheFS &fs) {
  SharedFd now = SharedFdOf(fs, kId);
  Check(now.refs == g_found.before.refs &&
            now.writable_refs == g_found.before.writable_refs,
        "counts");
  Check(Opens(fs).contains(kHandle), "handle");
  Check(OpenFilesHeld(fs).contains(kId) && g_stop.found.open_files,
        "open-files");
}

void CheckWriteErrors() {
  const Before &before = g_found.before;
  Check(g_open.failed_writes_marked ==
            (before.removed ? 0 : g_stop.failed_writes),
        "failed-write-not-marked");
  if (before.writable_refs == 0) return;
  if (g_found.may_end && g_stop.mount_gone) {
    Check(g_stop.heard == 1, "write-errors-not-heard");
  }
  if (g_stop.none_left) {
    Check(g_stop.heard == 2 && g_stop.heard_of_reader == 1,
          "write-errors-not-heard-of-the-reader");
  }
}

void CheckTheOpens(DirCacheFS &fs) {
  bool ended = !SharedFdOf(fs, kId).held;
  bool none = g_found.may_end && (g_stop.mount_gone || g_stop.none_left);
  Check(!ended || none, "ended-though-a-program-may-have-it");
  Check(ended || !none || g_stop.found.hold_failed, "not-ended");
  Check(!g_stop.asked || g_found.may_ask, "asked-though-no-answer-counts");
  Check(g_stop.asked || !g_found.may_ask || g_stop.found.ask_failed,
        "not-asked");
  Check(g_stop.warned == (g_stop.lease_failed || g_stop.reader_failed ? 1 : 0),
        "said");
  Check(g_found.may_end || (g_stop.found.reopens == 0 && g_stop.heard == 0 &&
                            g_stop.found.open_fds == g_found.open_fds),
        "touched-though-it-may-wait");
  bool writes = g_found.before.writable_refs > 0;
  Check(g_stop.found.writes_ended == (writes ? 1 : 0), "writes-end-late");
  Check(g_stop.found.written == g_found.before.written, "written");
  Check(g_stop.found.removed == g_found.before.removed, "removed");
  if (ended) {
    CheckEnded(fs);
  } else {
    CheckKept(fs);
  }
  CheckWriteErrors();
}

void CheckAcceptIsReached([[maybe_unused]] const SharedFd &now,
                          [[maybe_unused]] bool writes) {
#ifdef VACUITY_ACCEPT
  bool ended =
      writes && !now.held && (kAsks ? g_stop.none_left : g_stop.mount_gone);
  bool ended_unopened =
      g_open.reopen_failed && (kAsks ? writes && now.held : !now.held);
  bool found_accept = kReopens ? ended : ended_unopened;
  Check(!found_accept, "vacuity-accept");
#endif
}

void CheckRefuseIsReached([[maybe_unused]] const SharedFd &now,
                          [[maybe_unused]] bool has_write_fd,
                          [[maybe_unused]] bool writes) {
#ifdef VACUITY_REFUSE
  bool kept = now.held && writes && (!kAsks || (g_stop.asked && !has_write_fd));
  bool kept_unopened = g_open.reopen_failed && !writes;
  bool found_refuse = kReopens ? kept : kept_unopened;
  Check(!found_refuse, "vacuity-refuse");
#endif
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  World world(Any64("max-held"));
  DirCacheFS &fs = world.fs();
#ifdef NFS
  PutHiddenFiles(world.ctx());
#endif
  AnyStop(world);

  g_log = {.named = kLines};
  fs.Destroy(state);

  SharedFd now = SharedFdOf(fs, kId);
  Check(g_stop.steps == kStepsAfter, "steps");
  CheckTheOpens(fs);
  CheckLog(now.held);
  if (now.held) {
    bool said = UnmarkedHolds(fs).contains(kId);
    Check(g_open.held || !g_open.exists || said, "kept-without-a-row");
    Check(g_found.before.writable_refs == 0 || !g_open.exists ||
              g_open.held_as_open || said,
          "writers-hold-not-an-opens");
  }
  bool has_write_fd = now.write_fd != SharedFd::WriteFd::kNone;
  bool own_fd = g_found.own_fd && now.held;
  int of_the_opens =
      (now.held ? 1 : 0) + (has_write_fd ? 1 : 0) + (own_fd ? 1 : 0);
  Check(g_open.kernel.open == of_the_opens, "descriptors");
#ifdef NFS
  Check(g_nfs_file.stops == 1, "hidden-names-left");
  Check(g_nfs_file.open_at_the_stop == of_the_opens, "removed-while-open");
#endif
  Check(!g_open.kernel.registered, "registration-left");
  Check(g_open.exists || !g_found.before.exists, "row-lost");
  Check(!g_open.exists || g_found.before.exists || g_found.named,
        "row-of-nothing");
  bool writes = g_found.before.writable_refs > 0;
  Check(g_open.writes_ended == (writes ? 1 : 0), "writes-ended");
  Check(!OpenForWrite(fs).contains(kId), "open-for-write");
  Check(!writes || world.ctx().dirty.any, "no-sync-point-due");
  Check(LookupCounts(fs).empty(), "lookups-left");
  Check(!Written(fs).Contains(kId), "written-left");
  CheckWhatTheNextStartReliesOn();
  CheckAcceptIsReached(now, writes);
  CheckRefuseIsReached(now, has_write_fd, writes);
}

}  // namespace

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
