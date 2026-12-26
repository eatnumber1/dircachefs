// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/dcfs_xfstests_plan.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/xfstests_lists.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;

using Texts = absl::btree_map<std::string, std::string>;

// Of the group "auto", 1 to 9: 3 is excluded, 4 and 7 to 9 are slow, 5 does not
// run for a good reason and 6 for another.
Texts Lists() {
  return {
      {"group.list",
       "001 auto\n002 auto\n003 auto\n004 auto\n005 auto\n006 auto\n"
       "007 auto\n008 auto\n009 auto\n010 quick\n"},
      {"xfstests.excluded", "generic/003 no such device\n"},
      {"xfstests.ext4.excluded", "# none\n"},
      {"xfstests.slow", "generic/008 the longest\ngeneric/004 long\n"},
      {"xfstests.ext4.slow", "generic/009 long\ngeneric/007 short\n"},
      {"xfstests.ext4.expected_failures", "generic/002 a bug\n"},
      {"xfstests.ext4.notrun",
       "generic/005 fuse does not reflink\ngeneric/006 no such tool\n"},
      {"xfstests.slow.ext4.expected_failures", "generic/004 a bug\n"},
      {"xfstests.slow.ext4.notrun", ""},
      {"xfstests.skipped_reasons", "# good ones\n\n^fuse does not \n"},
  };
}

absl::StatusOr<DcfsXfstestsPlan> Plan(std::string_view cmdline,
                                      const Texts &texts = Lists(),
                                      std::string_view guest = "qemu",
                                      std::string_view fstype = "ext4") {
  return PlanDcfsXfstests(
      cmdline, fstype, guest,
      [&](std::string_view name) -> absl::StatusOr<std::string> {
        auto text = texts.find(name);
        if (text != texts.end()) return text->second;
        return NotFoundErrorBuilder() << name;
      });
}

template <typename Matcher>
auto Runs(Matcher ids) {
  return IsOkAndHolds(Field("ids", &DcfsXfstestsPlan::ids, ids));
}

constexpr std::string_view kWhole = "quiet xfstests_shard=1 xfstests_shards=1";

TEST(CommandLineWordTest, IsTheValueOfTheLastSuchWord) {
  EXPECT_EQ(CommandLineWord("a=1 ba=2 a=3 a a=b=c\n", "a"), "b=c");
  EXPECT_EQ(CommandLineWord("ba=2 a ab=1", "a"), "");
}

TEST(DcfsXfstestsPlanTest, TheNormalSetLeavesOutSlowExcludedAndSkippedTests) {
  EXPECT_THAT(Plan(kWhole),
              Runs(ElementsAre("generic/001", "generic/002", "generic/006")));
}

TEST(DcfsXfstestsPlanTest, TheSkippedTestsHaveAGuestOfTheirOwn) {
  // A heavy test is no matter of theirs.
  EXPECT_THAT(Plan(absl::StrCat(
                  kWhole, " xfstests_notrun=1 xfstests_heavy=generic/005")),
              Runs(ElementsAre("generic/005")));
}

TEST(DcfsXfstestsPlanTest, TheReasonOfTheGuestsKindDecidesWhatIsSkipped) {
  Texts texts = Lists();
  texts["xfstests.ext4.notrun"] =
      "generic/005 qemu: fuse does not reflink || uml: no such tool\n"
      "generic/006 uml: fuse does not reflink || qemu: no such tool\n";
  EXPECT_THAT(Plan(kWhole, texts, "qemu"),
              Runs(ElementsAre("generic/001", "generic/002", "generic/006")));
  EXPECT_THAT(Plan(kWhole, texts, "uml"),
              Runs(ElementsAre("generic/001", "generic/002", "generic/005")));
}

TEST(DcfsXfstestsPlanTest, ATestListedForTheOtherGuestAloneRuns) {
  Texts texts = Lists();
  texts["xfstests.ext4.notrun"] = "generic/005 uml: no such tool\n";
  // Any reason is a good one, and here there is none.
  texts["xfstests.skipped_reasons"] = "^\n";
  EXPECT_THAT(Plan(kWhole, texts, "qemu"),
              Runs(ElementsAre("generic/001", "generic/002", "generic/005",
                               "generic/006")));
  EXPECT_THAT(Plan(kWhole, texts, "uml"),
              Runs(ElementsAre("generic/001", "generic/002", "generic/006")));
}

TEST(DcfsXfstestsPlanTest, AShardOfTheNormalSetIsByTheTestsName) {
  // Java's String.hashCode of generic/001, modulo 23, is 5.
  EXPECT_THAT(Plan("xfstests_shard=6 xfstests_shards=23"),
              Runs(ElementsAre("generic/001")));
}

TEST(DcfsXfstestsPlanTest, AShardOfTheSlowSetPairsTheListsEnds) {
  constexpr std::string_view kSlow = "xfstests_set=slow xfstests_shards=2 ";
  EXPECT_THAT(Plan(absl::StrCat(kSlow, "xfstests_shard=1")),
              Runs(ElementsAre("generic/008", "generic/009")));
  EXPECT_THAT(Plan(absl::StrCat(kSlow, "xfstests_shard=2")),
              Runs(ElementsAre("generic/004", "generic/007")));
  // A heavy test leaves the others where they were.
  EXPECT_THAT(
      Plan(absl::StrCat(kSlow, "xfstests_shard=1 xfstests_heavy=generic/008")),
      Runs(ElementsAre("generic/009")));
  EXPECT_THAT(
      Plan(absl::StrCat(kSlow, "xfstests_shard=2 xfstests_heavy=generic/008")),
      Runs(ElementsAre("generic/004", "generic/007")));
}

TEST(DcfsXfstestsPlanTest, AHeavyTestRunsAloneAndInNoShard) {
  constexpr std::string_view kHeavy =
      " xfstests_heavy=generic/001,generic/005,generic/008";
  EXPECT_THAT(Plan(absl::StrCat(kWhole, kHeavy)),
              Runs(ElementsAre("generic/002", "generic/006")));
  EXPECT_THAT(Plan(absl::StrCat("xfstests_one=generic/001", kHeavy)),
              Runs(ElementsAre("generic/001")));
  // Not heavy; skipped in this kind of guest; and of the other set.
  for (std::string_view id : {"generic/002", "generic/005", "generic/008"}) {
    EXPECT_THAT(Plan(absl::StrCat("xfstests_one=", id, kHeavy)),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(id)));
  }
}

TEST(DcfsXfstestsPlanTest, AGuestWithoutAShardIsRefused) {
  for (std::string_view cmdline :
       {"", "xfstests_shard=1", "xfstests_shards=1",
        "xfstests_shard=0 xfstests_shards=1",
        "xfstests_shard=2 xfstests_shards=1",
        "xfstests_shard=x xfstests_shards=1",
        "xfstests_set=slow xfstests_shard=3 xfstests_shards=2"}) {
    EXPECT_THAT(Plan(cmdline), StatusIs(absl::StatusCode::kInvalidArgument))
        << cmdline;
  }
}

TEST(DcfsXfstestsPlanTest, NamedTestsRunWhateverTheListsSay) {
  EXPECT_THAT(
      Plan("xfstests_run=generic/010,generic/003,generic/003"),
      IsOkAndHolds(AllOf(Field("ids", &DcfsXfstestsPlan::ids,
                               ElementsAre("generic/003", "generic/010")),
                         Field("judged", &DcfsXfstestsPlan::judged, false))));
}

TEST(DcfsXfstestsPlanTest, AShardIsJudgedAndNamedTestsOnlyWhenAsked) {
  struct Case {
    std::string_view words;
    bool judged;
  };
  for (const Case &test :
       std::vector<Case>{{.words = "", .judged = true},
                         {.words = "xfstests_native=1", .judged = false},
                         {.words = "xfstests_run=generic/001", .judged = false},
                         {.words = "xfstests_run=generic/001 xfstests_gate=1",
                          .judged = true},
                         {.words = "xfstests_run=generic/001 xfstests_gate=1 "
                                   "xfstests_native=1",
                          .judged = false}}) {
    EXPECT_THAT(
        Plan(absl::StrCat(kWhole, " ", test.words)),
        IsOkAndHolds(Field("judged", &DcfsXfstestsPlan::judged, test.judged)))
        << test.words;
  }
}

TEST(DcfsXfstestsPlanTest, TheBatchIsTheOneAskedFor) {
  EXPECT_THAT(Plan(absl::StrCat(kWhole, " xfstests_batch=3")),
              IsOkAndHolds(Field("batch", &DcfsXfstestsPlan::batch, 3)));
  EXPECT_THAT(Plan(absl::StrCat(kWhole, " xfstests_batch=0")),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(DcfsXfstestsPlanTest, HasTheMkfsOptionsOfItsFileSystem) {
  EXPECT_THAT(
      Plan(absl::StrCat(kWhole,
                        " dcfs_ext4_mkfs=-O,^has_journal "
                        "dcfs_xfs_mkfs=-i,exchange=1")),
      IsOkAndHolds(Field("mkfs_options", &DcfsXfstestsPlan::mkfs_options,
                         ElementsAre("-O", "^has_journal"))));
}

TEST(DcfsXfstestsPlanTest, AnXfsWithoutItsMkfsOptionsIsRefused) {
  Texts texts;
  for (const auto &[name, text] : Lists()) {
    texts[absl::StrReplaceAll(name, {{"ext4", "xfs"}})] = text;
  }
  EXPECT_THAT(
      Plan(absl::StrCat(kWhole, " dcfs_ext4_mkfs=-q"), texts, "qemu", "xfs"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("dcfs_xfs_mkfs")));
  EXPECT_THAT(
      Plan(absl::StrCat(kWhole, " dcfs_xfs_mkfs=-q"), texts, "qemu", "xfs"),
      Runs(ElementsAre("generic/001", "generic/002", "generic/006")));
}

class DcfsXfstestsVerdictTest : public testing::Test {
 protected:
  absl::Status Verdict() const {
    return DcfsXfstestsVerdict(plan_, results_, ended_, log_, "qemu");
  }

  // Of the two tests the second is listed as one that fails.
  DcfsXfstestsPlan plan_ = {
      .ids = {"generic/001", "generic/002"},
      .lists = {.expected_failures = XfstestsEntries("generic/002 a bug\n")},
      .judged = true,
      .native = false,
      .batch = 1,
      .mkfs_options = {}};
  absl::StatusOr<std::vector<XfstestsResult>> results_ =
      std::vector<XfstestsResult>{
          {.id = "generic/001", .outcome = XfstestsOutcome::kPass},
          {.id = "generic/002", .outcome = XfstestsOutcome::kFail}};
  absl::Status ended_ = absl::OkStatus();
  absl::StatusOr<std::vector<std::string>> log_ =
      std::vector<std::string>{"dcfs: ready"};
};

TEST_F(DcfsXfstestsVerdictTest, ARunAsListedIsGood) {
  EXPECT_THAT(Verdict(), IsOk());
}

TEST_F(DcfsXfstestsVerdictTest, EachThingThatWentWrongIsTheVerdict) {
  log_->emplace_back("dcfs: an out-of-band change");
  EXPECT_THAT(Verdict(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                  HasSubstr("an out-of-band change")));
  log_ = OutOfRangeErrorBuilder() << "no log";
  EXPECT_THAT(Verdict(), StatusIs(absl::StatusCode::kOutOfRange, "no log"));
  ended_ = InternalErrorBuilder() << "no umount";
  EXPECT_THAT(Verdict(), StatusIs(absl::StatusCode::kInternal, "no umount"));
  // What the tests did is worth more than what followed from it.
  results_->front().outcome = XfstestsOutcome::kFail;
  EXPECT_THAT(Verdict(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                  HasSubstr("generic/001")));
  results_ = NotFoundErrorBuilder() << "no check";
  EXPECT_THAT(Verdict(), StatusIs(absl::StatusCode::kNotFound, "no check"));
}

TEST_F(DcfsXfstestsVerdictTest, AnUnjudgedRunMustOnlyEndWell) {
  plan_.judged = false;
  results_->front().outcome = XfstestsOutcome::kFail;
  log_->emplace_back("dcfs: an out-of-band change");
  EXPECT_THAT(Verdict(), IsOk());
  log_ = OutOfRangeErrorBuilder() << "no log";
  EXPECT_THAT(Verdict(), StatusIs(absl::StatusCode::kOutOfRange));
  ended_ = InternalErrorBuilder() << "no umount";
  EXPECT_THAT(Verdict(), StatusIs(absl::StatusCode::kInternal));
  results_ = NotFoundErrorBuilder() << "no check";
  EXPECT_THAT(Verdict(), StatusIs(absl::StatusCode::kNotFound));
}

TEST(BatchesTest, ATestThatWritesTheDiskEndsItsBatchOnlyWithoutDcfs) {
  constexpr size_t kBatch = 3;
  DcfsXfstestsPlan plan = {
      .ids = {"generic/739", "generic/740", "generic/741", "generic/742"},
      .lists = {},
      .judged = false,
      .native = true,
      .batch = kBatch,
      .mkfs_options = {}};
  EXPECT_THAT(Batches(plan),
              ElementsAre(ElementsAre("generic/739", "generic/740"),
                          ElementsAre("generic/741", "generic/742")));
  plan.native = false;
  EXPECT_THAT(
      Batches(plan),
      ElementsAre(ElementsAre("generic/739", "generic/740", "generic/741"),
                  ElementsAre("generic/742")));
}

TEST(XfstestsCostLineTest, HasTheWordsThatTheReportReads) {
  constexpr XfstestsCost kBefore = {
      .seconds = 100, .cpu_usec = 1000, .disks = {1, 2, 3, 4, 5}};
  constexpr XfstestsCost kAfter = {
      .seconds = 112, .cpu_usec = 2501000, .disks = {11, 42, 83, 904, 35}};
  XfstestsCost cost = kAfter.Since(kBefore);
  constexpr std::string_view kCost =
      "12s dcfs-cpu=2.500s reads=10 writes=40 sectors_read=80 "
      "sectors_written=900 flushes=30";
  EXPECT_EQ(XfstestsCostLine(
                {.id = "generic/001", .outcome = XfstestsOutcome::kPass}, cost),
            absl::StrCat("xfstests: generic/001 pass ", kCost));
  EXPECT_EQ(
      XfstestsCostLine({.id = "generic/002",
                        .outcome = XfstestsOutcome::kNotRun,
                        .detail = "no such tool"},
                       cost),
      absl::StrCat("xfstests: generic/002 notrun ", kCost, ": no such tool"));
  EXPECT_EQ(XfstestsCostLine({.id = "generic/003",
                              .outcome = XfstestsOutcome::kFail,
                              .detail = "generic/003.full:\nwhy\n"},
                             cost),
            absl::StrCat("xfstests: generic/003 fail ", kCost,
                         "\ngeneric/003.full:\nwhy\n"));
}

TEST(DcfsXfstestsPlanTest, ContradictoryListsAreRefused) {
  Texts texts = Lists();
  // A test that is slow is in no shard of the normal set.
  texts["xfstests.ext4.expected_failures"] = "generic/004 a bug\n";
  EXPECT_THAT(Plan(kWhole, texts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("generic/004")));
}

TEST(DcfsXfstestsPlanTest, AMissingListOrABadExpressionIsRefused) {
  Texts texts = Lists();
  texts["xfstests.skipped_reasons"] = "(\n";
  EXPECT_THAT(Plan(kWhole, texts), StatusIs(absl::StatusCode::kInvalidArgument,
                                            HasSubstr("skipped_reasons")));
  for (const auto &[name, text] : Lists()) {
    if (name.starts_with("xfstests.slow.")) continue;
    texts = Lists();
    texts.erase(name);
    EXPECT_THAT(Plan(kWhole, texts),
                StatusIs(absl::StatusCode::kNotFound, name));
  }
}

}  // namespace
}  // namespace dcfs
