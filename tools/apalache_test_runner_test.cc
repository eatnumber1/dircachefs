// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdict on a run of Apalache, and the program that gives it
// (tools/apalache_test_main.cc). The lines are Apalache 0.63.0's.
#include "tools/apalache_test_runner.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::EndsWith;
using ::testing::HasSubstr;

constexpr std::string_view kNoError =
    "The outcome is: NoError                               I@04:36:32.461\n"
    "Checker reports no error up to computation length 1   I@04:36:32.461\n";
constexpr std::string_view kViolation =
    "State 1: state invariant 6 holds.                     I@04:38:08.935\n"
    "State 1: state invariant 7 violated.                  I@04:38:09.075\n"
    "The outcome is: Error                                 I@04:38:09.080\n";
constexpr std::string_view kDeadlock =
    "Found a deadlock. No SMT model.                       E@04:38:12.751\n"
    "The outcome is: Deadlock                              I@04:38:12.755\n";

std::string NoError(int status, std::string_view output, int length = 1) {
  return WrongApalacheOutcome({.status = status, .output = output}, length,
                              ApalacheOutcome::kNoError);
}
std::string Violation(int status, std::string_view output, int length = 1) {
  return WrongApalacheOutcome({.status = status, .output = output}, length,
                              ApalacheOutcome::kViolation);
}

TEST(WrongApalacheOutcomeTest, IsEmptyForTheExpectedOutcome) {
  EXPECT_EQ(NoError(0, kNoError), "");
  EXPECT_EQ(Violation(12, kViolation), "");
}

TEST(WrongApalacheOutcomeTest, ARunThatShowsNoErrorNeedsStatusAndText) {
  EXPECT_EQ(NoError(12, kViolation), "expected no error, got exit status 12");
  EXPECT_EQ(NoError(12, kNoError), "expected no error, got exit status 12");
  EXPECT_EQ(NoError(0, ""), "expected no error, got exit status 0");
}

// Constants or a first state that nothing satisfies would prove anything.
TEST(WrongApalacheOutcomeTest, ADeadlockIsNeitherOutcome) {
  EXPECT_EQ(NoError(12, kDeadlock), "expected no error, got exit status 12");
  EXPECT_EQ(Violation(12, kDeadlock),
            "expected a violation, got exit status 12");
}

TEST(WrongApalacheOutcomeTest, TheStepsCheckedAreThoseAskedFor) {
  EXPECT_EQ(NoError(0, kNoError, 2), "Apalache did not check 2 steps");
  EXPECT_EQ(NoError(0, kNoError, 10), "Apalache did not check 10 steps");
}

TEST(WrongApalacheOutcomeTest, AViolationNeedsStatusTextAndState) {
  EXPECT_EQ(Violation(0, kNoError), "expected a violation, got exit status 0");
  EXPECT_EQ(Violation(0, kViolation),
            "expected a violation, got exit status 0");
  EXPECT_EQ(Violation(12, kViolation, 0), "the violation is not in state 0");
}

// ---- The program ------------------------------------------------------------

// Runs the program on a record of an Apalache that printed kNoError.
absl::StatusOr<ScriptOutcome> RunProgram(
    std::string_view expect, std::string_view length = "1",
    std::string_view last_line = "\ntlc_run: exit status 0\n") {
  ASSIGN_OR_RETURN(std::string directory, ScriptNewDirectory("run"));
  std::string output = absl::StrCat(directory, "/output");
  RETURN_IF_ERROR(ScriptWriteFile(output, absl::StrCat(kNoError, last_line)));
  std::vector<std::pair<std::string, std::string>> environment = {
      {"APALACHE_EXPECT", std::string(expect)},
      {"APALACHE_LENGTH", std::string(length)},
      {"APALACHE_OUTPUT", output}};
  return RunScript(ScriptPathFromEnv("APALACHE_TEST_TOOL"), {},
                   {.environment = environment});
}

TEST(ApalacheTestProgramTest, PrintsWhatApalachePrintedAndThenTheVerdict) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunProgram("no_error"));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  EXPECT_EQ(run.output, absl::StrCat(kNoError, "\napalache_test: PASS\n"));
}

TEST(ApalacheTestProgramTest, FailsWithTheReason) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunProgram("violation"));
  EXPECT_EQ(run.exit_code, 1) << run.output;
  EXPECT_THAT(run.output, EndsWith("apalache_test: FAIL: expected a violation, "
                                   "got exit status 0\n"));
}

TEST(ApalacheTestProgramTest, SaysWhyItHasNoRunToJudge) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome no_outcome, RunProgram("maybe"));
  EXPECT_EQ(no_outcome.exit_code, 2);
  EXPECT_THAT(no_outcome.output,
              HasSubstr("APALACHE_EXPECT is no outcome: maybe"));

  ASSERT_OK_AND_ASSIGN(ScriptOutcome no_number, RunProgram("no_error", "x"));
  EXPECT_EQ(no_number.exit_code, 2);
  EXPECT_THAT(no_number.output, HasSubstr("APALACHE_LENGTH is no number"));

  ASSERT_OK_AND_ASSIGN(ScriptOutcome cut, RunProgram("no_error", "1", ""));
  EXPECT_EQ(cut.exit_code, 2);
  EXPECT_THAT(cut.output, HasSubstr("cut short"));

  std::vector<std::pair<std::string, std::string>> no_file = {
      {"APALACHE_EXPECT", "no_error"},
      {"APALACHE_LENGTH", "1"},
      {"APALACHE_OUTPUT", "no/such/file"}};
  ASSERT_OK_AND_ASSIGN(ScriptOutcome no_record,
                       RunScript(ScriptPathFromEnv("APALACHE_TEST_TOOL"), {},
                                 {.environment = no_file}));
  EXPECT_EQ(no_record.exit_code, 2);
  EXPECT_THAT(no_record.output, HasSubstr("no/such/file"));
}

}  // namespace
}  // namespace dcfs
