// SPDX-License-Identifier: MIT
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

bool IsDigits(std::string_view text) {
  return !text.empty() && absl::c_all_of(text, absl::ascii_isdigit);
}

}  // namespace

bool SyncfsReportsStoppedExt4(std::string_view release) {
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
         std::pair(major, minor) >= kSyncfsReportsStoppedExt4From;
}

bool SyncfsFailsOnStoppedSource(std::string_view release, int64_t f_type) {
  return f_type == EXT4_SUPER_MAGIC && SyncfsReportsStoppedExt4(release);
}

}  // namespace dcfs
