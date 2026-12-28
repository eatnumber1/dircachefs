// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The counts of a file's opens (dcfs/dir_cache_fs.cc: Open, as it is, with
// OpenInode, MakeBackingFile, ReopenToWrite, CountWriter, BeginWriting,
// GiveBackFailedOpen, HoldForReading, FileHolds::Reconcile and
// dcfs/open_files.cc), for crux-llvm, over the stubs of the descriptors, of the
// registration for passthrough, of the metadata cache and of the reply
// (open_stubs.cc).
//
// Proved, whatever fails, for any flags, for the first open of a file and for
// one beside any number of others, of which any number may write:
// - a granted open is counted once, among the writers exactly if it may write;
//   it has its handle's entry, and the reply names the registration there is;
// - a failed one is counted nowhere, its handle has no entry, the registration
//   is as it was, and so is the hold's row, unless the open found the object
//   gone: then both its rows are;
// - dcfs has open the descriptor that the opens share and at most one to write
//   with, the latter only while there is a writer, and nothing else: none is
//   lost and none is closed twice;
// - a granted open for writing leaves one to write with where dcfs needs it: if
//   the file has no passthrough, or if a close tells of failed writes;
// - one that may write opens no descriptor beside a writer's where the file's
//   flags can refuse none (its close would be told the writers' errors), and
//   beside other opens it writes the database in its phase 1 alone, once;
// - the file is in Context::open_for_write exactly while an open may write, and
//   in Context::open_files while one is there;
// - a granted open of a file with a row has its hold's row, or, if none may
//   write, the file is in Context::unmarked_holds, and the next start is told
//   of it by the cache's mark, durably gone (dcfs/cache_mark.h), or, beside
//   other opens, by a mutation's row, or need not be told, as no read moves an
//   access time;
// - one that may write has marked the file before (BeginWrites), then dropped
//   the kernel's attributes, and has made it a written file, but for a removed
//   object, whose row, if it is back, ReinstateInode marked;
// - nothing looks for the request's interrupt.
//
// An open whose reply fails stays counted: the connection is gone then, and no
// release comes for any open (EndOpensNoProgramHas ends them).
//
// Assumed, by reading dcfs: a file open for writing, or a removed object whose
// row is back, has its hold's row (BeginWrites, ReinstateInode); fewer than
// 2^30 opens.
//
// Not covered:
// - Create, Tmpfile and their undo;
// - whether the reply asks for no FLUSH, which is held by
//   DirCacheFSTest.OnlyACloseThatCanTellAnErrorIsFlushed, and for a create's
//   and an O_TMPFILE's by
//   DirCacheFSTest.TmpfileAndCreateRepliesCarryTheirOpenPart;
// - a dcfs without a mark (Context::mark is null), as a unit test has;
// - the flags that a descriptor is opened with, and which writer's is kept
//   (O_APPEND, access mode 3);
// - what else an open remembers: before_writes, write_errors_seen, sync_flags,
//   source_read_only_at_start;
// - Context::unmarked_holds after a failed open, or when it need not have the
//   file;
// - another id than this one, whose hash crux would have to follow;
// - that each stub is what its function does.

#include <fcntl.h>

#include <cstdint>

#include "absl/status/status.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/protocol_events.h"
#include "fusewire/fuse_request.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {
namespace {

void CheckGranted(DirCacheFS &fs, const Before &before, const SharedFd &now,
                  bool writes) {
  Check(now.refs == before.refs + 1, "refs");
  Check(now.writable_refs == before.writable_refs + (writes ? 1 : 0),
        "writable-refs");
  auto entry = Opens(fs).find(g_open.handle);
  Check(entry != Opens(fs).end(), "no-handle");
  if (entry != Opens(fs).end()) {
    Check(entry->second.ino == kId && entry->second.writable == writes,
          "the-handles-file");
  }
  Check(g_open.with_backing_id == g_open.kernel.registered,
        "reply-registration");
  if (g_open.exists && !g_open.held) {
    Check(!writes && (g_open.mark_gone || before.reads_move_nothing ||
                      (before.refs > 0 && g_open.mutation_row)),
          "granted-without-a-hold");
    Check(UnmarkedHolds(fs).contains(kId), "missing-hold-not-kept");
  }
  if (!writes) return;
  Check(before.removed || g_open.marked, "not-marked");
  Check(before.removed || Written(fs).Contains(kId), "not-a-written-file");
  Check(g_open.phase_1s == (before.removed ? 0 : 1), "phase-1-not-once");
  Check(g_open.dropped && g_open.marked_when_dropped == g_open.marked,
        "dropped-before-the-mark");
}

void CheckFailed(DirCacheFS &fs, const Before &before, const SharedFd &now) {
  Check(now.refs == before.refs && now.writable_refs == before.writable_refs,
        "failed-open-counted");
  Check(Opens(fs).empty(), "failed-opens-handle");
  Check(g_open.kernel.registered == before.kernel.registered,
        "failed-registration");
  Check(Written(fs).Contains(kId) == before.written, "failed-written-file");
  // (One that joins others may write a row that was missing.)
  bool forgotten = !g_open.exists && !g_open.held;
  Check(g_open.held == before.held || forgotten ||
            (before.refs > 0 && g_open.held),
        "failed-opens-hold");
}

void Prove() {
  World world;
  DirCacheFS &fs = world.fs();
  Before before = AnyFile(world.ctx(), fs, world.device(), OTHERS);
  bool had_write_fd = SharedFdOf(fs, kId).write_fd != SharedFd::WriteFd::kNone;
  g_open.begins = g_open.reopens = 0;

  Storage<FuseRequest> request;
  uint32_t flags = Any32("open-flags");
  bool writes = (flags & O_ACCMODE) != O_RDONLY;
  absl::Status answer = fs.Open(request.value, kId, {.flags = flags});

  SharedFd now = SharedFdOf(fs, kId);
  bool granted = g_open.replies > 0;
  Check(g_open.replies == 1 || !answer.ok(), "no-reply");
  if (granted) {
    CheckGranted(fs, before, now, writes);
  } else {
    CheckFailed(fs, before, now);
  }
  if (OTHERS && writes) {
    Check(!had_write_fd || world.ctx().filesystem.has_inode_flags ||
              g_open.reopens == 0,
          "opened-beside-a-writer");
    // Phase 1 (BeginWrites) writes the hold's row.
    Check(g_open.begins == 0 || !granted, "written-twice");
  }
  Check(now.held == (now.refs > 0), "entry");
  bool has_write_fd = now.write_fd != SharedFd::WriteFd::kNone;
  // (One of access mode 3 may not write.)
  bool wants_one =
      granted && writes && (flags & O_ACCMODE) != O_ACCMODE &&
      (!g_open.kernel.registered || world.ctx().filesystem.flushes_at_close);
  Check(has_write_fd || !wants_one, "no-write-descriptor");
  Check(!has_write_fd || now.writable_refs > 0, "write-descriptor");
  Check(g_open.kernel.open == (now.held ? 1 : 0) + (has_write_fd ? 1 : 0) +
                                  (before.removed ? 1 : 0),
        "descriptors");
  Check(OpenForWrite(fs).contains(kId) == (now.writable_refs > 0),
        "open-for-write");
  Check(OpenFilesHeld(fs).contains(kId) == (granted || before.held_on),
        "open-files");
#ifdef VACUITY_ACCEPT
  if (answer.ok() && writes) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!granted && writes && g_open.phase_1_failed) {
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
