// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/tlc_test_runner.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// TLC's exit statuses (tlc2/output/EC.java, ExitStatus): a deadlock, and a
// violation of a safety property (an invariant or an action property) or of a
// liveness property. An error in the specification or the configuration is 75
// and up, and must never count as the expected outcome.
constexpr int kDeadlock = 11;
constexpr int kSafetyViolation = 12;
constexpr int kLivenessViolation = 13;

constexpr std::string_view kDeadlockText = "Error: Deadlock reached.";
constexpr std::string_view kNoErrorText =
    "Model checking completed. No error has been found.";

// Names and counts: the actions of a coverage report.
using Coverage = absl::btree_map<std::string, int64_t>;

std::string_view Basename(std::string_view path) {
  return path.substr(path.rfind('/') + 1);
}

std::string Below(std::string_view directory, std::string_view path) {
  return absl::StrCat(directory, "/", path);
}

template <typename Number>
absl::StatusOr<Number> PositiveNumber(std::string_view key,
                                      std::string_view value) {
  Number number = 0;
  if (!absl::SimpleAtoi(value, &number) || number <= 0) {
    return InvalidArgumentErrorBuilder()
           << key << " is not a positive number: " << value;
  }
  return number;
}

// Sets what the line `key=value` says in `options`.
absl::Status SetOption(std::string_view line,
                       TlcTestOptions *absl_nonnull options,
                       absl::btree_set<std::string> *absl_nonnull seen) {
  absl::btree_map<std::string_view, std::vector<std::string> *absl_nonnull>
      lists = {
          {"srcs", &options->srcs},
          {"tlc_args", &options->tlc_args},
          {"expect_output", &options->expect_output},
      };
  absl::btree_map<std::string_view, std::string *absl_nonnull> strings = {
      {"java", &options->java},
      {"jar", &options->jar},
      {"spec", &options->spec},
      {"config", &options->config},
      {"xmx", &options->xmx},
      {"expect_violation", &options->expect_violation},
      {"coverage", &options->coverage},
  };
  std::pair<std::string_view, std::string_view> option =
      absl::StrSplit(line, absl::MaxSplits('=', 1));
  auto [key, value] = option;
  if (value.empty()) {
    return InvalidArgumentErrorBuilder() << "no value: " << line;
  }
  if (auto list = lists.find(key); list != lists.end()) {
    list->second->emplace_back(value);
    return absl::OkStatus();
  }
  if (!seen->emplace(key).second) {
    return InvalidArgumentErrorBuilder() << "repeated key: " << key;
  }
  if (auto string = strings.find(key); string != strings.end()) {
    *string->second = value;
    return absl::OkStatus();
  }
  if (key == "workers") {
    ASSIGN_OR_RETURN(options->workers, PositiveNumber<int>(key, value));
    return absl::OkStatus();
  }
  if (key == "expect_distinct_states") {
    ASSIGN_OR_RETURN(options->expect_distinct_states,
                     PositiveNumber<int64_t>(key, value));
    return absl::OkStatus();
  }
  if (line == "expect_deadlock=true") {
    options->expect_deadlock = true;
    return absl::OkStatus();
  }
  return InvalidArgumentErrorBuilder() << "not an option: " << line;
}

// The number `count` of the coverage line `line`.
absl::StatusOr<int64_t> CoverageCount(std::string_view count,
                                      std::string_view line) {
  int64_t number = 0;
  if (!absl::SimpleAtoi(count, &number)) {
    return InvalidArgumentErrorBuilder() << "no count of states: " << line;
  }
  return number;
}

// The actions the last coverage block of TLC's output shows (-coverage), each
// with the states it generated: the second number of `distinct:generated`,
// which does not depend on the order TLC explores in.
absl::StatusOr<Coverage> CoverageOf(
    const std::vector<std::string_view> &lines) {
  static constexpr LazyRE2 kAction = {
      .pattern_ =
          R"(<([A-Za-z_][A-Za-z0-9_]*) line [0-9]+.*>: [0-9]+:([0-9]+))"};
  std::optional<Coverage> last;
  for (std::string_view line : lines) {
    if (absl::StartsWith(line, "The coverage statistics")) last.emplace();
    std::string action;
    std::string_view count;
    if (!last.has_value() || !RE2::FullMatch(line, *kAction, &action, &count)) {
      continue;
    }
    ASSIGN_OR_RETURN((*last)[action], CoverageCount(count, line));
  }
  return last.value_or(Coverage());
}

// The actions of a committed report: `ACTION COUNT` lines, one for an action,
// and `#` comments.
absl::StatusOr<Coverage> ReportOf(std::string_view text) {
  Coverage report;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (absl::StripAsciiWhitespace(line).empty() ||
        absl::StartsWith(line, "#")) {
      continue;
    }
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (words.size() != 2) {
      return InvalidArgumentErrorBuilder()
             << "not a line of a coverage report: " << line;
    }
    ASSIGN_OR_RETURN(int64_t count, CoverageCount(words[1], line));
    if (!report.emplace(words[0], count).second) {
      return InvalidArgumentErrorBuilder()
             << "a coverage report has two lines for " << words[0];
    }
  }
  return report;
}

// The actions `committed` has taken that `now` has not, each after a space.
std::string LostActions(const Coverage &committed, const Coverage &now) {
  std::string lost;
  for (const auto &[action, count] : committed) {
    if (count == 0) continue;
    auto it = now.find(action);
    if (it == now.end() || it->second == 0) absl::StrAppend(&lost, " ", action);
  }
  return lost;
}

// The distinct states of the run's end: the last line whose queue is empty.
// The generated count on it varies with the workers.
std::optional<int64_t> DistinctStates(
    const std::vector<std::string_view> &lines) {
  static constexpr LazyRE2 kFinal = {
      .pattern_ =
          "[0-9]+ states generated, ([0-9]+) distinct states found, "
          "0 states left on queue"};
  std::optional<int64_t> found;
  for (std::string_view line : lines) {
    int64_t distinct = 0;
    if (RE2::Consume(&line, *kFinal, &distinct)) found = distinct;
  }
  return found;
}

// Why the outcome is not the one `options` expects, or nothing if it is.
std::optional<std::string> WrongOutcome(const TlcTestOptions &options,
                                        int status, std::string_view output) {
  if (options.expect_deadlock) {
    if (status != kDeadlock) {
      return absl::StrCat(
          "expected TLC to report a deadlock (exit status 11), got ", status);
    }
    if (!absl::StrContains(output, kDeadlockText)) {
      return absl::StrCat(
          "TLC exited with status 11, but not a deadlock: no \"", kDeadlockText,
          "\" in its output");
    }
    return std::nullopt;
  }
  if (options.expect_violation.empty()) {
    if (status != 0 || !absl::StrContains(output, kNoErrorText)) {
      return "expected TLC to find no error";
    }
    return std::nullopt;
  }
  if (status != kSafetyViolation && status != kLivenessViolation) {
    return absl::StrCat(
        "expected TLC to report a violation (exit status 12 or 13), got ",
        status);
  }
  if (!absl::StrContains(output, options.expect_violation)) {
    return absl::StrCat("TLC reported a violation, but not the expected one: ",
                        options.expect_violation);
  }
  return std::nullopt;
}

// The outcome `options` expects, for the line that says it was found.
std::string Expected(const TlcTestOptions &options) {
  if (options.expect_deadlock) return "found the expected deadlock";
  if (options.expect_violation.empty()) return "no error found";
  return absl::StrCat("found the expected violation: ",
                      options.expect_violation);
}

// The first of `expected` that is no whole line of `lines`, if any.
std::optional<std::string> MissingLine(
    const std::vector<std::string> &expected,
    const std::vector<std::string_view> &lines) {
  absl::flat_hash_set<std::string_view> printed(lines.begin(), lines.end());
  for (const std::string &line : expected) {
    if (!printed.contains(line)) return line;
  }
  return std::nullopt;
}

// The check of `expect_distinct_states`: why it fails, or nothing.
std::optional<std::string> WrongDistinctStates(
    const TlcTestOptions &options, const std::vector<std::string_view> &lines) {
  if (!options.expect_distinct_states.has_value()) return std::nullopt;
  std::optional<int64_t> found = DistinctStates(lines);
  if (found == options.expect_distinct_states) return std::nullopt;
  return absl::StrCat("expected ", *options.expect_distinct_states,
                      " distinct states, TLC found ",
                      found.has_value() ? absl::StrCat(*found) : "none");
}

}  // namespace

absl::StatusOr<TlcTestOptions> ParseTlcTestOptions(std::string_view text) {
  TlcTestOptions options;
  absl::btree_set<std::string> seen;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    RETURN_IF_ERROR(SetOption(line, &options, &seen));
  }
  for (std::string_view key :
       {"java", "jar", "spec", "config", "xmx", "workers"}) {
    if (!seen.contains(key)) {
      return InvalidArgumentErrorBuilder() << "missing key: " << key;
    }
  }
  return options;
}

absl::StatusOr<absl::btree_map<std::string, std::string>> TlcInputs(
    const TlcTestOptions &options) {
  std::vector<std::string> paths = {options.spec, options.config};
  paths.insert(paths.end(), options.srcs.begin(), options.srcs.end());
  absl::btree_map<std::string, std::string> inputs;
  for (std::string &path : paths) {
    std::string name(Basename(path));
    if (!inputs.try_emplace(name, std::move(path)).second) {
      return InvalidArgumentErrorBuilder()
             << "two inputs share the basename " << name;
    }
  }
  return inputs;
}

std::vector<std::string> TlcArgv(const TlcTestOptions &options,
                                 std::string_view root, std::string_view work,
                                 std::string_view tmp, int cpus) {
  std::string workers = absl::StrCat(std::min(options.workers, cpus));
  // -XX:ParallelGCThreads: as many as the workers, the test's resource class.
  // -fp, -seed: TLC draws both at random when it is told neither. The first
  // picks the hash by which it knows a state again, so which states could be
  // taken for one another would differ from run to run; fixed, a run repeats.
  // -cleanup drops the state files of earlier runs, and -metadir keeps this
  // one's out of the inputs' directory.
  std::vector<std::string> argv = {
      Below(root, options.java),
      "-XX:+UseParallelGC",
      absl::StrCat("-XX:ParallelGCThreads=", workers),
      absl::StrCat("-Xmx", options.xmx),
      "-Xss4m",
      absl::StrCat("-Djava.io.tmpdir=", tmp),
      "-jar",
      Below(root, options.jar),
      "-workers",
      workers,
      "-fp",
      "0",
      "-seed",
      "0",
      "-cleanup",
      "-metadir",
      Below(work, "states"),
      "-config",
      std::string(Basename(options.config))};
  argv.insert(argv.end(), options.tlc_args.begin(), options.tlc_args.end());
  argv.emplace_back(absl::StripSuffix(Basename(options.spec), ".tla"));
  return argv;
}

absl::StatusOr<TlcVerdict> JudgeTlc(const TlcTestOptions &options, int status,
                                    std::string_view output,
                                    std::string_view coverage) {
  std::vector<std::string_view> lines = absl::StrSplit(output, '\n');
  TlcVerdict verdict = {.report = absl::StrCat(
                            "tlc_test: TLC exited with status ", status, "\n")};
  auto fail = [&verdict](std::string_view why) {
    absl::StrAppend(&verdict.report, "tlc_test: FAIL: ", why, "\n");
    return verdict;
  };
  if (!options.coverage.empty()) {
    ASSIGN_OR_RETURN(Coverage now, CoverageOf(lines));
    ASSIGN_OR_RETURN(Coverage committed, ReportOf(coverage));
    absl::StrAppend(&verdict.report,
                    "tlc_test: coverage (action, states generated):\n");
    for (const auto &[action, count] : now) {
      absl::StrAppend(&verdict.report, "  ", action, " ", count, "\n");
    }
    if (std::string lost = LostActions(committed, now); !lost.empty()) {
      return fail(
          absl::StrCat("actions the committed coverage report has "
                       "taken are taken by no step now:",
                       lost));
    }
  }
  if (std::optional<std::string> line =
          MissingLine(options.expect_output, lines);
      line.has_value()) {
    return fail(absl::StrCat("TLC did not print the expected line: ", *line));
  }
  if (std::optional<std::string> why = WrongDistinctStates(options, lines);
      why.has_value()) {
    return fail(*why);
  }
  if (std::optional<std::string> why = WrongOutcome(options, status, output);
      why.has_value()) {
    return fail(*why);
  }
  verdict.passed = true;
  absl::StrAppend(&verdict.report, "tlc_test: PASS: ", Expected(options), "\n");
  return verdict;
}

}  // namespace dcfs
