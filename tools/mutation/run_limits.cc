// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/run_limits.h"

#include <cstdint>
#include <span>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "tools/mutation/report.h"

namespace dcfs {

absl::StatusOr<bool> RunLimits::EndsBefore(std::span<const int> ids) {
  if (deadline_.has_value()) {
    ASSIGN_OR_RETURN(absl::Time now, surroundings_.clock());
    if (now >= *deadline_) {
      over_time_.insert(ids.begin(), ids.end());
      surroundings_.log(absl::StrCat("time budget spent: ", over_time_.size(),
                                     " mutants not run"));
      return true;
    }
  }
  // Once the disk is short the run does not go on: a later part would take a
  // mutant whose earlier part was left out for a survivor.
  if (short_of_disk_.empty()) {
    ASSIGN_OR_RETURN(int64_t free, surroundings_.free_disk());
    if (free >= kDiskFloorBytes) return false;
  }
  short_of_disk_.insert(ids.begin(), ids.end());
  constexpr int64_t kGiB = int64_t{1} << 30;
  surroundings_.log(absl::StrCat("less than ", kDiskFloorBytes / kGiB,
                                 " GiB of disk free: ", short_of_disk_.size(),
                                 " mutants not run"));
  return true;
}

NotRun RunLimits::not_run() const {
  return {.time = over_time_.size(), .disk = short_of_disk_.size()};
}

}  // namespace dcfs
