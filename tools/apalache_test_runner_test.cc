// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdict on a run of Apalache. The lines are Apalache 0.63.0's.
#include "tools/apalache_test_runner.h"

#include <string>
#include <string_view>

#include "gtest/gtest.h"

namespace dcfs {
namespace {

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

}  // namespace
}  // namespace dcfs
