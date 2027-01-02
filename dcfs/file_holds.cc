// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/file_holds.h"

#include "absl/algorithm/container.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/cache_mark.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/inline_io.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/periodic_sync.h"
#include "dcfs/sorted_keys.h"
#include "ringwork/co.h"
#include "ringwork/mutex.h"
#include "ringwork/status_macros.h"

namespace dcfs {

FileHolds::FileHolds(Context &ctx) : ctx_(ctx) {
  ctx_.open_for_write = &writing_;
  ctx_.open_files = &held_;
  ctx_.unmarked_holds = &unmarked_;
}

FileHolds::~FileHolds() {
  if (ctx_.open_for_write == &writing_) ctx_.open_for_write = nullptr;
  if (ctx_.open_files == &held_) ctx_.open_files = nullptr;
  if (ctx_.unmarked_holds == &unmarked_) ctx_.unmarked_holds = nullptr;
}

void FileHolds::BeginWriting(const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  writing_.insert(id);
}

void FileHolds::EndWriting(const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  writing_.erase(id);
}

bool FileHolds::Hold(const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  return held_.insert(id).second;
}

void FileHolds::LetGo(const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  held_.erase(id);
}

void FileHolds::NoteUnmarked(const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  unmarked_.insert(id);
}

void FileHolds::MarkRecorded(const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  if (!Holds(id) && unmarked_.erase(id) == 1) NoteNoLongerKept(id);
}

absl::Status FileHolds::Reconcile(const AnswerMark &mark, InodeId id) {
  mark.ExpectNames(id);
  absl::Status reconciled = ReconcileRow(id);
  // A hold for reading whose row could not be written keeps its dirty row
  // through sync points until a reconcile writes it (Context::
  // unmarked_holds): a failed step does not end the protection the writer's
  // mutation row gave it, as a failed record does not end the hold.
  // Logged once as it goes in and once as it comes out, not at each
  // request's WriteUnmarked. (A writer's row is left as it is, which does not
  // fail.)
  if (!reconciled.ok() && held_.contains(id)) {
    if (unmarked_.insert(id).second) {
      LOG(WARNING) << "the held_inodes row of inode " << id
                   << " cannot be written; its dirty row is kept until it "
                   << "can be: " << reconciled;
    }
  } else if (unmarked_.erase(id) == 1 && NoteNoLongerKept(id)) {
    LOG(INFO) << "inode " << id << " no longer keeps its dirty row for its "
              << "hold: "
              << (reconciled.ok() ? "its row is written" : "the hold ended");
  }
  return reconciled;
}

bool FileHolds::NoteNoLongerKept(InodeId id) {
  absl::StatusOr<bool> mutation = HasMutationMark(ctx_, id);
  // (If the cache cannot say, a sync point too many is the safe side.)
  bool kept_one = !mutation.ok() || *mutation;
  if (kept_one) NoteMutationRow(ctx_);
  return kept_one;
}

absl::Status FileHolds::HoldForReading(const AnswerMark &mark, InodeId id,
                                       bool joins) {
  mark.ExpectNames(id);
  absl::Status held = joins ? Reconcile(mark, id) : HoldInode(ctx_, id);
  if (held.ok() || ctx_.mark == nullptr) return held;
  // The hold of a writer, or one that a last writer left without its row
  // (unmarked_), has the writer's dirty row, which stays with it: that
  // tells the next start as much.
  if (joins) {
    absl::StatusOr<bool> mutation = HasMutationMark(ctx_, id);
    if (mutation.ok() && *mutation) return absl::OkStatus();
  }
  // A hold that has gone on since an earlier open (a last release that could
  // not be recorded; a written file's) may have its row, and with it unknown
  // attributes.
  if (absl::StatusOr<bool> marked = IsHeld(ctx_, id); marked.ok() && *marked) {
    return absl::OkStatus();
  }
  if (ReadsMoveNoAtime(ctx_)) {
    // What the cache has of the file stays right, for the next start too.
    unmarked_.insert(id);
    return absl::OkStatus();
  }
  const bool first = !ctx_.mark->IsGone();
  InlineIo io;
  co::Request<absl::StatusOr<bool>> run(io, OpenUnmarked(id));
  ASSIGN_OR_RETURN(bool opened, AnswerAtOnce(io, run));
  if (!opened) return held;
  LOG_IF(WARNING, first)
      << "the cache cannot record that a file is open for reading (" << held
      << "): such files are opened all the same, and if dcfs ends before it "
         "can, the next start reads every file's attributes again";
  return absl::OkStatus();
}

co::Co<absl::StatusOr<bool>> FileHolds::OpenUnmarked(InodeId id) {
  co::MutexLock order(mark_order_);
  CO_RETURN_IF_ERROR(co_await order.Lock());
  if (absl::Status removed = ctx_.mark->Remove(); !removed.ok()) {
    LOG_EVERY_N_SEC(WARNING, 60)
        << "a file is not opened, as the cache can neither record that it is "
           "open nor that this is missing: "
        << removed;
    co_return false;
  }
  unmarked_.insert(id);
  co_return true;
}

co::Co<absl::StatusOr<bool>> FileHolds::MakeMark() {
  co::MutexLock order(mark_order_);
  CO_RETURN_IF_ERROR(co_await order.Lock());
  if (AnyUnmarked()) co_return false;
  // The rows first: with the mark there, a power loss that took them would
  // leave nothing to say that they are missing.
  CO_RETURN_IF_ERROR(MakeCacheDurable(ctx_));
  CO_RETURN_IF_ERROR(ctx_.mark->Make());
  co_return true;
}

absl::Status FileHolds::ReconcileRow(InodeId id) {
  // The rule (formal/dcfs_atime.tla's fHeldMark; the checker's held-row):
  // an inode wants its held_inodes row exactly when it has an inodes row
  // (the row's to say, not removed_'s: MarkHeld writes nothing without
  // one) and an open of this run holds it (held_, a hold whose
  // last record failed included), or its written hold stands (written_:
  // from the writable open's phase 1 to the kernel's last FORGET, row
  // F3014), a removed record's whose row a resolve gave back included
  // (MayBePunched).

  // With a writable open of this run (writing_) the row is left as
  // it is: its phase 1 wrote the written hold, and the mutation's dirty row
  // stands for it too (WriterLeavesMarkCode).
  if (writing_.contains(id)) return absl::OkStatus();
  // Kept for a dead connection (Context::dead_held), the row is the
  // connection's late close's too, whatever this run's opens do
  // (formal/dcfs_atime.tla, LastHold; the checker's held-row). That alone
  // decides only with no open of this run and no written file: a writable
  // open's file stays in written_ past its last release, and a removed
  // record's last release finds no row unless a resolve gave it back (a
  // written file then), so only the undo of a failed read-only CREATE
  // (GiveBackFailedOpen) comes here with a row, which reaches a kept file
  // only through a link made behind dcfs (row F3013).
  bool written = MayBePunched(ctx_, id);
  bool wanted = held_.contains(id) || written || ctx_.dead_held.contains(id);
  ASSIGN_OR_RETURN(bool present, IsHeld(ctx_, id));
  if (wanted == present) return absl::OkStatus();
  // Of the written kind while `id` is a written file (WrittenKindExact): a
  // row a failed write of it left missing.
  if (wanted && written) {
    return ctx_.db.Transaction([&] { return MarkWrittenHeld(ctx_, id); });
  }
  // The row makes the attributes unknown with it: those of a file that was
  // opened unmarked may be there as known (HoldForReading;
  // formal/known_bugs/full_cache_retry_keeps_row).
  if (wanted) return HoldInode(ctx_, id);
  return ctx_.db.Transaction([&] { return EndHold(ctx_, id); });
}

absl::Status FileHolds::WriteUnmarked() {
  // Each failed already, logged where it did, and is held still: whatever
  // ends a hold takes it out, or says itself that it could not (EndLastOpen,
  // GiveBackFailedOpen). So a failure again is the one that was logged, and the
  // others' would be the same: each request's end makes one write that fails.
  // chosen: a few milliseconds of commits, none of which waits for the disk.
  constexpr int kMostInOneRequest = 64;
  for (int written = 0; !unmarked_.empty() && written < kMostInOneRequest;) {
    if (to_reconcile_.empty()) {
      to_reconcile_ = SortedKeys(unmarked_);
      absl::c_reverse(to_reconcile_);
    }
    // Taken out first: if its row alone cannot be written, the next request
    // goes on with the others.
    InodeId id = to_reconcile_.back();
    to_reconcile_.pop_back();
    if (!unmarked_.contains(id)) continue;
    AnswerMark mark(ctx_.answers, id);
    if (absl::Status failed = Reconcile(mark, id); !failed.ok()) {
      return failed;
    }
    ++written;
  }
  return absl::OkStatus();
}

}  // namespace dcfs
