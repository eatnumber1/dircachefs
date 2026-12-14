// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// scripts/run-qemu.sh under Bazel test sharding (qemu_cc_test's shard_count):
// the run says to Bazel that it supports sharding, carries its shard into the
// guest, passes with a shard that has no case, compares skips for the cases of
// its own shard only, names its shard in its verdict, and refuses a target
// that has budget lines. A fake qemu (fake_qemu.cc) prints the canned logs.
// Environment, from BUILD.bazel: RUN_QEMU, FAKE_QEMU, STRACE_LIB.
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs::testonly {
namespace {

constexpr std::string_view kUnitPassed =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\nDCFS-TEST-EXIT=0\n";
constexpr std::string_view kMismatch =
    "skipped checks differ from expected_skips";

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
    return std::string(std::istreambuf_iterator<char>(in), {});
  }

  std::filesystem::path status_file_;
};

// A gtest case of this shard, as the console prints it.
std::string Ran(std::string_view name) {
  return absl::StrCat("[ RUN      ] ", name, "\n[       OK ] ", name,
                      " (1 ms)\n");
}

TEST_F(RunQemuShardsTest, AShardedRunTellsBazelItSupportsShardingAndPasses) {
  Shard(1, 3);
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(std::filesystem::exists(status_file_)) << out;
}

TEST_F(RunQemuShardsTest, TheGuestIsGivenItsShardAsGtestsVariables) {
  Shard(1, 3);
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  const std::string args = QemuArguments();
  EXPECT_TRUE(absl::StrContains(args, " GTEST_TOTAL_SHARDS=3")) << args;
  EXPECT_TRUE(absl::StrContains(args, " GTEST_SHARD_INDEX=1")) << args;
}

TEST_F(RunQemuShardsTest, AnUnshardedRunTouchesNothingAndGivesNoShard) {
  env_ = absl::StrCat("FAKE_QEMU_ARGS=", work_.string(), "/qemu_args ");
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(QemuArguments(), "GTEST_")) << out;
  EXPECT_FALSE(absl::StrContains(out, "shard")) << out;
}

// Bazel's own value for a test that is not sharded.
TEST_F(RunQemuShardsTest, ZeroShardsIsNoSharding) {
  env_ = absl::StrCat("TEST_TOTAL_SHARDS=0 FAKE_QEMU_ARGS=", work_.string(),
                      "/qemu_args ");
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(QemuArguments(), "GTEST_")) << out;
}

// More shards than cases: gtest runs nothing in the last shards and exits 0.
TEST_F(RunQemuShardsTest, AShardThatRunsNoCaseStillPasses) {
  Shard(4, 5);
  int status = -1;
  const std::string out =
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
  Shard(1, 5);
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: PASS (")) << out;
  EXPECT_TRUE(absl::StrContains(out, "shard 2/5")) << out;
}

TEST_F(RunQemuShardsTest, TheVerdictOfAFailureNamesTheShard) {
  Shard(0, 2);
  int status = -1;
  const std::string out = Run("--unit", "DCFS-TEST-EXIT=1\n", &status);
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
  const std::string out =
      Run("--unit", absl::StrCat(Ran("B.Runs"), kUnitPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(out, "not skipped")) << out;
}

TEST_F(RunQemuShardsTest, AListedCaseThisShardRanAndPassedStillFails) {
  Shard(0, 2);
  flags_ = "--expected-skips=A.Skips ";
  int status = -1;
  const std::string out =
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
  const std::string out =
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
  const std::string out =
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
  const std::string out =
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
  const std::string out =
      Run("--unit", absl::StrCat(Ran("B.Runs"), kUnitPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_FALSE(absl::StrContains(out, "did not skip")) << out;
}

TEST_F(RunQemuShardsTest, AMayPassCaseThatRanAndPassedPassesAndIsReported) {
  Shard(0, 2);
  flags_ = "--expected-skips=?A.Maybe ";
  int status = -1;
  const std::string out =
      Run("--unit", absl::StrCat(Ran("A.Maybe"), kUnitPassed), &status);
  EXPECT_EQ(status, 0) << out;
  EXPECT_TRUE(
      absl::StrContains(out, "listed as may pass, and did not skip: A.Maybe"))
      << out;
}

// A target's budget lines are for the whole target; a shard has a share of
// its work, so the comparison would be wrong in every shard.
TEST_F(RunQemuShardsTest, AShardedTargetWithABudgetLineIsRefused) {
  Shard(0, 2);
  std::ofstream(work_ / "io_budgets.txt") << "//t:io reads 50\n";
  env_ = absl::StrCat(env_, "TEST_TARGET=//t:io ");
  flags_ = absl::StrCat("--io-budgets ", work_.string(), "/io_budgets.txt ");
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "//t:io has budget lines")) << out;
  EXPECT_TRUE(absl::StrContains(out, "shard_count")) << out;
  // Bazel is told the runner supports sharding, so it reports this refusal.
  EXPECT_TRUE(std::filesystem::exists(status_file_)) << out;
}

TEST_F(RunQemuShardsTest, ACpuBudgetLineRefusesAShardedTargetToo) {
  Shard(0, 2);
  std::ofstream(work_ / "cpu_budgets.txt") << "//t:cpu cpu_us 5000\n";
  env_ = absl::StrCat(env_, "TEST_TARGET=//t:cpu ");
  flags_ = absl::StrCat("--cpu-budgets ", work_.string(), "/cpu_budgets.txt ");
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out,
                                "//t:cpu has budget lines in "
                                "cpu_budgets.txt"))
      << out;
  EXPECT_TRUE(std::filesystem::exists(status_file_)) << out;
}

TEST_F(RunQemuShardsTest, ARunWithNoTargetNameIsNotRefusedForBudgets) {
  Shard(0, 2);
  std::ofstream(work_ / "io_budgets.txt") << "//t:io reads 50\n";
  env_ = absl::StrCat(env_, "env -u TEST_TARGET ");
  flags_ = absl::StrCat(
      "--budget-lib ", std::filesystem::absolute(getenv("STRACE_LIB")).string(),
      " --io-budgets ", work_.string(), "/io_budgets.txt ");
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
}

TEST_F(RunQemuShardsTest, AShardIndexOutsideTheCountIsRefused) {
  Shard(3, 3);
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(
      out, "TEST_SHARD_INDEX is not a shard of TEST_TOTAL_SHARDS=3"))
      << out;
  EXPECT_TRUE(std::filesystem::exists(status_file_)) << out;
}

TEST_F(RunQemuShardsTest, AMissingProbeIsNamedBeforeTheShardIsAsked) {
  env_ = "DCFS_PRESSURE_PROBE= ";
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "DCFS_PRESSURE_PROBE: must be set"))
      << out;
}

TEST_F(RunQemuShardsTest, ABudgetLineOfAnotherTargetDoesNotRefuseAShard) {
  Shard(0, 2);
  std::ofstream(work_ / "io_budgets.txt") << "//t:io_more reads 50\n";
  env_ = absl::StrCat(env_, "TEST_TARGET=//t:io ");
  flags_ = absl::StrCat(
      "--budget-lib ", std::filesystem::absolute(getenv("STRACE_LIB")).string(),
      " --io-budgets ", work_.string(), "/io_budgets.txt ");
  int status = -1;
  const std::string out = Run("--unit", kUnitPassed, &status);
  EXPECT_EQ(status, 0) << out;
}

}  // namespace
}  // namespace dcfs::testonly
