// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The end of a file's last open (dcfs/dir_cache_fs.cc: EndLastOpen, as it is,
// with FileHolds::Reconcile, WrittenFiles::NoteReleased and
// backing.cc's FillReleasedAttrs), for crux-llvm, over the stubs of the
// metadata cache and of the reads of the file (release_stubs.cc,
// hold_stubs.cc).
//
// Proved, whatever fails, for a last open that wrote or did not, for any state
// of the inode's rows, and with the inode among the holds that have no row
// (Context::unmarked_holds) or not:
// - the inode is held no more only if its hold's row says so: that is gone, or
//   stays for a dead connection or for a written file until its last FORGET.
//   Otherwise the inode is held on, with its rows as they were, and only if
//   the database failed: not for a statx that fails or a mutation beside it;
// - if another open came while this one waited, the inode is held on, and
//   nothing of it is recorded or noted;
// - its attributes are current afterwards exactly if a last reader's release
//   read them, no mutation came between, and nothing may store to it unseen;
// - an unmarked hold that ends is unmarked no more, and a sync point is due for
//   the mutation's row that it kept, if there is one; one that goes on without
//   its row stays there;
// - the caller, and the table of the written files for the last FORGET, get
//   what was read of the file, and nothing if nothing was; the table also gets
//   nothing if a reader's record failed.
// The proof of FillReleasedAttrs alone (harness_release_record.cc) says more of
// the record.
//
// Assumed, by reading dcfs: no writer is left (Release: EndWriting); and after
// a writer's open an inode with a row is a written file with its hold's row.
// - BeginWrites writes that row in the transaction that lets the open go on.
// - Until the last FORGET, FileHolds::Reconcile, CheckDeadConnections and
// DESTROY keep
//   it, and the kernel sends no FORGET for an open file.
// - One that went with the inode's row comes back with it (ReinstateInode, in
//   one transaction).
// The second assumption hides this: for a writer's file without its hold's row,
// a FileHolds::Reconcile that fails here would take the inode out of
// Context::unmarked_holds, and EndLastOpen would hold it on with nothing that
// keeps its dirty row.
//
// Not covered: a kept file that lost its hold's row gets none from a reader's
// last release; that FileHolds::Reconcile writes a missing one for a writer's
// file that has a row in `inodes` (the assumption excludes it); another id than
// this one, whose hash crux would have to follow; that each stub is what its
// function does; the callers (Release, EndOpensNoProgramHas).

#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <optional>
#include <type_traits>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/random/random.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/written_files.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/release_ghost.h"

namespace dcfs {

// The member itself, which is private.
void EndLastOpen(DirCacheFS &fs, Request &, const AnswerMark &, InodeId id, const FileDescriptor &fd, bool writes, bool xattrs, absl::FunctionRef<bool()> still_last, struct statx &released) __asm__(
    "_ZN4dcfs10DirCacheFS11EndLastOpenERNS_7RequestERKNS_10AnswerMarkElRKN7b"
    "edrock14FileDescriptorEbbN4absl12lts_2026081711FunctionRefIFbvEEER5statx");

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

// Concrete: crux cannot follow a table's hash of any id.
constexpr InodeId kId = 7;

// The tables that Context lets others read; they are DirCacheFS's own.
template <typename T>
T &Own(const T *absl_nullable table) {
  return *const_cast<T *>(table);
}

// How the open ends: a writer's, what that read of the file before, and whether
// the xattrs are wanted.
struct End {
  bool writes = false;
  bool read_before = false;
  bool xattrs = false;
  // Whether the inode was in Context::unmarked_holds.
  bool unmarked = false;
  // Another open came while this one waited.
  bool joined = false;
};

// Any answer of the statx, and any state of the inode's rows.
void AnyRows() {
  g_release.id = kId;
  g_release.exists = Either("exists");
  g_release.rows = {.known = false,
                    .dirty = Either("dirty"),
                    .held = g_release.exists && Either("held")};
  g_release.mutation_row = g_release.rows.dirty && Either("mutation-row");
  g_release.had_hold = g_release.rows.held;
  g_release.copied = g_release.rows.held && Either("copied");
  g_release.same = Either("same");
  g_release.fill_allowed = Either("fill-allowed");
  g_release.times_are_times = Either("times");
  g_release.stx.stx_mask = STATX_BASIC_STATS;
  g_release.stx.stx_size = Any64("size");
  g_release.stx.stx_nlink = Any32("nlink");
  g_release.stx.stx_mode = static_cast<uint16_t>(Any32("mode"));
  g_release.stx.stx_ctime.tv_sec = static_cast<int64_t>(Any64("ctime"));
}

// Any state of dcfs's tables with the file open, and any end of that.
End AnyEnd(Context &ctx) {
  End end = {.writes = Either("writes"),
             .xattrs = Either("wants-xattrs"),
             .unmarked = Either("unmarked")};
  // (A writer's end waits for nothing.)
  end.joined = !end.writes && Either("another-open-came");
  end.read_before = end.writes && Either("read-before");
  bool reinstated = Either("reinstated");
  // (The table of the written files answers from the ghost.)
  g_release.in_written_files = Either("in-written-files");
  g_release.dead = Either("dead");
  g_release.written = g_release.in_written_files || reinstated;
  ctx.files_unseen = Either("files-unseen");
  g_release.unseen = g_release.dead || g_release.written ||
                     (ctx.files_unseen && S_ISREG(g_release.stx.stx_mode));
  Own(ctx.open_files).insert(kId);
  if (reinstated) {
    ctx.removed->NoteReinstated(AnswerMark(ctx.answers, kId), kId);
  }
  if (end.unmarked) Own(ctx.unmarked_holds).insert(kId);
  if (g_release.dead) ctx.dead_held.insert(kId);
  if (end.writes && g_release.exists) {
    Assume(g_release.written && g_release.rows.held);
  }
  // An open that the cache could not record left the attributes as they were
  // (FileHolds::HoldForReading).
  g_release.rows.known = end.unmarked && g_release.exists &&
                         !g_release.rows.held && Either("known");
  return end;
}

void CheckRows(const End &end, const ReleasedRows &before, bool still_held) {
  const ReleasedRows &rows = g_release.rows;
  bool stays = g_release.dead || g_release.written;
  Check(still_held || !end.joined, "hold-of-another-open-ended");
  if (still_held) {
    Check(g_release.database_failed || end.joined,
          "held-on-without-a-failed-database");
    Check(rows.held == before.held && rows.known == before.known,
          "failed-end-changed-rows");
  } else if (g_release.exists) {
    Check(rows.held == (stays && before.held), "hold-row");
  }
  bool may_be_current = !end.writes && !still_held && g_release.exists;
  bool current = may_be_current && g_release.answered &&
                 g_release.fill_allowed && g_release.times_are_times &&
                 !g_release.unseen && g_release.stx.stx_nlink != 0;
  Check(still_held || rows.known == current, "current");
  Check(!rows.xattrs || end.xattrs, "xattrs-not-wanted");
}

void CheckUnmarked(const Context &ctx, const End &end, bool still_held) {
  bool still_unmarked = ctx.unmarked_holds->contains(kId);
  Check(!still_unmarked || (end.unmarked && still_held), "unmarked-left");
  if (!end.unmarked) return;
  // A sync point may clear its dirty row from here on.
  if (!still_unmarked && g_release.mutation_row) {
    Check(ctx.dirty.any, "no-sync-point-for-the-row");
  }
  if (still_held && g_release.exists && !g_release.rows.held) {
    Check(still_unmarked, "unmarked-lost");
  }
}

// What a last FORGET compares with, and what the caller gets.
void CheckWhatWasRead(const Context &ctx, const End &end,
                      const struct statx &released) {
  bool answered = end.read_before || g_release.answered;
  Check(answered == (released.stx_mask != 0), "released");
  std::optional<WrittenFiles::StoreFields> noted = ctx.written->ReleasedOf(kId);
  // (A record that failed marks no row for what was stored before it.)
  bool recorded = !end.joined && (end.writes || !ctx.open_files->contains(kId));
  Check(
      noted.has_value() == (answered && recorded && g_release.in_written_files),
      "noted");
  if (noted.has_value()) {
    Check(*noted == WrittenFiles::StoreFields::Of(g_release.stx),
          "noted-the-statx");
  }
}

void Prove() {
  Request state;
  AnyRows();
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  ProtocolEvents events;
  Storage<Context> ctx;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.now = [] { return absl::UnixEpoch(); };
  ctx.value.events = &events;
  ctx.value.dirty.any = false;
  Storage<DirCacheFS::Options> options;
  new (&options.value) DirCacheFS::Options();
  options.value.max_held_fds = 1;
  Storage<DirCacheFS> fs;
  new (&fs.value) DirCacheFS(ctx.value, options.value, absl::UnixEpoch());
  End end = AnyEnd(ctx.value);
  ReleasedRows before = g_release.rows;

  FileDescriptor fd;
  g_release.fd = &fd;
  struct statx released = {};
  if (end.read_before) released = g_release.stx;
  AnswerMark mark(ctx.value.answers, kId);
  EndLastOpen(
      fs.value, state, mark, kId, fd, end.writes, end.xattrs,
      [&] { return !end.joined; }, released);

  Check(g_release.transactions == 0, "transaction-left-open");
  bool still_held = ctx.value.open_files->contains(kId);
  CheckRows(end, before, still_held);
  CheckUnmarked(ctx.value, end, still_held);
  CheckWhatWasRead(ctx.value, end, released);
#ifdef VACUITY_ACCEPT
  if (!still_held && g_release.rows.known && !g_release.rows.dirty) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (still_held && g_release.ended) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
