// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/periodic_sync.h"

#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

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
#include "dcfs/dirty_ages.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sync_failures.h"
#include "dcfs/sync_point.h"
#include "dcfs/time_ticks.h"

namespace dcfs {

namespace {

// Of its own, so that the clock's failure costs a request without one nothing.
[[gnu::cold, gnu::noinline]] void LogNoTime(ClockReading failed) {
  LOG_EVERY_N_SEC(WARNING, 60)
      << "no periodic sync point, and no access time of a listing, while the "
         "time cannot be read: "
      << failed.ToStatusOr().status();
}

// Of its own, so that the answers that need it not save no registers for it.
[[gnu::noinline]] bool HasPassedExactly(int64_t since, absl::Duration wait,
                                        absl::Time now) {
  return TimeTicks(now - wait) >= since;
}

// Whether `wait` has passed at `now` since `since`, which is TimeTicks.
bool HasPassed(int64_t since, absl::Duration wait, absl::Time now) {
  // By the whole seconds first: it is cheaper, and enough for most answers.
  int64_t seconds = absl::ToUnixSeconds(now) - SecondOfTicks(since);
  return absl::Seconds(seconds + 1) > wait &&
         HasPassedExactly(since, wait, now);
}

// TimeTicks of when the row with `seq` was first seen. (One that was not may be
// of any age.)
int64_t SeenTicks(const DirtyAges &ages, uint64_t seq) {
  return TimeTicks(ages.FirstSeen(seq).value_or(absl::UnixEpoch()));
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
    : ctx_(ctx), started_(started), last_sync_(TimeTicks(started)) {}

bool PeriodicSync::SyncDue(const DirtyBounds &old) const {
  auto due = [](uint64_t oldest, uint64_t bound) {
    return oldest != 0 && oldest <= bound;
  };
  return due(ctx_.dirty.any_seq, old.mutation) ||
         due(ctx_.dirty.atime_seq, old.atime);
}

bool PeriodicSync::RunDueSyncPoint(Request &request, ClockReading now,
                                   DiskRef<void()> as_one_begins) {
  if (!now.ok()) {
    // No request may fail over it, and the rows stay. No timer is set: the
    // next request asks again.
    LogNoTime(now);
    return false;
  }
  DirtyState &dirty = ctx_.dirty;
  if (dirty.moved_seq != dirty.seq) {
    dirty.moved_seq = dirty.seq;
    dirty.moved_at = *now;
  }
  bool more = (MayHaveStep(*now) || WantsTimer(*now)) &&
              TakeStep(request, *now, as_one_begins);
  ctx_.events->DaemonWorked(ctx_, more);
  return more;
}

bool PeriodicSync::WithinPeriod(absl::Time now) const {
  absl::Duration period = ctx_.writeback.period;
  return period > absl::ZeroDuration() && TimeTicks(now - period) < last_sync_;
}

bool PeriodicSync::MayHaveStep(absl::Time now) const {
  if (under_way_ || ctx_.dirty.proved_at > proved_past_ || timer_came_) {
    return true;
  }
  absl::Duration period = ctx_.writeback.period;
  // Without a period a point begins for a row alone (BeginDueSyncPoint).
  if (period == absl::ZeroDuration()) return MayHaveOldRow(now);
  return HasPassed(last_sync_, period, now);
}

bool PeriodicSync::MayHaveOldRow(absl::Time now) const {
  const DirtyState &dirty = ctx_.dirty;
  const WritebackSettings &kernel = ctx_.writeback;
  if (dirty.any_seq == 0 && dirty.atime_seq == 0) return false;
  // Each change is noted at once, as a row's age counts from there.
  if (dirty.seq != aged_.seq || dirty.any_seq != aged_.any_seq ||
      dirty.atime_seq != aged_.atime_seq) {
    return true;
  }
  if (!HasPassed(last_sync_, kernel.expiry, now)) return false;
  return (dirty.any_seq != 0 &&
          HasPassed(aged_.any_seen, kernel.Wait(), now)) ||
         (dirty.atime_seq != 0 &&
          HasPassed(aged_.atime_seen, kernel.AtimeWait(), now));
}

void PeriodicSync::NoteAges() {
  NoteDirtyAges(ctx_);
  const DirtyState &dirty = ctx_.dirty;
  aged_.any_seen = SeenTicks(dirty.ages, dirty.any_seq);
  aged_.atime_seen = SeenTicks(dirty.atime_ages, dirty.atime_seq);
  // After the times that they stand for.
  aged_.any_seq = dirty.any_seq;
  aged_.atime_seq = dirty.atime_seq;
  aged_.seq = dirty.seq;
}

bool PeriodicSync::TakeStep(Request &request, absl::Time now,
                            DiskRef<void()> as_one_begins) {
  // Said before the lock is tried, and read after it is given back: whoever
  // finds it held has said so before the one who holds it looks. Both are
  // needed, and a look before the lock is given back would be too early. (Each
  // is an exchange, as a store and a later load of another atomic may change
  // places.)
  was_held_.exchange(true);
  if (!steps_.TryLock()) return false;
  was_held_.exchange(false);
  bool more = GoOnWithSyncPoint(request, now, as_one_begins);
  if (!more) SetSyncTimer(now);
  // (For MayHaveStep alone, which decides nothing.)
  under_way_.store(sync_point_.has_value(), std::memory_order_relaxed);
  proved_past_.store(unproved_.has_value() ? unproved_->ProvedPast() : kNoProof,
                     std::memory_order_relaxed);
  steps_.Unlock();
  return was_held_.exchange(false) || more;
}

bool PeriodicSync::GoOnWithSyncPoint(Request &request, absl::Time now,
                                     DiskRef<void()> as_one_begins) {
  if (!sync_point_.has_value() && unproved_.has_value() &&
      unproved_->Proved(ctx_)) {
    sync_point_ = std::exchange(unproved_, std::nullopt);
    point_was_proved_ = true;
  }
  if (!sync_point_.has_value()) {
    bool within = WithinPeriod(now);
    if (timer_came_.exchange(false)) {
      // Set before the period was: a period of zero is no timer.
      if (ctx_.writeback.period == absl::ZeroDuration()) return false;
      // For due rows alone: it wakes no disk for another reason.
      NoteDirtyAges(ctx_);
      within = !SyncDue(OldEnough(ctx_, now));
    }
    if (within || !BeginDueSyncPoint(now, as_one_begins)) return false;
  }
  return StepSyncPoint(request, now);
}

bool PeriodicSync::BeginDueSyncPoint(absl::Time now,
                                     DiskRef<void()> as_one_begins) {
  const WritebackSettings &kernel = ctx_.writeback;
  NoteAges();
  DirtyBounds old = OldEnough(ctx_, now);
  // formal/durability.tla's PointDue. A period of zero turns the kernel's
  // periodic writeback off, and dcfs's periodic sync point with it (russ,
  // 2026-12-18: "No periodic sync"): then one runs only for a due row, and
  // at most once an expiry.
  if (kernel.period == absl::ZeroDuration() &&
      (!SyncDue(old) || TimeTicks(now - kernel.expiry) < last_sync_)) {
    return false;
  }
  last_sync_ = TimeTicks(now);
  as_one_begins();
  // With no row due no backing syscall is made, and no row is looked at: the
  // disks may be spun down.
  if (SyncDue(old)) {
    sync_point_.emplace(old, unproved_.has_value());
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
      << absl::FormatDuration(now - TimeOfTicks(last_sync_));
  SayWhatMayBeGone(point.may_be_gone());
  // Only a sync point that ran says whether syncing fails: one not due (a
  // raised vm.dirty_expire_centisecs, with a period) leaves the last
  // failure standing, so the next failure is still a repeat
  // (WarnFailedSync). Safe to carry on after one: the dirty rows stay, and
  // only cost a larger re-read after a crash.
  if (synced.ok()) {
    failures_.Succeeded(now);
  } else {
    WarnFailedSync(now, synced);
  }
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
    absl::StatusOr<bool> stepped = point.Step(
        ctx_, request, unproved_.has_value() ? &*unproved_ : nullptr);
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

bool PeriodicSync::WantsTimer(absl::Time now) const {
  if (!set_timer_ || ctx_.writeback.period == absl::ZeroDuration()) {
    return false;
  }
  if (!ctx_.dirty.any && !ctx_.dirty.atime) return false;
  // As soon as it would for a change made now: soon enough for any.
  return timer_due_ > TimeTicks(now + ctx_.writeback.Wait() +
                                WritebackSettings::kAfterTheKernel);
}

void PeriodicSync::SetSyncTimer(absl::Time now) {
  if (!WantsTimer(now)) return;
  absl::Time due = SyncTimerDue(ctx_, now);
  int64_t ticks = TimeTicks(due);
  if (timer_due_ <= ticks) return;
  // First: the timer may come at once (OnSyncTimer).
  timer_due_ = ticks;
  set_timer_(due - now);
}

void PeriodicSync::OnSyncTimer() {
  timer_due_ = kNever;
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
  // Quiet as a periodic point is: its success at VLOG, its failure through
  // WarnFailedSync (a line a minute while it fails the same way), so that a
  // program that asks again and again does not flood the log. A success
  // resets what the warning counts from, as a periodic point's does.
  absl::Status synced = SyncBacking(ctx_, request, SyncPointLog::kVerbose);
  if (!synced.ok()) {
    WarnFailedSync(now, synced);
    return synced;
  }
  failures_.Succeeded(now);
  // As RunDueSyncPoint's: nothing repairs it, and the run ends.
  absl::Status durable = MakeCacheDurable(ctx_);
  LOG_IF(ERROR, !durable.ok())
      << "DCFS_IOC_SYNC: fsync of the cache's WAL failed; dcfs discards the "
         "cache and stops: "
      << durable;
  return durable;
}

void PeriodicSync::WarnFailedSync(absl::Time now, const absl::Status &failed) {
  std::optional<SyncFailures::Line> line =
      failures_.Failed(now, StatusToErrno(failed));
  if (!line.has_value()) return;
  // The ages below are never negative: RunDueSyncPoint runs one only
  // at a `now` no earlier than last_sync_, which is no earlier than
  // started_ (its first value) and than any last_good (a past value of
  // it); a clock set back holds sync points off until it catches up.
  absl::StatusOr<int64_t> rows = CountDirtyRows(ctx_);
  std::string kept = rows.ok()
                         ? absl::StrCat("keeping ", *rows, " dirty rows")
                         : absl::StrCat("keeping the dirty rows (not counted: ",
                                        rows.status().ToString(), ")");
  std::string since =
      line->last_good.has_value()
          ? absl::StrCat("the last sync point that succeeded was ",
                         absl::FormatDuration(now - *line->last_good), " ago")
          : absl::StrCat("no sync point has succeeded since the start ",
                         absl::FormatDuration(now - started_), " ago");
  LOG(WARNING) << "periodic sync of the backing filesystems failed, " << kept
               << "; " << since
               << " (while it fails the same way, at most one such line a "
                  "minute): "
               << failed;
}

}  // namespace dcfs
