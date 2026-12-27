// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/clock_reading.h"

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/status.h"

namespace bedrock {

absl::StatusOr<absl::Time> ClockReading::ToStatusOr() const {
  if (ok()) return time_;
  return ErrnoToStatus(error_number_, "clock_gettime");
}

}  // namespace bedrock
