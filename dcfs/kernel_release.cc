// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/kernel_release.h"

#include <linux/magic.h>

#include <cstdint>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"

namespace dcfs {
namespace {

// The first release with 150c174a6053 (v6.13-rc1), as major and minor.
constexpr std::pair<int, int> kSyncfsReportsStoppedExt4From = {6, 13};

// The first release with 2d86293c7075 and 5679897eb104 (both v5.17-rc3), the
// pair that makes syncfs return xfs_log_force's error.
constexpr std::pair<int, int> kSyncfsReportsStoppedXfsFrom = {5, 17};

bool IsDigits(std::string_view text) {
  return !text.empty() && absl::c_all_of(text, absl::ascii_isdigit);
}

bool ReleaseAtLeast(std::string_view release, std::pair<int, int> from) {
  // The major and minor numbers lead, joined by a dot ("6.13.0-rc1"); the rest
  // is the patch level and the build's suffix. Only digits count: a sign, a
  // space or a '-' for the dot is not a release.
  std::string_view::size_type dot = release.find('.');
  if (dot == std::string_view::npos) return false;
  std::string_view major_text = release.substr(0, dot);
  std::string_view rest = release.substr(dot + 1);
  std::string_view minor_text =
      rest.substr(0, rest.find_first_not_of("0123456789"));
  int major = 0;
  int minor = 0;
  return IsDigits(major_text) && IsDigits(minor_text) &&
         absl::SimpleAtoi(major_text, &major) &&
         absl::SimpleAtoi(minor_text, &minor) &&
         std::pair(major, minor) >= from;
}

}  // namespace

bool SyncfsReportsStoppedExt4(std::string_view release) {
  return ReleaseAtLeast(release, kSyncfsReportsStoppedExt4From);
}

bool SyncfsReportsStoppedXfs(std::string_view release) {
  return ReleaseAtLeast(release, kSyncfsReportsStoppedXfsFrom);
}

bool SyncfsFailsOnStoppedSource(std::string_view release, int64_t f_type) {
  switch (f_type) {
    case EXT4_SUPER_MAGIC:
      return SyncfsReportsStoppedExt4(release);
    case XFS_SUPER_MAGIC:
      return SyncfsReportsStoppedXfs(release);
    default:
      return false;
  }
}

}  // namespace dcfs
