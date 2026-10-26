// SPDX-License-Identifier: MIT
#include "dcfs/kernel_release.h"

#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

// The first release with 150c174a6053 (v6.13-rc1), as major and minor.
constexpr std::pair<int, int> kSyncfsReportsStoppedExt4From = {6, 13};

}  // namespace

bool SyncfsReportsStoppedExt4(std::string_view release) {
  // The major and minor numbers lead ("6.13.0-rc1"); the rest is the patch
  // level and the build's suffix.
  std::vector<std::string_view> parts =
      absl::StrSplit(release, absl::ByAnyChar(".-"));
  int major = 0;
  int minor = 0;
  return parts.size() >= 2 && absl::SimpleAtoi(parts[0], &major) &&
         absl::SimpleAtoi(parts[1], &minor) &&
         std::pair(major, minor) >= kSyncfsReportsStoppedExt4From;
}

}  // namespace dcfs
