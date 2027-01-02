// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/spinup_monitor.h"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/syscalls_process.h"
#include "dcfs/disk_counters.h"
#include "dcfs/protocol_events.h"
#include "dcfs/shared_estimate.h"

namespace dcfs {
namespace {

// What the kernel keeps of an object once it has read it: bits of
// SpinupMonitor::asked_.
constexpr uint8_t kListing = 1;
constexpr uint8_t kTarget = 2;
constexpr uint8_t kXattrs = 4;

// The bit of what `op` asks for; 0 for any other request.
uint8_t Asks(Op op) {
  if (op == Op::kReaddir || op == Op::kReaddirplus) return kListing;
  if (op == Op::kReadlink) return kTarget;
  if (op == Op::kGetxattr || op == Op::kListxattr) return kXattrs;
  return 0;
}

// How long a look at the disks' counters holds: no longer is the time of a use
// in doubt. chosen: nothing beside the shortest of kSpindownTimes.
constexpr absl::Duration kLookLasts = absl::Seconds(1);

// (Another by the time it is used costs time alone.)
size_t ThisCpu() { return static_cast<size_t>(syscalls::sched_getcpu()); }

bool AsksForMetadata(Op op) {
  return Asks(op) != 0 || op == Op::kLookup || op == Op::kGetattr ||
         op == Op::kOpendir || op == Op::kAccess || op == Op::kStatfs;
}

}  // namespace

void SpinupMonitor::WatchDisks(ReadIos read_ios, absl::Time now) {
  if (!look_.TryLock()) return;
  read_ios_ = std::move(read_ios);
  estimate_.Start(now);
  last_look_ = now;
  LookAtDisks(now);
  look_.Unlock();
}

bool SpinupMonitor::LookIsOld(absl::Time now) {
  // (The last look may have come a little after what this says.)
  absl::Duration since = now - estimate_.LastLook(ThisCpu());
  return since >= kLookLasts ||
         since <= SharedEstimate::kToldWithin - kLookLasts;
}

void SpinupMonitor::Begins(ClockReading now) {
  // The disks are looked at first, so that what the request or the work itself
  // reads is known to come now; but not again for each request of a burst.
  if (!now.ok() || !estimate_.Runs()) return;
  if (LookIsOld(*now)) Look(*now);
}

bool SpinupMonitor::NeedsDisks(const ProtocolRequest &request) {
  if (request.op == Op::kLookup) return true;
  uint8_t asks = Asks(request.op);
  if (asks == 0) return false;
  uint8_t &asked = asked_[request.ino];
  bool first = (asked & asks) == 0;
  asked |= asks;
  return first;
}

void SpinupMonitor::Answered(const ProtocolRequest &request,
                             bool reached_backing, bool kernel_has_name,
                             int errnum, ClockReading now) {
  if (!AsksForMetadata(request.op)) return;
  std::optional<absl::Time> spared;
  // An answer that something is not there needs the disks as well.
  bool answered = errnum == 0 || errnum == ENOENT || errnum == ENODATA;
  // (Asked also of a request that dcfs passed on: the kernel has read it now.)
  if (estimate_.Runs() && answered && NeedsDisks(request) && !kernel_has_name &&
      !reached_backing && now.ok()) {
    spared = *now;
  }
  estimate_.Answered(ThisCpu(), !reached_backing, spared);
}

void SpinupMonitor::Worked(uint64_t backing_calls, ClockReading now) {
  // (Each is only read if nothing has happened, as after most answers.)
  bool called = backing_calls_.load(std::memory_order_relaxed) != backing_calls;
  if (called) backing_calls_.store(backing_calls, std::memory_order_relaxed);
  bool let_go = let_go_.load(std::memory_order_relaxed) &&
                let_go_.exchange(false, std::memory_order_relaxed);
  if (!now.ok() || !estimate_.Runs()) return;
  // An answer of the cache alone costs no look.
  if (called || let_go || LookIsOld(*now)) Look(*now);
}

void SpinupMonitor::Look(absl::Time now) {
  // Said before the lock is tried, each time, and asked after it is given back:
  // whoever finds it held has said so before the holder asks. (Each is an
  // exchange, as a store and a later load of another atomic may change places.)
  do {
    wanted_.exchange(true);
    if (!look_.TryLock()) return;
    wanted_.exchange(false);
    LookAtDisks(now);
    look_.Unlock();
  } while (wanted_.exchange(false));
}

void SpinupMonitor::LookAtDisks(absl::Time now) {
  if (!estimate_.Runs()) return;
  absl::StatusOr<DiskIos> ios = read_ios_();
  if (!ios.ok()) {
    LOG(WARNING) << "the disks' counters cannot be read, so dcfs stats has no "
                    "spin-ups from now on: "
                 << ios.status();
    estimate_.Stop();
    return;
  }
  std::optional<absl::Time> used_since;
  if (ios->in_flight || ios->completed != last_ios_.completed) {
    used_since = last_look_;
  }
  estimate_.Looked(used_since, now);
  last_ios_ = *ios;
  last_look_ = now;
}

SpinupMonitor::Report SpinupMonitor::ReportAt(absl::Time now) {
  SharedEstimate::Totals totals = estimate_.Report(now);
  return {.since = since_,
          .metadata_requests = totals.from_cache + totals.passed_on,
          .from_cache = totals.from_cache,
          .spinups = totals.spinups};
}

}  // namespace dcfs
