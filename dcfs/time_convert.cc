// SPDX-License-Identifier: MIT
#include "dcfs/time_convert.h"

#include <ctime>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace dcfs {

absl::StatusOr<absl::Time> FromTimespec(const struct timespec &) {
  return absl::UnimplementedError("FromTimespec");
}

absl::StatusOr<struct timespec> TimespecFromTime(absl::Time) {
  return absl::UnimplementedError("TimespecFromTime");
}

}  // namespace dcfs
