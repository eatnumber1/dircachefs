// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdict on a SQLite test file (docs/plan/notes/
// sqlite-testfixture-design-2026-10-31.md, "What counts as a dcfs failure").
// Each test names its input and the expected output. The output lines parsed
// are the ones testfixture_test.cc RunsARealTestFileWithoutAnError
// reads (`N errors out of M tests`); `!Failures on these tests: a b ...` is
// printed with `output2 -nonewline` by finish_test (SQLite 3.53.4,
// test/tester.tcl:1304, names appended at :1305-1307; the summary is :1301).
#include "test/qemu/guest/sqlite_verdict.h"

#include <csignal>
#include <optional>
#include <string>

#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

using Exit = TestfixtureExit;

constexpr Exit kClean = {.kind = Exit::Kind::kExited, .code = 0};
constexpr Exit kFailedExit = {.kind = Exit::Kind::kExited, .code = 1};
// chosen: SIGSEGV, the crash a testfixture would die of.
constexpr Exit kCrash = {.kind = Exit::Kind::kSignaled, .code = SIGSEGV};
constexpr Exit kTimeout = {.kind = Exit::Kind::kTimedOut, .code = 0};

// chosen: sizes of a file's run in the parse tests; any distinct counts show
// that both numbers of the summary line are read, not defaulted.
constexpr int kManyTests = 120;
constexpr int kSomeTests = 50;
constexpr int kThreeErrors = 3;

TestfixtureResult Parse(const std::string &text, Exit exit = kClean) {
  return ParseTestfixtureOutput(text, exit);
}

// Output of a file that ran `tests` tests and failed `names`.
std::string Output(int errors, int tests, const std::string &names = "") {
  std::string out = "select1-1.1... Ok\n";
  out += absl::StrCat(errors) + " errors out of " + absl::StrCat(tests) +
         " tests\n";
  // tester.tcl:1304 prints the line with `-nonewline`, so no "\n" ends it.
  if (!names.empty()) out += "!Failures on these tests: " + names;
  return out;
}

const absl::NoDestructor<absl::flat_hash_set<std::string>> kNoKnown;

// ---- ParseTestfixtureOutput -------------------------------------------------

TEST(ParseTest, EmptyOutputHasNoSummary) {
  TestfixtureResult r = Parse("");
  EXPECT_FALSE(r.has_summary);
  EXPECT_EQ(r.tests_run, 0);
  EXPECT_EQ(r.errors, 0);
  EXPECT_THAT(r.failed_names, IsEmpty());
}

TEST(ParseTest, ZeroErrorsOutOfManyTestsHasCountsAndNoNames) {
  TestfixtureResult r = Parse(Output(0, kManyTests));
  EXPECT_TRUE(r.has_summary);
  EXPECT_EQ(r.tests_run, kManyTests);
  EXPECT_EQ(r.errors, 0);
  EXPECT_THAT(r.failed_names, IsEmpty());
}

TEST(ParseTest, FailuresLineGivesSortedUniqueNames) {
  TestfixtureResult r =
      Parse(Output(kThreeErrors, kSomeTests, "b-2.1 a-1.2 a-1.1 a-1.2"));
  EXPECT_TRUE(r.has_summary);
  EXPECT_EQ(r.errors, kThreeErrors);
  EXPECT_EQ(r.tests_run, kSomeTests);
  EXPECT_THAT(r.failed_names, ElementsAre("a-1.1", "a-1.2", "b-2.1"));
}

TEST(ParseTest, RealFailuresLineAfterOtherOutputWithoutTrailingNewline) {
  TestfixtureResult r = Parse(
      "select1-1.1... Ok\nselect1-1.2...\nExpected: [1]\n     Got: [2]\n"
      "2 errors out of 9 tests on host linux\n"
      "!Failures on these tests: select1-1.2 select1-1.5");
  EXPECT_TRUE(r.has_summary);
  EXPECT_EQ(r.errors, 2);
  EXPECT_EQ(r.tests_run, 9);
  EXPECT_THAT(r.failed_names, ElementsAre("select1-1.2", "select1-1.5"));
}

TEST(ParseTest, RealFailuresLineWithRepeatedNameAndDoubleSpaces) {
  TestfixtureResult r = Parse(
      "3 errors out of 9 tests\n"
      "!Failures on these tests:  b-2.1  a-1.1 b-2.1");
  EXPECT_THAT(r.failed_names, ElementsAre("a-1.1", "b-2.1"));
}

TEST(ParseTest, LineWithoutBangIsNotTheFailuresLine) {
  TestfixtureResult r =
      Parse("1 errors out of 9 tests\nFailures on these tests: a-1.1");
  EXPECT_THAT(r.failed_names, IsEmpty());
}

TEST(ParseTest, TruncatedSummaryLineIsNoSummary) {
  EXPECT_FALSE(Parse("0 errors out of\n").has_summary);
  EXPECT_FALSE(Parse("x errors out of 5 tests\n").has_summary);
}

TEST(ParseTest, FailuresLineWithoutSummaryIsNoSummary) {
  TestfixtureResult r = Parse("!Failures on these tests: a-1.1");
  EXPECT_FALSE(r.has_summary);
}

TEST(ParseTest, ExitIsKeptAsGiven) {
  EXPECT_EQ(Parse("", kCrash).exit, kCrash);
  EXPECT_EQ(Parse(Output(1, 2, "a-1.1"), kFailedExit).exit, kFailedExit);
}

// ---- Judge: no answer -------------------------------------------------------

TEST(JudgeTest, NativeMissingIsNoAnswer) {
  EXPECT_EQ(Judge(std::nullopt, Parse(Output(0, 5)), (*kNoKnown)),
            Verdict::kNoAnswer);
}

TEST(JudgeTest, BothMissingIsNoAnswerNotSame) {
  EXPECT_EQ(Judge(std::nullopt, std::nullopt, (*kNoKnown)), Verdict::kNoAnswer);
}

TEST(JudgeTest, DcfsMissingTheGuestNeverReachedTheFileIsNoAnswer) {
  EXPECT_EQ(Judge(Parse(Output(0, 5)), std::nullopt, (*kNoKnown)),
            Verdict::kNoAnswer);
}

TEST(JudgeTest, NativeEmptyOutputIsNoAnswerEvenWhenDcfsIsAlsoEmpty) {
  EXPECT_EQ(Judge(Parse(""), Parse(""), (*kNoKnown)), Verdict::kNoAnswer);
}

TEST(JudgeTest, NativeZeroTestsRunIsNoAnswerEvenWhenDcfsRunsZeroToo) {
  EXPECT_EQ(Judge(Parse(Output(0, 0)), Parse(Output(0, 0)), (*kNoKnown)),
            Verdict::kNoAnswer);
}

TEST(JudgeTest, NativeMissingSummaryLineIsNoAnswer) {
  EXPECT_EQ(
      Judge(Parse("select1-1.1... Ok\n"), Parse(Output(0, 5)), (*kNoKnown)),
      Verdict::kNoAnswer);
}

TEST(JudgeTest, NativeCrashBySignalIsNoAnswer) {
  EXPECT_EQ(
      Judge(Parse(Output(0, 5), kCrash), Parse(Output(0, 5)), (*kNoKnown)),
      Verdict::kNoAnswer);
}

TEST(JudgeTest, NativeTimeoutIsNoAnswerEvenWhenDcfsTimesOutToo) {
  EXPECT_EQ(Judge(Parse("", kTimeout), Parse("", kTimeout), (*kNoKnown)),
            Verdict::kNoAnswer);
}

// ---- Judge: dcfs failure ----------------------------------------------------

class JudgeDcfsExitTest
    : public testing::TestWithParam<bedrock::NamedInput<Exit>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(JudgeDcfsExitTest, AnotherExitThanNativesIsDcfsFailure) {
  EXPECT_EQ(Judge(Parse(Output(0, 5)), Parse(Output(0, 5), GetParam().input),
                  (*kNoKnown)),
            Verdict::kDcfsFailure);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, JudgeDcfsExitTest,
    testing::Values(
        bedrock::NamedInput<Exit>{"DcfsCrashWhereNativeCompletedIsDcfsFailure",
                                  kCrash},
        bedrock::NamedInput<Exit>{
            "DcfsNonZeroExitWhereNativeExitedZeroIsDcfsFailure", kFailedExit}),
    bedrock::CaseName());

TEST(JudgeTest, DcfsTimeoutWhereNativeCompletedIsDcfsFailure) {
  EXPECT_EQ(Judge(Parse(Output(0, 5)), Parse("", kTimeout), (*kNoKnown)),
            Verdict::kDcfsFailure);
}

TEST(JudgeTest, DcfsEmptyOutputWhereNativeCompletedIsDcfsFailure) {
  EXPECT_EQ(Judge(Parse(Output(0, 5)), Parse(""), (*kNoKnown)),
            Verdict::kDcfsFailure);
}

TEST(JudgeTest, ExtraFailedNameOnlyUnderDcfsIsDcfsFailure) {
  EXPECT_EQ(Judge(Parse(Output(0, 5)),
                  Parse(Output(1, 5, "a-1.2"), kFailedExit), (*kNoKnown)),
            Verdict::kDcfsFailure);
}

TEST(JudgeTest, ExtraFailedNameOnlyUnderDcfsStaysFailureWhenOthersAreKnown) {
  EXPECT_EQ(Judge(Parse(Output(1, 5, "a-1.1"), kFailedExit),
                  Parse(Output(2, 5, "a-1.1 a-1.2"), kFailedExit),
                  {"a-1.1", "a-1.2"}),
            Verdict::kDcfsFailure);
}

TEST(JudgeTest, BothFailAndDcfsFailsOneMoreNameIsDcfsFailure) {
  EXPECT_EQ(Judge(Parse(Output(1, 5, "a-1.1"), kFailedExit),
                  Parse(Output(2, 5, "a-1.1 a-1.2"), kFailedExit), (*kNoKnown)),
            Verdict::kDcfsFailure);
}

class JudgeTestCountTest
    : public testing::TestWithParam<bedrock::NamedInput<int>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(JudgeTestCountTest, AnotherCountThanNativesIsDcfsFailure) {
  EXPECT_EQ(Judge(Parse(Output(0, 5)), Parse(Output(0, GetParam().input)),
                  (*kNoKnown)),
            Verdict::kDcfsFailure);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, JudgeTestCountTest,
    testing::Values(
        bedrock::NamedInput<int>{"FewerTestsUnderDcfsIsDcfsFailure", 4},
        bedrock::NamedInput<int>{"MoreTestsUnderDcfsIsDcfsFailure", 6},
        bedrock::NamedInput<int>{"DcfsZeroTestsWhereNativeRanSomeIsDcfsFailure",
                                 0}),
    bedrock::CaseName());

// ---- Judge: same ------------------------------------------------------------

TEST(JudgeTest, ZeroErrorsOnBothSidesAndSameCountIsSame) {
  EXPECT_EQ(Judge(Parse(Output(0, 5)), Parse(Output(0, 5)), (*kNoKnown)),
            Verdict::kSame);
}

TEST(JudgeTest, SameFailureOnBothSidesAndListedIsSame) {
  EXPECT_EQ(Judge(Parse(Output(1, 5, "a-1.1"), kFailedExit),
                  Parse(Output(1, 5, "a-1.1"), kFailedExit), {"a-1.1"}),
            Verdict::kSame);
}

TEST(JudgeTest, SameFailureOnBothSidesAndUnlistedIsSameUnlisted) {
  EXPECT_EQ(Judge(Parse(Output(1, 5, "a-1.1"), kFailedExit),
                  Parse(Output(1, 5, "a-1.1"), kFailedExit), (*kNoKnown)),
            Verdict::kSameUnlisted);
}

TEST(JudgeTest, OneOfTwoSharedFailuresUnlistedIsSameUnlisted) {
  EXPECT_EQ(Judge(Parse(Output(2, 5, "a-1.1 a-1.2"), kFailedExit),
                  Parse(Output(2, 5, "a-1.2 a-1.1"), kFailedExit), {"a-1.1"}),
            Verdict::kSameUnlisted);
}

TEST(JudgeTest,
     NameFailedOnlyNativelyIsNotADcfsFailureAndIsSameUnlistedForTriage) {
  // dcfs passes what native failed: dcfs is not at fault, but native's
  // failure is not a listed backing failure, so the caller triages it.
  EXPECT_EQ(Judge(Parse(Output(1, 5, "a-1.1"), kFailedExit),
                  Parse(Output(0, 5)), (*kNoKnown)),
            Verdict::kSameUnlisted);
}

TEST(JudgeTest, NameFailedOnlyNativelyAndListedIsSame) {
  EXPECT_EQ(Judge(Parse(Output(1, 5, "a-1.1"), kFailedExit),
                  Parse(Output(0, 5)), {"a-1.1"}),
            Verdict::kSame);
}

TEST(JudgeTest, KnownListNamesNobodyFailedChangeNothing) {
  EXPECT_EQ(Judge(Parse(Output(0, 5)), Parse(Output(0, 5)), {"z-9.9"}),
            Verdict::kSame);
}

}  // namespace
}  // namespace dcfs
