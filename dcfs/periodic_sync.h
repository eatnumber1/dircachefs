// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_PERIODIC_SYNC_H_
#define DCFS_PERIODIC_SYNC_H_

#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"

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

  // Called after every request, once it is answered (FuseDispatch::
  // AfterRequest): does the next step of the sync point under way, or of a new
  // one if one is due (docs/rules/design/sync-points.md, "Sync points run"),
  // and says whether there is more to do. A point ends with MakeCacheDurable,
  // whose failure is logged at ERROR and ends the run; another failure is
  // logged at WARNING (WarnFailedSync), as no request may fail over it.
  // `now` is Context::now, read after the reply.
  // `as_one_begins` is called as a point begins, before its first step.
  bool RunDueSyncPoint(Request &request, ClockReading now,
                       absl::FunctionRef<void()> as_one_begins)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The sync timer (docs/rules/style/no-timers.md; russ, 2026-12-23: "Yes, I
  // approve that one timer."): `set` makes OnSyncTimer be called once, that
  // long from then, in place of any time set before, and RunDueSyncPoint after
  // it. It decides when a point begins, never what one may clear.
  void UseSyncTimer(absl::AnyInvocable<void(absl::Duration after)> set) {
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
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

 private:
  // Whether a sync point's backing half has a reason to run now: a dirty
  // row past the kernel's expiry for its kind (see RunDueSyncPoint).
  bool SyncDue(const DirtyBounds &old) const;
  // Begins a sync point if one is due: whether it did.
  bool GoOnWithSyncPoint(Request &request, absl::Time now,
                         absl::FunctionRef<void()> as_one_begins)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  bool BeginDueSyncPoint(absl::Time now,
                         absl::FunctionRef<void()> as_one_begins);
  // The next step of the one under way, or its end: whether more is left.
  bool StepSyncPoint(Request &request, absl::Time now)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Counts and logs what `point`, which ended with `synced` or awaits its
  // proof, has done.
  void EndSyncPoint(absl::Time now, const SyncPoint &point,
                    absl::Status synced);
  // Logs, for the objects a point `met` that may be gone (SyncPoint::
  // may_be_gone), one line if there is one it has not said yet.
  void SayWhatMayBeGone(std::span<const InodeId> met);
  // Sets the timer for the oldest row that drives a point, if one does.
  void SetSyncTimer(absl::Time now);
  // What is left to sync after it.
  absl::Status CountLeft(const SyncPoint &point, bool ended);
  // RunDueSyncPoint's WARNING for a sync point that failed at `now` with
  // `failed`, before failed_at_seq_ records it: how many dirty rows are
  // kept and how long since the last sync point that succeeded (or the
  // start). The first failure after a success, or of the run, is logged,
  // and one whose errno differs from the last line's; a later one at most
  // once kFailedSyncWarningInterval.
  void WarnFailedSync(absl::Time now, const absl::Status &failed);

  Context &ctx_;
  // When the daemon started, for WarnFailedSync's "since the start".
  absl::Time started_;
  // When the last sync point that ran a syncfs succeeded; none yet at
  // first (WarnFailedSync).
  std::optional<absl::Time> last_good_sync_;
  // When WarnFailedSync last logged, and the errno of the failure it
  // logged (StatusToErrno); none yet at first.
  absl::Time last_sync_warning_ = absl::InfinitePast();
  int last_sync_warning_errno_ = 0;
  // What SayWhatMayBeGone has said.
  absl::flat_hash_set<int64_t> said_may_be_gone_;
  // When the last sync point ran (or was attempted); see RunDueSyncPoint.
  // Set only by RunDueSyncPoint, which ends with a durable point: a reset
  // without one would let commits older than one period wait
  // (formal/known_bugs/durability_sync_point_skips_checkpoint.tla).
  absl::Time last_sync_;
  // The dirty table's clock (Context::dirty.seq) when the last sync
  // point's failed syncfs began, nullopt if it did not fail: with no
  // period and an expiry of zero, RunDueSyncPoint runs none again until a row
  // is added.
  std::optional<uint64_t> failed_at_seq_;
  // The sync point under way, if it syncs any object and not the cache alone;
  // and Context::dirty.seq when the last began.
  std::optional<SyncPoint> sync_point_;
  // The sync timer, if the daemon has given one: when it is set for, by
  // Context::now, or never; and whether it has come since the last point
  // began.
  absl::AnyInvocable<void(absl::Duration after)> set_timer_;
  absl::Time timer_due_ = absl::InfiniteFuture();
  bool timer_came_ = false;
  // One that has committed and waits for a proof (SyncPoint::AwaitsProof).
  std::optional<SyncPoint> unproved_;
  // sync_point_ was that one, and goes on.
  bool point_was_proved_ = false;
  uint64_t point_began_at_seq_ = 0;
};

}  // namespace dcfs

#endif  // DCFS_PERIODIC_SYNC_H_
