// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/diff_coverage/diff_coverage.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// The fields that are read of a line `DA:LINE,HITS` and of a line
// `BRDA:LINE,BLOCK,BRANCH,TAKEN`.
constexpr size_t kLineFields = 2;
constexpr size_t kBranchFields = 4;
constexpr std::string_view kSection = "Exempt changed lines";
constexpr std::string_view kNoRecord = "(no coverage record)";
constexpr std::string_view kKernelBugs = "tools/kernel_bugs/";
// What only proofs use: no program runs it.
constexpr std::array<std::string_view, 3> kProofOnly = {
    "bedrock/proof/proof_only/", "tools/parser_proof/proof_only/",
    "tools/sqlite_proof/proof_only/"};

// The first `count` of the comma-separated numbers `fields` of a line. A branch
// of a block that never ran has the count "-", which is 0.
absl::StatusOr<std::vector<uint64_t>> NumbersOf(std::string_view line,
                                                std::string_view fields,
                                                size_t count) {
  std::vector<uint64_t> numbers;
  for (std::string_view field : absl::StrSplit(fields, ',')) {
    if (numbers.size() == count) break;
    uint64_t number = 0;
    if (field != "-" && !absl::SimpleAtoi(field, &number)) break;
    numbers.push_back(number);
  }
  if (numbers.size() == count) return numbers;
  return InvalidArgumentErrorBuilder()
         << "the report has the line '" << line << "', whose fields are no "
         << "numbers";
}

// The path in the header `+++ FIELD`; that of a deleted file is /dev/null.
absl::StatusOr<std::string> NewName(std::string_view field) {
  if (field.starts_with('"')) {
    return InvalidArgumentErrorBuilder()
           << "quoted file name in the diff: " << field;
  }
  // Git ends a name that has a space in it with a tab.
  field = absl::StripSuffix(field, "\t");
  return std::string(absl::StripPrefix(field, "b/"));
}

// The cells of a row, which starts with a pipe and in which `\|` is a pipe. A
// pair of backticks around a cell is not part of it.
absl::StatusOr<std::vector<std::string>> CellsOf(std::string_view row) {
  row = absl::StripAsciiWhitespace(row.substr(1));
  if (absl::EndsWith(row, "\\|") || !absl::ConsumeSuffix(&row, "|")) {
    return InvalidArgumentErrorBuilder() << "a table row must end with |";
  }
  std::string text = absl::StrReplaceAll(row, {{"\\|", std::string(1, '\0')}});
  std::vector<std::string> cells;
  for (std::string_view cell : absl::StrSplit(text, '|')) {
    cell = absl::StripAsciiWhitespace(cell);
    std::string_view quoted = cell;
    if (absl::ConsumePrefix(&quoted, "`") &&
        absl::ConsumeSuffix(&quoted, "`")) {
      cell = quoted;
    }
    cells.push_back(
        absl::StrReplaceAll(cell, {{std::string_view("\0", 1), "|"}}));
  }
  return cells;
}

// Whether `line` is the one between the header of a table and its rows.
bool IsSeparator(std::string_view line) {
  static const absl::NoDestructor<RE2> kSeparator(
      R"(\s*\|(\s*:?-+:?\s*\|)+\s*)");
  return RE2::FullMatch(line, *kSeparator);
}

bool IsJudged(std::string_view file, std::span<const std::string> prefixes) {
  if (file.ends_with("_test.cc") || absl::StrContains(file, "/testonly/") ||
      file.starts_with(kKernelBugs)) {
    return false;
  }
  return (file.ends_with(".cc") || file.ends_with(".h") ||
          file.ends_with(".c")) &&
         absl::c_any_of(prefixes, [&](const std::string &prefix) {
           return file.starts_with(prefix);
         });
}

// The findings, as they are made.
class Judgement {
 public:
  explicit Judgement(std::span<const Exemption> exemptions)
      : exemptions_(exemptions) {}

  // The files of `changed` that the report has no record of.
  void JudgeUnknownFile(const std::string &file,
                        std::span<const ChangedLine> lines) {
    std::optional<std::string> reason = ReasonFor(file, kNoRecord);
    if (!reason && absl::c_any_of(kProofOnly, [&](std::string_view directory) {
          return file.starts_with(directory);
        })) {
      reason = "a source only proofs run: no program runs it";
    }
    if (!reason) reason = ReasonForAll(file, lines);
    if (reason) {
      AddListed(file, *reason);
      return;
    }
    ++files_;
    absl::StrAppend(&findings_, file, ": no coverage record: ", kNoRecord,
                    "\n");
  }

  void JudgeLine(const std::string &file, const ChangedLine &line,
                 const LineCoverage &coverage) {
    std::string where = absl::StrCat(file, ":", line.number);
    std::string found;
    int lines = 0;
    int branches = 0;
    if (coverage.hits == 0) {
      ++lines;
      absl::StrAppend(&found, where, ": line has no hit: ", line.text, "\n");
    }
    for (const auto &[branch, taken] : coverage.branches) {
      if (taken != 0) continue;
      ++branches;
      absl::StrAppend(&found, where, ": branch ", branch.first, ".",
                      branch.second, " was never taken: ", line.text, "\n");
    }
    if (found.empty()) return;
    if (std::optional<std::string> reason = ReasonFor(file, line.text)) {
      AddListed(where, *reason);
      return;
    }
    lines_ += lines;
    branches_ += branches;
    absl::StrAppend(&findings_, found);
  }

  // `checked` is the number of the lines that were judged.
  DiffCoverageVerdict Verdict(int checked) const {
    DiffCoverageVerdict verdict = {.passed = findings_.empty(),
                                   .report = absl::StrCat(listed_, findings_)};
    if (verdict.passed) {
      absl::StrAppend(&verdict.report, "diff_coverage: ok: ", checked,
                      " changed lines checked, none uncovered\n");
      return verdict;
    }
    absl::StrAppendFormat(
        &verdict.report,
        "diff_coverage: FAIL: %d uncovered (lines %d, branches %d, files %d) "
        "among %d changed lines; cover them, or list each in "
        "docs/coverage.md under \"%s\" with its reason\n",
        lines_ + branches_ + files_, lines_, branches_, files_, checked,
        kSection);
    return verdict;
  }

 private:
  void AddListed(std::string_view where, std::string_view reason) {
    absl::StrAppend(&listed_, where, ": listed in docs/coverage.md: ", reason,
                    "\n");
  }

  std::optional<std::string> ReasonFor(std::string_view file,
                                       std::string_view text) const {
    for (const Exemption &exemption : exemptions_) {
      if (exemption.file == file && absl::StrContains(text, exemption.text)) {
        return exemption.reason;
      }
    }
    return std::nullopt;
  }

  // The reasons for the lines, each once; nothing if a line has none.
  std::optional<std::string> ReasonForAll(
      std::string_view file, std::span<const ChangedLine> lines) const {
    std::vector<std::string> reasons;
    for (const ChangedLine &line : lines) {
      std::optional<std::string> reason = ReasonFor(file, line.text);
      if (!reason) return std::nullopt;
      if (!absl::c_linear_search(reasons, *reason)) reasons.push_back(*reason);
    }
    return absl::StrJoin(reasons, "; ");
  }

  std::span<const Exemption> exemptions_;
  std::string listed_;
  std::string findings_;
  int lines_ = 0;
  int branches_ = 0;
  int files_ = 0;
};

}  // namespace

absl::StatusOr<CoverageReport> ParseCoverageReport(std::string_view lcov) {
  CoverageReport report;
  std::string file;
  for (std::string_view line : absl::StrSplit(lcov, '\n')) {
    std::string_view rest = line;
    if (absl::ConsumePrefix(&rest, "SF:")) {
      file = rest;
    } else if (absl::ConsumePrefix(&rest, "DA:")) {
      ASSIGN_OR_RETURN(std::vector<uint64_t> numbers,
                       NumbersOf(line, rest, kLineFields));
      std::optional<uint64_t> &hits =
          report[file][static_cast<int>(numbers[0])].hits;
      hits = hits.value_or(0) + numbers.back();
    } else if (absl::ConsumePrefix(&rest, "BRDA:")) {
      ASSIGN_OR_RETURN(std::vector<uint64_t> numbers,
                       NumbersOf(line, rest, kBranchFields));
      report[file][static_cast<int>(numbers[0])]
          .branches[{numbers[1], numbers[2]}] += numbers.back();
    }
  }
  return report;
}

absl::StatusOr<ChangedLines> ParseChangedLines(std::string_view diff) {
  static const absl::NoDestructor<RE2> kHunk(
      R"(@@ -\d+(?:,(\d+))? \+(\d+)(?:,(\d+))? @@)");
  ChangedLines changed;
  std::string file;
  // Of the hunk: what is left of its two sides, and the next line's number.
  int old_left = 0;
  int new_left = 0;
  int number = 0;
  for (std::string_view line : absl::StrSplit(diff, '\n')) {
    std::string_view rest = line;
    if (line.starts_with('-') && old_left > 0) {
      --old_left;
    } else if (line.starts_with('+') && new_left > 0) {
      --new_left;
      changed[file].push_back(
          {.number = number++, .text = std::string(line.substr(1))});
    } else if (absl::ConsumePrefix(&rest, "+++ ")) {
      ASSIGN_OR_RETURN(file, NewName(rest));
    } else {
      // The count of a side is left out if it is 1.
      std::optional<int> old_count;
      std::optional<int> new_count;
      if (RE2::PartialMatch(line, *kHunk, &old_count, &number, &new_count)) {
        old_left = old_count.value_or(1);
        new_left = new_count.value_or(1);
      }
    }
  }
  return changed;
}

absl::StatusOr<std::vector<Exemption>> ParseExemptions(
    std::string_view document) {
  std::vector<std::string_view> lines = absl::StrSplit(document, '\n');
  size_t at = static_cast<size_t>(
      absl::c_find(lines, absl::StrCat("## ", kSection)) - lines.begin());
  if (at == lines.size()) {
    return InvalidArgumentErrorBuilder()
           << "no \"## " << kSection << "\" section";
  }
  std::vector<Exemption> exemptions;
  for (++at; at < lines.size() && !lines[at].starts_with('#'); ++at) {
    // The line before the separator is the header.
    if (!lines[at].starts_with('|') || IsSeparator(lines[at]) ||
        (at + 1 < lines.size() && IsSeparator(lines[at + 1]))) {
      continue;
    }
    absl::StatusOr<std::vector<std::string>> cells = CellsOf(lines[at]);
    constexpr size_t kCells = 3;
    if (!cells.ok() || cells->size() != kCells ||
        absl::c_linear_search(*cells, "")) {
      return InvalidArgumentErrorBuilder()
             << "line " << at + 1
             << ": a row needs a file, the text of the line and a reason, and "
                "ends with |";
    }
    exemptions.push_back({.file = std::move((*cells)[0]),
                          .text = std::move((*cells)[1]),
                          .reason = std::move((*cells)[2])});
  }
  return exemptions;
}

DiffCoverageVerdict JudgeDiffCoverage(const ChangedLines &changed,
                                      const CoverageReport &report,
                                      std::span<const Exemption> exemptions,
                                      std::span<const std::string> prefixes) {
  Judgement judgement(exemptions);
  int checked = 0;
  for (const auto &[file, lines] : changed) {
    if (!IsJudged(file, prefixes)) continue;
    auto record = report.find(file);
    if (record == report.end()) {
      if (!file.ends_with(".h")) judgement.JudgeUnknownFile(file, lines);
      continue;
    }
    for (const ChangedLine &line : lines) {
      ++checked;
      auto coverage = record->second.find(line.number);
      if (coverage != record->second.end()) {
        judgement.JudgeLine(file, line, coverage->second);
      }
    }
  }
  return judgement.Verdict(checked);
}

}  // namespace dcfs
