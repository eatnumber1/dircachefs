// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/gated_files.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

constexpr std::string_view kRunKeyword = "Coverage-run:";
constexpr std::string_view kRunForm =
    "Coverage-run: lines 97.31 branches 84.05 (CI RUN ID OR URL)";

// A coverage figure `97.27` (digits, a point, two digits) in hundredths.
std::optional<int> ParseHundredths(std::string_view text) {
  constexpr size_t kDecimals = 2;
  constexpr size_t kMaxDigits = 7;  // 99999.99 fits an int
  size_t point = text.size() < kDecimals + 2 ? std::string_view::npos
                                             : text.size() - kDecimals - 1;
  if (point == std::string_view::npos || text[point] != '.' ||
      text.size() > kMaxDigits + 1) {
    return std::nullopt;
  }
  std::string digits =
      absl::StrCat(text.substr(0, point), text.substr(point + 1));
  int value = 0;
  if (!absl::c_all_of(digits, [](char c) {
        return absl::ascii_isdigit(static_cast<unsigned char>(c));
      })) {
    return std::nullopt;
  }
  // The shape and digit checks above leave three to seven ASCII digits:
  // at most 9999999, within int's range, so SimpleAtoi always succeeds.
  static_cast<void>(absl::SimpleAtoi(digits, &value));
  return value;
}

// `97.27` for 9727.
std::string FormatHundredths(int value) {
  constexpr int kHundred = 100;
  constexpr int kTen = 10;
  int cents = value % kHundred;
  return absl::StrCat(value / kHundred, ".", cents < kTen ? "0" : "", cents);
}

// The run a line holds, or none when the line is not of the form.
std::optional<CoverageRun> ParseCoverageRun(std::string_view line) {
  constexpr std::string_view kLines = " lines ";
  constexpr std::string_view kBranches = " branches ";
  absl::ConsumePrefix(&line, kRunKeyword);
  if (!absl::ConsumePrefix(&line, kLines)) return std::nullopt;
  size_t space = line.find(' ');
  if (space == std::string_view::npos) return std::nullopt;
  std::optional<int> lines = ParseHundredths(line.substr(0, space));
  line.remove_prefix(space);
  if (!lines || !absl::ConsumePrefix(&line, kBranches)) return std::nullopt;
  space = line.find(' ');
  if (space == std::string_view::npos) return std::nullopt;
  std::optional<int> branches = ParseHundredths(line.substr(0, space));
  line.remove_prefix(space + 1);
  if (!branches || !absl::ConsumePrefix(&line, "(") ||
      !absl::ConsumeSuffix(&line, ")") ||
      absl::StripAsciiWhitespace(line).empty()) {
    return std::nullopt;
  }
  return CoverageRun{.values = {.lines = *lines, .branches = *branches},
                     .source = std::string(line)};
}

// The output of `argv` without its trailing whitespace; a non-zero exit code
// is an error.
absl::StatusOr<std::string> Capture(CommandRunner &runner,
                                    std::vector<std::string> argv) {
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  if (result.exit_code != 0) {
    return InternalErrorBuilder()
           << "`" << absl::StrJoin(argv, " ") << "` exit " << result.exit_code
           << ": " << result.output;
  }
  return std::string(absl::StripTrailingAsciiWhitespace(result.output));
}

// The commits of the range, the first one first.
absl::StatusOr<std::vector<std::string>> RangeCommits(
    CommandRunner &runner, const GatedFilesReport &report) {
  ASSIGN_OR_RETURN(std::string listing,
                   Capture(runner, {"git", "rev-list", "--reverse", report.last,
                                    "--not", report.first}));
  std::vector<std::string> commits = {report.first};
  for (std::string_view id : absl::StrSplit(listing, '\n', absl::SkipEmpty())) {
    commits.emplace_back(id);
  }
  return commits;
}

// The commit id the report prints, at kShortIdLength.
std::string_view Short(std::string_view commit) {
  return commit.substr(0, kShortIdLength);
}

// What the commits of a range say and change besides the gated files.
struct Collected {
  std::vector<std::pair<std::string, CoverageRun>> runs;  // commit, run
  bool baseline_touched = false;
};

// Adds what `commit`'s message cites and whether it changes the baseline to
// `collected`.
absl::Status ReadCommit(CommandRunner &runner, const std::string &commit,
                        GatedFilesReport &report, Collected &collected) {
  ASSIGN_OR_RETURN(
      std::string files,
      Capture(runner, {"git", "diff-tree", "--no-commit-id", "--name-only",
                       "-r", "--no-renames", "--root", "-m", commit}));
  for (std::string_view path : absl::StrSplit(files, '\n', absl::SkipEmpty())) {
    collected.baseline_touched |= path == kCoverageBaseline;
  }
  ASSIGN_OR_RETURN(
      std::string message,
      Capture(runner, {"git", "log", "-n", "1", "--format=%B", commit}));
  CoverageRuns cited = ReadCoverageRuns(message);
  for (CoverageRun &run : cited.found) {
    collected.runs.emplace_back(commit, std::move(run));
  }
  for (const std::string &line : cited.malformed) {
    report.reasons.push_back(absl::StrCat("malformed Coverage-run line in ",
                                          Short(commit), ": ", line,
                                          " (the form is: ", kRunForm, ")"));
  }
  return absl::OkStatus();
}

// The baseline's change over the range, against the runs the range cites. The
// text of the baseline before the range is read at the first commit's parent
// and after it at the last commit.
absl::Status CheckBaseline(CommandRunner &runner, const Collected &collected,
                           GatedFilesReport &report) {
  std::vector<std::string> before_argv = {
      "git", "show", absl::StrCat(report.first, "^:", kCoverageBaseline)};
  ASSIGN_OR_RETURN(CommandResult before_shown, runner.Run(before_argv));
  if (before_shown.exit_code != 0) {
    return FailedPreconditionErrorBuilder()
           << kCoverageBaseline << " cannot be read before " << report.first
           << ": " << before_shown.output;
  }
  ASSIGN_OR_RETURN(BaselineCoverage before,
                   ParseCoverageBaseline(before_shown.output));
  std::vector<std::string> after_argv = {
      "git", "show", absl::StrCat(report.last, ":", kCoverageBaseline)};
  ASSIGN_OR_RETURN(CommandResult after_shown, runner.Run(after_argv));
  if (after_shown.exit_code != 0) {
    report.reasons.push_back(absl::StrCat(kCoverageBaseline,
                                          " cannot be read at ", report.last,
                                          ": ", after_shown.output));
    return absl::OkStatus();
  }
  absl::StatusOr<BaselineCoverage> after =
      ParseCoverageBaseline(after_shown.output);
  if (!after.ok()) {
    report.reasons.push_back(absl::StrCat(
        kCoverageBaseline, " at ", Short(report.last), " is not of the form ",
        "`lines 97.27` and `branches 83.97`: ", after.status()));
    return absl::OkStatus();
  }
  auto lowered = [&](std::string_view name, int was, int now) {
    if (now >= was) return false;
    report.reasons.push_back(absl::StrCat(kCoverageBaseline, ": ", name, " ",
                                          FormatHundredths(was), " -> ",
                                          FormatHundredths(now),
                                          " lowers the baseline; it only ever "
                                          "rises (rule-never-lower-coverage); "
                                          "fix: put the old number back, and "
                                          "cover the change with tests; see "
                                          "docs/rules/process/"
                                          "coverage-baseline.md"));
    return true;
  };
  bool lines_lowered = lowered("lines", before.lines, after->lines);
  bool branches_lowered = lowered("branches", before.branches, after->branches);
  if (lines_lowered || branches_lowered) return absl::OkStatus();
  if (before.lines == after->lines && before.branches == after->branches) {
    return absl::OkStatus();
  }
  auto cites = [&](const auto &entry) {
    const BaselineCoverage &run = entry.second.values;
    return (after->lines == before.lines || run.lines == after->lines) &&
           (after->branches == before.branches ||
            run.branches == after->branches);
  };
  auto cited = absl::c_find_if(collected.runs, cites);
  if (cited == collected.runs.end()) {
    report.reasons.push_back(absl::StrCat(
        kCoverageBaseline, ": lines ", FormatHundredths(before.lines), " -> ",
        FormatHundredths(after->lines), ", branches ",
        FormatHundredths(before.branches), " -> ",
        FormatHundredths(after->branches),
        " is a raise, and no Coverage-run line of the range cites a "
        "coverage "
        "run with the new values (the form is: ",
        kRunForm,
        "); fix: add the line, with the values the coverage gate printed, to "
        "a commit message of the range; see "
        "docs/rules/process/coverage-baseline.md"));
    return absl::OkStatus();
  }
  report.baseline = {.before = before,
                     .after = *after,
                     .run = cited->second,
                     .run_in = cited->first};
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<BaselineCoverage> ParseCoverageBaseline(std::string_view text) {
  std::optional<int> lines;
  std::optional<int> branches;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty()) continue;
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    std::optional<int> *slot = nullptr;
    std::optional<int> value;
    if (words.size() == 2) {
      value = ParseHundredths(words[1]);
      if (words[0] == "lines") {
        slot = &lines;
      } else if (words[0] == "branches") {
        slot = &branches;
      }
    }
    if (slot == nullptr || !value || slot->has_value()) {
      return InvalidArgumentErrorBuilder()
             << "line `" << line << "` is not `lines 97.27` or `branches "
             << "83.97` (once each, two decimals)";
    }
    *slot = value;
  }
  if (!lines || !branches) {
    return InvalidArgumentErrorBuilder()
           << "it needs a `lines` and a `branches` value";
  }
  return BaselineCoverage{.lines = *lines, .branches = *branches};
}

CoverageRuns ReadCoverageRuns(std::string_view message) {
  CoverageRuns runs;
  for (std::string_view line : absl::StrSplit(message, '\n')) {
    line = absl::StripSuffix(line, "\r");
    if (!line.starts_with(kRunKeyword)) continue;
    if (std::optional<CoverageRun> run = ParseCoverageRun(line)) {
      runs.found.push_back(*std::move(run));
    } else {
      runs.malformed.emplace_back(line);
    }
  }
  return runs;
}

absl::StatusOr<GatedFilesReport> CheckGatedFilesRange(
    CommandRunner &runner, const GatedFilesOptions &options) {
  GatedFilesReport report;
  ASSIGN_OR_RETURN(report.first,
                   Capture(runner, {"git", "rev-parse", "--verify",
                                    absl::StrCat(options.first, "^{commit}")}));
  ASSIGN_OR_RETURN(report.last,
                   Capture(runner, {"git", "rev-parse", "--verify",
                                    absl::StrCat(options.last, "^{commit}")}));
  const std::vector<std::string> ancestor_argv = {
      "git", "merge-base", "--is-ancestor", report.first, report.last};
  ASSIGN_OR_RETURN(CommandResult ancestry, runner.Run(ancestor_argv));
  if (ancestry.exit_code != 0) {
    return InvalidArgumentErrorBuilder()
           << options.first << " is not an ancestor of " << options.last;
  }
  ASSIGN_OR_RETURN(std::vector<std::string> commits,
                   RangeCommits(runner, report));

  Collected collected;
  for (const std::string &commit : commits) {
    RETURN_IF_ERROR(ReadCommit(runner, commit, report, collected));
  }
  if (collected.baseline_touched) {
    RETURN_IF_ERROR(CheckBaseline(runner, collected, report));
  }
  return report;
}

std::string FormatGatedFilesReport(const GatedFilesReport &report) {
  std::string text = absl::StrCat(
      "gated-files: ", report.Accepted() ? "ACCEPTED" : "REFUSED",
      "\nrange: ", Short(report.first), "..", Short(report.last), "\n");
  if (report.baseline) {
    const BaselineChange &change = *report.baseline;
    absl::StrAppend(&text, "coverage-baseline: lines ",
                    FormatHundredths(change.before.lines), " -> ",
                    FormatHundredths(change.after.lines), ", branches ",
                    FormatHundredths(change.before.branches), " -> ",
                    FormatHundredths(change.after.branches), ", run (",
                    change.run.source, ") in ", Short(change.run_in), "\n");
  }
  for (const std::string &reason : report.reasons) {
    absl::StrAppend(&text, "refused: ", reason, "\n");
  }
  return text;
}

}  // namespace dcfs
