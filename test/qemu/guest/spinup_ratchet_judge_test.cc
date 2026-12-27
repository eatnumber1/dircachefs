// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/spinup_ratchet_judge.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/container/btree_map.h"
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
  return {
      .name = "w01-made", .kind = Kind::kAsleep, .seen = {}, .excess = excess};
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
  EXPECT_THAT(
      JudgeWindow("uml-tt.ext4.relatime.", true, window, table, &spinups),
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
  EXPECT_THAT(
      JudgeWindow("uml-tt.ext4.relatime.", true, window, table, &spinups),
      HasSubstr("less than the control"));
}

TEST(SpinupRatchetJudgeTest, MoreReadsAndFewerWritesIsARegression) {
  // The row has 2 writes; the window has 2 reads and no writes: the totals are
  // the same, and both kinds are wrong, the reads for the worse.
  Table table = *ParseTable("uml-tt.ext4.relatime.w01-made.writes 2\n");
  int spinups = 0;
  std::string problem = JudgeWindow("uml-tt.ext4.relatime.", true,
                                    Made({.reads = 2}), table, &spinups);
  EXPECT_THAT(problem, HasSubstr("saw 2 reads"));
  EXPECT_THAT(problem, HasSubstr("remove it"));
  EXPECT_THAT(
      problem,
      HasSubstr("lower the row to `uml-tt.ext4.relatime.w01-made.writes 0`"));
}

TEST(SpinupRatchetJudgeTest, KindsOnlyIgnoresTheCounts) {
  Table table = *ParseTable("qemu.ext4.relatime.w01-made.writes 1\n");
  int spinups = 0;
  EXPECT_EQ(JudgeWindow("qemu.ext4.relatime.", false, Made({.writes = 2}),
                        table, &spinups),
            "");
  EXPECT_EQ(spinups, 1);
}

TEST(SpinupRatchetJudgeTest, TheRowToWriteForAKindsOnlyPlatformIsNominal) {
  // A qemu window with 2 writes suggests the row with the count 1, which the
  // parser accepts; a uml-tt window suggests its count.
  std::string qemu = RowToWrite("qemu.ext4.relatime.w01-made", Req::kWrites, 2,
                                /*exact=*/false);
  EXPECT_EQ(qemu, "qemu.ext4.relatime.w01-made.writes 1");
  EXPECT_THAT(ParseTable(qemu + "\n").status(), IsOk());
  EXPECT_EQ(RowToWrite("uml-tt.ext4.relatime.w01-made", Req::kWrites, 2,
                       /*exact=*/true),
            "uml-tt.ext4.relatime.w01-made.writes 2");
}

TEST(SpinupRatchetFlushTest, AFlushThatCostsTheControlIsClean) {
  Seen control = {.writes = 1, .flushes = 1};
  EXPECT_EQ(CheckFlushCost(control, control), "");
  EXPECT_EQ(CheckFlushCost({}, {}), "");
}

TEST(SpinupRatchetFlushTest, AnEventInTheGapIsAnError) {
  // Something dirtied between the quiescence and the flush (a late RELEASE
  // freeing an unlinked inode) was written by the flush's own sync: counted
  // in no window, unless the window refuses to start.
  Seen control = {.writes = 1, .flushes = 1};
  Seen with_gap = {.writes = 2, .flushes = 1};
  std::string problem = CheckFlushCost(with_gap, control);
  EXPECT_THAT(problem, HasSubstr("reads 0 writes 2 flushes 1 discards 0"));
  EXPECT_THAT(problem, HasSubstr("reads 0 writes 1 flushes 1 discards 0"));
  EXPECT_THAT(problem, HasSubstr("fix: "));
  // Less than the control is as wrong as more.
  EXPECT_NE(CheckFlushCost({}, control), "");
}

TEST(SpinupRatchetJudgeTest, AnExactRowIsHeldBothWays) {
  Table table = *ParseTable("uml-tt.ext4.relatime.w01-made.writes 1\n");
  int spinups = 0;
  EXPECT_THAT(JudgeWindow("uml-tt.ext4.relatime.", true, Made({.writes = 2}),
                          table, &spinups),
              HasSubstr("remove it"));
  Table again = *ParseTable("uml-tt.ext4.relatime.w01-made.writes 2\n");
  EXPECT_THAT(JudgeWindow("uml-tt.ext4.relatime.", true, Made({.writes = 1}),
                          again, &spinups),
              HasSubstr("lower the row"));
}

TEST(SpinupRatchetTableTest, ARowThatIsNotAKeyAndACountIsRefused) {
  EXPECT_THAT(ParseTable("uml-tt.ext4.relatime.w01-made.writes\n").status(),
              Not(IsOk()));
  EXPECT_THAT(ParseTable("uml-tt.ext4.relatime.w01-made.writes two\n").status(),
              Not(IsOk()));
  EXPECT_THAT(ParseTable("uml-tt.ext4.relatime.w01-made.writes 0\n").status(),
              Not(IsOk()));
  EXPECT_THAT(ParseTable("uml-tt.ext4.relatime.w01-made.writes 1 2\n").status(),
              Not(IsOk()));
}

TEST(SpinupRatchetTableTest,
     APlatformFilesystemOrAtimeOutsideTheMatrixIsRefused) {
  EXPECT_THAT(ParseTable("qemu.xfs.noatime.w01-made.writes 1\n").status(),
              IsOk());
  std::string platform =
      ParseTable("quemu.ext4.relatime.w01-made.writes 1\n").status().ToString();
  EXPECT_THAT(platform, HasSubstr("platform"));
  EXPECT_THAT(platform, HasSubstr("quemu"));
  EXPECT_THAT(platform, HasSubstr("fix: "));
  EXPECT_THAT(
      ParseTable("qemu.ext5.relatime.w01-made.writes 1\n").status().ToString(),
      HasSubstr("filesystem"));
  EXPECT_THAT(
      ParseTable("qemu.ext4.relatim.w01-made.writes 1\n").status().ToString(),
      HasSubstr("atime"));
  // PLATFORM.FS.ATIME.WINDOW.KIND: a key with fewer parts is no key.
  EXPECT_THAT(ParseTable("qemu.w01-made.writes 1\n").status(), Not(IsOk()));
}

TEST(SpinupRatchetTableTest, AKeyWithNoKindOfRequestIsRefused) {
  EXPECT_THAT(
      ParseTable("uml-tt.ext4.relatime.w01-made.syncs 1\n").status().ToString(),
      HasSubstr("kind of request"));
}

TEST(SpinupRatchetTableTest, RowsOutOfOrderOrTwiceAreRefused) {
  EXPECT_THAT(ParseTable("uml-tt.ext4.relatime.w02.reads "
                         "1\numl-tt.ext4.relatime.w01.reads 1\n")
                  .status()
                  .ToString(),
              HasSubstr("sorted"));
  EXPECT_THAT(ParseTable("uml-tt.ext4.relatime.w01.reads "
                         "1\numl-tt.ext4.relatime.w01.reads 1\n")
                  .status()
                  .ToString(),
              HasSubstr("sorted"));
}

TEST(SpinupRatchetTableTest, CommentsAndReasonsAreAllowed) {
  absl::StatusOr<Table> table = ParseTable(
      "# a comment\n\numl-tt.ext4.relatime.w01.flushes 1 | the stop's "
      "syncfs\n");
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
  // A mount from "": an empty field where the source stands.
  EXPECT_THAT(DiscardOptionInEffect("30 24 254:32 / /src rw - ext4  rw,discard",
                                    "/src"),
              IsOkAndHolds("discard"));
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

// Linux 7.3's NFS windows have rows of their own: the platform name has no
// dot, which is the key's separator, and a count above 1 is as on qemu-nfs.
TEST(SpinupRatchetTableTest, TheNfsRowsOfLinux73AreAPlatformOfTheirOwn) {
  Table table = *ParseTable(
      "qemu-nfs-7_3.ext4.relatime.w11-made.nfs-DELEGRETURN 19\n"
      "qemu-nfs-7_3.ext4.relatime.w11-made.writes 1\n");
  EXPECT_EQ(
      table.at("qemu-nfs-7_3.ext4.relatime.w11-made.nfs-DELEGRETURN").count,
      19u);
  EXPECT_THAT(
      ParseTable("qemu-nfs-7_3.ext4.relatime.w11-made.writes 2\n").status(),
      Not(IsOk()));
}

TEST(SpinupRatchetTableTest, ACountIsOnlyForAPlatformThatComparesCounts) {
  EXPECT_THAT(ParseTable("uml-tt.ext4.relatime.w01-made.writes 5\n").status(),
              IsOk());
  std::string refused =
      ParseTable("qemu.ext4.relatime.w01-made.writes 5\n").status().ToString();
  EXPECT_THAT(refused, HasSubstr("qemu.ext4.relatime.w01-made.writes 5"));
  EXPECT_THAT(refused, HasSubstr("fix: "));
  EXPECT_THAT(refused, HasSubstr("`qemu.ext4.relatime.w01-made.writes 1`"));
  EXPECT_THAT(ParseTable("qemu.ext4.relatime.w01-made.writes 1\n").status(),
              IsOk());
}

// The client's calls to the server by operation (platform qemu-nfs): a window
// of NFSv4.2 over an export of the guest's own disk. The operations whose
// count the sources fix (OpIsExact) are compared whole, the others by whether
// there are any.
Observed WithOps(absl::btree_map<std::string, uint64_t> ops) {
  Observed window = Made({});
  window.nfs_ops = std::move(ops);
  return window;
}

constexpr std::string_view kNfsPrefix = "qemu-nfs.ext4.relatime.";

TEST(SpinupRatchetNfsTest,
     TheOperationsWhoseCountIsFixedAreExactTheRestByKind) {
  EXPECT_TRUE(OpIsExact("GETATTR"));
  EXPECT_TRUE(OpIsExact("LOOKUP"));
  EXPECT_TRUE(OpIsExact("DELEGRETURN"));
  EXPECT_TRUE(OpIsExact("STATFS"));
  EXPECT_FALSE(OpIsExact("READDIR"));
  EXPECT_FALSE(OpIsExact("SEQUENCE"));
}

TEST(SpinupRatchetNfsTest, AnOperationRowIsAKindOfItsOwn) {
  Table table = *ParseTable(
      "qemu-nfs.ext4.relatime.w01-made.nfs-GETATTR 3\n"
      "qemu-nfs.ext4.relatime.w01-made.nfs-READDIR 1\n"
      "qemu-nfs.ext4.relatime.w01-made.reads 1\n");
  EXPECT_EQ(table.at("qemu-nfs.ext4.relatime.w01-made.nfs-GETATTR").count, 3u);
  // A count above 1 is for an exact operation only.
  std::string refused =
      ParseTable("qemu-nfs.ext4.relatime.w01-made.nfs-READDIR 2\n")
          .status()
          .ToString();
  EXPECT_THAT(refused,
              HasSubstr("`qemu-nfs.ext4.relatime.w01-made.nfs-READDIR 1`"));
  EXPECT_THAT(
      ParseTable("qemu-nfs.ext4.relatime.w01-made.nfs-GETATTR 0\n").status(),
      Not(IsOk()));
  // The disk's kinds on this platform are by kind, as on qemu.
  EXPECT_THAT(ParseTable("qemu-nfs.ext4.relatime.w01-made.writes 2\n").status(),
              Not(IsOk()));
  // An operation is spelled as the client's mountstats has it.
  EXPECT_THAT(
      ParseTable("qemu-nfs.ext4.relatime.w01-made.nfs-getattr 1\n").status(),
      Not(IsOk()));
}

TEST(SpinupRatchetNfsTest, AnAddedCallOfAnExactOperationFails) {
  Table table = *ParseTable("qemu-nfs.ext4.relatime.w01-made.nfs-GETATTR 3\n");
  constexpr uint64_t kGotCalls = 4;
  int spinups = 0;
  std::string problem = JudgeWindow(
      kNfsPrefix, false, WithOps({{"GETATTR", kGotCalls}}), table, &spinups);
  EXPECT_THAT(problem, HasSubstr("saw 4 GETATTR"));
  EXPECT_THAT(problem, HasSubstr("the table says 3"));
  EXPECT_THAT(problem, HasSubstr("remove it"));
  EXPECT_EQ(spinups, 1);
}

TEST(SpinupRatchetNfsTest, ACallThatWentAwayMustBeTakenOutOfTheTable) {
  Table table = *ParseTable("qemu-nfs.ext4.relatime.w01-made.nfs-GETATTR 3\n");
  int spinups = 0;
  EXPECT_THAT(JudgeWindow(kNfsPrefix, false, WithOps({{"GETATTR", 2}}), table,
                          &spinups),
              HasSubstr("lower the row to `qemu-nfs.ext4.relatime.w01-made."
                        "nfs-GETATTR 2`"));
  Table gone = *ParseTable("qemu-nfs.ext4.relatime.w01-made.nfs-GETATTR 3\n");
  EXPECT_THAT(JudgeWindow(kNfsPrefix, false, WithOps({}), gone, &spinups),
              HasSubstr("saw 0 GETATTR"));
}

TEST(SpinupRatchetNfsTest, ANewOperationHasNoRowAndFails) {
  Table table;
  int spinups = 0;
  EXPECT_THAT(JudgeWindow(kNfsPrefix, false, WithOps({{"DELEGRETURN", 1}}),
                          table, &spinups),
              HasSubstr("saw 1 DELEGRETURN"));
}

TEST(SpinupRatchetNfsTest, AKindOnlyOperationIgnoresTheCount) {
  Table table = *ParseTable("qemu-nfs.ext4.relatime.w01-made.nfs-READDIR 1\n");
  int spinups = 0;
  EXPECT_EQ(JudgeWindow(kNfsPrefix, false, WithOps({{"READDIR", 5}}), table,
                        &spinups),
            "");
}

TEST(SpinupRatchetNfsTest, TheRowToWriteIsExactForAnExactOperationOnly) {
  std::string key = "qemu-nfs.ext4.relatime.w01-made";
  EXPECT_EQ(OpRowToWrite(key, "GETATTR", 4), key + ".nfs-GETATTR 4");
  EXPECT_EQ(OpRowToWrite(key, "READDIR", 4), key + ".nfs-READDIR 1");
  EXPECT_THAT(ParseTable(OpRowToWrite(key, "READDIR", 4) + "\n").status(),
              IsOk());
}

TEST(SpinupRatchetNfsTest, AnAwakeWindowsOperationsAreShownNotJudged) {
  constexpr uint64_t kWriteCalls = 9;
  Observed window = WithOps({{"WRITE", kWriteCalls}});
  window.kind = Kind::kAwake;
  Table table;
  int spinups = 0;
  EXPECT_EQ(JudgeWindow(kNfsPrefix, false, window, table, &spinups), "");
  EXPECT_EQ(spinups, 0);
}

}  // namespace
}  // namespace dcfs
