// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_finish.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::foreman {

absl::StatusOr<std::string> TokensJson(const std::vector<Session> &sessions) {
  (void)sessions;
  return absl::UnimplementedError("TokensJson");
}

std::string SummaryMarkdown(const SummaryInput &input) {
  (void)input;
  return "";
}

std::string ReportMarkdown(std::string_view text) {
  return std::string(text);
}

std::vector<std::vector<std::string>> LedgerCommands(
    const LedgerInput &input) {
  (void)input;
  return {};
}

}  // namespace dcfs::foreman
