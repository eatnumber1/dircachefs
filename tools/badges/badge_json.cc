// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/badges/badge_json.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/time/civil_time.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "simdjson.h"
#include "tools/osv_ignores.h"

namespace dcfs {
namespace {

constexpr std::string_view kGreen = "green";
constexpr std::string_view kRed = "red";
constexpr std::string_view kBlue = "blue";
// The six states of a mutant and their total.
constexpr size_t kMutationColumns = 7;
constexpr double kPercent = 100;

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

// The elements of the array `key` of `object`, none if it has no such key.
absl::StatusOr<std::vector<simdjson::dom::element>> ArrayOf(
    simdjson::dom::element object, std::string_view key) {
  simdjson::dom::element value;
  simdjson::error_code error = object.at_key(key).get(value);
  std::vector<simdjson::dom::element> elements;
  if (error == simdjson::NO_SUCH_FIELD) return elements;
  simdjson::dom::array array;
  if (error == simdjson::SUCCESS) error = value.get(array);
  if (error != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder()
           << key << ": " << simdjson::error_message(error);
  }
  // A default array must not be walked: it has no document behind it.
  for (simdjson::dom::element element : array) elements.push_back(element);
  return elements;
}

// Adds the id of every finding of one scan to `ids`.
absl::Status AddFindings(std::string_view scan,
                         absl::flat_hash_set<std::string> &ids) {
  simdjson::dom::parser parser;
  simdjson::dom::element document;
  simdjson::error_code error =
      parser.parse(scan.data(), scan.size()).get(document);
  if (error != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder()
           << "not JSON: " << simdjson::error_message(error);
  }
  ASSIGN_OR_RETURN(std::vector<simdjson::dom::element> results,
                   ArrayOf(document, "results"));
  for (simdjson::dom::element result : results) {
    ASSIGN_OR_RETURN(std::vector<simdjson::dom::element> packages,
                     ArrayOf(result, "packages"));
    for (simdjson::dom::element package : packages) {
      ASSIGN_OR_RETURN(std::vector<simdjson::dom::element> findings,
                       ArrayOf(package, "vulnerabilities"));
      for (simdjson::dom::element finding : findings) {
        std::string_view id;
        if (finding.at_key("id").get(id) != simdjson::SUCCESS) {
          return InvalidArgumentErrorBuilder() << "a finding has no id";
        }
        ids.emplace(id);
      }
    }
  }
  return absl::OkStatus();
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

absl::StatusOr<Badge> ReproducibleBadge(std::string_view output) {
  if (RE2::PartialMatch(output,
                        R"((?m)^NOT REPRODUCIBLE: .+ differ in \d+ bytes$)")) {
    return Badge{.message = "differs", .color = kRed};
  }
  if (RE2::PartialMatch(
          output,
          R"((?m)^reproducible: .+ are byte-identical across two builds$)")) {
    return Badge{.message = "bit-identical", .color = kGreen};
  }
  return InvalidArgumentErrorBuilder() << "no reproducible verdict line";
}

absl::StatusOr<Badge> MutationBadge(std::string_view report) {
  std::string row;
  if (!RE2::PartialMatch(report, R"((?m)^\| \*\*all\*\* \|(.*)\|$)", &row)) {
    return InvalidArgumentErrorBuilder() << "no '| **all** |' row";
  }
  std::vector<int64_t> counts;
  for (std::string_view cell : absl::StrSplit(row, '|')) {
    int64_t count = 0;
    if (!absl::SimpleAtoi(cell, &count) || count < 0) {
      return InvalidArgumentErrorBuilder()
             << "the '**all**' row has a cell that is no count: " << cell;
    }
    counts.push_back(count);
  }
  if (counts.size() != kMutationColumns) {
    return InvalidArgumentErrorBuilder()
           << "the '**all**' row is not six status counts and a total";
  }
  int64_t killed = counts.front();
  int64_t total = counts.back();
  if (total == 0) {
    return InvalidArgumentErrorBuilder() << "no mutant ran (the total is 0)";
  }
  double percent =
      kPercent * static_cast<double>(killed) / static_cast<double>(total);
  Badge badge = {.message = absl::StrCat(
                     "killed ", killed, "/", total, " (",
                     static_cast<int64_t>(std::nearbyint(percent)), "%)"),
                 .color = kBlue};
  // The report of the nightly rotation (tools/mutation) rests on the latest
  // result of each group of files that has one.
  std::string done;
  std::string groups;
  if (RE2::PartialMatch(report, R"((?m)^Rests on (\d+) of (\d+) groups)", &done,
                        &groups)) {
    absl::StrAppend(&badge.message, ", ", done, " of ", groups, " groups");
  }
  return badge;
}

absl::StatusOr<Badge> TlcBadge(std::string_view log) {
  std::string distinct;
  if (!RE2::PartialMatch(log,
                         R"((?m)^\d+ states generated, (\d+) distinct states )"
                         R"(found, \d+ states left on queue\.$)",
                         &distinct)) {
    return InvalidArgumentErrorBuilder()
           << "no 'N states generated, M distinct states found' line";
  }
  if (RE2::PartialMatch(log, R"((?m)^Error: .+$)")) {
    return Badge{.message = absl::StrCat(distinct, " states \u00b7 violation"),
                 .color = kRed};
  }
  if (RE2::PartialMatch(
          log,
          R"((?m)^Model checking completed\. No error has been found\.$)")) {
    return Badge{
        .message = absl::StrCat(distinct, " states \u00b7 0 violations"),
        .color = kGreen};
  }
  return InvalidArgumentErrorBuilder()
         << "neither 'Model checking completed' nor an 'Error:' line";
}

absl::StatusOr<Badge> OsvBadge(std::span<const std::string> scans,
                               std::string_view config) {
  absl::flat_hash_set<std::string> ids;
  for (std::string_view scan : scans) RETURN_IF_ERROR(AddFindings(scan, ids));
  ASSIGN_OR_RETURN(std::vector<OsvIgnore> ignores, ParseOsvIgnores(config));
  std::optional<absl::CivilDay> earliest;
  for (const OsvIgnore &ignore : ignores) {
    if (ignore.id.empty() || !ignore.until.has_value()) {
      return InvalidArgumentErrorBuilder()
             << "an ignore needs an id and an ignoreUntil date: " << ignore.id;
    }
    ids.erase(ignore.id);
    earliest = std::min(earliest.value_or(*ignore.until), *ignore.until);
  }
  std::string message = absl::StrCat(ids.size(), " vulnerabilities \u00b7 ",
                                     ignores.size(), " ignored");
  if (earliest.has_value()) {
    absl::StrAppend(&message, " until ", absl::FormatCivilTime(*earliest));
  }
  return Badge{.message = message, .color = ids.empty() ? kGreen : kRed};
}

std::string EndpointJson(std::string_view label, const Badge &badge) {
  // The messages above hold no other character that JSON escapes.
  return absl::StrCat(
      R"({"schemaVersion":1,"label":")", label, R"(","message":")",
      absl::StrReplaceAll(badge.message, {{"\u00b7", R"(\u00b7)"}}),
      R"(","color":")", badge.color, "\"}\n");
}

}  // namespace dcfs
