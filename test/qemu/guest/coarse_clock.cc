// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/coarse_clock.h"

#include <bits/time.h>

#include <ctime>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/time/time.h"
#include "bedrock/syscalls.h"

namespace dcfs {

namespace {

// The first release with multigrain timestamps (v6.13-rc1).
constexpr std::pair<int, int> kMultigrainTimestampsFrom = {6, 13};

bool IsDigits(std::string_view text) {
  return !text.empty() && absl::c_all_of(text, absl::ascii_isdigit);
}

}  // namespace

bool InodeTimesFollowTheTick(std::string_view release) {
  // The major and minor numbers lead, joined by a dot ("6.13.0-rc1"); the
  // rest is the patch level and the build's suffix. Only digits count.
  std::string_view::size_type dot = release.find('.');
  if (dot == std::string_view::npos) return true;
  std::string_view major_text = release.substr(0, dot);
  std::string_view rest = release.substr(dot + 1);
  std::string_view minor_text =
      rest.substr(0, rest.find_first_not_of("0123456789"));
  int major = 0;
  int minor = 0;
  if (!IsDigits(major_text) || !IsDigits(minor_text) ||
      !absl::SimpleAtoi(major_text, &major) ||
      !absl::SimpleAtoi(minor_text, &minor)) {
    return true;
  }
  return std::pair(major, minor) < kMultigrainTimestampsFrom;
}

absl::Status WaitOutACoarseStamp(const struct timespec &time,
                                 std::string_view release) {
  if (!InodeTimesFollowTheTick(release)) return absl::OkStatus();
  while (true) {
    ASSIGN_OR_RETURN(struct timespec now,
                     syscalls::clock_gettime(CLOCK_REALTIME_COARSE));
    if (std::pair(now.tv_sec, now.tv_nsec) >
        std::pair(time.tv_sec, time.tv_nsec)) {
      return absl::OkStatus();
    }
  }
}

absl::Status WaitOutACoarseStamp(const struct timespec &time) {
  ASSIGN_OR_RETURN(auto kernel, syscalls::uname());
  return WaitOutACoarseStamp(time, kernel.release);
}

absl::StatusOr<absl::Time> CoarseNow() {
  ASSIGN_OR_RETURN(auto now, syscalls::clock_gettime(CLOCK_REALTIME_COARSE));
  return absl::TimeFromTimespec(now);
}

absl::StatusOr<absl::Time> NextTick() {
  ASSIGN_OR_RETURN(absl::Time before, CoarseNow());
  absl::Time now = before;
  while (now == before) {
    ASSIGN_OR_RETURN(now, CoarseNow());
  }
  return now;
}

absl::Status WaitOutEveryStamp() {
  ASSIGN_OR_RETURN(auto fine, syscalls::clock_gettime(CLOCK_REALTIME));
  absl::Time now = absl::InfinitePast();
  while (now <= absl::TimeFromTimespec(fine)) {
    ASSIGN_OR_RETURN(now, CoarseNow());
  }
  return absl::OkStatus();
}

}  // namespace dcfs
