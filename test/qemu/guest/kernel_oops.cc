// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/kernel_oops.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"

namespace dcfs::testonly {
namespace {

constexpr std::size_t kMaxMatches = 20;
constexpr std::size_t kLinesBefore = 20;
constexpr std::size_t kLinesAfter = 40;

constexpr std::string_view kFailureMarkers[] = {
    "BUG:",          "Oops",         "kernel BUG at",
    "WARNING: CPU:", "WARNING: at ", "------------[ cut here ]------------",
    "Call Trace:",   "Kernel panic", "general protection fault",
};

bool IsFailure(std::string_view line) {
  return absl::c_any_of(kFailureMarkers, [&](std::string_view marker) {
    return absl::StrContains(line, marker);
  });
}

}  // namespace

std::string StripLogLevels(std::string_view kernel_log) {
  std::string stripped;
  stripped.reserve(kernel_log.size());
  bool at_line_start = true;
  for (std::size_t i = 0; i < kernel_log.size(); ++i) {
    if (at_line_start && kernel_log[i] == '<') {
      std::size_t digits = i + 1;
      while (
          digits < kernel_log.size() &&
          absl::ascii_isdigit(static_cast<unsigned char>(kernel_log[digits]))) {
        ++digits;
      }
      if (digits > i + 1 && digits < kernel_log.size() &&
          kernel_log[digits] == '>') {
        i = digits;
        at_line_start = false;
        continue;
      }
    }
    stripped.push_back(kernel_log[i]);
    at_line_start = kernel_log[i] == '\n';
  }
  return stripped;
}

std::vector<std::string> KernelOopsReport(std::string_view kernel_log) {
  std::vector<std::string_view> lines = absl::StrSplit(kernel_log, '\n');
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  std::vector<std::string> report;
  std::size_t first = lines.size();
  std::size_t matches = 0;
  for (std::size_t i = 0; i < lines.size() && matches < kMaxMatches; ++i) {
    if (!IsFailure(lines[i])) continue;
    if (matches == 0) first = i;
    report.push_back(absl::StrCat("KERNEL-OOPS: ", lines[i]));
    ++matches;
  }
  if (matches == 0) return report;
  std::size_t from = first > kLinesBefore ? first - kLinesBefore : 0;
  std::size_t to = std::min(lines.size(), first + kLinesAfter + 1);
  for (std::size_t i = from; i < to; ++i) {
    report.push_back(absl::StrCat("KERNEL-LOG: ", lines[i]));
  }
  return report;
}

}  // namespace dcfs::testonly
