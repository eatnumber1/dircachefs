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
#include "test/qemu/kernel_warning.h"
#include "test/qemu/state_dump.h"

namespace dcfs {
namespace {

constexpr std::size_t kMaxMatches = 20;
constexpr std::size_t kLinesBefore = 20;
constexpr std::size_t kLinesAfter = 40;

constexpr std::string_view kFailureMarkers[] = {
    "BUG:",
    "Oops",
    "kernel BUG at",
    "WARNING: at ",
    "------------[ cut here ]------------",
    "Call Trace:",
    "Kernel panic",
    "general protection fault",
};

// True if the first line of a kernel WARN is anywhere in `line`, as a
// timestamp or a log level may come before it (the CPU mitigation advisories'
// "WARNING: ..." do not start one).
bool HasKernelWarning(std::string_view line) {
  constexpr std::string_view kWarning = "WARNING: ";
  for (std::size_t at = line.find(kWarning); at != std::string_view::npos;
       at = line.find(kWarning, at + 1)) {
    if (StartsWithKernelWarning(line.substr(at))) return true;
  }
  return false;
}

// The markers of failures that stay failures inside an allocation-failure
// block: every marker but the trace's own.
bool IsFailure(std::string_view line, bool in_advisory_block) {
  return HasKernelWarning(line) ||
         absl::c_any_of(kFailureMarkers, [&](std::string_view marker) {
           if (in_advisory_block && marker == "Call Trace:") return false;
           return absl::StrContains(line, marker);
         });
}

// `line` without a leading console timestamp, "[  204.1] ".
std::string_view WithoutTimestamp(std::string_view line) {
  if (!line.starts_with('[')) return line;
  std::size_t close = line.find("] ");
  return close == std::string_view::npos ? line : line.substr(close + 2);
}

// mm/page_alloc.c's warn_alloc header for a failed allocation, "page
// allocation failure: order:N, mode:0x...(flags)", of a request that could
// fail: the allocation of __GFP_NOFAIL cannot, so its failure is no advisory.
bool IsAllocationFailureHeader(std::string_view line) {
  return absl::StrContains(line, "page allocation failure: order:") &&
         absl::StrContains(line, "mode:") &&
         !absl::StrContains(line, "__GFP_NOFAIL");
}

// One past the last line of the block whose header is line `header`: the
// "Call Trace:" line, within kMaxLinesBeforeTrace lines of the header, and
// the indented lines after it; `header` when there is no such trace.
std::size_t BlockEnd(const std::vector<std::string_view> &lines,
                     std::size_t header) {
  std::size_t last_trace_line =
      std::min(lines.size(), header + kMaxLinesBeforeTrace + 2);
  std::size_t trace = header + 1;
  while (trace < last_trace_line &&
         WithoutTimestamp(lines[trace]) != "Call Trace:") {
    ++trace;
  }
  if (trace == last_trace_line) return header;
  std::size_t end = trace + 1;
  while (end < lines.size() && WithoutTimestamp(lines[end]).starts_with(' ')) {
    ++end;
  }
  return end;
}

// Marks, in `in_block`, each line of a warn_alloc block: the header, through
// the end of its trace (the indented lines that follow "Call Trace:"). A
// header with no trace within kMaxLinesBeforeTrace lines starts no block.
void MarkAllocationFailureBlocks(const std::vector<std::string_view> &lines,
                                 std::vector<bool> &in_block) {
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (!IsAllocationFailureHeader(lines[i])) continue;
    std::size_t end = BlockEnd(lines, i);
    if (end == i) continue;
    for (std::size_t line = i; line < end; ++line) in_block[line] = true;
    i = end - 1;
  }
}

// `KERNEL-OOPS: <line>` for the first kMaxMatches failure lines, then
// `KERNEL-LOG:` for the log around the first.
void AppendFailures(const std::vector<std::string_view> &lines,
                    const std::vector<bool> &in_block,
                    std::vector<std::string> &report) {
  // The host has the kernel dump its tasks near the guest's limit.
  std::vector<bool> dumped = StateDumpTraces(lines);
  std::size_t first = lines.size();
  std::size_t matches = 0;
  for (std::size_t i = 0; i < lines.size() && matches < kMaxMatches; ++i) {
    if (dumped[i] || !IsFailure(lines[i], in_block[i])) continue;
    if (matches == 0) first = i;
    report.push_back(absl::StrCat("KERNEL-OOPS: ", lines[i]));
    ++matches;
  }
  if (matches == 0) return;
  std::size_t from = first > kLinesBefore ? first - kLinesBefore : 0;
  std::size_t to = std::min(lines.size(), first + kLinesAfter + 1);
  for (std::size_t i = from; i < to; ++i) {
    report.push_back(absl::StrCat("KERNEL-LOG: ", lines[i]));
  }
}

// The advisories stay visible. No timestamp and no space follow the colon:
// the host's failure pattern (scripts/run-qemu.sh KERNEL_FAIL_RE) takes
// "Call Trace:" after a space or a timestamp's "]".
void AppendAdvisories(const std::vector<std::string_view> &lines,
                      const std::vector<bool> &in_block,
                      std::vector<std::string> &report) {
  std::size_t advisories = 0;
  for (std::size_t i = 0; i < lines.size() && advisories < kMaxAdvisoryLines;
       ++i) {
    if (!in_block[i]) continue;
    report.push_back(
        absl::StrCat("KERNEL-ADVISORY:", WithoutTimestamp(lines[i])));
    ++advisories;
  }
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
  std::vector<bool> in_block(lines.size(), false);
  MarkAllocationFailureBlocks(lines, in_block);
  std::vector<std::string> report;
  AppendFailures(lines, in_block, report);
  AppendAdvisories(lines, in_block, report);
  return report;
}

}  // namespace dcfs
