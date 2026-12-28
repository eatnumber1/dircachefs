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
//   object that has no row;
// - each failure that no reply tells of, and that the kernel or the server
//   refuses what dcfs does without, is a line of the log, once, at its level,
//   with the inode and the error, but that the mark cannot be removed is said
//   once a minute at most; nothing else is logged. (The lines of passthrough,
//   of root and of the mark are of no inode, and of data that was not written
//   the error is not compared);
// - the cache's invariant (cache_invariant.h) holds after it, if it did before,
//   for any rows of the file, of the database and of what a power cut leaves of
//   it, and also at each commit what the next start relies on;
// - nothing looks for the request's interrupt.
//
// An open whose reply fails stays counted: the connection is gone then, and no
// release comes for any open (EndOpensNoProgramHas ends them).
//
// Assumed: the invariant, but that an open may lack its hold's row; fewer than
// 2^30 opens.
//
// Not covered:
// - Create, Tmpfile and their undo;
// - a commit that fails but is durable;
// - a file of which more may change unseen on a server (Context::files_unseen,
//   a suspect file: MayStoreUnseen);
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

#include <array>
#include <cerrno>
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/protocol_events.h"
#include "fusewire/fuse_request.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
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
  // (A removed object may have a row only if it was given back.)
  bool without_a_row =
      before.removed && !RemovedObjects(fs).identities().Reinstated(kId);
  Check(g_open.phase_1s == (without_a_row ? 0 : 1), "phase-1-not-once");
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

// What an open may log.
enum class Line : uint8_t {
  kOff,
  kFileRefused,
  kUncompared,
  kRootRefused,
  kNotOpened,
  kUnrecorded,
  kHoldUnwritten,
  kUnheard,
  kUndropped,
};
using enum Line;
// The seconds between two of the lines that are limited.
constexpr int kMinute = 60;
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kInfo,
     .begins = "the kernel left FUSE passthrough off for this connection"},
    {.level = LogLevel::kInfo,
     .begins = "the kernel refused passthrough for a backing file"},
    {.level = LogLevel::kWarning,
     .begins = "inode ",
     .says = "could not read the attributes before the first open for writing"},
    {.level = LogLevel::kError,
     .begins = "the NFS server refuses root what dcfs has to do as root: "
               "export SOURCE with no_root_squash"},
    {.level = LogLevel::kWarning,
     .begins = "a file is not opened, as the cache can neither record"},
    {.level = LogLevel::kWarning,
     .begins = "the cache cannot record that a file is open for reading"},
    {.level = LogLevel::kWarning, .begins = "the held_inodes row of inode "},
    {.level = LogLevel::kWarning, .begins = "data of inode "},
    {.level = LogLevel::kError, .begins = ": the drop of inode "},
});

// The line is there, once, and with what failed, exactly if something failed
// (`status`) and `may` be said.
void CheckLine(Line line, uintptr_t status, bool may,
               const void *absl_nonnull check) {
  const WrittenLine &written = LineOf(line);
  bool said = status != 0 && may;
  Check(written.times == (said ? 1 : 0), check);
  Check(!said || written.status == status, "line-of-another-failure");
}

int ErrnoOf(uintptr_t status) {
  return status == 0
             ? 0
             : StatusToErrno(*reinterpret_cast<const absl::Status *>(&status));
}

// Those that name the file name this one.
void CheckNamed(Line line) {
  Check(LineOf(line).times == 0 || LineOf(line).number == kId,
        "line-of-another-inode");
}

// What the file was before the open, for what is logged of it.
struct Quiet {
  bool warned = false;
  bool checks_the_requester = false;
  bool unmarked = false;
};

void CheckLog(DirCacheFS &fs, const Before &before, const Quiet &quiet,
              const decltype(DirtyState::write_errors) &write_errors) {
  bool off = ErrnoOf(g_open.not_registered) == EPERM;
  CheckLine(kOff, g_open.not_registered, off, "passthrough-off-not-said");
  CheckLine(kFileRefused, g_open.not_registered, !off,
            "refused-passthrough-not-said");
  CheckLine(kUncompared, g_open.unread, !quiet.warned, "uncompared-not-said");
  CheckLine(
      kRootRefused, g_open.not_reopened,
      quiet.checks_the_requester && ErrnoOf(g_open.not_reopened) == EACCES,
      "refused-root-not-said");
  Check(g_open.mark_left == 0 || g_open.log_every == kMinute,
        "not-opened-not-once-a-minute");
  CheckLine(kNotOpened, g_open.mark_left, g_open.logs_now,
            "not-opened-not-said");
  CheckLine(kUnrecorded, g_open.unheld, g_open.marks_removed != 0,
            "unrecorded-open-not-said");
  // (A first open that keeps the file unmarked says kUnrecorded.)
  bool newly_unmarked = UnmarkedHolds(fs).contains(kId) && !quiet.unmarked;
  CheckLine(kHoldUnwritten, g_open.unheld, OTHERS && newly_unmarked,
            "unwritten-hold-not-said");
  Check(LineOf(kUnheard).times == g_open.failed_writes_marked,
        "unheard-not-said");
  CheckLine(kUndropped, g_open.undropped, true, "undropped-not-said");
  for (Line line : {kUncompared, kHoldUnwritten, kUnheard, kUndropped}) {
    CheckNamed(line);
  }
  // bedrock says each other close that failed; that of the descriptor to write
  // a removed object with is kept for its fsyncs instead (NoteWriteError).
  bool noted = before.removed && write_errors.contains(kId);
  int closes = g_log.others + g_open.failed_writes_marked + (noted ? 1 : 0);
  Check(closes == g_open.failed_closes, "another-line");
}

// Those that are open are the file's own, and what a removal has.
void CheckDescriptors(const Before &before, const SharedFd &now,
                      bool has_write_fd) {
  Check(g_open.kernel.open == (now.held ? 1 : 0) + (has_write_fd ? 1 : 0) +
                                  (before.removed ? 1 : 0) +
                                  (before.refused_holds ? 1 : 0),
        "descriptors");
}

void Prove() {
  World world;
  DirCacheFS &fs = world.fs();
  // (An open that joins others also mends what a hold of theirs lacks.)
  Before before = AnyFile(world.ctx(), fs, world.device(), OTHERS,
                          /*without=*/"open-without-a-hold");
  bool had_write_fd = SharedFdOf(fs, kId).write_fd != SharedFd::WriteFd::kNone;
  g_open.begins = g_open.reopens = 0;
  g_open.not_registered = 0;
  g_open.unheld = 0;
  Quiet quiet = {.warned = Either("warned-within-the-minute"),
                 .checks_the_requester = Either("checks-the-requester"),
                 .unmarked = UnmarkedHolds(fs).contains(kId)};
  world.ctx().filesystem.checks_the_requester = quiet.checks_the_requester;
  if (quiet.warned) {
    world.ctx().last_uncached_warning = absl::UnixEpoch();
  }
  g_open.failed_closes = 0;
  g_log = {.named = kLines};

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
  CheckLog(fs, before, quiet, world.ctx().dirty.write_errors);
  Check(now.held == (now.refs > 0), "entry");
  bool has_write_fd = now.write_fd != SharedFd::WriteFd::kNone;
  // (One of access mode 3 may not write.)
  bool wants_one =
      granted && writes && (flags & O_ACCMODE) != O_ACCMODE &&
      (!g_open.kernel.registered || world.ctx().filesystem.flushes_at_close);
  Check(has_write_fd || !wants_one, "no-write-descriptor");
  Check(!has_write_fd || now.writable_refs > 0, "write-descriptor");
  CheckDescriptors(before, now, has_write_fd);
  Check(OpenForWrite(fs).contains(kId) == (now.writable_refs > 0),
        "open-for-write");
  Check(OpenFilesHeld(fs).contains(kId) == (granted || before.held_on),
        "open-files");
  CheckTheInvariant(fs, before);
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
