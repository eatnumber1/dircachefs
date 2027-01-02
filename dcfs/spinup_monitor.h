// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SPINUP_MONITOR_H_
#define DCFS_SPINUP_MONITOR_H_

// What `dcfs stats` reports, kept from what the daemon tells of each request:
// how many the cache answered, and the spin-ups that saved
// (dcfs/spinup_estimate.h; docs/design.md, "The spin-ups dcfs avoids").
//
// Decides which answers of the cache would have needed the disks without dcfs,
// and when to look at the disks' counters; it makes no system call itself.
// For reports alone: nothing that dcfs serves depends on it.
//
// Requests may be answered at once. What an answer counts is its CPU's
// (dcfs/shared_estimate.h), and one at a time looks at the counters, for which
// no other waits. If the calls of two on the source overlap, the one that ends
// first may look for both; what the disks did for the other after that is seen
// at the next look, and the estimate leaves the quiet time until then out.

#include <atomic>
#include <cstdint>
#include <optional>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "dcfs/disk_counters.h"
#include "dcfs/protocol_events.h"
#include "dcfs/shared_estimate.h"
#include "dcfs/spinup_estimate.h"
#include "dcfs/tried_lock.h"

namespace dcfs {

class SpinupMonitor {
 public:
  using ReadIos = absl::AnyInvocable<absl::StatusOr<DiskIos>() const>;

  struct Report {
    absl::Time since;
    // Requests for names, attributes and listings, and those of them that the
    // cache answered.
    int64_t metadata_requests = 0;
    int64_t from_cache = 0;
    // nullopt where the disks' counters cannot be read (an NFS source).
    std::optional<SpinupEstimate::Rows> spinups;
  };

  explicit SpinupMonitor(absl::Time since) : since_(since) {}

  // From `now` on the disks are watched through `read_ios`, awake now. Before
  // any request is served.
  void WatchDisks(ReadIos read_ios, absl::Time now)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!look_);

  // A request arrived, or the daemon begins work of its own.
  void Begins(ClockReading now) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!look_);
  // It was answered: `reached_backing`, whether dcfs asked the source for it;
  // `kernel_has_name`, whether it asked for a name that the kernel has, and
  // asks for again only because dcfs has it do so; `errnum`, the reply's
  // errno, 0 for none.
  void Answered(const ProtocolRequest &request, bool reached_backing,
                bool kernel_has_name, int errnum, ClockReading now);
  // The daemon has done work of its own, or a part of it: what follows each
  // request, and what its timer begins. It has made `backing_calls` calls on
  // the source since it started.
  void Worked(uint64_t backing_calls, ClockReading now)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!look_);
  // The kernel holds `id` no more, whose descriptors dcfs may have closed.
  void Forgot(Ino id) {
    asked_.erase(id);
    let_go_.store(true, std::memory_order_relaxed);
  }

  Report ReportAt(absl::Time now);

 private:
  // Whether an answer to `request` would have needed the disks without dcfs, if
  // the kernel had nothing of it in memory. It has a name's object while it
  // holds the object, and what it has once read of the object.
  bool NeedsDisks(const ProtocolRequest &request);
  // Whether the last look has become too old to go by, or the clock was set
  // back since: what the cache answers until the next look is then told of in
  // its order.
  bool LookIsOld(absl::Time now);
  // Has the disks looked at: by the caller, or by who does so already, once
  // more.
  void Look(absl::Time now) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!look_);
  void LookAtDisks(absl::Time now) ABSL_EXCLUSIVE_LOCKS_REQUIRED(look_);

  absl::Time since_;
  SharedEstimate estimate_;
  // One looks at the disks' counters at a time. Another that wants a look does
  // not wait for it, and has said so (wanted_), before it tried.
  TriedLock look_;
  std::atomic<bool> wanted_ = false;
  // Null where there are no counters.
  ReadIos read_ios_ ABSL_GUARDED_BY(look_);
  DiskIos last_ios_ ABSL_GUARDED_BY(look_);
  absl::Time last_look_ ABSL_GUARDED_BY(look_);
  // What may have used the disks: the calls on the source when Worked last
  // asked, and whether an object was let go since.
  std::atomic<uint64_t> backing_calls_ = 0;
  std::atomic<bool> let_go_ = false;
  // Of the objects the kernel holds, what it has asked of each (kListing and
  // the others), so this grows with the kernel's inode cache at most.
  absl::flat_hash_map<Ino, uint8_t> asked_;
};

}  // namespace dcfs

#endif  // DCFS_SPINUP_MONITOR_H_
