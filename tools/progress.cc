// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/progress.h"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <ostream>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/strings/str_format.h"

namespace dcfs_tools {

std::string ProgressLine(std::string_view tag, std::string_view step,
                         const std::timespec &now) {
  return absl::StrFormat("PROGRESS %s %s %d.%09d", tag, step,
                         static_cast<int64_t>(now.tv_sec),
                         static_cast<int64_t>(now.tv_nsec));
}

}  // namespace dcfs_tools

extern "C" int TestutilProgress(const void *absl_nonnull tag, size_t tag_size,
                                const void *absl_nonnull step,
                                size_t step_size) {
  std::timespec now{};
  // TIME_UTC is always supported; the call cannot fail.
  static_cast<void>(std::timespec_get(&now, TIME_UTC));
  std::cout << dcfs_tools::ProgressLine(
                   std::string_view(static_cast<const char *>(tag), tag_size),
                   std::string_view(static_cast<const char *>(step), step_size),
                   now)
            << '\n';
  std::cout.flush();
  return std::cout.good() ? 0 : 1;
}
