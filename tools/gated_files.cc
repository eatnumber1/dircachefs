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
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"
#include "tools/test_first.h"

namespace dcfs::gated_files {
namespace {

using ::dcfs::test_first::CommandResult;
using ::dcfs::test_first::CommandRunner;

constexpr std::string_view kKeyword = "Russ-approved: ";
constexpr std::string_view kApprover = " (russ, ";
constexpr std::string_view kDateAndQuote = ": \"";
constexpr std::string_view kClosing = "\")";
constexpr std::string_view kListRule = "the list of gated files";
constexpr std::string_view kRunKeyword = "Coverage-run:";
constexpr std::string_view kRunForm =
    "Coverage-run: lines 97.31 branches 84.05 (CI RUN ID OR URL)";

// An approval's date is `YYYY-MM-DD`: the form of `Approval` in
// tools/gated_files.h, which the rule quotes (docs/rules/process/
// russ-gated-files.md).
constexpr size_t kDateLength = 10;
constexpr size_t kYearLength = 4;
constexpr size_t kFirstDashIndex = 4;
constexpr size_t kMonthStart = 5;
constexpr size_t kSecondDashIndex = 7;
constexpr size_t kDayStart = 8;
constexpr size_t kDatePartLength = 2;

// `YYYY-MM-DD` with a month of 01 to 12 and a day of 01 to 31.
bool IsDate(std::string_view text) {
  if (text.size() != kDateLength || text[kFirstDashIndex] != '-' ||
      text[kSecondDashIndex] != '-') {
    return false;
  }
  const std::string_view year = text.substr(0, kYearLength);
  const std::string_view month = text.substr(kMonthStart, kDatePartLength);
  const std::string_view day = text.substr(kDayStart, kDatePartLength);
  const auto digits = [](std::string_view s) {
    return absl::c_all_of(s, [](char c) {
      return absl::ascii_isdigit(static_cast<unsigned char>(c));
    });
  };
  return digits(year) && digits(month) && digits(day) && month >= "01" &&
         month <= "12" && day >= "01" && day <= "31";
}

// The approval a line holds, or none when the line is not of the form.
std::optional<Approval> ParseApproval(std::string_view line) {
  absl::ConsumePrefix(&line, kKeyword);
  const size_t approver = line.find(kApprover);
  if (approver == std::string_view::npos || approver == 0) return std::nullopt;
  Approval approval = {.path = std::string(line.substr(0, approver))};
  if (absl::StrContains(approval.path, ' ')) return std::nullopt;
  line.remove_prefix(approver + kApprover.size());
  if (line.size() < kDateLength || !IsDate(line.substr(0, kDateLength))) {
    return std::nullopt;
  }
  approval.date = std::string(line.substr(0, kDateLength));
  line.remove_prefix(kDateLength);
  if (!absl::ConsumePrefix(&line, kDateAndQuote) ||
      !absl::ConsumeSuffix(&line, kClosing) ||
      absl::StripAsciiWhitespace(line).empty()) {
    return std::nullopt;
  }
  approval.quote = std::string(line);
  return approval;
}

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
absl::StatusOr<std::vector<std::string>> RangeCommits(CommandRunner &runner,
                                                      const Report &report) {
  ASSIGN_OR_RETURN(std::string listing,
                   Capture(runner, {"git", "rev-list", "--reverse", report.last,
                                    "--not", report.first}));
  std::vector<std::string> commits = {report.first};
  for (std::string_view id : absl::StrSplit(listing, '\n', absl::SkipEmpty())) {
    commits.emplace_back(id);
  }
  return commits;
}

// The gated files: the list's, and the list itself.
absl::StatusOr<std::vector<GatedFile>> ReadList(CommandRunner &runner,
                                                const std::string &last) {
  const std::vector<std::string> argv = {"git", "show",
                                         absl::StrCat(last, ":", kGatedList)};
  ASSIGN_OR_RETURN(CommandResult shown, runner.Run(argv));
  if (shown.exit_code != 0) {
    return FailedPreconditionErrorBuilder()
           << kGatedList << " cannot be read at " << last << ": "
           << shown.output;
  }
  ASSIGN_OR_RETURN(std::vector<GatedFile> files, ParseGatedList(shown.output));
  if (!absl::c_any_of(files, [](const GatedFile &file) {
        return file.path == kGatedList;
      })) {
    files.push_back({.path = kGatedList, .rule = std::string(kListRule)});
  }
  return files;
}

// The commit id the report prints, at test_first::kShortIdLength.
std::string_view Short(std::string_view commit) {
  return commit.substr(0, test_first::kShortIdLength);
}

bool IsTouched(const std::vector<Touch> &touched, std::string_view path) {
  return absl::c_any_of(touched,
                        [&](const Touch &touch) { return touch.path == path; });
}

// What the commits of a range say and change besides the gated files.
struct Collected {
  std::vector<std::pair<std::string, Approval>> approvals;  // commit, approval
  std::vector<std::pair<std::string, CoverageRun>> runs;    // commit, run
  bool baseline_touched = false;
};

// Adds what `commit` changes among the gated files to `report.touched`, and
// what its message carries and its change of the baseline to `collected`.
absl::Status ReadCommit(CommandRunner &runner, const std::string &commit,
                        const std::vector<GatedFile> &gated, Report &report,
                        Collected &collected) {
  ASSIGN_OR_RETURN(
      std::string files,
      Capture(runner, {"git", "diff-tree", "--no-commit-id", "--name-only",
                       "-r", "--no-renames", "--root", "-m", commit}));
  for (std::string_view path : absl::StrSplit(files, '\n', absl::SkipEmpty())) {
    if (absl::c_any_of(
            gated, [&](const GatedFile &file) { return file.path == path; }) &&
        !IsTouched(report.touched, path)) {
      report.touched.push_back({.path = std::string(path), .commit = commit});
    }
    collected.baseline_touched |= path == kCoverageBaseline;
  }
  ASSIGN_OR_RETURN(
      std::string message,
      Capture(runner, {"git", "log", "-n", "1", "--format=%B", commit}));
  Approvals read = ReadApprovals(message);
  for (Approval &approval : read.found) {
    collected.approvals.emplace_back(commit, std::move(approval));
  }
  for (const std::string &line : read.malformed) {
    report.reasons.push_back(
        absl::StrCat("malformed approval line in ", Short(commit), ": ", line,
                     " (the form is: ", kKeyword,
                     "PATH (russ, YYYY-MM-DD: \"HIS WORDS\"))"));
  }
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
                           Report &report) {
  std::vector<std::string> before_argv = {
      "git", "show", absl::StrCat(report.first, "^:", kCoverageBaseline)};
  ASSIGN_OR_RETURN(CommandResult before_shown, runner.Run(before_argv));
  if (before_shown.exit_code != 0) {
    return FailedPreconditionErrorBuilder()
           << kCoverageBaseline << " cannot be read before " << report.first
           << ": " << before_shown.output;
  }
  ASSIGN_OR_RETURN(Coverage before, ParseBaseline(before_shown.output));
  std::vector<std::string> after_argv = {
      "git", "show", absl::StrCat(report.last, ":", kCoverageBaseline)};
  ASSIGN_OR_RETURN(CommandResult after_shown, runner.Run(after_argv));
  if (after_shown.exit_code != 0) {
    report.reasons.push_back(absl::StrCat(kCoverageBaseline,
                                          " cannot be read at ", report.last,
                                          ": ", after_shown.output));
    return absl::OkStatus();
  }
  absl::StatusOr<Coverage> after = ParseBaseline(after_shown.output);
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
                                          "rises (rule-never-lower-coverage)"));
    return true;
  };
  bool lines_lowered = lowered("lines", before.lines, after->lines);
  bool branches_lowered = lowered("branches", before.branches, after->branches);
  if (lines_lowered || branches_lowered) return absl::OkStatus();
  if (before.lines == after->lines && before.branches == after->branches) {
    return absl::OkStatus();
  }
  auto cites = [&](const auto &entry) {
    const Coverage &run = entry.second.values;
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
        " is a raise, and no Coverage-run line of the range cites a coverage "
        "run with the new values (the form is: ",
        kRunForm, ")"));
    return absl::OkStatus();
  }
  report.baseline = {.before = before,
                     .after = *after,
                     .run = cited->second,
                     .run_in = cited->first};
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<GatedFile>> ParseGatedList(std::string_view text) {
  // A line of the list is `path | the rule`, as `GatedFile` in
  // tools/gated_files.h says.
  constexpr std::string_view kSeparator = " | ";
  std::vector<GatedFile> files;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) continue;
    const size_t bar = line.find(kSeparator);
    GatedFile file;
    if (bar != std::string_view::npos) {
      file.path = std::string(absl::StripAsciiWhitespace(line.substr(0, bar)));
      file.rule = std::string(
          absl::StripAsciiWhitespace(line.substr(bar + kSeparator.size())));
    }
    if (file.path.empty() || file.rule.empty()) {
      return InvalidArgumentErrorBuilder()
             << kGatedList << " line " << number << ": " << line
             << " (the form is: path | the rule that gates it)";
    }
    if (absl::c_any_of(files, [&](const GatedFile &seen) {
          return seen.path == file.path;
        })) {
      return InvalidArgumentErrorBuilder() << kGatedList << " line " << number
                                           << ": " << file.path << " twice";
    }
    files.push_back(std::move(file));
  }
  return files;
}

Approvals ReadApprovals(std::string_view message) {
  Approvals approvals;
  for (std::string_view line : absl::StrSplit(message, '\n')) {
    line = absl::StripSuffix(line, "\r");
    if (!line.starts_with(kKeyword)) continue;
    if (std::optional<Approval> approval = ParseApproval(line)) {
      approvals.found.push_back(*std::move(approval));
    } else {
      approvals.malformed.emplace_back(line);
    }
  }
  return approvals;
}

absl::StatusOr<Coverage> ParseBaseline(std::string_view text) {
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
  return Coverage{.lines = *lines, .branches = *branches};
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

absl::StatusOr<Report> CheckRange(CommandRunner &runner,
                                  const Options &options) {
  Report report;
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
  ASSIGN_OR_RETURN(std::vector<GatedFile> gated, ReadList(runner, report.last));
  ASSIGN_OR_RETURN(std::vector<std::string> commits,
                   RangeCommits(runner, report));

  Collected collected;
  for (const std::string &commit : commits) {
    RETURN_IF_ERROR(ReadCommit(runner, commit, gated, report, collected));
  }
  for (Touch &touch : report.touched) {
    const auto approved = absl::c_find_if(
        collected.approvals,
        [&](const auto &entry) { return entry.second.path == touch.path; });
    if (approved != collected.approvals.end()) {
      touch.approved_in = approved->first;
      touch.approval = approved->second;
      continue;
    }
    const auto rule = absl::c_find_if(
        gated, [&](const GatedFile &file) { return file.path == touch.path; });
    report.reasons.push_back(absl::StrCat(
        touch.path, " is changed in ", Short(touch.commit),
        " and no commit of the range approves it; only russ may change it (",
        rule->rule, "): ask him, then put his words in a commit message as ",
        kKeyword, touch.path, " (russ, YYYY-MM-DD: \"HIS WORDS\")"));
  }
  if (collected.baseline_touched) {
    RETURN_IF_ERROR(CheckBaseline(runner, collected, report));
  }
  return report;
}

std::string FormatReport(const Report &report) {
  std::string text = absl::StrCat(
      "gated-files: ", report.Accepted() ? "ACCEPTED" : "REFUSED",
      "\nrange: ", Short(report.first), "..", Short(report.last), "\n");
  if (report.touched.empty()) {
    absl::StrAppend(&text, "no gated file is changed\n");
  }
  for (const Touch &touch : report.touched) {
    if (touch.approved_in.empty()) continue;
    absl::StrAppend(&text, "approved: ", touch.path, " (russ, ",
                    touch.approval.date, ": \"", touch.approval.quote,
                    "\") in ", Short(touch.approved_in), "\n");
  }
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

}  // namespace dcfs::gated_files
