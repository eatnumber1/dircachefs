// SPDX-License-Identifier: MIT
#include "tools/progress.h"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"

namespace dcfs_tools {

std::string ProgressLine(std::string_view tag, std::string_view step,
                         const std::timespec &now) {
  return absl::StrFormat("PROGRESS %s %s %d.%09d", tag, step,
                         static_cast<int64_t>(now.tv_sec),
                         static_cast<int64_t>(now.tv_nsec));
}

}  // namespace dcfs_tools

namespace {

// testutil progress <tag> <step>...: where each is in the command line.
constexpr size_t kTagIndex = 2;
constexpr size_t kFirstStepIndex = 3;
constexpr int kUsageStatus = 2;

}  // namespace

extern "C" int TestutilProgress() {
  std::ifstream file("/proc/self/cmdline", std::ios::binary);
  std::string cmdline((std::istreambuf_iterator<char>(file)),
                      std::istreambuf_iterator<char>());
  if (!cmdline.empty() && cmdline.back() == '\0') cmdline.pop_back();
  std::vector<std::string_view> args = absl::StrSplit(cmdline, '\0');
  if (args.size() <= kFirstStepIndex) {
    std::cerr << "usage: testutil progress <tag> <step>...\n";
    return kUsageStatus;
  }
  for (size_t i = kFirstStepIndex; i < args.size(); ++i) {
    std::timespec now{};
    if (std::timespec_get(&now, TIME_UTC) != TIME_UTC) return 1;
    std::cout << dcfs_tools::ProgressLine(args[kTagIndex], args[i], now)
              << '\n';
  }
  std::cout.flush();
  return std::cout.good() ? 0 : 1;
}
