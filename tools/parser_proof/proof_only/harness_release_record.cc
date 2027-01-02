// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The record that a file's last release makes (dcfs/backing.cc:
// FillReleasedAttrs, as it is, with DecideReleaseRecord, FindsTheCopy,
// ReadReleasedXattrs, WriteAttrs and MayStoreUnseen), for crux-llvm, over the
// stubs of the metadata cache and of the reads of the file (release_stubs.cc).
//
// Proved, for every inode id, any size, link count, mode and change time that
// the statx answers, any state of the inode's rows, and every failure of a
// read, of a statement (which may end the transaction), or of the begin or
// commit of a transaction:
// - the cache takes no attributes for current that may be older than the last
//   write: they are of a statx made after the snapshot, of the released file,
//   with no mutation since, and of no file that the kernel may store to unseen,
//   that has no link left, or whose times are no times;
// - the hold ends only in the transaction that records what the release found:
//   it leaves the row dirty, and the guard advanced, so that no sync point that
//   began before clears it, unless the attributes are current and equal to
//   what the open found;
// - the hold of a file that is kept for a dead connection, or that was written
//   and that the kernel has not forgotten, stays, its row dirty;
// - an error leaves every row as it was, the hold too, and OK with a row means
//   that the hold ended where it may; an inode without a row is no error;
// - there is an error only if the database failed: its read of the row, a
//   statement of the record, or the begin or commit of the transaction. So a
//   statx that fails, or a mutation beside it, does not keep the hold; a failed
//   read of the hold's copy is no error either;
// - the extended attributes are read after the statx, by the same snapshot, and
//   recorded in the same transaction or not at all;
// - a read that fails, of the attributes, of the extended ones or of the hold's
//   copy, and the question whether the extended ones are recorded, is a line of
//   the log at WARNING, once, with the inode and the error, but that the first
//   and the last of these are said once a minute at most; nothing else is
//   logged at that level;
// - if the file has another open by the time its hold may end (`end_hold`,
//   which is asked once, after the last read), every row stays as it was;
// - the caller gets the statx's answer whenever there is one, and the
//   protocol's event says what was recorded.
//
// A kept file has its hold's row (formal/dcfs_atime.tla, HeldMarkExact), but
// that is not assumed: of one that lost it the same is proved, and that this
// release writes none.
//
// Not covered: that each stub is what its function does, SameAttrs with them;
// the fields of the statx that the stubs do not compare; the callers
// (DirCacheFS::EndLastOpen), which give `written` and take the inode out of
// Context::open_files when they are asked to.

#include <linux/stat.h>
#include <sys/stat.h>

#include <array>
#include <cstdint>
#include <memory>
#include <type_traits>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_set.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/lifetime.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/release_ghost.h"

namespace dcfs {
namespace {

// A T that is never constructed, for a reference that nothing looks behind, or
// never destroyed, for one whose destructor is no part of the proof.
template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

class Events : public ProtocolEvents {
 public:
  void AttrsFilled(Context &, Ino id, bool recorded) override {
    Check(id == g_release.id, "event-inode");
    Check(recorded == (g_release.rows.known && g_release.rows.recorded),
          "event-recorded");
    ++filled;
  }
  int filled = 0;
};

void CheckNothingChanged(const ReleasedRows &before) {
  const ReleasedRows &rows = g_release.rows;
  Check(rows.known == before.known && !rows.recorded, "attributes-changed");
  Check(rows.held == before.held, "hold-changed");
  Check(rows.dirty == before.dirty && !rows.xattrs, "rows-changed");
}

// What a record that was committed has to have done.
void CheckRecord(const ReleasedRows &before) {
  const ReleasedRows &rows = g_release.rows;
  bool current = g_release.answered && g_release.fill_allowed &&
                 g_release.times_are_times && !g_release.unseen &&
                 g_release.stx.stx_nlink != 0;
  // Those that were current before may be older than the last read.
  Check(rows.known == current, "record-current");
  bool stays = g_release.dead || g_release.written;
  Check(rows.held == (stays && before.held), "record-hold");
  Check(rows.xattrs == (g_release.xattrs_answered && g_release.fill_allowed),
        "record-xattrs");
}

// Any state of the inode's rows, and any answer of the statx.
void AnyRelease() {
  g_release.id = static_cast<InodeId>(Any64("id"));
  g_release.exists = Either("exists");
  // Its attributes are unknown: the open made them so with the hold's row
  // (HoldInode, BeginWriting; ReinstateInode, for a row that came back), and no
  // record makes those of an open file current (WriteAttrs: MayStoreUnseen).
  // Without that row they may be as they were before the open, known
  // (FileHolds::HoldForReading). An inode without a row in
  // `inodes` has none in `held_inodes` (its foreign key: dcfs/schema.sql); one
  // left in `dirty` is possible.
  g_release.rows = {.known = false,
                    .dirty = Either("dirty"),
                    .held = g_release.exists && Either("held")};
  g_release.rows.known =
      g_release.exists && !g_release.rows.held && Either("known");
  g_release.copied = g_release.rows.held && Either("copied");
  g_release.same = Either("same");
  g_release.in_written_files = Either("in-written-files");
  g_release.fill_allowed = Either("fill-allowed");
  g_release.times_are_times = Either("times");
  g_release.stx.stx_size = Any64("size");
  g_release.stx.stx_nlink = Any32("nlink");
  g_release.stx.stx_mode = static_cast<uint16_t>(Any32("mode"));
  g_release.stx.stx_ctime.tv_sec = static_cast<int64_t>(Any64("ctime"));
}

// It decides whether a line is logged, and nothing else.
absl::Time Clock() { return absl::UnixEpoch(); }

// What a release's record may log.
enum class Line : uint8_t {
  kUnread,
  kWholeUnknown,
  kXattrsUnread,
  kCopyUnread
};
using enum Line;
// The seconds between two of the lines that are limited.
constexpr int kMinute = 60;
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kWarning,
     .begins = "inode ",
     .says = "could not read the attributes of a released file"},
    {.level = LogLevel::kWarning,
     .begins = "inode ",
     .says = "could not ask the cache whether the xattrs of a released file"},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not read the xattrs of written inode "},
    {.level = LogLevel::kWarning,
     .begins = "Release: could not read the copy of inode "},
});

// The line is there, once, of this inode and with what failed, exactly if
// something failed (`status`) and `may` be said.
void CheckLine(Line line, uintptr_t status, bool may,
               const void *absl_nonnull check) {
  const WrittenLine &written = LineOf(line);
  bool said = status != 0 && may;
  Check(written.times == (said ? 1 : 0), check);
  Check(!said || written.number == g_release.id, "line-of-another-inode");
  Check(!said || written.status == status, "line-of-another-failure");
}

// `warned`: a line that is written once a minute was, less than one ago.
void CheckLog(bool warned) {
  CheckLine(kUnread, g_release.unread, !warned, "unread-not-said");
  CheckLine(kWholeUnknown, g_release.whole_unknown, !warned,
            "xattrs-unknown-not-said");
  CheckLine(kXattrsUnread, g_release.xattrs_unread, true,
            "xattrs-unread-not-said");
  CheckLine(kCopyUnread, g_release.copy_unread, true, "copy-unread-not-said");
  Check(g_log.others == 0, "another-line");
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  g_log = {.named = kLines};
  AnyRelease();

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Events events;
  // Each set holds one id, any: the inode's or another's.
  auto any_id = [] { return static_cast<int64_t>(Any64("held")); };
  Storage<absl::flat_hash_set<int64_t>> writable;
  Storage<absl::flat_hash_set<int64_t>> open;
  std::construct_at(&writable.value);
  std::construct_at(&open.value);
  int64_t writable_id = any_id();
  int64_t open_id = any_id();
  int64_t dead_id = any_id();
  writable.value.insert(writable_id);
  open.value.insert(open_id);
  // The table of the written files answers from the ghost (release_stubs.cc).
  Storage<std::remove_pointer_t<decltype(Context::written)>> written;
  std::construct_at(&written.value);
  Storage<RemovedIdentities> removed;
  std::construct_at(&removed.value);
  int64_t reinstated_id = any_id();
  ChangeClock answers;
  removed.value.NoteReinstated(AnswerMark(answers, reinstated_id),
                               reinstated_id);
  Storage<Context> ctx;
  // In place: a move would read what the map of another leaves unset.
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.open_for_write = &writable.value;
  ctx.value.open_files = &open.value;
  ctx.value.written = &written.value;
  ctx.value.removed = &removed.value;
  ctx.value.now = Clock;
  bool warned = Either("warned-within-the-minute");
  // In WarningTicks (backing.cc).
  ctx.value.last_uncached_warning = -int64_t{warned ? kMinute - 1 : kMinute} *
                                    Context::kWarningTicksPerSecond;
  ctx.value.dead_held.insert(dead_id);
  ctx.value.events = &events;
  ctx.value.files_unseen = Either("files-unseen");
  // As DirCacheFS::IsWrittenFile says it.
  g_release.written =
      g_release.in_written_files || reinstated_id == g_release.id;
  g_release.dead = dead_id == g_release.id;
  g_release.unseen =
      writable_id == g_release.id || open_id == g_release.id ||
      g_release.dead || g_release.written ||
      (ctx.value.files_unseen && S_ISREG(g_release.stx.stx_mode));
  g_release.had_hold = g_release.rows.held;
  ReleasedRows before = g_release.rows;

  FileDescriptor fd;
  g_release.fd = &fd;
  struct statx fetched = {};
  bool ends = Either("still-the-last");
  auto end_hold = [&] {
    Check(g_release.asked && g_release.transactions == 0, "ended-too-early");
    g_release.hold_ends = true;
    ++g_release.asked_to_end;
    return ends;
  };
  absl::Status answer =
      FillReleasedAttrs(ctx.value, state, g_release.id, fd, g_release.written,
                        Either("wants-xattrs"), end_hold, &fetched);

  CheckLog(warned);
  Check(g_release.transactions == 0, "transaction-left-open");
  Check(g_release.asked, "no-statx");
  if (g_release.answered) Check(IsTheReleasedStatx(fetched), "fetched");
  if (answer.ok()) {
    Check(events.filled == 1, "answer-event");
    Check(g_release.asked_to_end == 1, "hold-not-ended");
    if (g_release.exists && ends) {
      CheckRecord(before);
    } else {
      CheckNothingChanged(before);
    }
  } else {
    CheckNothingChanged(before);
    Check(events.filled == 0, "error-event");
    // An error would keep the file held for good.
    Check(g_release.database_failed, "error-without-a-failed-database");
    Check(g_release.exists || g_release.row_unread, "no-row-an-error");
  }
#ifdef VACUITY_ACCEPT
  // The rarest OK: nothing changed since the open, so nothing is left dirty.
  if (answer.ok() && g_release.rows.known && g_release.rows.recorded &&
      !g_release.rows.dirty) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok() && g_release.ended) Check(false, "vacuity-refuse");
#endif
}

}  // namespace

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
