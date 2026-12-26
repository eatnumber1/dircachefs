// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Pure parsers, request precedence without file I/O, baseline matching and
// serverhelper arguments (pynfs_tests.h). File readers run in
// pynfs_file_test.cc.
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/pynfs/pynfs_tests.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsNull;
using ::testing::NotNull;
using ::testing::Optional;

TEST(ParsePynfsTestList, SkipsBlankAndCommentLinesAndTrimsWhitespace) {
  EXPECT_THAT(ParsePynfsTestList("\n\t# why\nLOCK1\n  LOCK2 \r\n# tail\n"),
              IsOkAndHolds(ElementsAre("LOCK1", "LOCK2")));
}

TEST(ParsePynfsTestList, RejectsAListWithNoCodes) {
  EXPECT_THAT(ParsePynfsTestList("\n# only a why line\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("names no test codes")));
}

TEST(ParsePynfsSuite, ReadsBackEachSuitesId) {
  for (PynfsSuite suite : {PynfsSuite::k40, PynfsSuite::k41}) {
    EXPECT_THAT(ParsePynfsSuite(PynfsSuiteId(suite)), IsOkAndHolds(suite));
  }
  EXPECT_EQ(PynfsSuiteId(PynfsSuite::k40), "40");
  EXPECT_EQ(PynfsSuiteId(PynfsSuite::k41), "41");
}

TEST(ParsePynfsClass, ReadsBackTestmodsFiveWords) {
  EXPECT_THAT(ParsePynfsClass("PASS"), IsOkAndHolds(PynfsClass::kPass));
  EXPECT_THAT(ParsePynfsClass("WARNING"), IsOkAndHolds(PynfsClass::kWarning));
  EXPECT_THAT(ParsePynfsClass("OMIT"), IsOkAndHolds(PynfsClass::kOmit));
  EXPECT_THAT(ParsePynfsClass("FAILURE"), IsOkAndHolds(PynfsClass::kFailure));
  EXPECT_THAT(ParsePynfsClass("UNSUPPORTED"),
              IsOkAndHolds(PynfsClass::kUnsupported));
  for (PynfsClass outcome :
       {PynfsClass::kPass, PynfsClass::kWarning, PynfsClass::kOmit,
        PynfsClass::kFailure, PynfsClass::kUnsupported}) {
    EXPECT_THAT(ParsePynfsClass(PynfsClassName(outcome)),
                IsOkAndHolds(outcome));
  }
}

TEST(ParsePynfsResults, ReadsTheReadersFourFields) {
  EXPECT_THAT(
      ParsePynfsResults("LOCK1\tPASS\t12\t\nLOCK2\tFAILURE\t3\tgot\tDELAY\n"),
      IsOkAndHolds(ElementsAre(
          AllOf(Field(&PynfsResult::code, "LOCK1"),
                Field(&PynfsResult::outcome,
                      AllOf(Field(&PynfsOutcome::outcome, PynfsClass::kPass),
                            Field(&PynfsOutcome::time, absl::Milliseconds(12)),
                            Field(&PynfsOutcome::msg, "")))),
          AllOf(Field(&PynfsResult::code, "LOCK2"),
                Field(&PynfsResult::outcome,
                      AllOf(Field(&PynfsOutcome::outcome, PynfsClass::kFailure),
                            Field(&PynfsOutcome::time, absl::Milliseconds(3)),
                            Field(&PynfsOutcome::msg, "got\tDELAY")))))));
}

// The reader always prints four fields, a whole number of milliseconds and
// one of testmod's outcome words: anything else is a reader or pynfs change
// the runner must not read as a result.
TEST(ParsePynfsResults, RejectsALineWithoutItsFourFields) {
  EXPECT_THAT(ParsePynfsResults("LOCK1\tPASS\t12\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("LOCK1\tPASS\t12")));
}

TEST(ParsePynfsResults, RejectsATimeThatIsNotANumber) {
  EXPECT_THAT(ParsePynfsResults("LOCK1\tPASS\tsoon\t\n"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("soon")));
}

TEST(ParsePynfsResults, RejectsAnUnknownOutcomeClass) {
  EXPECT_THAT(
      ParsePynfsResults("LOCK1\tPASSED\t12\t\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("PASSED")));
  // testmod's word for a test the run never considered: a complete run
  // leaves none.
  EXPECT_THAT(
      ParsePynfsResults("LOCK1\tNOT RUN\t0\t\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("NOT RUN")));
}

// A baseline line in the format the checked-in file uses: the message the
// runner must find in both outcomes, a bar, then the why.
constexpr std::string_view kLock18 =
    "LOCK18 40 FAILURE FAILURE can only concatenate str (not \"bytes\") to "
    "str | pynfs str+bytes TypeError, tests nothing\n";
constexpr std::string_view kTypeError =
    "TypeError: can only concatenate str (not \"bytes\") to str";

PynfsOutcome Result(PynfsClass outcome, std::string_view msg = "") {
  return PynfsOutcome{outcome, absl::ZeroDuration(), std::string(msg)};
}

TEST(ParsePynfsBaseline, SkipsCommentLinesAndReadsTheFiveFields) {
  EXPECT_THAT(ParsePynfsBaseline(absl::StrCat("# why\n", kLock18, "# tail\n")),
              IsOkAndHolds(ElementsAre(
                  AllOf(Field(&PynfsBaselineEntry::code, "LOCK18"),
                        Field(&PynfsBaselineEntry::suite, PynfsSuite::k40),
                        Field(&PynfsBaselineEntry::plain, PynfsClass::kFailure),
                        Field(&PynfsBaselineEntry::dcfs, PynfsClass::kFailure),
                        Field(&PynfsBaselineEntry::why,
                              "pynfs str+bytes TypeError, tests nothing")))));
}

TEST(ParsePynfsBaseline, RejectsALineWithoutAWhy) {
  EXPECT_THAT(ParsePynfsBaseline("LOCK18 40 FAILURE FAILURE\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("LOCK18 40 FAILURE FAILURE")));
}

TEST(FindPynfsBaseline, MatchesTheSuiteTheCodeAndBothClasses) {
  ASSERT_OK_AND_ASSIGN(std::vector<PynfsBaselineEntry> entries,
                       ParsePynfsBaseline(kLock18));
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK18",
                                Result(PynfsClass::kFailure, kTypeError),
                                Result(PynfsClass::kFailure, kTypeError)),
              NotNull());
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k41, "LOCK18",
                                Result(PynfsClass::kFailure, kTypeError),
                                Result(PynfsClass::kFailure, kTypeError)),
              IsNull());
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK19",
                                Result(PynfsClass::kFailure, kTypeError),
                                Result(PynfsClass::kFailure, kTypeError)),
              IsNull());
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK18",
                                Result(PynfsClass::kPass),
                                Result(PynfsClass::kFailure, kTypeError)),
              IsNull());
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK18",
                                Result(PynfsClass::kFailure, kTypeError),
                                Result(PynfsClass::kPass)),
              IsNull());
}

TEST(FindPynfsBaseline, ReadsAFailuresMessageWithItsWhitespaceCollapsed) {
  // baseline.txt promises the message is matched with runs of spaces, tabs
  // and carriage returns read as one space, as the entry's own words are
  // split.
  ASSERT_OK_AND_ASSIGN(std::vector<PynfsBaselineEntry> entries,
                       ParsePynfsBaseline(kLock18));
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK18",
                                Result(PynfsClass::kFailure,
                                       "can only  concatenate str (not "
                                       "\"bytes\")\t to   str"),
                                Result(PynfsClass::kFailure, kTypeError)),
              NotNull());
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK18",
                                Result(PynfsClass::kFailure, kTypeError),
                                Result(PynfsClass::kFailure,
                                       "TypeError:  can only concatenate "
                                       "str (not \"bytes\") to str \r")),
              NotNull());
}

TEST(FindPynfsBaseline, RejectsAFailureWhoseMessageDiffersOnTheDcfsExport) {
  // A partial fix of pynfs, or another failure with the same class on both
  // exports, must not stay accepted under the old reason.
  ASSERT_OK_AND_ASSIGN(std::vector<PynfsBaselineEntry> entries,
                       ParsePynfsBaseline(kLock18));
  EXPECT_THAT(
      FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK18",
                        Result(PynfsClass::kFailure, kTypeError),
                        Result(PynfsClass::kFailure, "Locking is not fair")),
      IsNull());
}

TEST(FindPynfsBaseline, RejectsAFailureWhoseMessageDiffersOnThePlainExport) {
  ASSERT_OK_AND_ASSIGN(std::vector<PynfsBaselineEntry> entries,
                       ParsePynfsBaseline(kLock18));
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK18",
                                Result(PynfsClass::kFailure, "NFS4ERR_DELAY"),
                                Result(PynfsClass::kFailure, kTypeError)),
              IsNull());
}

TEST(FindPynfsBaseline, RejectsAFailureWithNoMessage) {
  ASSERT_OK_AND_ASSIGN(std::vector<PynfsBaselineEntry> entries,
                       ParsePynfsBaseline(kLock18));
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK18",
                                Result(PynfsClass::kFailure),
                                Result(PynfsClass::kFailure)),
              IsNull());
}

TEST(FindPynfsBaseline, ADivergenceNeedsItsMessageOnlyOnTheFailingSide) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<PynfsBaselineEntry> entries,
      ParsePynfsBaseline(
          "LOCK1 40 PASS FAILURE NFS4ERR_DELAY | an accepted divergence\n"));
  EXPECT_THAT(FindPynfsBaseline(
                  entries, PynfsSuite::k40, "LOCK1", Result(PynfsClass::kPass),
                  Result(PynfsClass::kFailure, "got NFS4ERR_DELAY")),
              NotNull());
  EXPECT_THAT(FindPynfsBaseline(
                  entries, PynfsSuite::k40, "LOCK1", Result(PynfsClass::kPass),
                  Result(PynfsClass::kFailure, "got NFS4ERR_PERM")),
              IsNull());
}

TEST(ParsePynfsBaseline, SplitsTheMessageFromTheWhyAtTheFirstBar) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<PynfsBaselineEntry> entries,
      ParsePynfsBaseline("LOCK1 40 FAILURE FAILURE one two | why | more\n"));
  EXPECT_THAT(entries,
              ElementsAre(Field(&PynfsBaselineEntry::why, "why | more")));
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK1",
                                Result(PynfsClass::kFailure, "xone twoy"),
                                Result(PynfsClass::kFailure, "one two")),
              NotNull());
  EXPECT_THAT(FindPynfsBaseline(entries, PynfsSuite::k40, "LOCK1",
                                Result(PynfsClass::kFailure, "one"),
                                Result(PynfsClass::kFailure, "one two")),
              IsNull());
}

TEST(ParsePynfsBaseline, TakesTheUncoveredMarkerOutOfTheWhy) {
  EXPECT_THAT(
      ParsePynfsBaseline(
          "LOCK1 40 FAILURE FAILURE a message | UNCOVERED F1316: tests "
          "nothing\n"
          "LOCK2 40 FAILURE FAILURE a message | tests something\n"),
      IsOkAndHolds(ElementsAre(
          AllOf(
              Field(&PynfsBaselineEntry::uncovered_row, Optional(Eq("F1316"))),
              Field(&PynfsBaselineEntry::why, "tests nothing")),
          Field(&PynfsBaselineEntry::uncovered_row, Eq(std::nullopt)))));
}

TEST(ParsePynfsBaseline, RejectsAnUncoveredMarkerWithoutARow) {
  EXPECT_THAT(
      ParsePynfsBaseline(
          "LOCK1 40 FAILURE FAILURE a message | UNCOVERED nothing\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("UNCOVERED")));
}

TEST(ParsePynfsBaseline, RejectsAnEntryWithoutTheBar) {
  EXPECT_THAT(
      ParsePynfsBaseline("LOCK1 40 FAILURE FAILURE a message and a why\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("LOCK1 40 FAILURE")));
}

TEST(ParsePynfsBaseline, RejectsAnEntryWithNoMessage) {
  EXPECT_THAT(ParsePynfsBaseline("LOCK1 40 FAILURE FAILURE | a why\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("LOCK1 40 FAILURE")));
}

TEST(ParsePynfsBaseline, RejectsAnUnknownSuite) {
  // A typo would make an entry that never matches any code.
  EXPECT_THAT(
      ParsePynfsBaseline("LOCK1 42 FAILURE FAILURE a message | a why\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("42")));
}

TEST(ParsePynfsBaseline, RejectsAnUnknownOutcomeClass) {
  EXPECT_THAT(
      ParsePynfsBaseline("LOCK1 40 FAILED FAILURE a message | a why\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("FAILED")));
  EXPECT_THAT(ParsePynfsBaseline("LOCK1 40 FAILURE FAIL a message | a why\n"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("FAIL ")));
}

TEST(ParsePynfsBaseline, RejectsAnEntryWithNoWhy) {
  EXPECT_THAT(ParsePynfsBaseline("LOCK1 40 FAILURE FAILURE a message |\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("LOCK1 40 FAILURE")));
}

TEST(PynfsRequestOverride, TheExplicitRequestWins) {
  EXPECT_THAT(PynfsRequestOverride({"LOCK1"}, {"LOCK2"}),
              Optional(ElementsAre("LOCK1")));
}

TEST(PynfsRequestOverride, TheCmdlineIsTheNext) {
  EXPECT_THAT(PynfsRequestOverride({}, {"LOCK2"}),
              Optional(ElementsAre("LOCK2")));
}

TEST(PynfsRequestOverride, NeitherLeavesTheList) {
  EXPECT_EQ(PynfsRequestOverride({}, {}), std::nullopt);
}

TEST(IsPynfsServerHelperReboot, RecognisesPynfsAskingForAReboot) {
  EXPECT_TRUE(IsPynfsServerHelperReboot(
      {std::string(kPynfsServerHelperArg), "reboot"}));
}

TEST(IsPynfsServerHelperReboot, LeavesTheRebootTestFlagToTheTests) {
  // Taking this for the helper call would bounce the server, run no test and
  // exit 0.
  EXPECT_FALSE(IsPynfsServerHelperReboot({"reboot"}));
}

TEST(IsPynfsServerHelperWaitGraceEnd, RecognisesPynfsAskingForTheWait) {
  EXPECT_TRUE(IsPynfsServerHelperWaitGraceEnd(
      {std::string(kPynfsServerHelperArg), "wait-grace-end"}));
}

TEST(IsPynfsServerHelperWaitGraceEnd, IsNotTheReboot) {
  EXPECT_FALSE(IsPynfsServerHelperWaitGraceEnd(
      {std::string(kPynfsServerHelperArg), "reboot"}));
  EXPECT_FALSE(IsPynfsServerHelperReboot(
      {std::string(kPynfsServerHelperArg), "wait-grace-end"}));
}

TEST(IsPynfsServerHelperWaitGraceEnd, LeavesAWordOfTheTestsAlone) {
  EXPECT_FALSE(IsPynfsServerHelperWaitGraceEnd({"wait-grace-end"}));
}

}  // namespace
}  // namespace dcfs
