// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command line of bench/dcfs_bench (bench/flags.h, bench/helper.h,
// bench/error_reporter.h): the flags it owns are taken out of argv, a number
// that is not one is a usage error that names it, the helper subcommands are
// run in process, and a benchmark that failed is named on standard error.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bench/error_reporter.h"
#include "bench/flags.h"
#include "bench/helper.h"
#include "bench/tree.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// chosen: the first of four distinct numbers given to the four number flags.
constexpr uint64_t kFirstEntries = 5;

// Takes the flags of `args` into `config` as main does, in order; the
// arguments that are not ours are left in `left`. False for the first bad one.
bool TakeAll(BenchConfig &config, const std::vector<std::string> &args,
             std::vector<std::string> *left) {
  for (const std::string &arg : args) {
    BenchFlag taken = TakeBenchFlag(config, arg);
    if (taken == BenchFlag::kBad) return false;
    if (taken == BenchFlag::kNotOurs) left->push_back(arg);
  }
  return true;
}

TEST(BenchFlagsTest, EveryFlagOfTheFileIsTaken) {
  BenchConfig config;
  std::vector<std::string> left;
  ASSERT_TRUE(TakeAll(config,
                      {"--dcfs=/x/dcfs", "--src=/s", "--benchmark_filter=Stat",
                       "--slow_src=/slow", "--mnt_dir=/m", "--cache_dir=/c",
                       "--dcfs_flags=--v=2,,--w", "--smoke", "--entries=5",
                       "--slow_entries=6", "--big=7", "--dirty=8", "extra"},
                      &left));
  EXPECT_EQ(config.dcfs, "/x/dcfs");
  EXPECT_EQ(config.src, "/s");
  EXPECT_EQ(config.slow_src, "/slow");
  EXPECT_EQ(config.mnt_dir, "/m");
  EXPECT_EQ(config.cache_dir, "/c");
  EXPECT_THAT(config.dcfs_flags, ElementsAre("--v=2", "--w"));
  EXPECT_TRUE(config.smoke);
  EXPECT_EQ(config.entries, kFirstEntries);
  EXPECT_EQ(config.slow_entries, kFirstEntries + 1);
  EXPECT_EQ(config.big, kFirstEntries + 2);
  EXPECT_EQ(config.dirty, kFirstEntries + 3);
  // What is not ours stays, in order, for google/benchmark.
  EXPECT_THAT(left, ElementsAre("--benchmark_filter=Stat", "extra"));
}

TEST(BenchFlagsTest, TheDefaultsStandWhenNoFlagIsGiven) {
  BenchConfig config;
  EXPECT_EQ(config.dcfs, "/bin/dcfs");
  EXPECT_EQ(config.entries, kDefaultEntries);
  EXPECT_FALSE(config.smoke);
  EXPECT_THAT(config.dcfs_flags, IsEmpty());
}

TEST(BenchFlagsTest, ABareFlagOrAFlagOfALongerNameIsNotAValue) {
  // `--smoke` alone takes it; `--smokes` and `-smoke` are not it.
  BenchConfig config;
  std::vector<std::string> left;
  ASSERT_TRUE(TakeAll(
      config, {"--smoke", "--smokes=1", "-smoke", "--entriesx=3"}, &left));
  EXPECT_TRUE(config.smoke);
  EXPECT_THAT(left, ElementsAre("--smokes=1", "-smoke", "--entriesx=3"));
}

TEST(BenchFlagsTest, ANumberThatIsNotOneIsRefusedAndNamed) {
  for (std::string_view flag : {"entries", "slow_entries", "big", "dirty"}) {
    for (std::string_view value :
         {"=12x", "", "=-1", "=99999999999999999999"}) {
      BenchConfig config;
      std::vector<std::string> left;
      testing::internal::CaptureStderr();
      bool ok = TakeAll(config, {absl::StrCat("--", flag, value)}, &left);
      std::string error = testing::internal::GetCapturedStderr();
      EXPECT_FALSE(ok) << flag << value;
      EXPECT_THAT(error, HasSubstr(absl::StrCat("--", flag))) << flag << value;
    }
  }
}

TEST(BenchHelperTest, ArgumentsThatAreNoHelperAreNotRun) {
  EXPECT_EQ(RunBenchHelper({"dcfs_bench"}), std::nullopt);
  EXPECT_EQ(RunBenchHelper({"dcfs_bench", "mktree", "/r", "1"}), std::nullopt);
  EXPECT_EQ(RunBenchHelper({"dcfs_bench", "other", "a", "b", "c"}),
            std::nullopt);
}

TEST(BenchHelperTest, MktreeMakesTheTreeAndSaysSoWhenItCannot) {
  absl::StatusOr<std::string> root = ScriptNewDirectory("bench_tree");
  ASSERT_THAT(root, IsOk());
  EXPECT_EQ(RunBenchHelper({"dcfs_bench", "mktree", *root, "3", "2"}), 0);
  EXPECT_THAT(syscalls::stat(absl::StrCat(*root, "/", BenchEntryPath(2))),
              IsOk());
  testing::internal::CaptureStderr();
  EXPECT_EQ(RunBenchHelper({"dcfs_bench", "mktree", "/nonexistent", "3", "2"}),
            1);
  testing::internal::GetCapturedStderr();
}

TEST(BenchHelperTest, ANumberThatIsNotOneIsAUsageError) {
  testing::internal::CaptureStderr();
  EXPECT_EQ(RunBenchHelper({"dcfs_bench", "mktree", "/r", "many", "2"}),
            kBenchUsageStatus);
  EXPECT_EQ(RunBenchHelper({"dcfs_bench", "mktree", "/r", "2", "-1"}),
            kBenchUsageStatus);
  EXPECT_EQ(RunBenchHelper({"dcfs_bench", "dm-delay", "n", "/d", "slow"}),
            kBenchUsageStatus);
  std::string error = testing::internal::GetCapturedStderr();
  EXPECT_THAT(error, HasSubstr("mktree ENTRIES"));
  EXPECT_THAT(error, HasSubstr("mktree BIG"));
  EXPECT_THAT(error, HasSubstr("dm-delay MS"));
}

TEST(BenchHelperTest, ADelayDeviceOverAMissingDeviceIsNotMade) {
  testing::internal::CaptureStderr();
  EXPECT_EQ(
      RunBenchHelper({"dcfs_bench", "dm-delay", "n", "/nonexistent", "5"}), 1);
  EXPECT_THAT(testing::internal::GetCapturedStderr(),
              HasSubstr("open /nonexistent"));
}

TEST(BenchErrorsTest, EachFailedBenchmarkIsNamedAndFailsTheRun) {
  testing::internal::CaptureStderr();
  EXPECT_EQ(ReportBenchErrors({}), 0);
  EXPECT_THAT(testing::internal::GetCapturedStderr(), IsEmpty());
  testing::internal::CaptureStderr();
  EXPECT_EQ(ReportBenchErrors({"Stat/dcfs: operation failed"}), 1);
  EXPECT_THAT(testing::internal::GetCapturedStderr(),
              HasSubstr("dcfs_bench: benchmark failed: Stat/dcfs: operation "
                        "failed"));
}

}  // namespace
}  // namespace dcfs
