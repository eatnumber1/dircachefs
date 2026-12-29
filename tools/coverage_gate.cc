// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/coverage_gate.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// Of each line printed: tools/badges/badge_json.cc finds the totals by it.
constexpr std::string_view kPrefix = "coverage_gate.sh: ";

// Real counts are under it: 2.45 * 10^9 at most on 2026-12-24.
constexpr uint64_t kFirstArtifactCount = uint64_t{3} << 30;

// How far above the baseline a value is a rise, in hundredths of a percent.
constexpr int64_t kRaise = 10;

// The sums of one scope's records.
struct Totals {
  std::string_view scope;
  uint64_t lines_hit = 0;
  uint64_t lines_found = 0;
  uint64_t branches_hit = 0;
  uint64_t branches_found = 0;
};

// A percentage at the two decimals that the gate prints and compares.
struct Percentage {
  std::string text;
  int64_t hundredths = 0;
};

absl::StatusOr<Percentage> ParsePercentage(std::string_view text) {
  double value = 0;
  if (!absl::SimpleAtod(text, &value) || !std::isfinite(value)) {
    return InvalidArgumentErrorBuilder()
           << "'" << text << "' is not a percentage";
  }
  constexpr double kHundredths = 100;
  return Percentage{.text = std::string(text),
                    .hundredths = std::llround(value * kHundredths)};
}

// `hit` of `found`: 0.00 where nothing was found.
Percentage PercentageOf(uint64_t hit, uint64_t found) {
  if (found == 0) return {.text = "0.00"};
  constexpr double kPercent = 100;
  Percentage percentage = {
      .text = absl::StrFormat("%.2f", kPercent * static_cast<double>(hit) /
                                          static_cast<double>(found))};
  // Its digits without the point: what is printed is what is compared.
  constexpr int64_t kTen = 10;
  for (char digit : percentage.text) {
    if (digit == '.') continue;
    percentage.hundredths = (percentage.hundredths * kTen) + (digit - '0');
  }
  return percentage;
}

// The value of the line `name value` of `baseline`.
absl::StatusOr<Percentage> BaselineValue(std::string_view baseline,
                                         std::string_view name) {
  for (std::string_view line : absl::StrSplit(baseline, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    if (words.size() == 2 && words[0] == name) {
      return ParsePercentage(words[1]);
    }
  }
  return InvalidArgumentErrorBuilder()
         << "the baseline has no '" << name << "' value";
}

// The scope of the source file `file`, or "" if it counts in none. The report
// lists tests' own sources with their lines and no hits (docs/coverage.md).
std::string_view ScopeOf(std::string_view file) {
  if (absl::EndsWith(file, "_test.cc") ||
      absl::StrContains(file, "/testonly/")) {
    return "";
  }
  if (absl::StartsWith(file, "dcfs/") && absl::EndsWith(file, ".cc")) {
    return "dcfs";
  }
  if (absl::StartsWith(file, "bench/")) return "bench";
  if (absl::StartsWith(file, "tools/")) return "tools";
  return "";
}

absl::StatusOr<uint64_t> ParseCount(std::string_view text,
                                    std::string_view line) {
  uint64_t count = 0;
  if (!absl::SimpleAtoi(text, &count)) {
    return InvalidArgumentErrorBuilder() << "the report has the line '" << line
                                         << "', whose count is no number";
  }
  return count;
}

// The totals of one source file, each absent until its line is read.
struct Record {
  std::optional<uint64_t> lines_hit;
  std::optional<uint64_t> lines_found;
  std::optional<uint64_t> branches_hit;
  std::optional<uint64_t> branches_found;
};

// Reads `line` into `record` if it is one of its totals.
absl::Status ReadTotal(std::string_view line, Record &record) {
  std::string_view value = line;
  std::optional<uint64_t> *total = nullptr;
  if (absl::ConsumePrefix(&value, "LH:")) {
    total = &record.lines_hit;
  } else if (absl::ConsumePrefix(&value, "LF:")) {
    total = &record.lines_found;
  } else if (absl::ConsumePrefix(&value, "BRH:")) {
    total = &record.branches_hit;
  } else if (absl::ConsumePrefix(&value, "BRF:")) {
    total = &record.branches_found;
  } else {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(*total, ParseCount(value, line));
  return absl::OkStatus();
}

// Adds the record of `file` to `totals`. A file without branches has neither
// total of them; the totals of its lines are always there.
absl::Status AddRecord(std::string_view file, const Record &record,
                       Totals &totals) {
  if (!record.lines_hit.has_value() || !record.lines_found.has_value() ||
      record.branches_hit.has_value() != record.branches_found.has_value()) {
    return InvalidArgumentErrorBuilder()
           << "the report's record of " << file << " lacks a total";
  }
  totals.lines_hit += *record.lines_hit;
  totals.lines_found += *record.lines_found;
  totals.branches_hit += record.branches_hit.value_or(0);
  totals.branches_found += record.branches_found.value_or(0);
  return absl::OkStatus();
}

// The line that names the branch of `line` (`BRDA:<line>,<block>,<branch>,
// <count>`) in `file` if its count is an artifact, or "".
absl::StatusOr<std::string> ArtifactOf(std::string_view file,
                                       std::string_view line) {
  std::string_view value = line;
  if (!absl::ConsumePrefix(&value, "BRDA:")) return "";
  std::vector<std::string_view> fields = absl::StrSplit(value, ',');
  constexpr size_t kLine = 0;
  constexpr size_t kBlock = 1;
  constexpr size_t kBranch = 2;
  constexpr size_t kCount = 3;
  if (fields.size() != kCount + 1) {
    return InvalidArgumentErrorBuilder()
           << "the report has the line '" << line << "', which is no branch";
  }
  if (fields[kCount] == "-") return "";
  ASSIGN_OR_RETURN(uint64_t count, ParseCount(fields[kCount], line));
  if (count < kFirstArtifactCount) return "";
  return absl::StrCat(file, ":", fields[kLine], " branch ", fields[kBlock], ".",
                      fields[kBranch], " count ", count, "\n");
}

// The report as the gate reads it.
struct Report {
  Totals dcfs = {.scope = "dcfs"};
  Totals bench = {.scope = "bench"};
  Totals tools = {.scope = "tools"};
  // A line for each branch whose count is an artifact.
  std::string artifacts = {};
};

// Adds the record of `file` to the scope it counts in, if any.
absl::Status CountRecord(std::string_view file, const Record &record,
                         Report &report) {
  std::string_view scope = ScopeOf(file);
  for (Totals *totals : {&report.dcfs, &report.bench, &report.tools}) {
    if (totals->scope == scope) return AddRecord(file, record, *totals);
  }
  return absl::OkStatus();
}

// The error of a record that `end_of_record` does not end.
absl::Status CutOff(std::string_view file) {
  return InvalidArgumentErrorBuilder()
         << "the report's record of " << file << " has no end";
}

absl::StatusOr<Report> ReadReport(std::string_view lcov) {
  Report report;
  std::string_view file;
  Record record;
  for (std::string_view line : absl::StrSplit(lcov, '\n')) {
    std::string_view source = line;
    if (absl::ConsumePrefix(&source, "SF:")) {
      if (!file.empty()) return CutOff(file);
      file = source;
      record = {};
    } else if (line == "end_of_record") {
      RETURN_IF_ERROR(CountRecord(file, record, report));
      file = "";
    } else {
      ASSIGN_OR_RETURN(std::string artifact, ArtifactOf(file, line));
      report.artifacts += artifact;
      RETURN_IF_ERROR(ReadTotal(line, record));
    }
  }
  if (!file.empty()) return CutOff(file);
  return report;
}

// The line and the branch coverage of a scope, or of the baseline.
struct Coverage {
  Percentage lines;
  Percentage branches;
};

Coverage CoverageOf(const Totals &totals) {
  return {.lines = PercentageOf(totals.lines_hit, totals.lines_found),
          .branches = PercentageOf(totals.branches_hit, totals.branches_found)};
}

std::string TotalsLine(const Totals &totals, std::string_view remark) {
  Coverage coverage = CoverageOf(totals);
  return absl::StrCat(kPrefix, totals.scope, ": lines ", totals.lines_hit, "/",
                      totals.lines_found, " = ", coverage.lines.text,
                      "%, branches ", totals.branches_hit, "/",
                      totals.branches_found, " = ", coverage.branches.text, "%",
                      remark, "\n");
}

// "lines X (baseline Y), branches X (baseline Y)".
std::string Compared(const Coverage &coverage, const Coverage &baseline) {
  return absl::StrCat("lines ", coverage.lines.text, " (baseline ",
                      baseline.lines.text, "), branches ",
                      coverage.branches.text, " (baseline ",
                      baseline.branches.text, ")");
}

// The note that coverage rose, or "" if it did not. It names the values as the
// report prints them: the commit that raises the baseline cites the run, and
// the two are compared exactly.
std::string RiseNote(const Coverage &coverage, const Coverage &baseline) {
  bool lines_rose =
      coverage.lines.hundredths - baseline.lines.hundredths >= kRaise;
  bool branches_rose =
      coverage.branches.hundredths - baseline.branches.hundredths >= kRaise;
  if (!lines_rose && !branches_rose) return "";
  return absl::StrCat(
      kPrefix, "NOTE: coverage rose (lines ", coverage.lines.text,
      ", branches ", coverage.branches.text, "; baseline ", baseline.lines.text,
      " / ", baseline.branches.text, "): raise dcfs/coverage_baseline.txt to ",
      lines_rose ? coverage.lines.text : baseline.lines.text, " / ",
      branches_rose ? coverage.branches.text : baseline.branches.text, "\n");
}

}  // namespace

absl::StatusOr<CoverageVerdict> JudgeCoverage(std::string_view lcov,
                                              std::string_view baseline_text,
                                              uint64_t branches_left_out) {
  Coverage baseline;
  ASSIGN_OR_RETURN(baseline.lines, BaselineValue(baseline_text, "lines"));
  ASSIGN_OR_RETURN(baseline.branches, BaselineValue(baseline_text, "branches"));
  ASSIGN_OR_RETURN(Report report, ReadReport(lcov));

  CoverageVerdict verdict;
  if (!report.artifacts.empty()) {
    verdict.failure = absl::StrCat(
        kPrefix,
        "FAIL: branch counts that are counter-underflow artifacts, not counts "
        "(docs/coverage.md); rerun the coverage job:\n",
        report.artifacts);
    return verdict;
  }
  constexpr std::string_view kNotGated = " (reported, not gated)";
  verdict.report = absl::StrCat(TotalsLine(report.dcfs, ""),
                                TotalsLine(report.bench, kNotGated),
                                TotalsLine(report.tools, kNotGated));
  if (report.dcfs.lines_found == 0) {
    verdict.failure =
        absl::StrCat(kPrefix, "FAIL: no dcfs/*.cc line in the report\n");
    return verdict;
  }

  Coverage coverage = CoverageOf(report.dcfs);
  Totals with_left_out = report.dcfs;
  with_left_out.branches_found += branches_left_out;
  verdict.note = RiseNote(CoverageOf(with_left_out), baseline);
  verdict.report += verdict.note;
  verdict.passed = coverage.lines.hundredths >= baseline.lines.hundredths &&
                   coverage.branches.hundredths >= baseline.branches.hundredths;
  if (verdict.passed) {
    absl::StrAppend(&verdict.report, kPrefix,
                    "ok: ", Compared(coverage, baseline), "\n");
  } else {
    verdict.failure = absl::StrCat(
        kPrefix, "FAIL: dcfs/*.cc coverage fell below the baseline: ",
        Compared(coverage, baseline),
        "; fix: cover the change with tests; the baseline is never lowered, "
        "see docs/rules/style/never-lower-coverage.md\n");
  }
  return verdict;
}

}  // namespace dcfs
