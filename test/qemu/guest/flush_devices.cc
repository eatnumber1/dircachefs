// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/flush_devices.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "bedrock/mountinfo.h"

namespace dcfs {

bool KernelIsSmp(std::string_view version) {
  std::vector<std::string_view> words =
      absl::StrSplit(version, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  return absl::c_linear_search(words, "SMP");
}

std::vector<std::string> DevicesToFlush(
    std::string_view mountinfo,
    absl::FunctionRef<bool(std::string_view)> is_device_mapper) {
  std::vector<std::string> devices;
  std::vector<std::string> seen;
  for (std::string_view line :
       absl::StrSplit(mountinfo, '\n', absl::SkipEmpty())) {
    std::optional<MountinfoLine> mount = ParseMountinfoLine(line);
    if (!mount.has_value()) continue;
    std::string major_minor(mount->device);
    if (!absl::StartsWith(mount->source, "/dev/") ||
        absl::c_linear_search(seen, major_minor) ||
        is_device_mapper(major_minor)) {
      continue;
    }
    seen.push_back(major_minor);
    devices.emplace_back(mount->source);
  }
  return devices;
}

}  // namespace dcfs
