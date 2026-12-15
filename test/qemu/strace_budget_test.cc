// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of strace_budget_compare (guest/strace_lib.sh), the comparison of
// a count with its budget that run-qemu.sh holds a COST line to (it sources
// this file alone, as the test does). The awk
// program counts a `?` (a count that was not measured: the COST line prints it
// for a disk it found no device of) as 0, which is under every budget, so a
// budgeted field that was not measured must fail it. The library's other
// functions are tested by strace_lib_test.cc.
#include <sys/wait.h>

#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"

using ::dcfs::testonly::TestEnvironmentValue;

namespace {

using ::dcfs::testonly::Spawn;
using ::dcfs::testonly::SpawnResult;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

struct Result {
  int exit_status = -1;
  std::string output;
};

void Write(const std::string &path, const std::string &text) {
  std::ofstream(path) << text;
}

// Runs strace_budget_compare over `budgets` and `counts` (their contents) for
// the operation "//t:io", as run-qemu.sh's cost_hold does.
Result Compare(const std::string &budgets, const std::string &counts) {
  std::string dir = TestEnvironmentValue("TEST_TMPDIR");
  Write(dir + "/budgets", budgets);
  Write(dir + "/counts", counts);
  std::string script = absl::StrCat(
      ". ", TestEnvironmentValue("STRACE_LIB"), " && strace_budget_compare ",
      dir, "/budgets ", dir, "/counts //t:io io_budgets.txt 0");
  std::vector<std::string> argv = {"bash", "-c", script};
  absl::StatusOr<SpawnResult> spawned = Spawn("/bin/bash", argv);
  EXPECT_TRUE(spawned.ok()) << spawned.status();
  Result result;
  if (!spawned.ok()) return result;
  result.output = spawned->output;
  int status = spawned->wait_status;
  result.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  return result;
}

TEST(StraceBudgetTest, ACountWithinItsBudgetPasses) {
  Result result = Compare("//t:io reads 10\n", "reads 10\nwrites 99\n");
  EXPECT_EQ(result.exit_status, 0) << result.output;
  EXPECT_THAT(result.output, IsEmpty());
}

TEST(StraceBudgetTest, ACountPastItsBudgetFails) {
  Result result = Compare("//t:io reads 10\n", "reads 20\n");
  EXPECT_EQ(result.exit_status, 1);
  EXPECT_THAT(result.output, HasSubstr("//t:io reads: count rose from 10 to"));
}

TEST(StraceBudgetTest, ABudgetedCountThatWasNotMeasuredFails) {
  Result result = Compare("//t:io reads 10\n", "reads ?\nwrites 5\n");
  EXPECT_EQ(result.exit_status, 1) << result.output;
  EXPECT_THAT(result.output, HasSubstr("//t:io reads: no such count"));
  EXPECT_THAT(result.output, HasSubstr("not measured"));
}

TEST(StraceBudgetTest, AnUnbudgetedCountThatWasNotMeasuredIsNotChecked) {
  Result result =
      Compare("//t:io reads 10\n", "reads 3\nwrites ?\nflushes ?\n");
  EXPECT_EQ(result.exit_status, 0) << result.output;
}

TEST(StraceBudgetTest, AMeasuredZeroIsAMeasurement) {
  Result result = Compare("//t:io reads 10\n", "reads 0\n");
  EXPECT_EQ(result.exit_status, 0) << result.output;
}

TEST(StraceBudgetTest, ABudgetedCountThatIsNotANumberFails) {
  Result result = Compare("//t:io reads 10\n", "reads x1\n");
  EXPECT_EQ(result.exit_status, 1);
  EXPECT_THAT(result.output, HasSubstr("not measured"));
}

}  // namespace
