// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/flush_devices.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"

namespace dcfs {

bool KernelIsSmp(std::string_view version) {
  std::vector<std::string_view> words =
      absl::StrSplit(version, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  return absl::c_linear_search(words, "SMP");
}

std::vector<std::string> DevicesToFlush(
    std::string_view mountinfo,
    absl::FunctionRef<bool(std::string_view)> is_device_mapper) {
  // proc(5), /proc/[pid]/mountinfo: `id parent major:minor root mount-point
  // options [optional fields...] - fstype source super-options`.
  constexpr size_t kMajorMinor = 2;
  constexpr size_t kAfterSeparatorToSource = 2;
  std::vector<std::string> devices;
  std::vector<std::string> seen;
  for (std::string_view line :
       absl::StrSplit(mountinfo, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    auto separator = absl::c_find(fields, "-");
    if (fields.size() <= kMajorMinor || separator == fields.end() ||
        std::cmp_less_equal(fields.end() - separator,
                            kAfterSeparatorToSource)) {
      continue;
    }
    std::string_view source = *(separator + kAfterSeparatorToSource);
    std::string major_minor(fields[kMajorMinor]);
    if (!absl::StartsWith(source, "/dev/") ||
        absl::c_linear_search(seen, major_minor) ||
        is_device_mapper(major_minor)) {
      continue;
    }
    seen.push_back(major_minor);
    devices.emplace_back(source);
  }
  return devices;
}

}  // namespace dcfs
