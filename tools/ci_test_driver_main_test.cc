// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command's exits over the real host (tools/ci_test_driver_main.cc): what
// it writes goes to the process's own standard output and error, and a
// workspace it cannot enter ends it before the driver runs. Output and error
// come back together (CommandResult::output).
// WIFEXITED, WEXITSTATUS, WIFSIGNALED and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

// SIGINT and SIGTERM: include-cleaner looks for them in <signal.h>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header.
#include <signal.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/directories.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr char kTool[] = "/test/data/ci_test_driver_static";

// The tool with the test's own environment (it holds LLVM_PROFILE_FILE, which
// the coverage run reads the tool's profile from) less the workspace, and
// `env` added.
absl::StatusOr<CommandResult> Tool(const std::vector<std::string> &env,
                                   const std::vector<std::string> &flags) {
  std::vector<std::string> argv = {"env", "-u", "BUILD_WORKSPACE_DIRECTORY"};
  argv.insert(argv.end(), env.begin(), env.end());
  argv.emplace_back(kTool);
  argv.insert(argv.end(), flags.begin(), flags.end());
  ProcessRunner runner("/bin");
  return runner.Run(argv);
}

TEST(CiTestDriverMain, PrintedQueriesGoToStandardOutputWithExitZero) {
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({"PATH=/bin"}, {"--print-queries", "--sizes=small"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output, HasSubstr("attr(size, '^small$'"));
  EXPECT_THAT(result.output, Not(HasSubstr("test.sh:")));
}

TEST(CiTestDriverMain, AQueryThatCannotRunBazelSaysSoOnStandardError) {
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({"PATH=/nonexistent-ci-path"}, {"--shard=0/1", "--sizes=small"}));
  EXPECT_EQ(result.exit_code, 127) << result.output;
  EXPECT_THAT(result.output,
              HasSubstr("test.sh: the query for targets that depend on the "
                        "static analyzer failed"));
}

TEST(CiTestDriverMain, AWorkspaceThatCannotBeEnteredExitsOneNamingIt) {
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({"PATH=/bin", "BUILD_WORKSPACE_DIRECTORY=/nonexistent-ci-workspace"},
           {"--print-queries"}));
  EXPECT_EQ(result.exit_code, 1) << result.output;
  EXPECT_THAT(result.output, HasSubstr("test.sh:"));
  EXPECT_THAT(result.output, HasSubstr("/nonexistent-ci-workspace"));
  EXPECT_THAT(result.output, Not(HasSubstr("usage:")));
}

// With no Bazel to run, the logs are those of the job's last run.
TEST(CiTestDriverMain, TheLogsOfTheWorkspaceAreKeptAndCounted) {
  ASSERT_OK_AND_ASSIGN(std::string workspace,
                       syscalls::mkdtemp("/tmp/workspace.XXXXXX"));
  std::string test = workspace + "/bazel-testlogs/t";
  ASSERT_THAT(MakeDirectoryPath(test), IsOk());
  ASSERT_THAT(WriteStringToFile(test + "/test.log", "PASS\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result,
                       Tool({"PATH=/nonexistent-ci-path",
                             "BUILD_WORKSPACE_DIRECTORY=" + workspace},
                            {"--targets=//t"}));
  EXPECT_EQ(result.exit_code, 127) << result.output;
  EXPECT_THAT(result.output,
              HasSubstr("accelerator: 1 of 1 test logs show no TCG fallback"));
  EXPECT_THAT(
      ReadFileToString(workspace + "/ci-test-logs/__targets___t/t/test.log"),
      IsOkAndHolds("PASS\n"));
  RemoveAll(workspace);
}

TEST(CiTestDriverMain, CoverageIsADriverOfItsOwn) {
  ASSERT_OK_AND_ASSIGN(CommandResult result,
                       Tool({"PATH=/nonexistent-ci-path"}, {"--coverage"}));
  EXPECT_EQ(result.exit_code, 1) << result.output;
  EXPECT_THAT(result.output, HasSubstr("coverage: "));
}

constexpr char kSignalChild[] = "/test/data/ci_signal_child";

// The driver, started with its standard error a pipe that the test reads, and
// the tools/bazel of its checkout the ci_signal_child.
struct RunningDriver {
  pid_t pid;
  FileDescriptor standard_error;  // the read end
};

absl::StatusOr<RunningDriver> StartDriverOverSignalChild(bool child_dies) {
  ASSIGN_OR_RETURN(std::string directory,
                   syscalls::mkdtemp("/tmp/signal-path.XXXXXX"));
  RETURN_IF_ERROR(MakeDirectory(directory + "/tools"));
  RETURN_IF_ERROR(syscalls::symlink(kSignalChild, directory + "/tools/bazel"));
  ASSIGN_OR_RETURN(auto pipe, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  std::vector<std::string> argv = {"env",
                                   "BUILD_WORKSPACE_DIRECTORY=" + directory};
  if (child_dies) argv.emplace_back("CI_SIGNAL_CHILD_DIES=1");
  argv.emplace_back(kTool);
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (syscalls::dup2(pipe.second, STDERR_FILENO).ok()) {
      syscalls::execv("/bin/env", argv).IgnoreError();
    }
    // The status of a shell that could not run a command (bash(1)).
    constexpr int kNotRun = 127;
    syscalls::_exit(kNotRun);
  }
  return RunningDriver{.pid = pid, .standard_error = std::move(pipe.first)};
}

// What the driver and its child write, once the child says it is ready and
// `signal` has been sent to the driver; and how the driver ended.
struct SignalledRun {
  std::string output;
  int wait_status;
};

absl::StatusOr<SignalledRun> SignalTheDriver(int signal, bool child_dies) {
  ASSIGN_OR_RETURN(RunningDriver driver,
                   StartDriverOverSignalChild(child_dies));
  std::string output;
  // The child says "ready" once it waits for the signal; reads end at the
  // newline, or at the end of the driver's output if it never comes.
  while (!output.ends_with("ready\n")) {
    char byte = 0;
    ASSIGN_OR_RETURN(size_t got, BackingRead(driver.standard_error, &byte, 1));
    if (got == 0) break;
    output.push_back(byte);
  }
  RETURN_IF_ERROR(syscalls::kill(driver.pid, signal));
  ASSIGN_OR_RETURN(std::string rest, ReadAll(driver.standard_error));
  output += rest;
  SignalledRun run{.output = output, .wait_status = 0};
  RETURN_IF_ERROR(syscalls::waitpid(driver.pid, &run.wait_status, 0).status());
  return run;
}

// GitHub ends a step that times out by signalling only the step's process;
// the driver passes the signal to the gate it runs, and ends as the gate does.
TEST(CiTestDriverMain, ASigtermToTheDriverReachesTheProgramItRuns) {
  ASSERT_OK_AND_ASSIGN(SignalledRun run, SignalTheDriver(SIGTERM, false));
  EXPECT_THAT(run.output, HasSubstr("signal 15\n"));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 42);
}

TEST(CiTestDriverMain, ASigintToTheDriverReachesTheProgramItRuns) {
  ASSERT_OK_AND_ASSIGN(SignalledRun run, SignalTheDriver(SIGINT, false));
  EXPECT_THAT(run.output, HasSubstr("signal 2\n"));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 42);
}

// A program the signal kills ends the driver with 128 plus the signal, as a
// shell reports it.
TEST(CiTestDriverMain, AProgramThatDiesOfTheSignalEndsTheDriverAs128PlusIt) {
  ASSERT_OK_AND_ASSIGN(SignalledRun run, SignalTheDriver(SIGTERM, true));
  EXPECT_THAT(run.output, HasSubstr("signal 15\n"));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.output;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 128 + SIGTERM);
}

}  // namespace
}  // namespace dcfs
