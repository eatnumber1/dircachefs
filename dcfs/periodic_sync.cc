// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/periodic_sync.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "absl/base/attributes.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sync_point.h"

namespace dcfs {

namespace {

// How often a periodic sync point that fails again may be warned about, so
// that a backing that cannot be made durable logs a line a minute, not one
// a period (row F150: "once a minute", as MayWarnUncached).
// The first failure after a success, and one of a new errno, are always
// logged (WarnFailedSync). A clock decides log volume here, never what is
// synced.
constexpr absl::Duration kFailedSyncWarningInterval = absl::Minutes(1);

// Of its own, so that the clock's failure costs a request without one nothing.
[[gnu::cold, gnu::noinline]] void LogNoTime(ClockReading failed) {
  LOG_EVERY_N_SEC(WARNING, 60)
      << "no periodic sync point, and no access time of a listing, while the "
         "time cannot be read: "
      << failed.ToStatusOr().status();
}

}  // namespace

absl::Status MakeCacheDurable(Context &ctx) {
  // A held failure first: a COMMIT that failed and rolled back may leave
  // the data version where the last durable point found it.
  RETURN_IF_ERROR(ctx.db.StorageFailure());
  ASSIGN_OR_RETURN(bool committed, ctx.db.CommittedSinceDurable());
  if (!committed) return absl::OkStatus();
  RETURN_IF_ERROR(ctx.db.MakeDurable());
  // Model: CacheDurable.
  ctx.events->CacheMadeDurable(ctx);
  return absl::OkStatus();
}

PeriodicSync::PeriodicSync(Context &ctx, absl::Time started)
    : ctx_(ctx), started_(started), last_sync_(started) {}

bool PeriodicSync::SyncDue(const DirtyBounds &old) const {
  auto due = [](uint64_t oldest, uint64_t bound) {
    return oldest != 0 && oldest <= bound;
  };
  return due(ctx_.dirty.any_seq, old.mutation) ||
         due(ctx_.dirty.atime_seq, old.atime);
}

bool PeriodicSync::RunDueSyncPoint(Request &request, ClockReading now,
                                   absl::FunctionRef<void()> as_one_begins) {
  if (!now.ok()) {
    // No request may fail over it, and the rows stay. No timer is set: the
    // next request asks again.
    LogNoTime(now);
    return false;
  }
  bool more = GoOnWithSyncPoint(request, *now, as_one_begins);
  if (!more) SetSyncTimer(*now);
  ctx_.events->DaemonWorked(ctx_, more);
  return more;
}

// Inlined, since every request's end comes here.
ABSL_ATTRIBUTE_ALWAYS_INLINE inline bool PeriodicSync::GoOnWithSyncPoint(
    Request &request, absl::Time now, absl::FunctionRef<void()> as_one_begins) {
  DirtyState &dirty = ctx_.dirty;
  if (dirty.moved_seq != dirty.seq) {
    dirty.moved_seq = dirty.seq;
    dirty.moved_at = now;
  }
  absl::Duration period = ctx_.writeback.period;
  if (!sync_point_.has_value() && unproved_.has_value() &&
      unproved_->Proved(ctx_)) {
    sync_point_ = std::exchange(unproved_, std::nullopt);
    point_was_proved_ = true;
  }
  if (!sync_point_.has_value()) {
    bool within = period > absl::ZeroDuration() && now - last_sync_ < period;
    if (std::exchange(timer_came_, false)) {
      // Set before the period was: a period of zero is no timer.
      if (period == absl::ZeroDuration()) return false;
      // For due rows alone: it wakes no disk for another reason.
      NoteDirtyAges(ctx_);
      within = !SyncDue(OldEnough(ctx_, now));
    }
    if (within || !BeginDueSyncPoint(now, as_one_begins)) return false;
  }
  return StepSyncPoint(request, now);
}

bool PeriodicSync::BeginDueSyncPoint(absl::Time now,
                                     absl::FunctionRef<void()> as_one_begins) {
  const WritebackSettings &kernel = ctx_.writeback;
  NoteDirtyAges(ctx_);
  DirtyBounds old = OldEnough(ctx_, now);
  // formal/durability.tla's PointDue. A period of zero turns the kernel's
  // periodic writeback off, and dcfs's periodic sync point with it (russ,
  // 2026-12-18: "No periodic sync"): then one runs only for a due row, and
  // at most once an expiry.
  if (kernel.period == absl::ZeroDuration() &&
      (!SyncDue(old) || now - last_sync_ < kernel.expiry)) {
    return false;
  }
  last_sync_ = now;
  as_one_begins();
  // Counted before the first fsync: a row added during the point (a cold
  // open's) is a new one, which a failure must not hide.
  point_began_at_seq_ = ctx_.dirty.seq;
  // With no row due no backing syscall is made, and no row is looked at: the
  // disks may be spun down.
  if (SyncDue(old)) {
    sync_point_.emplace(old, unproved_.has_value() ? &*unproved_ : nullptr);
  }
  return true;
}

void PeriodicSync::EndSyncPoint(absl::Time now, const SyncPoint &point,
                                absl::Status synced) {
  // (Of one that failed too: it is not tried again before something changes.)
  absl::Status counted = CountLeft(point, /*ended=*/synced.ok());
  if (synced.ok()) synced = std::move(counted);
  if (synced.ok()) synced = point.object_failure();
  LOG_IF(INFO, point.cleared() > 0)
      << "sync point: cleared " << point.cleared() << " dirty rows in "
      << absl::FormatDuration(now - last_sync_);
  SayWhatMayBeGone(point.may_be_gone());
  // Only a sync point that ran says whether syncing fails: one not due (a
  // raised vm.dirty_expire_centisecs, with a period) leaves the last
  // failure standing, so the next failure is still a repeat
  // (WarnFailedSync). Safe to carry on after one: the dirty rows stay, and
  // only cost a larger re-read after a crash.
  if (!synced.ok()) WarnFailedSync(now, synced);
  if (synced.ok()) last_good_sync_ = now;
  failed_at_seq_ =
      synced.ok() ? std::nullopt : std::optional(point_began_at_seq_);
}

void PeriodicSync::SayWhatMayBeGone(std::span<const InodeId> met) {
  int64_t first_met = 0;
  InodeId example = 0;
  for (InodeId id : met) {
    if (!said_may_be_gone_.insert(id).second) continue;
    ++first_met;
    example = id;
  }
  LOG_IF(WARNING, first_met > 0)
      << "sync point: passed over " << first_met
      << " changed objects whose handles answer ESTALE, not known to be gone "
         "(no name in the cache can tell; inode "
      << example << " is one); their rows stay (said once of each)";
}

bool PeriodicSync::StepSyncPoint(Request &request, absl::Time now) {
  if (sync_point_.has_value()) {
    SyncPoint &point = *sync_point_;
    absl::StatusOr<bool> stepped = point.Step(ctx_, request);
    if (stepped.ok() && *stepped) return true;
    EndSyncPoint(now, point, stepped.status());
    if (point.AwaitsProof()) unproved_ = std::move(point);
  }
  sync_point_.reset();
  // That one's own had come before it waited; the rows it has cleared since
  // cost a re-read if they are not.
  if (std::exchange(point_was_proved_, false)) return false;
  // The durable point comes last, so that it covers the rows' clearing too.
  absl::Status durable = MakeCacheDurable(ctx_);
  // Nothing repairs this: Linux reports a writeback error to one fsync only,
  // and the pages it could not write may never reach the disk, so SQLite's
  // recovery would stop at the gap (sqlite3::Connection::MakeDurable cites
  // both). The connection holds the failure, and
  // the cache's poison follows: the session loop serves nothing more
  // (main.cc's end check) and the daemon renames the cache aside and ends.
  LOG_IF(ERROR, !durable.ok())
      << "sync point: fsync of the cache's WAL failed; dcfs discards the "
         "cache and stops: "
      << durable;
  return false;
}

absl::Status PeriodicSync::CountLeft(const SyncPoint &point, bool ended) {
  // While it waited for its proof, what has changed since has been counted.
  if (point_was_proved_) return RecountCleared(ctx_);
  // A row that a commit covers waits for its proof, however young it is.
  if (ended && point.SomeWait()) {
    ASSIGN_OR_RETURN(OldestDirty left, point.Left(ctx_));
    RETURN_IF_ERROR(SetDriving(ctx_, left));
  } else {
    RETURN_IF_ERROR(RecountUntried(ctx_, point.Tried()));
  }
  // What a request served meanwhile has changed may have a row that the point
  // had tried.
  if (point.SomethingChanged(ctx_)) NoteMutationRow(ctx_);
  return absl::OkStatus();
}

void PeriodicSync::SetSyncTimer(absl::Time now) {
  if (!set_timer_ || ctx_.writeback.period == absl::ZeroDuration()) return;
  if (!ctx_.dirty.any && !ctx_.dirty.atime) return;
  // As soon as it would for a change made now: soon enough for any.
  if (timer_due_ <=
      now + ctx_.writeback.Wait() + WritebackSettings::kAfterTheKernel) {
    return;
  }
  absl::Time due = SyncTimerDue(ctx_, now);
  if (timer_due_ <= due) return;
  timer_due_ = due;
  set_timer_(due - now);
}

void PeriodicSync::OnSyncTimer() {
  timer_due_ = absl::InfiniteFuture();
  timer_came_ = true;
}

absl::Status PeriodicSync::SyncNow(Request &request) {
  // Unconditional, unlike RunDueSyncPoint's backing half: a change written
  // through a passthrough file, or by a write the daemon served, may have no
  // due row (or none at all, once its row was cleared while the file stayed
  // open), and its pages are the backing's, which only a syncfs makes
  // durable. The periodic clock (last_sync_) is left alone: this point
  // answers a program, and the next periodic one comes when it would have.
  ASSIGN_OR_RETURN(absl::Time now, ctx_.now().ToStatusOr());
  uint64_t seq_before = ctx_.dirty.seq;
  // Quiet as a periodic point is: its success at VLOG, its failure through
  // WarnFailedSync (a line a minute while it fails the same way), so that a
  // program that asks again and again does not flood the log. A success
  // resets what the warning counts from, as a periodic point's does.
  absl::Status synced = SyncBacking(ctx_, request, SyncPointLog::kVerbose);
  if (!synced.ok()) {
    WarnFailedSync(now, synced);
    failed_at_seq_ = seq_before;
  }
  RETURN_IF_ERROR(synced);
  last_good_sync_ = now;
  failed_at_seq_ = std::nullopt;
  // As RunDueSyncPoint's: nothing repairs it, and the run ends.
  absl::Status durable = MakeCacheDurable(ctx_);
  LOG_IF(ERROR, !durable.ok())
      << "DCFS_IOC_SYNC: fsync of the cache's WAL failed; dcfs discards the "
         "cache and stops: "
      << durable;
  return durable;
}

void PeriodicSync::WarnFailedSync(absl::Time now, const absl::Status &failed) {
  // failed_at_seq_ still says whether the last sync point failed. A
  // failure of another errno than the last line's is a new cause (a write
  // error that then makes the filesystem go read-only: fault_shutdown_test's
  // read-only case), so it is logged too.
  int err = StatusToErrno(failed);
  bool repeat = failed_at_seq_.has_value() && err == last_sync_warning_errno_;
  if (repeat &&
      !MayLogAgain(now, kFailedSyncWarningInterval, last_sync_warning_)) {
    return;
  }
  last_sync_warning_ = now;
  last_sync_warning_errno_ = err;
  // The ages below are never negative: RunDueSyncPoint runs one only
  // at a `now` no earlier than last_sync_, which is no earlier than
  // started_ (its first value) and than any last_good_sync_ (a past value
  // of it); a clock set back holds sync points off until it catches up.
  absl::StatusOr<int64_t> rows = CountDirtyRows(ctx_);
  std::string kept = rows.ok()
                         ? absl::StrCat("keeping ", *rows, " dirty rows")
                         : absl::StrCat("keeping the dirty rows (not counted: ",
                                        rows.status().ToString(), ")");
  std::string since =
      last_good_sync_.has_value()
          ? absl::StrCat("the last sync point that succeeded was ",
                         absl::FormatDuration(now - *last_good_sync_), " ago")
          : absl::StrCat("no sync point has succeeded since the start ",
                         absl::FormatDuration(now - started_), " ago");
  LOG(WARNING) << "periodic sync of the backing filesystems failed, " << kept
               << "; " << since
               << " (while it fails the same way, at most one such line a "
                  "minute): "
               << failed;
}

}  // namespace dcfs
