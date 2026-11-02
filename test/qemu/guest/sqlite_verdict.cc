// SPDX-License-Identifier: MIT
#include "test/qemu/guest/sqlite_verdict.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

// The lines the testfixture prints at the end of a run. Their shape is the one
// third_party/sqlite_src/testfixture_test.py parses with
// r"^(\d+) errors out of (\d+) tests"; `Failures on these tests: ` is
// finish_test's other line in the pinned tree's test/tester.tcl (design note,
// "What counts as a dcfs failure"). The tree under the Bazel external
// directory was not readable from the lane's shell, so the second prefix is
// the note's, not read from the source.
constexpr std::string_view kFailuresPrefix = "Failures on these tests: ";

constexpr std::string_view kSummaryMiddle = " errors out of ";
constexpr std::string_view kSummaryEnd = "tests";

// Reads `N errors out of M tests` (what follows "tests" is ignored, as the
// Python regex ignores it). Returns false for any other line.
bool ParseSummary(std::string_view line, int64_t &errors, int64_t &tests) {
  size_t middle = line.find(kSummaryMiddle);
  if (middle == std::string_view::npos) return false;
  std::string_view after = line.substr(middle + kSummaryMiddle.size());
  size_t space = after.find(' ');
  if (space == std::string_view::npos) return false;
  return absl::SimpleAtoi(line.substr(0, middle), &errors) &&
         absl::SimpleAtoi(after.substr(0, space), &tests) && errors >= 0 &&
         tests >= 0 && absl::StartsWith(after.substr(space + 1), kSummaryEnd);
}

}  // namespace

TestfixtureResult ParseTestfixtureOutput(std::string_view stdout_text,
                                         TestfixtureExit exit) {
  TestfixtureResult result = {.exit = exit};
  for (std::string_view line : absl::StrSplit(stdout_text, '\n')) {
    line = absl::StripTrailingAsciiWhitespace(line);
    if (ParseSummary(line, result.errors, result.tests_run)) {
      result.has_summary = true;
    } else if (absl::ConsumePrefix(&line, kFailuresPrefix)) {
      for (std::string_view name :
           absl::StrSplit(line, ' ', absl::SkipEmpty())) {
        result.failed_names.emplace_back(name);
      }
    }
  }
  if (!result.has_summary) {
    // Names without the summary are not an answer (a cut-off run); keep the
    // result honest about it.
    result.errors = 0;
    result.tests_run = 0;
    result.failed_names.clear();
  }
  absl::c_sort(result.failed_names);
  std::ranges::subrange duplicates = std::ranges::unique(result.failed_names);
  result.failed_names.erase(duplicates.begin(), duplicates.end());
  return result;
}

namespace {

bool Completed(const TestfixtureResult &r) {
  return r.exit.kind == TestfixtureExit::Kind::kExited && r.has_summary &&
         r.tests_run > 0;
}

bool ExitedZero(const TestfixtureResult &r) {
  return r.exit.kind == TestfixtureExit::Kind::kExited && r.exit.code == 0;
}

}  // namespace

Verdict Judge(const std::optional<TestfixtureResult> &native,
              const std::optional<TestfixtureResult> &dcfs,
              const absl::flat_hash_set<std::string> &known_backing_failures) {
  if (!native.has_value() || !dcfs.has_value() || !Completed(*native)) {
    return Verdict::kNoAnswer;
  }
  // Native completed, so dcfs's run is judged against it: anything short of
  // the same completed run is dcfs's.
  if (!Completed(*dcfs) || dcfs->tests_run != native->tests_run ||
      (ExitedZero(*native) && !ExitedZero(*dcfs))) {
    return Verdict::kDcfsFailure;
  }
  if (!absl::c_includes(native->failed_names, dcfs->failed_names)) {
    return Verdict::kDcfsFailure;
  }
  for (const std::string &name : native->failed_names) {
    if (!known_backing_failures.contains(name)) return Verdict::kSameUnlisted;
  }
  return Verdict::kSame;
}

}  // namespace dcfs
