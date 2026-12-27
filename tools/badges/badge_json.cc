// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/badges/badge_json.h"

#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr std::string_view kGreen = "green";
constexpr std::string_view kRed = "red";

absl::StatusOr<double> BaselineOf(std::string_view baseline,
                                  std::string_view name) {
  double value = 0;
  if (!RE2::PartialMatch(baseline,
                         absl::StrCat(R"((?m)^)", name, R"( (\d+\.\d+)$)"),
                         &value)) {
    return InvalidArgumentErrorBuilder() << "the baseline has no " << name;
  }
  return value;
}

}  // namespace

absl::StatusOr<Badge> CoverageBadge(std::string_view output,
                                    std::string_view baseline) {
  // Each value as it is printed, and as a number.
  std::string lines;
  std::string branches;
  double line_percent = 0;
  double branch_percent = 0;
  if (!RE2::PartialMatch(
          output,
          R"((?m)^coverage_gate\.sh: dcfs: lines \d+/\d+ = ((\d+\.\d+))%, )"
          R"(branches \d+/\d+ = ((\d+\.\d+))%$)",
          &lines, &line_percent, &branches, &branch_percent)) {
    return InvalidArgumentErrorBuilder()
           << "no 'coverage_gate.sh: dcfs: lines ... branches ...' line";
  }
  ASSIGN_OR_RETURN(double least_lines, BaselineOf(baseline, "lines"));
  ASSIGN_OR_RETURN(double least_branches, BaselineOf(baseline, "branches"));
  bool at_baseline =
      line_percent >= least_lines && branch_percent >= least_branches;
  return Badge{.message = absl::StrCat("lines ", lines, "% \u00b7 branches ",
                                       branches, "%"),
               .color = at_baseline ? kGreen : kRed};
}

std::string EndpointJson(std::string_view label, const Badge &badge) {
  // The message above holds no other character that JSON escapes.
  return absl::StrCat(
      R"({"schemaVersion":1,"label":")", label, R"(","message":")",
      absl::StrReplaceAll(badge.message, {{"\u00b7", R"(\u00b7)"}}),
      R"(","color":")", badge.color, "\"}\n");
}

}  // namespace dcfs
