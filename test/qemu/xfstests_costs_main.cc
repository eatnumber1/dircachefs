// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Puts the xfstests costs of a dcfs run and of a native run of the same shard
// side by side (test/qemu/xfstests_costs.h), the tests dcfs slows most first:
//
//   xfstests_costs DCFS_SERIAL_LOG NATIVE_SERIAL_LOG [--top=N]
//
// `extra_s` is the seconds dcfs added to a test, `cpu_s` the daemon's CPU for
// it and `waiting_s` the rest; the other `extra_` columns are the I/O it added.
// The exit code is 1 when a log cannot be read or has no cost lines, and 2 for
// a wrong argument.
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/xfstests_costs.h"

namespace {

constexpr int kNoTable = 1;
constexpr int kUsage = 2;
constexpr size_t kLogs = 2;

absl::Status Print(const std::vector<std::string_view> &logs, size_t top) {
  ASSIGN_OR_RETURN(std::string dcfs_log, dcfs::ReadFileToString(logs[0]));
  ASSIGN_OR_RETURN(std::string native_log, dcfs::ReadFileToString(logs[1]));
  ASSIGN_OR_RETURN(std::vector<dcfs::XfstestComparison> rows,
                   dcfs::CompareXfstestsCosts(dcfs_log, native_log));
  if (top != 0) rows.resize(std::min(rows.size(), top));
  if (absl::PrintF("%s", dcfs::XfstestsCostsTable(rows)) < 0 ||
      std::fflush(stdout) != 0) {
    return dcfs::InternalErrorBuilder() << "writing the table failed";
  }
  return absl::OkStatus();
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin() + 1, argv_span.end());
  std::vector<std::string_view> logs;
  size_t top = 0;  // all of them
  bool wrong = false;
  for (std::string_view arg : args) {
    if (absl::ConsumePrefix(&arg, "--top=")) {
      wrong |= !absl::SimpleAtoi(arg, &top);
    } else {
      logs.push_back(arg);
    }
  }
  if (wrong || logs.size() != kLogs) {
    absl::FPrintF(stderr,
                  "usage: xfstests_costs DCFS_SERIAL_LOG NATIVE_SERIAL_LOG "
                  "[--top=N]\n");
    return kUsage;
  }
  if (absl::Status printed = Print(logs, top); !printed.ok()) {
    absl::FPrintF(stderr, "xfstests_costs: %s\n", printed.ToString());
    return kNoTable;
  }
  return 0;
}
