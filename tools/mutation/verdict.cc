// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/verdict.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"

namespace dcfs {
namespace {

struct Failure {
  std::string test;
  bool too_long = false;
};

// The first test that failed. A model that takes too long fails its action, so
// Bazel has no test result to print for it.
Failure FirstFailure(std::string_view output) {
  static const absl::NoDestructor<RE2> kAction(
      R"((?m)^ERROR: .*Checking the model of (//\S+) failed)");
  static const absl::NoDestructor<RE2> kResult(
      R"((?m)^(FAIL|TIMEOUT):\s+(//\S+))");
  Failure failure;
  if (absl::StrContains(output, "tlc_run: TLC did not end by itself within") &&
      RE2::PartialMatch(output, *kAction, &failure.test)) {
    failure.too_long = true;
    return failure;
  }
  std::string how;
  if (RE2::PartialMatch(output, *kResult, &how, &failure.test)) {
    failure.too_long = how == "TIMEOUT";
  }
  return failure;
}

// What Bazel printed of the test, or all of it if the test is not found.
std::string_view OutputOf(std::string_view test, std::string_view output) {
  std::string heading = absl::StrCat("Test output for ", test, ":");
  size_t at = test.empty() ? std::string_view::npos : output.find(heading);
  if (at == std::string_view::npos) return output;
  std::string_view rest = output.substr(at + heading.size());
  return rest.substr(0, rest.find("Test output for //"));
}

bool SaysTlcFailed(std::string_view line) {
  static const absl::NoDestructor<RE2> kFailure(
      "Fatal errors while parsing|Parsing or semantic analysis failed"
      "|Semantic errors:|Lexical errors");
  static const absl::NoDestructor<RE2> kViolation(
      "^Error: (Invariant .* is violated|Action property .* is violated"
      "|Temporal propert\\w+ (were|was) violated|Deadlock reached"
      "|The behavior up to this point|The following behavior constitutes"
      "|Model checking completed)");
  return RE2::PartialMatch(line, *kFailure) ||
         (absl::StartsWith(line, "Error:") &&
          !RE2::PartialMatch(line, *kViolation));
}

// The status with which TLC ended last, if tlc_test says one.
std::string LastTlcStatus(std::string_view output) {
  static const absl::NoDestructor<RE2> kEnded(
      R"(tlc_test: TLC exited with status (\d+))");
  std::string status;
  while (RE2::FindAndConsume(&output, *kEnded, &status)) {
  }
  return status;
}

}  // namespace

std::vector<std::string> FailedTests(std::string_view output) {
  static const absl::NoDestructor<RE2> kFailed(
      R"((?m)^(?:FAIL|TIMEOUT):\s+(//\S+))");
  std::vector<std::string> tests;
  std::string test;
  while (RE2::FindAndConsume(&output, *kFailed, &test)) tests.push_back(test);
  return tests;
}

Verdict JudgeCpp(const ProgramOutcome &outcome, std::string_view file) {
  if (outcome.exit_code == 0) return {.status = MutantStatus::kSurvived};
  if (outcome.exit_code == kBazelTestsFailed) {
    std::vector<std::string> failed = FailedTests(outcome.output);
    return {.status = MutantStatus::kKilled,
            .killer = failed.empty() ? "" : failed.front()};
  }
  if (outcome.exit_code == kBazelBuildFailed &&
      RE2::PartialMatch(outcome.output, absl::StrCat(RE2::QuoteMeta(file),
                                                     R"(:\d+:\d+: error)"))) {
    return {.status = MutantStatus::kInvalid};
  }
  return {.status = MutantStatus::kError};
}

Verdict JudgeTla(const ProgramOutcome &outcome) {
  if (outcome.exit_code == 0) return {.status = MutantStatus::kSurvived};
  Failure failure = FirstFailure(outcome.output);
  if (outcome.exit_code == kBazelBuildFailed && failure.too_long) {
    return {.status = MutantStatus::kKilled, .killer = std::move(failure.test)};
  }
  // TLC ends with status 255 then, as at a fault of the machine, so the action
  // fails and no test tells of it.
  if (outcome.exit_code == kBazelBuildFailed &&
      absl::StrContains(outcome.output,
                        "\nError: current state is not a legal state\n")) {
    return {.status = MutantStatus::kInvalid};
  }
  if (outcome.exit_code != kBazelTestsFailed) {
    return {.status = MutantStatus::kError};
  }
  if (!TlcFailure(outcome.output).empty()) {
    return {.status = MutantStatus::kInvalid};
  }
  return {.status = MutantStatus::kKilled, .killer = std::move(failure.test)};
}

std::string TlcFailure(std::string_view output) {
  // That of a check that found nothing, a deadlock, a violation of safety and
  // one of liveness: tlc2.output.EC.ExitStatus.
  constexpr std::array<std::string_view, 4> kChecked = {"0", "11", "12", "13"};
  std::string_view printed = OutputOf(FirstFailure(output).test, output);
  std::string status = LastTlcStatus(printed);
  if (absl::c_contains(kChecked, status)) return "";
  std::vector<std::string_view> lines = absl::StrSplit(printed, '\n');
  auto line = absl::c_find_if(lines, SaysTlcFailed);
  if (line != lines.end()) return std::string(*line);
  if (status.empty()) return "";
  return absl::StrCat("TLC exited with status ", status);
}

bool NeedsConfirming(MutantLanguage language, std::string_view output) {
  return language == MutantLanguage::kCpp || FirstFailure(output).too_long;
}

std::string TailOf(std::string_view output) {
  // chosen: the last lines of a build's errors.
  constexpr size_t kTailBytes = 1500;
  return std::string(
      output.substr(output.size() - std::min(output.size(), kTailBytes)));
}

}  // namespace dcfs
