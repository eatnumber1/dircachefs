// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The counts of a file's opens at a release (dcfs/dir_cache_fs_opens.cc:
// Release, as it is, with AttrsAtLastWriterEnd, HearWriteError,
// RecordReleasedXattrs, EndWriting, FileHolds::Reconcile, EndLastOpen,
// HoldUntilForget, RetireRemoved, RetiredInMemory, WrittenFiles and
// dcfs/open_files.cc), for crux-llvm, over the stubs of the descriptors, of the
// registration, of the metadata cache and of the record (open_stubs.cc,
// release_file_stubs.cc).
//
// Proved, whatever fails, for the release of any one of any number of opens, of
// which any number may write, with the counts that Open leaves
// (harness_open_file.cc):
// - the open is counted no more, nor among the writers if it could write, its
//   handle has no entry, and what the handle had open of its own is closed;
// - while an open is left the file has its entry, its registration, its place
//   in Context::open_files, and those of its row and its hold's row that it
//   had;
// - after the last one, none of the first two is left, and
//   Context::open_files has the file exactly if the last reader's record, or
//   the end of the last writer's hold, failed;
// - a writer's descriptor is there only while a writer is, and the file is in
//   Context::open_for_write exactly as long; the last writer's end is told once
//   (EndWrites), after the file and its extended attributes were read, and a
//   sync point is due then unless the file has the size and times that it had
//   before the first of the writers;
// - the file is asked for its attributes at the last release alone, once, and
//   not if a writer's is that of a removed object; for its extended ones when
//   the last writer goes, once at most, beside those that a reader's record may
//   read (FillReleasedAttrs); a release that is neither asks for nothing;
// - a last reader's writes one record to the database, and a last writer's that
//   of the extended attributes, once at most; no other transaction begins, but
//   for an empty one of a written file whose row is gone, and one that ends the
//   hold of a removed object;
// - of a writer's release, the extended attributes are recorded only if they
//   were read, by a snapshot that was taken before the read;
// - dcfs has open what it needs and nothing else: none is lost, none is closed
//   twice;
// - the file's row is deleted only at the last release, only if that read that
//   the file has no link, and then always, unless the delete is refused, which
//   is kept for another try, with the file's descriptor;
// - a delete that was refused before is tried no more once the row is deleted,
//   nor is a removal that nobody could read looked at again; otherwise both are
//   kept, with their descriptors;
// - if the row is deleted and the kernel still knows the inode, a removed
//   object's record has the descriptor to answer from; if it is not, a file
//   that was written has a descriptor until the last FORGET, unless the reopen
//   for it failed, a name of it went where that renames a held file
//   (WrittenFiles::LoseName), or there is no room, for any cap and any number
//   of other files that have one: then it has none;
// - the count of the files that have one is right afterwards;
// - the cache's invariant (cache_invariant.h) holds after it, if it did before,
//   for any rows of the file, of the database and of what a power cut leaves of
//   it, and also at each commit what the next start relies on;
// - what the release notes for the last FORGET to compare with has no store
//   before it that the row does not owe;
// - EndWriteErrors comes once, at the last release, and for a removed object no
//   failed write is noted after it; the reply is 0;
// - each failure, and that a written file finds no room to stay open, is a line
//   of the log, once, at its level, with the inode and the error, as no reply
//   tells of it; nothing else is logged. (Of data that was not written the
//   error is not compared, and that there is no room is said of no inode.)
//
// Assumed: the invariant; that a file's links go down behind dcfs, if at all,
// and not while the cache knows its attributes; fewer than 2^30 opens.
//
// And on NFS (the run with NFS), where dcfs keeps a removed file by a hidden
// name: all of that; the row also goes if it could be read before the release
// and counted no link, though the file's read counts a name that the client
// made; and once the row is gone, and the kernel does not know the inode, the
// file's hidden names go, when no descriptor of it is left
// (hidden_change_of_a_file has their removal, and what it logs is not in these
// stubs).
//
// Assumed there: only dcfs changes the file's links. So not covered is a late
// object (HiddenFiles::IsLate), whose links the last request of a killed run
// may still take away.
//
// Not covered: an open that comes while the release waits (end_last_open, and
// JoinedCloseTest); a commit that fails but is durable; a dead mount's reads
// (Context::files_unseen); Context::unmarked_holds after the release; other
// files' opens in the same tables (of the written ones that have a descriptor
// only the count is there); the opens that a dead connection leaves
// (EndOpensNoProgramHas); an unlinked file whose row could not be read, which
// stays; another id than this one, whose hash crux would have to follow; that
// each stub is what its function does.

#include <linux/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/release_counts_ghost.h"
#ifdef NFS
#include "tools/parser_proof/nfs_file_ghost.h"
#endif

namespace dcfs {
namespace {

constexpr uint64_t kHandle = 3;

// One of the cases that the runs are for: crux does not end in time on all of
// them together (proofs.bzl, `parts`).
struct Case {
  bool writable = false;
  // No other open is there.
  bool last = false;
  // The kernel has the inode's number. (Without a value: it may or may not.)
  std::optional<bool> known = std::nullopt;
  // The file is a written one. (So too.)
  std::optional<bool> written = std::nullopt;
};
constexpr auto kCases = std::to_array<Case>({
    {.writable = true, .last = true, .known = true, .written = true},
    {.writable = true, .last = true, .known = false},
    {.writable = false, .last = true, .known = true, .written = true},
    {.writable = false, .last = true, .known = true, .written = false},
    {.writable = false, .last = true, .known = false, .written = true},
    {.writable = false, .last = true, .known = false, .written = false},
    {.writable = true, .last = false},
    {.writable = false, .last = false},
    // Of a removed object.
    {.writable = true, .last = true, .known = true, .written = false},
});

// What the harness adds to the state of the file.
struct Released {
  bool writable = false;
  bool known = false;
  // The first of the writers there are found the file so.
  std::optional<struct statx> before_writes;
  // A name of the file went where that renames a held file.
  bool lost_a_name = false;
  // The file has a descriptor since an earlier close.
  bool holds = false;
  // How many other files have one, and the most files that may.
  size_t others_hold = 0;
  size_t max_held = 0;
  // A name of it went, and nobody could read it since.
  bool unread_removal = false;
  // It is among Context::unmarked_holds.
  bool unmarked = false;
};

// What earlier removals left of the file.
void AnyEarlierRemoval(World &world, Released &open) {
  DirCacheFS &fs = world.fs();
  open.unread_removal = Either("unread-removal");
  if (open.unread_removal) {
    UnreadRemovals(fs).emplace(kId, NewDescriptor(world.ctx()));
  }
}

// The open that is released, one of those there are.
Released AnyOpen(World &world, Before &before, const Case &which) {
  DirCacheFS &fs = world.fs();
  Released open;
  open.writable = which.writable;
  if (open.writable) {
    Assume(before.writable_refs > 0);
  } else {
    Assume(before.refs > before.writable_refs);
  }
  OpenFile file{.ino = kId, .writable = open.writable};
  if (Either("own-descriptor")) file.own_fd = NewDescriptor(world.ctx());
  Opens(fs).emplace(kHandle, std::move(file));
  std::optional<struct statx> &before_writes =
      BackingFiles(fs).find(kId)->second->before_writes;
  if (before.writable_refs > 0 && Either("seen-before-the-writes")) {
    open.before_writes = AnyStatx();
    before_writes = open.before_writes;
  } else {
    // Without a value. Its bytes are written all the same: the compiler loads
    // the fields that Release compares before it knows whether there are any,
    // and does not use them then, but crux calls the load of a byte that was
    // never written an error.
    before_writes.emplace();
    before_writes.reset();
  }
  open.max_held = Written(fs).max_held();
  open.others_hold = Any64("others-hold");
  Assume(open.others_hold <= open.max_held);
  HeldCount(fs) = open.others_hold;
  open.lost_a_name = Either("lost-a-name");
  open.holds = before.written && !open.lost_a_name &&
               open.others_hold < open.max_held && Either("held-since-a-close");
  if (open.lost_a_name) Written(fs).LoseName(kId);
  if (open.holds) {
    Check(Written(fs)
              .Hold(AnswerMark(world.ctx().answers, kId), kId,
                    NewDescriptor(world.ctx()))
              .ok(),
          "no-room");
  }
  AnyEarlierRemoval(world, open);
  open.known =
      which.known.has_value() ? *which.known : Either("known-to-the-kernel");
  if (open.known) {
    LookupCounts(fs).emplace(kId, 1);
  }
#ifdef PLANTED
  // (Most mistakes are found without these two, and many times as soon. The
  // others are the `needs_all` of the proof: proofs.bzl.)
  Assume(!before.refused && !open.unread_removal);
#endif
  before.kernel = g_open.kernel;
  // (It begins true: Context.)
  world.ctx().dirty.any = false;
  return open;
}

// Whether a refused delete of the file has a descriptor of it.
bool RefusedHolds(DirCacheFS &fs) {
  auto refused = RefusedDeletes(fs).find(kId);
  return refused != RefusedDeletes(fs).end() && refused->second.held != nullptr;
}

void CheckNoNewRefusal(DirCacheFS &fs, const Before &before) {
  Check(RefusedDeletes(fs).contains(kId) == before.refused, "row-of-no-link");
  Check(RefusedHolds(fs) == before.refused_holds, "earlier-refusal");
}

void CheckOneLeft(DirCacheFS &fs, const Before &before) {
  Check(g_open.kernel.registered == before.kernel.registered,
        "registration-of-the-others");
  Check(OpenFilesHeld(fs).contains(kId), "open-files-of-the-others");
  Check(g_open.exists == before.exists, "row-of-an-open-file");
  CheckNoNewRefusal(fs, before);
  Check(g_open.held || !before.held, "hold-of-an-open-file");
  Check(g_counts.records == 0 && g_counts.errors_ended == 0, "not-the-last");
}

void CheckLast(DirCacheFS &fs, const Before &before, const Released &open,
               bool writes_end) {
  Check(!g_open.kernel.registered, "registration-left");
  bool goes_on = (writes_end ? g_open.unheld : g_counts.unrecorded) != 0;
  Check(!OpenFilesHeld(fs).contains(kId) || goes_on, "open-files-left");
  Check(OpenFilesHeld(fs).contains(kId) || !goes_on, "hold-of-a-failure-ended");
  Check(g_counts.records == (open.writable ? 0 : 1), "records");
  Check(g_counts.errors_ended == 1, "write-errors-left");
  bool goes = before.exists && g_counts.unlinked && !g_counts.row_unread;
  Check(goes || !g_counts.deleted, "row-of-a-link");
  if (g_counts.deleted) {
    Check(!RefusedDeletes(fs).contains(kId), "deleted-yet-refused");
    Check(RemovedObjects(fs).Contains(kId) || !open.known,
          "removed-without-a-descriptor");
    Check(!Written(fs).Contains(kId), "deleted-yet-written");
    return;
  }
  Check(g_open.exists == before.exists, "row-lost");
  if (goes) {
    Check(RefusedDeletes(fs).contains(kId), "row-of-no-link");
    Check(RefusedHolds(fs), "refused-without-a-descriptor");
    return;
  }
  CheckNoNewRefusal(fs, before);
  if (!before.written) return;
  Check(g_open.held || !before.held, "written-hold-lost");
  bool may_hold = !open.lost_a_name && open.others_hold < open.max_held;
  Check(Written(fs).Holds(kId) || !may_hold || g_open.reopen_failed,
        "written-not-held");
  Check(!Written(fs).Holds(kId) || may_hold, "held-though-it-may-not");
}

bool SameTime(const struct statx_timestamp &a,
              const struct statx_timestamp &b) {
  return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

// After the last writer's release.
void CheckWritesEnd(const Context &ctx, const Before &before,
                    const Released &open, bool last) {
  Check(g_open.writes_ended == 1, "writes-ended");
  const struct statx &now = g_counts.stx;
  const std::optional<struct statx> &was = open.before_writes;
  bool same = last && g_counts.read && was.has_value() &&
              was->stx_size == now.stx_size &&
              SameTime(was->stx_mtime, now.stx_mtime) &&
              SameTime(was->stx_ctime, now.stx_ctime);
  Check(ctx.dirty.any || same, "no-sync-point-for-what-was-written");
  Check(ctx.dirty.any || ctx.dirty.some_left_out, "left-out-unsaid");
  Check(!before.removed || !g_counts.read, "read-of-a-removed-object");
}

// How often the file was asked, and the database written, beside the deletes.
void CheckCalls(const Before &before, bool last, bool writes_end) {
  int attrs = last && !(writes_end && before.removed) ? 1 : 0;
  Check(g_counts.attrs_asked == attrs, "attributes-asked");
  Check(g_counts.xattrs_asked <= (writes_end ? 1 : 0), "xattrs-asked");
  Check(g_counts.fills <= g_counts.xattrs_asked, "xattrs-recorded-twice");
  // (Without a row in `inodes` a written file's hold has none to write.)
  int transactions = writes_end && (!before.exists || before.removed) ? 1 : 0;
  Check(g_open.begins <= transactions, "written-for-nothing");
}

// What a release may log.
enum class Line : uint8_t {
  kDataUnwritten,
  kUnread,
  kXattrsUnrecorded,
  kReadersHoldUnwritten,
  kHoldUnwritten,
  kHoldUnended,
  kUnrecorded,
  kNotHeld,
  kRowUnread,
  kUndeleted,
  kNoRoom,
};
using enum Line;
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kWarning, .begins = "data of inode "},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not read the attributes of inode "},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not record the xattrs of written inode "},
    {.level = LogLevel::kError,
     .begins = "Release: could not record that inode "},
    {.level = LogLevel::kWarning, .begins = "the held_inodes row of inode "},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not end the hold of inode "},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not record the attributes of inode "},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not hold written inode "},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not read the cached attributes of "},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not delete the row of unlinked inode "},
    {.level = LogLevel::kWarning, .begins = "Release: "},
});

// A line is there, once and of the file, exactly if `said`.
void CheckLine(Line line, bool said, const void *absl_nonnull check) {
  const WrittenLine &written = LineOf(line);
  Check(written.times == (said ? 1 : 0), check);
  Check(!said || written.number == kId, "line-of-another-inode");
}
// And tells the failure `status`, if that is one.
void CheckTold(Line line, uintptr_t status, const void *absl_nonnull check) {
  CheckLine(line, status != 0, check);
  Check(status == 0 || LineOf(line).status == status,
        "line-of-another-failure");
}

// (Its number is not the inode's.)
void CheckRoomLine(bool said) {
  Check(LineOf(kNoRoom).times == (said ? 1 : 0), "no-room-not-said");
}

void CheckLog(const Before &before, const Released &open, bool last,
              bool writes_end) {
  CheckTold(kUnread, g_counts.unread, "unread-not-said");
  CheckTold(kXattrsUnrecorded, g_counts.xattrs_unrecorded,
            "xattrs-unrecorded-not-said");
  CheckTold(kUnrecorded, g_counts.unrecorded, "unrecorded-not-said");
  CheckTold(kRowUnread, last ? g_counts.row_unread_as : 0,
            "row-unread-not-said");
  CheckTold(kUndeleted, g_counts.undeleted, "undeleted-not-said");
  CheckLine(kDataUnwritten, g_open.failed_writes_marked > 0,
            "data-unwritten-not-said");
  uintptr_t unheld = writes_end ? g_open.unheld : 0;
  CheckTold(kReadersHoldUnwritten, last ? 0 : unheld, "readers-hold-not-said");
  CheckTold(kHoldUnwritten, last || open.unmarked ? 0 : unheld,
            "unwritten-hold-not-said");
  CheckTold(kHoldUnended, last ? unheld : 0, "hold-not-said");
  CheckTold(kNotHeld, g_open.no_reopen, "not-held-not-said");
  bool stays =
      last && (!before.exists || !g_counts.unlinked || g_counts.row_unread);
  bool no_room = !open.holds && !open.lost_a_name && open.max_held > 0 &&
                 open.others_hold == open.max_held;
  CheckRoomLine(stays && before.written && no_room);
  Check(g_log.others == g_open.failed_closes, "another-line");
}

// What the file's last FORGET takes it for if it reads as it did at this
// release (ReleasedBefore).
void CheckWhatIsNoted(DirCacheFS &fs) {
  Check(!Written(fs).ReleasedOf(kId).has_value() || !g_open.exists ||
            g_open.links_there == 0 || g_open.mutation_row || g_open.store_row,
        "released-and-not-owed");
}

void CheckEnds([[maybe_unused]] const absl::Status &answer,
               [[maybe_unused]] DirCacheFS &fs,
               [[maybe_unused]] const Case &which,
               [[maybe_unused]] bool known) {
#ifdef VACUITY_ACCEPT
  // (The row of a removed object is deleted already.)
  bool has_a_row = !which.writable || which.written.value_or(true);
  if (answer.ok() &&
      (!which.last || !has_a_row ||
       (g_counts.deleted && RemovedObjects(fs).Contains(kId) == known))) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok() && (g_open.writes_ended == 1) == which.writable) {
    Check(false, "vacuity-refuse");
  }
#endif
}

void Prove(const Case &which) {
  AssertMayWaitForDisk();
  Request state;
  World world(Any64("max-held"));
  DirCacheFS &fs = world.fs();
#ifdef NFS
  PutHiddenFiles(world.ctx());
#endif
  Before before = AnyFile(world.ctx(), fs, world.device(), /*others=*/true);
  Assume((before.refs == 1) == which.last);
  Assume(before.written == which.written.value_or(before.written));
  bool had_write_fd = SharedFdOf(fs, kId).write_fd != SharedFd::WriteFd::kNone;
  Released open = AnyOpen(world, before, which);
  g_open.failed = false;
  g_open.begins = 0;
  g_open.unheld = g_open.no_reopen = 0;
#ifdef NFS
  // What is kept of a removed object goes at the kernel's last FORGET of it
  // (harness_forget.cc).
  Assume(!before.removed || open.known);
#endif
  open.unmarked = UnmarkedHolds(fs).contains(kId);
  g_open.failed_closes = 0;
  g_log = {.named = kLines};

  Storage<FuseRequest> request;
  absl::Status answer = fs.Release(state, request.value, kId, {.fh = kHandle});

  SharedFd now = SharedFdOf(fs, kId);
  Check(g_open.replies == 1, "no-reply");
  Check(answer.ok() || g_open.failed, "answer-of-an-error");
  Check(Opens(fs).empty(), "handle-left");
  Check(now.refs == before.refs - 1, "refs");
  Check(now.writable_refs == before.writable_refs - (open.writable ? 1 : 0),
        "writable-refs");
  Check(now.held == (now.refs > 0), "entry");
  bool has_write_fd = now.write_fd != SharedFd::WriteFd::kNone;
  Check(has_write_fd == (had_write_fd && now.writable_refs > 0),
        "write-descriptor");
  Check(OpenForWrite(fs).contains(kId) == (now.writable_refs > 0),
        "open-for-write");
  // With the row goes what was to be read of the file for its sake.
  bool unread_removal = open.unread_removal && !g_counts.deleted;
  Check(g_open.kernel.open == (now.held ? 1 : 0) + (has_write_fd ? 1 : 0) +
                                  (RemovedObjects(fs).Contains(kId) ? 1 : 0) +
                                  (Written(fs).Holds(kId) ? 1 : 0) +
                                  (RefusedHolds(fs) ? 1 : 0) +
                                  (unread_removal ? 1 : 0),
        "descriptors");
  Check(UnreadRemovals(fs).contains(kId) == unread_removal, "unread-removal");
  Check(HeldCount(fs) == open.others_hold + (Written(fs).Holds(kId) ? 1 : 0),
        "held-count");
  bool writes_end = open.writable && now.writable_refs == 0;
  if (now.refs > 0) {
    CheckOneLeft(fs, before);
  } else {
    CheckLast(fs, before, open, writes_end);
  }
  CheckCalls(before, now.refs == 0, writes_end);
  CheckLog(before, open, now.refs == 0, writes_end);
  if (writes_end) {
    CheckWritesEnd(world.ctx(), before, open, now.refs == 0);
  } else {
    Check(g_open.writes_ended == 0, "writes-ended");
  }
  CheckTheInvariant(fs, before);
  CheckWhatIsNoted(fs);
#ifdef NFS
  Check(!g_nfs_file.forgotten, "names-wait");
  Check(g_nfs_file.removals == (g_counts.deleted && !open.known ? 1 : 0),
        "names-of-a-closed-file");
#endif
  CheckEnds(answer, fs, which, open.known);
}

}  // namespace

}  // namespace dcfs

int main() {
  for (const dcfs::Case &which : dcfs::kCases) {
    if (dcfs::IsOfPart<PART, PARTS>()) dcfs::Prove(which);
  }
  return 0;
}
