// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command line of bench/dcfs_bench: a number that is not one is a usage
// error (exit status 2, before anything is made or mounted), for its flags and
// for the arguments of its helper subcommands. DCFS_BENCH is the binary.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr int kUsageStatus = 2;

ScriptOutcome RunBench(const std::vector<std::string> &arguments) {
  absl::StatusOr<ScriptOutcome> run =
      RunScript(ScriptPathFromEnv("DCFS_BENCH"), arguments);
  EXPECT_THAT(run, IsOk());
  return run.ok() ? *run : ScriptOutcome{.exit_code = -1};
}

TEST(DcfsBenchArgsTest, AFlagThatIsNotANumberIsAUsageErrorNamingIt) {
  for (std::string_view flag : {"entries", "slow_entries", "big", "dirty"}) {
    ScriptOutcome outcome = RunBench({absl::StrCat("--", flag, "=12x")});
    EXPECT_EQ(outcome.exit_code, kUsageStatus) << flag;
    EXPECT_THAT(outcome.output, HasSubstr(absl::StrCat("--", flag))) << flag;
    EXPECT_THAT(outcome.output, HasSubstr("12x")) << flag;
  }
}

// A flag of google/benchmark is left for it, not taken for a bad one of ours:
// the arguments after it are still read.
TEST(DcfsBenchArgsTest, AFlagOfTheBenchmarkLibraryIsPassedOver) {
  ScriptOutcome outcome = RunBench({"--benchmark_filter=Stat", "--big=12x"});
  EXPECT_EQ(outcome.exit_code, kUsageStatus);
  EXPECT_THAT(outcome.output, HasSubstr("--big"));
  EXPECT_THAT(outcome.output, Not(HasSubstr("benchmark_filter")));
}

TEST(DcfsBenchArgsTest, TheMktreeCountsMustBeNumbers) {
  EXPECT_EQ(RunBench({"mktree", "/nonexistent/root", "many", "5"}).exit_code,
            kUsageStatus);
  ScriptOutcome outcome = RunBench({"mktree", "/nonexistent/root", "5", "-1"});
  EXPECT_EQ(outcome.exit_code, kUsageStatus);
  EXPECT_THAT(outcome.output, HasSubstr("-1"));
}

TEST(DcfsBenchArgsTest, TheDelayMustBeAnIntThatFits) {
  for (std::string_view delay : {"slow", "-", "99999999999"}) {
    ScriptOutcome outcome =
        RunBench({"dm-delay", "name", "/dev/null", std::string(delay)});
    EXPECT_EQ(outcome.exit_code, kUsageStatus) << delay;
    EXPECT_THAT(outcome.output, HasSubstr(std::string(delay))) << delay;
  }
}

}  // namespace
}  // namespace dcfs
