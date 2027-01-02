// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_PERIODIC_SYNC_H_
#define DCFS_PERIODIC_SYNC_H_

#include <atomic>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_failures.h"
#include "dcfs/sync_point.h"
#include "dcfs/time_ticks.h"
#include "dcfs/tried_lock.h"

namespace dcfs {

// The cache's durable point: if anything committed since the last one, fsyncs
// the cache database's WAL (sqlite3::Connection::MakeDurable), after which a
// power cut loses no commit made so far. The periodic sync point's
// (PeriodicSync::RunDueSyncPoint), and an FSYNC's or FSYNCDIR's before its
// reply.
absl::Status MakeCacheDurable(Context &ctx);

// When the daemon syncs the backing filesystem and the cache, and what it
// remembers of it: the period, the point under way, the timer and the failures
// logged. What a point does is SyncPoint's.
class PeriodicSync {
 public:
  // `ctx` must outlive it. The first period counts from `started`.
  PeriodicSync(Context &ctx, absl::Time started);

  ~PeriodicSync() = default;
  // Neither copied nor moved: a daemon has one.
  PeriodicSync(PeriodicSync &&) = delete;
  PeriodicSync &operator=(PeriodicSync &&) = delete;
  PeriodicSync(const PeriodicSync &) = delete;
  PeriodicSync &operator=(const PeriodicSync &) = delete;

  // Called after every request, once it is answered: does the next step of the
  // sync point under way, or of a new one if one is due (docs/rules/design/
  // sync-points.md, "Sync points run"), and says whether there is more to do. A
  // failure of MakeCacheDurable, a point's end, is logged at ERROR and ends the
  // run; another at WARNING, as no request may fail over it. `now` is
  // Context::now, read after the reply. `as_one_begins` is called as a point
  // begins. One request at a time takes a step, which may wait for a disk: one
  // that finds something to do meanwhile leaves it to that one, which then says
  // that there is more. With nothing to do it takes no lock.
  bool RunDueSyncPoint(Request &request, ClockReading now,
                       DiskRef<void()> as_one_begins)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk, !steps_);
  // The sync timer (docs/rules/style/no-timers.md; russ, 2026-12-23: "Yes, I
  // approve that one timer."): `set` makes OnSyncTimer be called once, that
  // long from then, in place of any time set before, and RunDueSyncPoint after
  // it. It decides when a point begins, never what one may clear. OnSyncTimer
  // may come while another thread takes a step.
  void UseSyncTimer(absl::AnyInvocable<void(absl::Duration after) const> set) {
    set_timer_ = std::move(set);
  }
  void OnSyncTimer();
  // DCFS_IOC_SYNC (dcfs/dcfs_ioctl.h; formal/app_sync.tla's Ioctl, and the
  // read-only remount's RemountSync): a sync point a program asks for, now
  // and whatever is due: syncfs of every backing filesystem and the dirty
  // set's clearing (SyncBacking), then the cache's durable point. OK only
  // once both succeeded: then everything written through dcfs before the
  // request is durable on the backing (and every cache commit so far in
  // the cache). A failed durable point poisons the run, as
  // RunDueSyncPoint's does. Run between requests, as RunDueSyncPoint is
  // (fuse_dispatch.cc): it is no step of a request on a node.
  absl::Status SyncNow(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk, !steps_);

 private:
  // Whether a sync point's backing half has a reason to run now: a dirty
  // row past the kernel's expiry for its kind (see RunDueSyncPoint).
  bool SyncDue(const DirtyBounds &old) const;
  // Whether, at `now`, a point may have a next step or one may begin: what
  // TakeStep then finds out. Without it each cached answer would take a lock.
  bool MayHaveStep(absl::Time now) const;
  // MayHaveStep, if the kernel has no period: whether there is a row whose age
  // is to be noted, or one that is old enough, and no point was too short ago.
  bool MayHaveOldRow(absl::Time now) const;
  // NoteDirtyAges, and what MayHaveOldRow goes by.
  void NoteAges() ABSL_EXCLUSIVE_LOCKS_REQUIRED(steps_);
  // Whether the period has not passed since the last point began.
  bool WithinPeriod(absl::Time now) const;
  // RunDueSyncPoint, once there may be something to do.
  bool TakeStep(Request &request, absl::Time now, DiskRef<void()> as_one_begins)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk, !steps_);
  bool GoOnWithSyncPoint(Request &request, absl::Time now,
                         DiskRef<void()> as_one_begins)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk, steps_);
  // Begins a sync point if one is due: whether it did.
  bool BeginDueSyncPoint(absl::Time now, DiskRef<void()> as_one_begins)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk, steps_);
  // The next step of the one under way, or its end: whether more is left.
  bool StepSyncPoint(Request &request, absl::Time now)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk, steps_);
  // Counts and logs what `point`, which ended with `synced` or awaits its
  // proof, has done.
  void EndSyncPoint(absl::Time now, const SyncPoint &point, absl::Status synced)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(steps_);
  // Logs, for the objects a point `met` that may be gone (SyncPoint::
  // may_be_gone), one line if there is one it has not said yet.
  void SayWhatMayBeGone(std::span<const InodeId> met)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(steps_);
  // Whether the timer is to be set, unless it is for no later: if there is one,
  // and a row that drives a point.
  bool WantsTimer(absl::Time now) const;
  // Sets the timer for the oldest row that drives a point, if one does.
  void SetSyncTimer(absl::Time now) ABSL_EXCLUSIVE_LOCKS_REQUIRED(steps_);
  // What is left to sync after it.
  absl::Status CountLeft(const SyncPoint &point, bool ended)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(steps_);
  // Notes that a sync point failed at `now` with `failed`, and logs it at
  // WARNING if failures_ gives it a line: how many dirty rows are kept and how
  // long since the last sync point that succeeded (or the start).
  void WarnFailedSync(absl::Time now, const absl::Status &failed);

  Context &ctx_;
  // When the daemon started, for WarnFailedSync's "since the start".
  absl::Time started_;
  SyncFailures failures_;
  // Held for a step, also while that waits for a disk.
  TriedLock steps_;
  // Somebody has found it held since the one who holds it last looked.
  std::atomic<bool> was_held_ = false;
  // What SayWhatMayBeGone has said.
  absl::flat_hash_set<int64_t> said_may_be_gone_ ABSL_GUARDED_BY(steps_);
  // TimeTicks of when the last sync point ran (or was attempted); see
  // RunDueSyncPoint. Set only by RunDueSyncPoint, which ends with a durable
  // point: a reset without one would let commits older than one period wait
  // (formal/known_bugs/durability_sync_point_skips_checkpoint.tla). Like the
  // other atomics it is read without the lock (MayHaveStep), and what is done
  // is decided with it.
  std::atomic<int64_t> last_sync_;
  // Of when the rows' ages were last noted: Context::dirty's `seq`, and its
  // oldest row of each kind, with TimeTicks of when that was first seen. (At
  // the start none was: no `seq` is so large.)
  struct Aged {
    std::atomic<uint64_t> seq = std::numeric_limits<uint64_t>::max();
    std::atomic<uint64_t> any_seq = 0;
    std::atomic<uint64_t> atime_seq = 0;
    std::atomic<int64_t> any_seen = 0;
    std::atomic<int64_t> atime_seen = 0;
  };
  Aged aged_;
  // The sync point under way, if it syncs any object and not the cache alone.
  std::optional<SyncPoint> sync_point_ ABSL_GUARDED_BY(steps_);
  // Whether there is one.
  std::atomic<bool> under_way_ = false;
  // The sync timer, if the daemon has given one: TimeTicks of when it is set
  // for, by Context::now, or kNever; and whether it has come since the last
  // point began.
  absl::AnyInvocable<void(absl::Duration after) const> set_timer_;
  static constexpr int64_t kNever = std::numeric_limits<int64_t>::max();
  std::atomic<int64_t> timer_due_ = kNever;
  std::atomic<bool> timer_came_ = false;
  // One that has committed and waits for a proof (SyncPoint::AwaitsProof).
  std::optional<SyncPoint> unproved_ ABSL_GUARDED_BY(steps_);
  // Its proof has come once Context::dirty.proved_at is more (SyncPoint::
  // ProvedPast); if there is none, no proof is.
  static constexpr uint64_t kNoProof = std::numeric_limits<uint64_t>::max();
  std::atomic<uint64_t> proved_past_ = kNoProof;
  // sync_point_ was that one, and goes on.
  bool point_was_proved_ ABSL_GUARDED_BY(steps_) = false;
};

}  // namespace dcfs

#endif  // DCFS_PERIODIC_SYNC_H_
