// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/xfstests_lists.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kGroups =
    "# a comment\n\n"
    "003 auto quick\n001 auto\n002 quick\ngeneric/004 auto\n";

TEST(XfstestsEntriesTest, AnEntryIsAnIdAndItsReason) {
  EXPECT_THAT(
      XfstestsEntries("# why\n\ngeneric/476 heavy   and slow\ngeneric/007\n"),
      ElementsAre(AllOf(Field(&XfstestsEntry::id, "generic/476"),
                        Field(&XfstestsEntry::reason, "heavy and slow")),
                  AllOf(Field(&XfstestsEntry::id, "generic/007"),
                        Field(&XfstestsEntry::reason, ""))));
}

TEST(XfstestsInGroupTest, HasTheGroupsTestsButTheExcludedOnes) {
  EXPECT_THAT(XfstestsInGroup(kGroups, "auto", {}),
              ElementsAre("generic/001", "generic/003", "generic/004"));
  EXPECT_THAT(
      XfstestsInGroup(kGroups, "auto", XfstestsEntries("generic/003 why\n")),
      ElementsAre("generic/001", "generic/004"));
  // The test's name is not a group.
  EXPECT_THAT(XfstestsInGroup(kGroups, "001", {}), IsEmpty());
}

// The shards that Java's String.hashCode gives, which test/qemu/xfstests.bzl
// computes too: of 23, generic/130 is in the first and generic/001 in the
// sixth.
TEST(XfstestsShardTest, IsAHashOfTheName) {
  std::vector<std::string> ids = {"generic/800", "generic/001", "generic/130",
                                  "generic/364"};
  EXPECT_THAT(XfstestsShard(ids, 1, 23),
              IsOkAndHolds(ElementsAre("generic/130")));
  EXPECT_THAT(XfstestsShard(ids, 6, 23),
              IsOkAndHolds(ElementsAre("generic/001")));
  EXPECT_THAT(XfstestsShard(ids, 11, 23),
              IsOkAndHolds(ElementsAre("generic/800")));
  EXPECT_THAT(XfstestsShard(ids, 19, 23),
              IsOkAndHolds(ElementsAre("generic/364")));
  EXPECT_THAT(XfstestsShard(ids, 2, 23), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(XfstestsShard(ids, 1, 1), IsOkAndHolds(ids));
}

TEST(XfstestsShardTest, RefusesAShardThatIsNotThereAndANameThatIsNone) {
  std::vector<std::string> ids = {"generic/001", "generic/12\xc3\xa9"};
  EXPECT_THAT(XfstestsShard(ids, 1, 1),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not the name of a test")));
  ids.pop_back();
  EXPECT_THAT(XfstestsShard(ids, 0, 2),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(XfstestsShard(ids, 3, 2),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The problems of the lists, given as their texts, where all tests of `auto`
// run that are not excluded.
std::vector<std::string> Problems(std::string_view failures,
                                  std::string_view not_run,
                                  std::string_view excluded) {
  XfstestsLists lists = {.expected_failures = XfstestsEntries(failures),
                         .not_run = XfstestsEntries(not_run),
                         .excluded = XfstestsEntries(excluded)};
  return XfstestsListProblems(kGroups, lists,
                              XfstestsInGroup(kGroups, "auto", lists.excluded));
}

TEST(XfstestsListProblemsTest, GoodListsHaveNone) {
  EXPECT_THAT(Problems("generic/001 a\n", "generic/003 qemu: b || uml: c\n",
                       "generic/004 d\n"),
              IsEmpty());
  // Without a prefix the separator is part of the one reason.
  EXPECT_THAT(Problems("", "generic/003 b || c\n", ""), IsEmpty());
}

TEST(XfstestsListProblemsTest, EachBadEntryIsNamed) {
  EXPECT_THAT(Problems("generic/001\n", "", ""),
              ElementsAre("no reason: generic/001 (expected failures)"));
  EXPECT_THAT(Problems("", "generic/001 a\ngeneric/001 b\n", ""),
              ElementsAre("listed twice: generic/001 (not run)"));
  EXPECT_THAT(
      Problems("", "", "generic/777 a\n"),
      ElementsAre("not a test in the group list: generic/777 (excluded)"));
  EXPECT_THAT(Problems("generic/002 a\n", "", ""),
              ElementsAre("expected to fail but in no shard: generic/002"));
  EXPECT_THAT(Problems("", "generic/002 a\n", ""),
              ElementsAre("not run but in no shard: generic/002"));
  EXPECT_THAT(Problems("generic/001 a\n", "", "generic/001 b\n"),
              ElementsAre("both expected to fail and excluded: generic/001"));
  EXPECT_THAT(Problems("", "generic/001 a\n", "generic/001 b\n"),
              ElementsAre("both not run and excluded: generic/001"));
  EXPECT_THAT(Problems("generic/001 a\n", "generic/001 b\n", ""),
              ElementsAre("both expected to fail and not run: generic/001"));
  EXPECT_THAT(
      Problems("", "generic/001 qemu: a || b\n", ""),
      ElementsAre("a guest's reason beside one of no guest: generic/001"));
}

TEST(XfstestsReasonTest, IsTheFirstLineWithoutItsNumbersAndCut) {
  EXPECT_EQ(XfstestsReason("needs at least 5GB\t free on /mnt \nsecond line"),
            "needs at least NGB free on /mnt");
  EXPECT_EQ(XfstestsReason(std::string(150, 'x')), std::string(100, 'x'));
}

XfstestsResult Pass(std::string id) {
  return {.id = std::move(id), .outcome = XfstestsOutcome::kPass};
}
XfstestsResult Fail(std::string id) {
  return {.id = std::move(id),
          .outcome = XfstestsOutcome::kFail,
          .detail = "evidence"};
}
XfstestsResult NotRun(std::string id, std::string reason) {
  return {.id = std::move(id),
          .outcome = XfstestsOutcome::kNotRun,
          .detail = std::move(reason)};
}

// The differences of `results` from lists in which generic/001 fails and
// generic/002 does not run, and from the tests' ids 001 to 003.
std::vector<std::string> Unexpected(const std::vector<XfstestsResult> &results,
                                    std::string_view reason = "no fiemap",
                                    std::string_view guest = "qemu") {
  XfstestsLists lists = {
      .expected_failures = XfstestsEntries("generic/001 a\ngeneric/090 b\n"),
      .not_run = {{.id = "generic/002", .reason = std::string(reason)}}};
  std::vector<std::string> ids = {"generic/001", "generic/002", "generic/003"};
  return XfstestsUnexpected(lists, ids, results, guest);
}

TEST(XfstestsUnexpectedTest, TheListedOutcomesAreNone) {
  EXPECT_THAT(
      Unexpected({Fail("generic/001"), NotRun("generic/002", "no fiemap"),
                  Pass("generic/003")}),
      IsEmpty());
}

// However few tests ran: the lists say which do not, in both directions.
TEST(XfstestsUnexpectedTest, ARunOfTestsThatAreAllListedAsNotRunIsAGoodOne) {
  std::vector<std::string> ids = {"generic/002"};
  std::vector<XfstestsResult> results = {NotRun("generic/002", "no fiemap")};
  EXPECT_THAT(XfstestsUnexpected(
                  {.not_run = {{.id = "generic/002", .reason = "no fiemap"}}},
                  ids, results, "qemu"),
              IsEmpty());
}

TEST(XfstestsUnexpectedTest, EveryOtherOutcomeIsNamed) {
  EXPECT_THAT(Unexpected({Pass("generic/001"), Pass("generic/002"),
                          Fail("generic/003")}),
              ElementsAre("listed as failing but passed: generic/001",
                          "listed as not run but ran: generic/002",
                          "unexpected failure: generic/003\nevidence"));
  EXPECT_THAT(
      Unexpected({NotRun("generic/001", "no a"), NotRun("generic/002", "no b"),
                  NotRun("generic/003", "no c")}),
      ElementsAre("listed as failing but did not run: generic/001 (no a)",
                  "not-run reason changed: generic/002 (was \"no fiemap\", now "
                  "\"no b\")",
                  "unexpected not run: generic/003 (no c)"));
  // A failure is no better than a pass for a test that should not run.
  EXPECT_THAT(Unexpected({Fail("generic/001"), Fail("generic/002")}),
              ElementsAre("listed as not run but ran: generic/002",
                          "no result: generic/003"));
}

// A listed failure is none of a test that xfstests did not get to.
TEST(XfstestsUnexpectedTest, NoResultAndTwoAreNamed) {
  EXPECT_THAT(Unexpected({{.id = "generic/001",
                           .outcome = XfstestsOutcome::kNoResult,
                           .detail = "check died"},
                          NotRun("generic/002", "no fiemap"),
                          Pass("generic/003"),
                          Fail("generic/003")}),
              ElementsAre("two results: generic/003",
                          "no result: generic/001\ncheck died"));
}

TEST(XfstestsUnexpectedTest, ARunWithoutResultsIsNotAGoodOne) {
  EXPECT_THAT(Unexpected({}), ElementsAre("no results"));
}

TEST(XfstestsReasonInTest, IsAllOfItUnlessItHasOneForEachGuest) {
  EXPECT_EQ(XfstestsReasonIn("no tool || uml: x", "uml"), "no tool || uml: x");
  constexpr std::string_view kEach = "qemu: no disk: vdc || uml: no tool";
  EXPECT_EQ(XfstestsReasonIn(kEach, "qemu"), "no disk: vdc");
  EXPECT_EQ(XfstestsReasonIn(kEach, "uml"), "no tool");
  EXPECT_EQ(XfstestsReasonIn("uml: no tool", "qemu"), std::nullopt);
}

TEST(XfstestsUnexpectedTest, AReasonForEachGuestCountsInItsOwn) {
  auto differences = [](std::string_view listed, std::string_view guest) {
    return Unexpected({Fail("generic/001"), NotRun("generic/002", "no a"),
                       Pass("generic/003")},
                      listed, guest);
  };
  EXPECT_THAT(differences("qemu: no a || uml: no b", "qemu"), IsEmpty());
  EXPECT_THAT(differences("uml: no b || qemu: no a", "qemu"), IsEmpty());
  EXPECT_THAT(differences("qemu: no a || uml: no b", "uml"),
              ElementsAre(HasSubstr("not-run reason changed: generic/002")));
  // An entry for the other guest alone is none for this one.
  EXPECT_THAT(Unexpected({Fail("generic/001"), NotRun("generic/002", ""),
                          Pass("generic/003")},
                         "uml: no a", "qemu"),
              ElementsAre(HasSubstr("not-run reason changed: generic/002")));
  auto ran = [](std::string_view guest) {
    return Unexpected(
        {Fail("generic/001"), Pass("generic/002"), Pass("generic/003")},
        "uml: no a", guest);
  };
  EXPECT_THAT(ran("qemu"), IsEmpty());
  EXPECT_THAT(ran("uml"),
              ElementsAre("listed as not run but ran: generic/002"));
  EXPECT_THAT(differences("no a || no b", "qemu"),
              ElementsAre(HasSubstr("not-run reason changed: generic/002")));
}

}  // namespace
}  // namespace dcfs
