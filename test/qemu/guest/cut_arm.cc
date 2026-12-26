// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/cut_arm.h"

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "test/qemu/cut_boot.h"
#include "test/qemu/guest/kernel_log.h"
#include "test/qemu/guest/kernel_oops.h"

namespace dcfs {
namespace {

// guest/init's mem_report: `grep ... | head -n 10`.
constexpr std::size_t kMaxOomLines = 10;

}  // namespace

std::vector<std::string> CutArmLines(std::string_view kernel_log) {
  std::vector<std::string> oom_words = absl::StrSplit(kMemOomPattern, '|');
  std::vector<std::string> lines;
  for (std::string_view line : absl::StrSplit(kernel_log, '\n')) {
    if (lines.size() == kMaxOomLines) break;
    std::string lower = absl::AsciiStrToLower(line);
    for (std::string_view word : oom_words) {
      if (!absl::StrContains(lower, word)) continue;
      lines.push_back(absl::StrCat("MEM-OOM: ", line));
      break;
    }
  }
  std::vector<std::string> oops = KernelOopsReport(kernel_log);
  lines.insert(lines.end(), oops.begin(), oops.end());
  lines.emplace_back(kUmlCutArmedMarker);
  return lines;
}

absl::Status ArmCut() {
  ASSIGN_OR_RETURN(std::string log, KernelLog());
  for (const std::string &line : CutArmLines(log)) {
    absl::PrintF("%s\n", line);
  }
  if (std::fflush(stdout) != 0) {
    return InternalErrorBuilder() << "cannot flush the lines of the cut";
  }
  return absl::OkStatus();
}

}  // namespace dcfs
