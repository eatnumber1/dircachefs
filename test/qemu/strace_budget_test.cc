// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of strace_budget_compare (guest/strace_lib.sh), the comparison of
// a count with its budget that run-qemu.sh holds a COST line to (it sources
// this file alone, as the test does). The awk
// program counts a `?` (a count that was not measured: the COST line prints it
// for a disk it found no device of) as 0, which is under every budget, so a
// budgeted field that was not measured must fail it. The library's other
// functions are tested by strace_lib_test.cc.
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

struct Result {
  int exit_status = -1;
  std::string output;
};

std::string Path(const char *variable) {
  const char *value = getenv(variable);
  return value == nullptr ? "" : value;
}

void Write(const std::string &path, const std::string &text) {
  std::ofstream(path) << text;
}

// Runs strace_budget_compare over `budgets` and `counts` (their contents) for
// the operation "//t:io", as run-qemu.sh's cost_hold does; `report_only` is the
// words of the kinds it passes as not to be compared.
Result Compare(const std::string &budgets, const std::string &counts,
               const std::string &report_only = "") {
  const std::string dir = Path("TEST_TMPDIR");
  Write(dir + "/budgets", budgets);
  Write(dir + "/counts", counts);
  const std::string script =
      absl::StrCat(". ", Path("STRACE_LIB"), " && strace_budget_compare ", dir,
                   "/budgets ", dir, "/counts //t:io io_budgets.txt 0 '", report_only,
                   "'");
  int pipe_fds[2];
  EXPECT_EQ(pipe(pipe_fds), 0);
  const pid_t pid = fork();
  if (pid == 0) {
    dup2(pipe_fds[1], 1);
    dup2(pipe_fds[1], 2);
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    execl("/bin/bash", "bash", "-c", script.c_str(), nullptr);
    _exit(127);
  }
  close(pipe_fds[1]);
  Result result;
  char buffer[4096];
  ssize_t count;
  while ((count = read(pipe_fds[0], buffer, sizeof buffer)) > 0) {
    result.output.append(buffer, count);
  }
  close(pipe_fds[0]);
  int status = 0;
  EXPECT_EQ(waitpid(pid, &status, 0), pid);
  result.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  return result;
}

TEST(StraceBudgetTest, ACountWithinItsBudgetPasses) {
  const Result result = Compare("//t:io reads 10\n", "reads 10\nwrites 99\n");
  EXPECT_EQ(result.exit_status, 0) << result.output;
  EXPECT_THAT(result.output, IsEmpty());
}

TEST(StraceBudgetTest, ACountPastItsBudgetFails) {
  const Result result = Compare("//t:io reads 10\n", "reads 20\n");
  EXPECT_EQ(result.exit_status, 1);
  EXPECT_THAT(result.output, HasSubstr("//t:io reads: count rose from 10 to"));
}

TEST(StraceBudgetTest, ABudgetedCountThatWasNotMeasuredFails) {
  const Result result = Compare("//t:io reads 10\n", "reads ?\nwrites 5\n");
  EXPECT_EQ(result.exit_status, 1) << result.output;
  EXPECT_THAT(result.output, HasSubstr("//t:io reads: no such count"));
  EXPECT_THAT(result.output, HasSubstr("not measured"));
}

TEST(StraceBudgetTest, AnUnbudgetedCountThatWasNotMeasuredIsNotChecked) {
  const Result result =
      Compare("//t:io reads 10\n", "reads 3\nwrites ?\nflushes ?\n");
  EXPECT_EQ(result.exit_status, 0) << result.output;
}

TEST(StraceBudgetTest, AMeasuredZeroIsAMeasurement) {
  const Result result = Compare("//t:io reads 10\n", "reads 0\n");
  EXPECT_EQ(result.exit_status, 0) << result.output;
}

TEST(StraceBudgetTest, ABudgetedCountThatIsNotANumberFails) {
  const Result result = Compare("//t:io reads 10\n", "reads x1\n");
  EXPECT_EQ(result.exit_status, 1);
  EXPECT_THAT(result.output, HasSubstr("not measured"));
}

TEST(StraceBudgetTest, AReportOnlyKindIsNotComparedWhateverItsLine) {
  const Result result =
      Compare("//t:io reads 10\n//t:io daemon_steps 5\n",
              "reads 5000\ndaemon_steps 5\n", "reads writes");
  EXPECT_EQ(result.exit_status, 0) << result.output;
  EXPECT_THAT(result.output, IsEmpty());
}

TEST(StraceBudgetTest, AReportOnlyKindThatWasNotMeasuredIsNotRequired) {
  const Result result =
      Compare("//t:io reads 10\n//t:io daemon_steps 5\n",
              "reads ?\ndaemon_steps 5\n", "reads writes");
  EXPECT_EQ(result.exit_status, 0) << result.output;
}

TEST(StraceBudgetTest, ACountBesideReportOnlyKindsIsStillHeldExactly) {
  const Result result =
      Compare("//t:io reads 10\n//t:io daemon_steps 5\n",
              "reads 5000\ndaemon_steps 6\n", "reads writes");
  EXPECT_EQ(result.exit_status, 1);
  EXPECT_THAT(result.output,
              HasSubstr("//t:io daemon_steps: count rose from 5 to 6"));
  EXPECT_THAT(result.output, Not(HasSubstr("reads")));
}

}  // namespace
