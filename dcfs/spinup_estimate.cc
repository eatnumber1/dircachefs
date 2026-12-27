// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/spinup_estimate.h"

#include <cstddef>

#include "absl/time/time.h"

namespace dcfs {

void SpinupEstimate::History::Use(absl::Time at) {
  for (size_t which = 0; which < kSpindownTimes.size(); ++which) {
    Disks until = Until(which, at);
    if (until.asleep > disks_[which].asleep) ++disks_[which].spinups;
    disks_[which].asleep = until.asleep;
  }
  last_use_ = at;
}

SpinupEstimate::Disks SpinupEstimate::History::Until(size_t which,
                                                     absl::Time now) const {
  Disks disks = disks_[which];
  absl::Duration quiet = now - last_use_;
  if (quiet > kSpindownTimes[which]) {
    disks.asleep += quiet - kSpindownTimes[which];
  }
  return disks;
}

SpinupEstimate::SpinupEstimate(absl::Time start)
    : without_dcfs_(start), with_dcfs_(start) {}

void SpinupEstimate::DisksUsed(absl::Time quiet_until, absl::Time at) {
  absl::Time last_use = with_dcfs_.last_use();
  for (size_t which = 0; which < kSpindownTimes.size(); ++which) {
    absl::Duration spindown = kSpindownTimes[which];
    // Known to have slept: they are up from `quiet_until`. Else whether they
    // slept at all depends on when the use came.
    bool slept = quiet_until - last_use > spindown;
    if (at - (slept ? quiet_until : last_use) > spindown) {
      ++left_out_[which];
    }
  }
  without_dcfs_.Use(quiet_until);
  with_dcfs_.Use(quiet_until);
  without_dcfs_.AwakeUntil(at);
  with_dcfs_.AwakeUntil(at);
}

void SpinupEstimate::AnsweredFromCache(absl::Time at) {
  without_dcfs_.Use(at);
  // The clock was set back.
  if (at < with_dcfs_.last_use()) with_dcfs_.AwakeUntil(at);
}

SpinupEstimate::Rows SpinupEstimate::Report(absl::Time now) const {
  Rows rows;
  for (size_t which = 0; which < kSpindownTimes.size(); ++which) {
    rows[which] = {.spindown = kSpindownTimes[which],
                   .without_dcfs = without_dcfs_.Until(which, now),
                   .with_dcfs = with_dcfs_.Until(which, now),
                   .left_out = left_out_[which]};
  }
  return rows;
}

}  // namespace dcfs
