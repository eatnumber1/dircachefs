// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/kernel_mode.h"

#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

constexpr int kSysctls = 4;

struct Expected {
  // Of /proc/sys/vm.
  std::array<std::pair<std::string_view, std::string_view>, kSysctls> sysctls;
  int cpus = 0;
  bool noisy_word = false;
};

// No periodic writeback, nothing old enough to write for a day, laptop mode
// off, and a cache pressure at which drop_caches still drops.
constexpr Expected kQuiet = {.sysctls = {{{"dirty_writeback_centisecs", "0"},
                                          {"dirty_expire_centisecs", "8640000"},
                                          {"laptop_mode", "0"},
                                          {"vfs_cache_pressure", "100"}}},
                             .cpus = 1,
                             .noisy_word = false};
// The kernel's own defaults: the flushers wake every 5 s and write pages that
// are 30 s old.
constexpr Expected kNoisy = {.sysctls = {{{"dirty_writeback_centisecs", "500"},
                                          {"dirty_expire_centisecs", "3000"},
                                          {"laptop_mode", "0"},
                                          {"vfs_cache_pressure", "100"}}},
                             .cpus = 2,
                             .noisy_word = true};

// The text of `path` below `root`, or, as a problem, why it cannot be read.
std::string Read(std::string_view root, std::string_view path,
                 std::vector<std::string> &problems) {
  absl::StatusOr<std::string> text =
      ReadFileToString(absl::StrCat(root, "/proc/", path));
  if (text.ok()) return std::string(absl::StripAsciiWhitespace(*text));
  problems.push_back(text.status().ToString());
  return "";
}

}  // namespace

std::vector<std::string> KernelModeProblems(KernelMode mode,
                                            std::string_view root) {
  const Expected &expected = mode == KernelMode::kQuiet ? kQuiet : kNoisy;
  std::vector<std::string> problems;
  for (const auto &[name, want] : expected.sysctls) {
    std::string got = Read(root, absl::StrCat("sys/vm/", name), problems);
    if (got != want) {
      problems.push_back(
          absl::StrCat("vm.", name, " reads '", got, "', not '", want, "'"));
    }
  }
  std::string cpuinfo = Read(root, "cpuinfo", problems);
  std::vector<std::string_view> lines = absl::StrSplit(cpuinfo, '\n');
  auto cpus = absl::c_count_if(lines, [](std::string_view line) {
    return absl::StartsWith(line, "processor");
  });
  if (cpus != expected.cpus) {
    problems.push_back(
        absl::StrCat("the guest has ", cpus, " vCPUs, not ", expected.cpus));
  }
  std::string cmdline = Read(root, "cmdline", problems);
  std::vector<std::string_view> words = absl::StrSplit(cmdline, ' ');
  if (absl::c_linear_search(words, "dcfs_noisy=1") != expected.noisy_word) {
    problems.push_back(absl::StrCat("the kernel command line ",
                                    expected.noisy_word ? "lacks" : "has",
                                    " dcfs_noisy=1"));
  }
  return problems;
}

}  // namespace dcfs
