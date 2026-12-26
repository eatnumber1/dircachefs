// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bench/helper.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_format.h"
#include "bench/dm_delay.h"
#include "bench/flags.h"
#include "bench/tree.h"

namespace dcfs {

std::optional<int> RunBenchHelper(const std::vector<std::string_view> &argv) {
  constexpr int kHelperArgc = 5;
  constexpr int kHelperFirstArg = 2;   // ROOT, or NAME
  constexpr int kHelperSecondArg = 3;  // ENTRIES, or DEV
  constexpr int kHelperThirdArg = 4;   // BIG, or MS
  if (argv.size() != kHelperArgc) return std::nullopt;
  if (argv[1] == "mktree") {
    uint64_t entries = 0;
    uint64_t big = 0;
    if (!ReadNumber("mktree ENTRIES", argv[kHelperSecondArg], &entries) ||
        !ReadNumber("mktree BIG", argv[kHelperThirdArg], &big)) {
      return kBenchUsageStatus;
    }
    return MakeBenchTree(std::string(argv[kHelperFirstArg]), entries, big) ? 0
                                                                           : 1;
  }
  if (argv[1] == "dm-delay") {
    int delay_ms = 0;
    if (!ReadNumber("dm-delay MS", argv[kHelperThirdArg], &delay_ms)) {
      return kBenchUsageStatus;
    }
    std::string node =
        CreateDelayDevice(std::string(argv[kHelperFirstArg]),
                          std::string(argv[kHelperSecondArg]), delay_ms);
    if (node.empty()) return 1;
    absl::PrintF("%s\n", node);
    return 0;
  }
  return std::nullopt;
}

}  // namespace dcfs
