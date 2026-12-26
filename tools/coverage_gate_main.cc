// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The coverage gate (tools/coverage_gate.h) on a report:
//
//   coverage_gate_tool LCOV BASELINE [SUMMARY]
//
// The totals and the verdict go to standard output, the reason of a failure to
// standard error. A note that coverage rose is also appended to the file
// SUMMARY: CI names its job summary there. Exit code 0 is a report that
// passes, 1 one that fails, and 2 no verdict: usage, or a file that cannot be
// read or written.
#include <fcntl.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/coverage_gate.h"

namespace {

constexpr int kFailed = 1;
constexpr int kNoVerdict = 2;
constexpr std::string_view kUsage =
    "usage: coverage_gate_tool LCOV BASELINE [SUMMARY]\n";

absl::StatusOr<std::string> ReadText(const std::string &path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

absl::Status AppendText(const std::string &path, std::string_view text) {
  // 0644: a report for the steps after this one to read.
  constexpr auto kMode = 0644;
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::BackingOpenat(dcfs::DirFd::kCwd, path,
                                       O_WRONLY | O_CREAT | O_APPEND, kMode));
  while (!text.empty()) {
    ASSIGN_OR_RETURN(size_t written,
                     dcfs::BackingWrite(fd, text.data(), text.size()));
    text.remove_prefix(written);
  }
  return absl::OkStatus();
}

absl::StatusOr<dcfs::CoverageVerdict> Judge(const std::string &lcov_path,
                                            const std::string &baseline_path) {
  ASSIGN_OR_RETURN(std::string lcov, ReadText(lcov_path));
  ASSIGN_OR_RETURN(std::string baseline, ReadText(baseline_path));
  return dcfs::JudgeCoverage(lcov, baseline);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  constexpr size_t kLcov = 1;
  constexpr size_t kBaseline = 2;
  constexpr size_t kSummary = 3;
  if (args.size() != kSummary && args.size() != kSummary + 1) {
    absl::FPrintF(stderr, "%s", kUsage);
    return kNoVerdict;
  }
  absl::StatusOr<dcfs::CoverageVerdict> verdict =
      Judge(args[kLcov], args[kBaseline]);
  if (!verdict.ok()) {
    absl::FPrintF(stderr, "coverage_gate_tool: %s\n",
                  verdict.status().ToString());
    return kNoVerdict;
  }
  absl::PrintF("%s", verdict->report);
  absl::FPrintF(stderr, "%s", verdict->failure);
  if (args.size() > kSummary && !verdict->note.empty()) {
    absl::Status appended = AppendText(args[kSummary], verdict->note);
    if (!appended.ok()) {
      absl::FPrintF(stderr, "coverage_gate_tool: %s: %s\n", args[kSummary],
                    appended.ToString());
      return kNoVerdict;
    }
  }
  return verdict->passed ? 0 : kFailed;
}
