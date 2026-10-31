// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_history.h"

#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/test_first.h"

namespace dcfs::foreman {

absl::StatusOr<HistoryOutcome> RunHistoryChecks(
    test_first::CommandRunner &runner, const HistoryOptions &options) {
  (void)runner;
  (void)options;
  return absl::UnimplementedError("RunHistoryChecks");
}

std::string DescribeHistory(const HistoryOutcome &outcome) {
  (void)outcome;
  return "";
}

std::string HistoryReport(const HistoryOutcome &outcome) {
  (void)outcome;
  return "";
}

}  // namespace dcfs::foreman
