// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/spinup_monitor.h"

#include <cerrno>
#include <cstdint>
#include <optional>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "dcfs/disk_counters.h"
#include "dcfs/protocol_events.h"
#include "dcfs/spinup_estimate.h"

namespace dcfs {
namespace {

// What the kernel keeps of an object once it has read it: bits of
// SpinupMonitor::asked_.
constexpr uint8_t kListing = 1;
constexpr uint8_t kTarget = 2;
constexpr uint8_t kXattrs = 4;

// How far off the time of a use may be. chosen: nothing beside the shortest of
// kSpindownTimes.
constexpr absl::Duration kLookLasts = absl::Seconds(1);

// The bit of what `op` asks for; 0 for any other request.
uint8_t Asks(Op op) {
  if (op == Op::kReaddir || op == Op::kReaddirplus) return kListing;
  if (op == Op::kReadlink) return kTarget;
  if (op == Op::kGetxattr || op == Op::kListxattr) return kXattrs;
  return 0;
}

bool AsksForMetadata(Op op) {
  return Asks(op) != 0 || op == Op::kLookup || op == Op::kGetattr ||
         op == Op::kOpendir || op == Op::kAccess || op == Op::kStatfs;
}

}  // namespace

void SpinupMonitor::WatchDisks(ReadIos read_ios, absl::Time now) {
  read_ios_ = std::move(read_ios);
  estimate_.emplace(now);
  last_look_ = now;
  LookAtDisks(now);
}

void SpinupMonitor::Begins(ClockReading now) {
  // The disks are looked at first, so that what the request or the work itself
  // reads is known to come now; but not again for each request of a burst.
  if (!now.ok() || !estimate_.has_value()) return;
  if (*now - last_look_ >= kLookLasts) LookAtDisks(*now);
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
                             bool reached_backing, int errnum,
                             ClockReading now) {
  bool had_name = std::exchange(kernel_has_name_, false);
  if (!AsksForMetadata(request.op)) return;
  ++metadata_requests_;
  if (!reached_backing) ++from_cache_;
  if (!estimate_.has_value()) return;
  SpinupEstimate &estimate = *estimate_;
  // An answer that something is not there needs the disks as well.
  if (errnum != 0 && errnum != ENOENT && errnum != ENODATA) return;
  // Asked also of a request that dcfs passed on: the kernel has read it now.
  bool needs_disks = NeedsDisks(request) && !had_name;
  if (reached_backing || !needs_disks || !now.ok()) return;
  estimate.AnsweredFromCache(*now);
}

void SpinupMonitor::Worked(uint64_t backing_calls, ClockReading now) {
  bool called = std::exchange(backing_calls_, backing_calls) != backing_calls;
  bool let_go = std::exchange(let_go_, false);
  if (!now.ok()) return;
  // An answer of the cache alone costs no look.
  if (called || let_go || *now - last_look_ >= kLookLasts) LookAtDisks(*now);
}

void SpinupMonitor::LookAtDisks(absl::Time now) {
  if (!estimate_.has_value()) return;
  absl::StatusOr<DiskIos> ios = read_ios_();
  if (!ios.ok()) {
    LOG(WARNING) << "the disks' counters cannot be read, so dcfs stats has no "
                    "spin-ups from now on: "
                 << ios.status();
    estimate_.reset();
    asked_.clear();
    return;
  }
  if (ios->in_flight || ios->completed != last_ios_.completed) {
    estimate_->DisksUsed(last_look_, now);
  }
  last_ios_ = *ios;
  last_look_ = now;
}

SpinupMonitor::Report SpinupMonitor::ReportAt(absl::Time now) const {
  Report report;
  report.since = since_;
  report.metadata_requests = metadata_requests_;
  report.from_cache = from_cache_;
  if (estimate_.has_value()) report.spinups = estimate_->Report(now);
  return report;
}

}  // namespace dcfs
