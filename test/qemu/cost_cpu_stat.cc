// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cost_cpu_stat.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs::cost {
namespace {

// Sets `*out` to the number in `line` if it starts with `key`; an error where
// what follows is no number.
absl::Status Take(std::string_view key, std::string_view line,
                  std::optional<uint64_t> *out) {
  if (!absl::ConsumePrefix(&line, key)) return absl::OkStatus();
  uint64_t value = 0;
  if (!absl::SimpleAtoi(line, &value)) {
    return absl::InvalidArgumentError(
        absl::StrCat("invalid counter: ", key, line));
  }
  *out = value;
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<CpuStat> ParseCpuStat(std::string_view text) {
  std::optional<uint64_t> usage;
  CpuStat stat;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    absl::Status status = Take("usage_usec ", line, &usage);
    if (!status.ok()) return status;
    // The split is a report: a half that is no number is absent, no error.
    if (!Take("user_usec ", line, &stat.user_usec).ok()) stat.user_usec = {};
    if (!Take("system_usec ", line, &stat.system_usec).ok()) {
      stat.system_usec = {};
    }
  }
  if (!usage.has_value()) {
    return absl::InvalidArgumentError("missing usage_usec");
  }
  stat.usage_usec = *usage;
  return stat;
}

std::string CostCpuLine(const CpuStat &stat) {
  if (!stat.user_usec.has_value() || !stat.system_usec.has_value()) return "";
  return absl::StrFormat("COST-CPU user_us=%d system_us=%d", *stat.user_usec,
                         *stat.system_usec);
}

}  // namespace dcfs::cost
