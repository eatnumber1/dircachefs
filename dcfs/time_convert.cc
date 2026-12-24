// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/time_convert.h"

#include <cstdint>
#include <ctime>
#include <optional>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/time/time.h"

namespace dcfs {
namespace {
constexpr int64_t kNanosPerSecond = 1000000000;
// "Never saturates" (time_convert.h) holds for a 64-bit time_t, whose range
// is absl::Time's.
static_assert(sizeof(time_t) == sizeof(int64_t));
}  // namespace

absl::StatusOr<absl::Time> FromTimespec(const struct timespec &ts) {
  if (ts.tv_nsec < 0 || ts.tv_nsec >= kNanosPerSecond) {
    return absl::InvalidArgumentError(
        absl::StrFormat("tv_nsec %d is not in [0, 1e9)", ts.tv_nsec));
  }
  return absl::FromUnixSeconds(ts.tv_sec) + absl::Nanoseconds(ts.tv_nsec);
}

absl::StatusOr<struct timespec> TimespecFromTime(absl::Time time) {
  if (time == absl::InfinitePast() || time == absl::InfiniteFuture()) {
    return absl::InvalidArgumentError("an infinite time has no timespec");
  }
  return absl::ToTimespec(time);
}

std::string FormatTimeOf(absl::Time time) {
  struct timespec ts = absl::ToTimespec(time);
  return absl::StrFormat("%d.%09d", ts.tv_sec, ts.tv_nsec);
}

bool BtimesAgree(std::optional<absl::Time> a, std::optional<absl::Time> b) {
  return !a || !b || *a == *b;
}

}  // namespace dcfs
