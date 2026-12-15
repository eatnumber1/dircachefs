// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/judge_summary.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/span.h"
#include "dcfs/testonly/files.h"

namespace dcfs::testonly {
namespace {

// The fields of a results line, in StateResult's order.
enum Field : size_t {
  kSequence,
  kName,
  kOutcome,
  kBest,
  kFirst,
  kBound,
  kAcked,
  kUpper,
  kInScript,
  kFingerprint,
  kInfo,
  kEntries,
  kDetail,
  kFields,
};

// A number field; with `commit`, "-" is no commit (-1).
absl::StatusOr<int64_t> ParseNumber(std::string_view field,
                                    std::string_view what, bool commit) {
  int64_t value = 0;
  if (commit && field == "-") return -1;
  if (!absl::SimpleAtoi(field, &value)) {
    return absl::InvalidArgumentError(
        absl::StrCat(what, " is not a number: '", field, "'"));
  }
  return value;
}

std::string Quoted(std::string_view value) {
  return absl::StrCat("'", absl::StrReplaceAll(value, {{"'", "'\\''"}}), "'");
}

bool Judged(const StateResult &result) {
  return result.outcome == "ok" || result.outcome == "lost" ||
         result.outcome == "none";
}

// The value of `key=` among the words of crash_states wal-info's line; 0 for
// a state without a WAL.
int64_t InfoField(std::string_view info, std::string_view key) {
  for (std::string_view word : absl::StrSplit(info, ' ')) {
    int64_t value = 0;
    if (absl::ConsumePrefix(&word, key) && absl::ConsumePrefix(&word, "=") &&
        absl::SimpleAtoi(word, &value)) {
      return value;
    }
  }
  return 0;
}

// The frames of this WAL generation past the recovered ones, and of them
// those after a frame that did not land.
int64_t Beyond(const StateResult &result) {
  return InfoField(result.info, "beyond");
}
int64_t Gap(const StateResult &result) {
  return InfoField(result.info, "aftergap");
}

// Recovered the state after a commit past the last the crash point allows.
bool Future(const StateResult &result) {
  return result.outcome == "ok" && result.first > result.upper;
}

std::string Recovered(const StateResult &result) {
  return result.best < 0 ? "none" : absl::StrCat(result.best);
}

// The text the totals print for the first state with a gap.
std::string Example(const StateResult &result) {
  return absl::StrCat(result.name, ": recovered commit ", Recovered(result),
                      " (", result.info, "); entries: ", result.entries);
}

// Why the state violates the model; empty if it does not.
std::string Violation(const StateResult &result) {
  if (result.outcome == "nomount") {
    return absl::StrCat("the crash state does not mount: ", result.detail,
                        "; entries: ", result.entries);
  }
  if (result.outcome == "noopen") {
    return absl::StrCat("the database does not open as a database: ",
                        result.detail, "; entries: ", result.entries);
  }
  if (result.outcome == "lost") {
    return absl::StrCat(
        "an acknowledged synced commit was lost: recovered the state after "
        "commit ",
        result.best, ", the bound is ", result.bound,
        "; entries: ", result.entries);
  }
  if (result.outcome == "none") {
    return absl::StrCat("the recovered database (", result.fingerprint, "; ",
                        result.info,
                        ") is the state after no commit: a commit survived "
                        "an earlier lost one; entries: ",
                        result.entries);
  }
  if (Future(result)) {
    return absl::StrCat("recovered the state after commit ", result.first,
                        " (or a later one alike), past the last the crash "
                        "point allows (",
                        result.upper,
                        "): a replay bug; entries: ", result.entries);
  }
  return "";
}

}  // namespace

absl::StatusOr<StateResult> ParseStateResult(std::string_view line) {
  std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
  if (fields.size() != kFields) {
    return absl::InvalidArgumentError(
        absl::StrCat("a results line has ", kFields, " fields, not ",
                     fields.size(), ": '", line, "'"));
  }
  static constexpr std::string_view kOutcomes[] = {
      "ok", "lost", "none", "nomount", "noopen", "error"};
  if (!absl::c_linear_search(kOutcomes, fields[kOutcome])) {
    return absl::InvalidArgumentError(
        absl::StrCat("unknown outcome '", fields[kOutcome], "'"));
  }
  StateResult result{.name = std::string(fields[kName]),
                     .outcome = std::string(fields[kOutcome]),
                     .fingerprint = std::string(fields[kFingerprint]),
                     .info = std::string(fields[kInfo]),
                     .entries = std::string(fields[kEntries]),
                     .detail = std::string(fields[kDetail])};
  struct NumberField {
    Field field;
    std::string_view what;
    bool commit;
    int64_t *into;
  };
  for (const NumberField &number : {
           NumberField{.field = kSequence,
                       .what = "the sequence",
                       .commit = false,
                       .into = &result.sequence},
           NumberField{.field = kBest,
                       .what = "best",
                       .commit = true,
                       .into = &result.best},
           NumberField{.field = kFirst,
                       .what = "first",
                       .commit = true,
                       .into = &result.first},
           NumberField{.field = kBound,
                       .what = "the bound",
                       .commit = false,
                       .into = &result.bound},
           NumberField{.field = kAcked,
                       .what = "acked",
                       .commit = false,
                       .into = &result.acked},
           NumberField{.field = kUpper,
                       .what = "upper",
                       .commit = false,
                       .into = &result.upper},
       }) {
    absl::StatusOr<int64_t> value =
        ParseNumber(fields[number.field], number.what, number.commit);
    if (!value.ok()) return value.status();
    *number.into = *value;
  }
  absl::StatusOr<int64_t> in_script =
      ParseNumber(fields[kInScript], "in_script", false);
  if (!in_script.ok()) return in_script.status();
  result.in_script = *in_script != 0;
  return result;
}

namespace {

// The totals of the reach counts and the example's pick.
struct Reach {
  const StateResult *example = nullptr;
  void Count(const StateResult &result, JudgeSummary &summary) {
    if (!Judged(result) || Beyond(result) <= 0) return;
    ++summary.reach_beyond;
    if (Gap(result) <= 0) return;
    ++summary.reach_gap;
    if (!result.in_script) return;
    ++summary.reach_gap_script;
    if (example == nullptr || result.sequence < example->sequence) {
      example = &result;
    }
  }
};

// The smallest margin of the states that met their bound, and how many of
// them recovered less than a completed operation's last commit.
struct Margin {
  std::optional<int64_t> smallest;
  void Count(const StateResult &result, JudgeSummary &summary) {
    if (result.outcome != "ok") return;
    if (result.best < result.acked) ++summary.lost_acked;
    int64_t margin = result.best - result.bound;
    if (!smallest || margin < *smallest) smallest = margin;
  }
};

}  // namespace

JudgeSummary Summarize(const std::vector<StateResult> &results,
                       int64_t expected_states, int64_t bad_lines) {
  JudgeSummary summary;
  Reach reach;
  Margin margin;
  for (const StateResult &result : results) {
    ++summary.states;
    if (!Violation(result).empty()) ++summary.violations;
    reach.Count(result, summary);
    margin.Count(result, summary);
    if (Judged(result)) {
      ++summary.recovered[result.best];
      if (result.name == "full-log") summary.full_log = Recovered(result);
    }
  }
  summary.violations += bad_lines;
  if (summary.states != expected_states) ++summary.violations;
  if (margin.smallest) summary.min_margin = absl::StrCat(*margin.smallest);
  if (reach.example != nullptr) {
    summary.reach_example = Example(*reach.example);
  }
  return summary;
}

std::vector<std::string> SummaryLines(const JudgeSummary &summary) {
  std::vector<std::string> histogram;
  histogram.reserve(summary.recovered.size());
  for (const auto &[commit, states] : summary.recovered) {
    histogram.push_back(
        absl::StrCat(commit < 0 ? "none" : absl::StrCat(commit), ":", states));
  }
  std::vector<std::string> lines = {
      absl::StrCat("SQLITE-DURABILITY recovered (commit: states): ",
                   absl::StrJoin(histogram, " ")),
      absl::StrCat("SQLITE-DURABILITY reach: ", summary.reach_beyond,
                   " states with this generation's frames past the recovered "
                   "ones, ",
                   summary.reach_gap,
                   " with one after a frame that did not land, ",
                   summary.reach_gap_script,
                   " of them in the script's epochs (ending before the cut "
                   "mark)")};
  if (!summary.reach_example.empty()) {
    lines.push_back(absl::StrCat("SQLITE-DURABILITY reach example: ",
                                 summary.reach_example));
  }
  return lines;
}

std::vector<std::string> FailureLines(std::vector<StateResult> results) {
  absl::c_sort(results, [](const StateResult &a, const StateResult &b) {
    return a.sequence < b.sequence;
  });
  std::vector<std::string> lines;
  for (const StateResult &result : results) {
    std::string why = Violation(result);
    if (!why.empty()) {
      lines.push_back(absl::StrCat("TEST ", result.name, " FAIL (", why, ")"));
    }
  }
  return lines;
}

std::string ShellAssignments(const JudgeSummary &summary) {
  return absl::StrCat("STATES=", summary.states,
                      "\nVIOLATIONS=", summary.violations,
                      "\nLOST_ACKED=", summary.lost_acked,
                      "\nDISTINCT=", summary.recovered.size(),
                      "\nMIN_MARGIN=", Quoted(summary.min_margin),
                      "\nREACH_BEYOND=", summary.reach_beyond,
                      "\nREACH_GAP=", summary.reach_gap,
                      "\nREACH_GAP_SCRIPT=", summary.reach_gap_script,
                      "\nREACH_EXAMPLE=", Quoted(summary.reach_example),
                      "\nFULL=", Quoted(summary.full_log), "\n");
}

namespace {

// What the files hold: the states, and the lines that did not parse as the
// FAIL line each is.
struct Files {
  std::vector<StateResult> results;
  std::vector<std::string> bad_lines;
};

// Reads the files named in `paths`; false, and why on `err`, for one that
// cannot be read.
bool ReadFiles(absl::Span<const std::string> paths, Files &files,
               std::ostream &err) {
  for (const std::string &path : paths) {
    absl::StatusOr<std::string> text = testonly::ReadFileToString(path);
    if (!text.ok()) {
      err << "judge_summary: cannot read " << path << ": " << text.status()
          << "\n";
      return false;
    }
    // Only a file of no bytes has no states; every line before the final
    // newline counts, an empty one as a damaged line.
    if (text->empty()) continue;
    std::string_view body = *text;
    absl::ConsumeSuffix(&body, "\n");
    for (std::string_view line : absl::StrSplit(body, '\n')) {
      absl::StatusOr<StateResult> result = ParseStateResult(line);
      if (result.ok()) {
        files.results.push_back(*std::move(result));
      } else {
        files.bad_lines.push_back(absl::StrCat(
            "TEST judge-results FAIL (", path, ": ", result.status(), ")"));
      }
    }
  }
  return true;
}

void Print(const std::vector<std::string> &lines, std::ostream &out) {
  for (const std::string &line : lines) out << line << "\n";
}

}  // namespace

int RunJudgeSummary(const std::vector<std::string> &args, std::ostream &out,
                    std::ostream &err) {
  constexpr size_t kTotalsFixed = 3;  // the command, VARIABLES and EXPECTED
  Files files;
  if (!args.empty() && args[0] == "failures") {
    if (!ReadFiles(absl::MakeConstSpan(args).subspan(1), files, err)) return 1;
    Print(files.bad_lines, out);
    Print(FailureLines(std::move(files.results)), out);
    return 0;
  }
  int64_t expected = 0;
  if (args.size() <= kTotalsFixed || args[0] != "totals" ||
      !absl::SimpleAtoi(args[2], &expected)) {
    err << "usage: judge_summary failures RESULTS... | totals VARIABLES "
           "EXPECTED RESULTS...\n";
    return 1;
  }
  if (!ReadFiles(absl::MakeConstSpan(args).subspan(kTotalsFixed), files, err)) {
    return 1;
  }
  JudgeSummary summary = Summarize(
      files.results, expected, static_cast<int64_t>(files.bad_lines.size()));
  if (summary.states != expected) {
    out << "TEST judge-states FAIL (judged " << summary.states
        << " states, the replay took " << expected << ")\n";
  }
  if (summary.violations > 0) {
    out << "TEST crash-states-allowed-by-the-model FAIL (" << summary.violations
        << " violations, listed above)\n";
  }
  Print(SummaryLines(summary), out);
  if (absl::Status written =
          testonly::WriteStringToFile(args[1], ShellAssignments(summary));
      !written.ok()) {
    err << "judge_summary: cannot write " << args[1] << ": " << written << "\n";
    return 1;
  }
  return 0;
}

}  // namespace dcfs::testonly
