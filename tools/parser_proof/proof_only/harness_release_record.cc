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
// - the extended attributes are read after the statx, by the same snapshot, and
//   recorded in the same transaction or not at all;
// - the caller gets the statx's answer whenever there is one, and the
//   protocol's event says what was recorded.
//
// Assumed, by reading dcfs: a file that is kept, and has a row in `inodes`, has
// its hold's row (formal/dcfs_atime.tla, HeldMarkExact).
// - Context::dead_held is the inodes that had one at the start (StartRun), and
//   while an inode is there nothing deletes it.
// - Each open that is granted wrote the row or found it (HoldInode,
//   ReconcileHold, BeginWrites), and the inode is in
//   DirCacheFS::open_files_held_ from there to its last release. Meanwhile
//   ReconcileHold, CheckDeadConnections and DESTROY keep the row;
//   ReconcileWritten and RecordNamedRow end it at a last FORGET, which the
//   kernel sends for no open file.
// - A row that went with the inode's comes back with it (ReinstateInode, in one
//   transaction), and no other inode gets the id (AUTOINCREMENT).
// - An inode in Context::unmarked_holds is no exception. ReconcileHold puts it
//   there when it could not write a missing row, or could not read whether
//   there is one. A written file's row is there, so only that read can fail.
//   (The tests of unmarked_holds delete the row by hand first.)
//
// Not covered: a kept file that lost its hold's row all the same; that each
// stub is what its function does, SameAttrs with them; the fields of the statx
// that the stubs do not compare; the callers (DirCacheFS::EndLastOpen), which
// give `written` and take the inode out of Context::open_files before.

#include <linux/stat.h>

#include <cstdint>
#include <memory>
#include <type_traits>

#include "absl/container/flat_hash_set.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/lifetime.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "tools/parser_proof/io_ghost.h"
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
  // None were current before, so those that are now are this release's.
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
  // Its attributes are unknown: the open made them so (HoldInode, BeginWriting;
  // ReinstateInode, for a row that came back), and no record makes those of an
  // open file current (WriteAttrs: MayStoreUnseen). An inode without a row in
  // `inodes` has none in `held_inodes` (its foreign key: dcfs/schema.sql); one
  // left in `dirty` is possible.
  g_release.rows = {.known = false,
                    .dirty = Either("dirty"),
                    .held = g_release.exists && Either("held")};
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
absl::Time AnyClock() {
  return Either("clock") ? absl::UnixEpoch() : absl::InfinitePast();
}

void Prove() {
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
  removed.value.NoteReinstated(reinstated_id);
  Storage<Context> ctx;
  // In place: a move would read what the map of another leaves unset.
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.open_for_write = &writable.value;
  ctx.value.open_files = &open.value;
  ctx.value.written = &written.value;
  ctx.value.removed = &removed.value;
  ctx.value.now = AnyClock;
  ctx.value.dead_held.insert(dead_id);
  ctx.value.events = &events;
  // As DirCacheFS::IsWrittenFile says it.
  g_release.written =
      g_release.in_written_files || reinstated_id == g_release.id;
  g_release.dead = dead_id == g_release.id;
  g_release.unseen = writable_id == g_release.id || open_id == g_release.id ||
                     g_release.dead || g_release.written;
  // HeldMarkExact (the file's comment says why it holds, with an inode in
  // Context::unmarked_holds too).
  if (g_release.exists && (g_release.dead || g_release.written)) {
    Assume(g_release.rows.held);
  }
  ReleasedRows before = g_release.rows;

  FileDescriptor fd;
  g_release.fd = &fd;
  struct statx fetched = {};
  absl::Status answer =
      FillReleasedAttrs(ctx.value, g_release.id, fd, g_release.written,
                        Either("wants-xattrs"), &fetched);

  Check(g_release.transactions == 0, "transaction-left-open");
  Check(g_release.asked, "no-statx");
  if (g_release.answered) Check(IsTheReleasedStatx(fetched), "fetched");
  if (answer.ok()) {
    Check(events.filled == 1, "answer-event");
    if (g_release.exists) {
      CheckRecord(before);
    } else {
      CheckNothingChanged(before);
    }
  } else {
    CheckNothingChanged(before);
    Check(events.filled == 0, "error-event");
    // An error would keep the file held for good.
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
