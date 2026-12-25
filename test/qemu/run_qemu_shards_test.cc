// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// scripts/run-qemu.sh under Bazel test sharding (qemu_cc_test's shard_count):
// the run says to Bazel that it supports sharding, carries its shard into the
// guest, passes with a shard that has no case, compares skips for the cases of
// its own shard only, and names its shard in its verdict. A fake qemu
// (fake_qemu.cc) prints the canned logs.
// Environment, from BUILD.bazel: RUN_QEMU, FAKE_QEMU.
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs {
namespace {

constexpr std::string_view kUnitPassed =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\nDCFS-TEST-EXIT=0\n";
constexpr std::string_view kMismatch =
    "skipped checks differ from expected_skips";

// Shard counts and indexes the cases use.
constexpr int kThreeShards = 3;
constexpr int kFiveShards = 5;
constexpr int kLastOfFive = 4;
// A filter that makes the kernel line longer than x86's 2048 bytes, and one
// that leaves it shorter.
constexpr int kPastTheCommandLine = 2100;
constexpr int kWithinTheCommandLine = 1700;

class RunQemuShardsTest : public RunQemuFake {
 protected:
  // The environment of shard `index` of `total`, as Bazel gives a test.
  void Shard(int index, int total) {
    status_file_ = work_ / "shard_status";
    env_ =
        absl::StrCat("TEST_TOTAL_SHARDS=", total, " TEST_SHARD_INDEX=", index,
                     " TEST_SHARD_STATUS_FILE=", status_file_.string(),
                     " FAKE_QEMU_ARGS=", work_.string(), "/qemu_args ");
  }

  std::string QemuArguments() {
    std::ifstream in(work_ / "qemu_args");
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }

  std::filesystem::path status_file_;
};

// A gtest case of this shard, as the console prints it.
std::string Ran(std::string_view name) {
  return absl::StrCat("[ RUN      ] ", name, "\n[       OK ] ", name,
                      " (1 ms)\n");
}

TEST_F(RunQemuShardsTest, AShardedRunTellsBazelItSupportsShardingAndPasses) {
  Shard(1, kThreeShards);
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(std::filesystem::exists(status_file_)) << out;
}

TEST_F(RunQemuShardsTest, TheGuestIsGivenItsShardAsGtestsVariables) {
  Shard(1, kThreeShards);
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  std::string args = QemuArguments();
  EXPECT_TRUE(absl::StrContains(args, " GTEST_TOTAL_SHARDS=3")) << args;
  EXPECT_TRUE(absl::StrContains(args, " GTEST_SHARD_INDEX=1")) << args;
}

TEST_F(RunQemuShardsTest, AnUnshardedRunTouchesNothingAndGivesNoShard) {
  env_ = absl::StrCat("FAKE_QEMU_ARGS=", work_.string(), "/qemu_args ");
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(QemuArguments(), "GTEST_")) << out;
  EXPECT_FALSE(absl::StrContains(out, "shard")) << out;
}

// Bazel's own value for a test that is not sharded.
TEST_F(RunQemuShardsTest, ZeroShardsIsNoSharding) {
  env_ = absl::StrCat("TEST_TOTAL_SHARDS=0 FAKE_QEMU_ARGS=", work_.string(),
                      "/qemu_args ");
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(QemuArguments(), "GTEST_")) << out;
}

// More shards than cases: gtest runs nothing in the last shards and exits 0.
TEST_F(RunQemuShardsTest, AShardThatRunsNoCaseStillPasses) {
  Shard(kLastOfFive, kFiveShards);
  int status = -1;
  std::string out =
      Run("--unit",
          absl::StrCat("[==========] Running 0 tests from 0 test suites.\n"
                       "[==========] 0 tests from 0 test suites ran. (0 ms "
                       "total)\n[  PASSED  ] 0 tests.\n",
                       kUnitPassed),
          &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS (")) << out;
  EXPECT_TRUE(absl::StrContains(out, "shard 5/5")) << out;
  EXPECT_TRUE(std::filesystem::exists(status_file_)) << out;
}

TEST_F(RunQemuShardsTest, TheVerdictOfAPassNamesTheShardAsOneBasedOfTotal) {
  Shard(1, kFiveShards);
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS (")) << out;
  EXPECT_TRUE(absl::StrContains(out, "shard 2/5")) << out;
}

TEST_F(RunQemuShardsTest, TheVerdictOfAFailureNamesTheShard) {
  Shard(0, 2);
  int status = -1;
  std::string out = Run("--unit", "DCFS-TEST-EXIT=1\n", &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: FAIL (")) << out;
  EXPECT_TRUE(absl::StrContains(out, "shard 1/2")) << out;
}

// The check the listed case belongs to is in another shard: this one never
// started it.
TEST_F(RunQemuShardsTest, AListedCaseOfAnotherShardIsNotAMissingSkip) {
  Shard(0, 2);
  flags_ = "--expected-skips=A.Skips ";
  int status = -1;
  std::string out =
      Run("--unit", absl::StrCat(Ran("B.Runs"), kUnitPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(out, "not skipped")) << out;
}

TEST_F(RunQemuShardsTest, AListedCaseThisShardRanAndPassedStillFails) {
  Shard(0, 2);
  flags_ = "--expected-skips=A.Skips ";
  int status = -1;
  std::string out =
      Run("--unit", absl::StrCat(Ran("A.Skips"), kUnitPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, kMismatch)) << out;
  EXPECT_TRUE(
      absl::StrContains(out, "in expected_skips but not skipped: A.Skips"))
      << out;
}

TEST_F(RunQemuShardsTest, AListedCaseThisShardRanAndSkippedPasses) {
  Shard(0, 2);
  flags_ = "--expected-skips=A.Skips ";
  int status = -1;
  std::string out =
      Run("--unit",
          absl::StrCat("[ RUN      ] A.Skips\n[  SKIPPED ] A.Skips (1 ms)\n",
                       kUnitPassed),
          &status);
  EXPECT_EQ(status, 0) << out;
}

TEST_F(RunQemuShardsTest, AnUnlistedSkipOfThisShardStillFails) {
  Shard(0, 2);
  flags_ = "--expected-skips=A.Skips ";
  int status = -1;
  std::string out =
      Run("--unit",
          absl::StrCat("[ RUN      ] B.Skips\n[  SKIPPED ] B.Skips (1 ms)\n",
                       kUnitPassed),
          &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "not in expected_skips: B.Skips")) << out;
}

// A name with no RUN line is another shard's only in a sharded run: an
// unsharded run that never started a listed case still fails.
TEST_F(RunQemuShardsTest, WithoutShardsAListedCaseThatNeverRanStillFails) {
  flags_ = "--expected-skips=A.Skips ";
  int status = -1;
  std::string out =
      Run("--unit", absl::StrCat(Ran("B.Runs"), kUnitPassed), &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(
      absl::StrContains(out, "in expected_skips but not skipped: A.Skips"))
      << out;
}

TEST_F(RunQemuShardsTest, AMayPassCaseOfAnotherShardIsNotReported) {
  Shard(0, 2);
  flags_ = "--expected-skips=?A.Maybe ";
  int status = -1;
  std::string out =
      Run("--unit", absl::StrCat(Ran("B.Runs"), kUnitPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(out, "did not skip")) << out;
}

TEST_F(RunQemuShardsTest, AMayPassCaseThatRanAndPassedPassesAndIsReported) {
  Shard(0, 2);
  flags_ = "--expected-skips=?A.Maybe ";
  int status = -1;
  std::string out =
      Run("--unit", absl::StrCat(Ran("A.Maybe"), kUnitPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(
      absl::StrContains(out, "listed as may pass, and did not skip: A.Maybe"))
      << out;
}

TEST_F(RunQemuShardsTest, AShardIndexOutsideTheCountIsRefused) {
  Shard(kThreeShards, kThreeShards);
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(
      out, "TEST_SHARD_INDEX is not a shard of TEST_TOTAL_SHARDS=3"))
      << out;
  EXPECT_TRUE(std::filesystem::exists(status_file_)) << out;
}

// `bazel test --test_filter` (F1560): Bazel's TESTBRIDGE_TEST_ONLY.
TEST_F(RunQemuShardsTest, ATestFilterIsGivenToTheGuestAsGtestsVariable) {
  env_ = absl::StrCat("TESTBRIDGE_TEST_ONLY='A.B:C.*-C.D' FAKE_QEMU_ARGS=",
                      work_.string(), "/qemu_args ");
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(QemuArguments(), " GTEST_FILTER=A.B:C.*-C.D"))
      << QemuArguments();
}

TEST_F(RunQemuShardsTest, NoTestFilterGivesTheGuestNoFilter) {
  env_ = absl::StrCat("FAKE_QEMU_ARGS=", work_.string(), "/qemu_args ");
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(QemuArguments(), "GTEST_FILTER"));
}

TEST_F(RunQemuShardsTest, ATestFilterTheKernelLineCannotCarryIsRefused) {
  env_ = "TESTBRIDGE_TEST_ONLY='A.B C.D' ";
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "--test_filter")) << out;
}

// x86's COMMAND_LINE_SIZE is 2048 with the NUL (Linux v6.18
// arch/x86/include/asm/setup.h): QEMU's -append takes a longer line and the
// kernel cuts it without a word, so a long filter would be run cut short.
TEST_F(RunQemuShardsTest, ABootLineTheKernelWouldCutIsRefused) {
  env_ = absl::StrCat("TESTBRIDGE_TEST_ONLY=A.",
                      std::string(kPastTheCommandLine, 'B'),
                      " FAKE_QEMU_ARGS=", work_.string(), "/qemu_args ");
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "COMMAND_LINE_SIZE")) << out;
  EXPECT_EQ(QemuArguments(), "") << "QEMU was started";
}

// The boundary itself is pressure_probe_test's.
TEST_F(RunQemuShardsTest, ALongBootLineThatFitsIsKept) {
  env_ = absl::StrCat("TESTBRIDGE_TEST_ONLY=A.",
                      std::string(kWithinTheCommandLine, 'B'),
                      " FAKE_QEMU_ARGS=", work_.string(), "/qemu_args ");
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
}

TEST_F(RunQemuShardsTest, ATestFilterOnAScriptGuestIsRefused) {
  env_ = "TESTBRIDGE_TEST_ONLY=A.B ";
  int status = -1;
  std::string out = Run("boot.sh", "ALL-TESTS-PASSED\n", &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "--test_filter")) << out;
  EXPECT_TRUE(absl::StrContains(out, "script")) << out;
}

TEST_F(RunQemuShardsTest, AMissingProbeIsNamedBeforeTheShardIsAsked) {
  env_ = "DCFS_PRESSURE_PROBE= ";
  int status = -1;
  std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "DCFS_PRESSURE_PROBE: must be set"))
      << out;
}

}  // namespace
}  // namespace dcfs
