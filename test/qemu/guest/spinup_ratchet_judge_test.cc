// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/spinup_ratchet_judge.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::Not;

// The judging, on made-up windows: no guest I/O.
Observed Made(Seen excess) {
  return {.name = "w01-made", .kind = Kind::kAsleep, .excess = excess};
}

// A window's counts over its control: the arithmetic of CountWindow.
constexpr Seen kSyncControl = {.reads = 0, .writes = 1, .flushes = 1};
constexpr Seen kUnmountControl = {.reads = 0, .writes = 2, .flushes = 2};

Observed Counted(Kind kind, End end, Seen seen) {
  return CountWindow("w01-made", kind, end, seen, "", kSyncControl,
                     kUnmountControl);
}

TEST(SpinupRatchetCountTest, AboveTheControlTheExcessIsPerKind) {
  Observed window = Counted(Kind::kAsleep, End::kSync,
                            {.reads = 2, .writes = 2, .flushes = 1});
  EXPECT_TRUE(window.excess_ok);
  EXPECT_EQ(window.excess, (Seen{.reads = 2, .writes = 1, .flushes = 0}));
  EXPECT_EQ(window.seen, (Seen{.reads = 2, .writes = 2, .flushes = 1}));
}

TEST(SpinupRatchetCountTest, EqualToTheControlIsClean) {
  Observed window = Counted(Kind::kAsleep, End::kSync, kSyncControl);
  EXPECT_TRUE(window.excess_ok);
  EXPECT_EQ(window.excess, Seen{});
}

TEST(SpinupRatchetCountTest, BelowTheControlInOneKindIsAProblemNotClamped) {
  // Two writes where the control has one, but no flush where it has one.
  Observed window = Counted(Kind::kAsleep, End::kSync, {.writes = 2});
  EXPECT_FALSE(window.excess_ok);
  EXPECT_EQ(window.excess, (Seen{.writes = 2}));
  Table table;
  int spinups = 0;
  EXPECT_THAT(JudgeWindow("uml-tt.", true, window, table, &spinups),
              HasSubstr("less than the control"));
}

TEST(SpinupRatchetCountTest, AWindowThatEndsInAnUnmountHasTheUnmountControl) {
  Observed window = Counted(Kind::kAsleep, End::kNone,
                            {.reads = 1, .writes = 2, .flushes = 2});
  EXPECT_TRUE(window.excess_ok);
  EXPECT_EQ(window.excess, (Seen{.reads = 1}));
}

TEST(SpinupRatchetCountTest, AnAwakeWindowKeepsItsRawCount) {
  Observed window = Counted(Kind::kAwake, End::kSync, {.reads = 2});
  EXPECT_TRUE(window.excess_ok);
  EXPECT_EQ(window.excess, (Seen{.reads = 2}));
}

TEST(SpinupRatchetJudgeTest, AWindowBelowItsControlIsAProblem) {
  Observed window = Made({});
  window.excess_ok = false;
  Table table;
  int spinups = 0;
  EXPECT_THAT(JudgeWindow("uml-tt.", true, window, table, &spinups),
              HasSubstr("less than the control"));
}

TEST(SpinupRatchetJudgeTest, MoreReadsAndFewerWritesIsARegression) {
  // The row has 2 writes; the window has 2 reads and no writes: the totals are
  // the same, and both kinds are wrong, the reads for the worse.
  Table table = *ParseTable("uml-tt.w01-made.writes 2\n");
  int spinups = 0;
  std::string problem =
      JudgeWindow("uml-tt.", true, Made({.reads = 2}), table, &spinups);
  EXPECT_THAT(problem, HasSubstr("saw 2 reads"));
  EXPECT_THAT(problem, HasSubstr("remove it"));
  EXPECT_THAT(problem,
              HasSubstr("lower the row to `uml-tt.w01-made.writes 0`"));
}

TEST(SpinupRatchetJudgeTest, KindsOnlyIgnoresTheCounts) {
  Table table = *ParseTable("qemu.w01-made.writes 1\n");
  int spinups = 0;
  EXPECT_EQ(JudgeWindow("qemu.", false, Made({.writes = 2}), table, &spinups),
            "");
  EXPECT_EQ(spinups, 1);
}

TEST(SpinupRatchetJudgeTest, AnExactRowIsHeldBothWays) {
  Table table = *ParseTable("uml-tt.w01-made.writes 1\n");
  int spinups = 0;
  EXPECT_THAT(
      JudgeWindow("uml-tt.", true, Made({.writes = 2}), table, &spinups),
      HasSubstr("remove it"));
  Table again = *ParseTable("uml-tt.w01-made.writes 2\n");
  EXPECT_THAT(
      JudgeWindow("uml-tt.", true, Made({.writes = 1}), again, &spinups),
      HasSubstr("lower the row"));
}

TEST(SpinupRatchetTableTest, ARowThatIsNotAKeyAndACountIsRefused) {
  EXPECT_THAT(ParseTable("uml-tt.w01-made.writes\n").status(), Not(IsOk()));
  EXPECT_THAT(ParseTable("uml-tt.w01-made.writes two\n").status(), Not(IsOk()));
  EXPECT_THAT(ParseTable("uml-tt.w01-made.writes 0\n").status(), Not(IsOk()));
  EXPECT_THAT(ParseTable("uml-tt.w01-made.writes 1 2\n").status(), Not(IsOk()));
}

TEST(SpinupRatchetTableTest, AKeyWithNoKindOfRequestIsRefused) {
  EXPECT_THAT(ParseTable("uml-tt.w01-made.syncs 1\n").status().ToString(),
              HasSubstr("kind of request"));
}

TEST(SpinupRatchetTableTest, RowsOutOfOrderOrTwiceAreRefused) {
  EXPECT_THAT(ParseTable("uml-tt.w02.reads 1\numl-tt.w01.reads 1\n")
                  .status()
                  .ToString(),
              HasSubstr("sorted"));
  EXPECT_THAT(ParseTable("uml-tt.w01.reads 1\numl-tt.w01.reads 1\n")
                  .status()
                  .ToString(),
              HasSubstr("sorted"));
}

TEST(SpinupRatchetTableTest, CommentsAndReasonsAreAllowed) {
  absl::StatusOr<Table> table =
      ParseTable("# a comment\n\numl-tt.w01.flushes 1 | the stop's syncfs\n");
  ASSERT_THAT(table.status(), IsOk());
  EXPECT_EQ(table->size(), 1u);
}

// /proc/self/mountinfo (man 5 proc): the mount options, then `- FSTYPE SOURCE
// SUPER-OPTIONS`; the filesystem's own options (discard among them) are last.
std::string MountinfoOf(std::string_view fs, std::string_view super_options) {
  return absl::StrCat("24 1 253:0 / / rw,relatime - ext4 /dev/root rw\n",
                      "30 24 254:32 / /src rw,noatime - ", fs, " /dev/vdc ",
                      super_options, "\n");
}

TEST(SpinupRatchetDiscardTest, NoDiscardOptionIsNone) {
  EXPECT_THAT(
      DiscardOptionInEffect(MountinfoOf("ext4", "rw,commit=3600"), "/src"),
      IsOkAndHolds(""));
  EXPECT_THAT(
      DiscardOptionInEffect(MountinfoOf("btrfs", "rw,nodiscard"), "/src"),
      IsOkAndHolds(""));
  EXPECT_THAT(
      DiscardOptionInEffect(MountinfoOf("xfs", "rw,nodiscard,attr2"), "/src"),
      IsOkAndHolds(""));
}

TEST(SpinupRatchetDiscardTest, ADiscardOptionIsNamed) {
  EXPECT_THAT(DiscardOptionInEffect(MountinfoOf("ext4", "rw,discard"), "/src"),
              IsOkAndHolds("discard"));
  EXPECT_THAT(DiscardOptionInEffect(
                  MountinfoOf("btrfs", "rw,discard=async,space_cache"), "/src"),
              IsOkAndHolds("discard=async"));
}

TEST(SpinupRatchetDiscardTest, OnlyTheMountAtThePathIsLookedAt) {
  // The root filesystem has a discard option, the backing does not.
  std::string text =
      "24 1 253:0 / / rw - ext4 /dev/root rw,discard\n"
      "30 24 254:32 / /src rw - ext4 /dev/vdc rw\n";
  EXPECT_THAT(DiscardOptionInEffect(text, "/src"), IsOkAndHolds(""));
  EXPECT_THAT(DiscardOptionInEffect(text, "/elsewhere").status(),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(SpinupRatchetTableTest, ACountIsOnlyForAPlatformThatComparesCounts) {
  EXPECT_THAT(ParseTable("uml-tt.w01-made.writes 5\n").status(), IsOk());
  std::string refused =
      ParseTable("qemu.w01-made.writes 5\n").status().ToString();
  EXPECT_THAT(refused, HasSubstr("qemu.w01-made.writes 5"));
  EXPECT_THAT(refused, HasSubstr("fix: "));
  EXPECT_THAT(refused, HasSubstr("`qemu.w01-made.writes 1`"));
  EXPECT_THAT(ParseTable("qemu.w01-made.writes 1\n").status(), IsOk());
}

}  // namespace
}  // namespace dcfs
