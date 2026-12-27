// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/program_host.h"

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the names are defined here.
#include <signal.h>

#include <optional>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

class ChildProgramHostTest : public ::testing::Test {
 protected:
  // The signals that end a program, which this process does not take.
  static absl::StatusOr<FileDescriptor> Signals() {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    RETURN_IF_ERROR(syscalls::pthread_sigmask(SIG_BLOCK, mask));
    return syscalls::signalfd(mask);
  }

  static absl::StatusOr<ProgramOutcome> RunShell(
      std::string script,
      std::optional<absl::Duration> time_limit = std::nullopt,
      bool stdout_only = false) {
    ASSIGN_OR_RETURN(FileDescriptor signals, Signals());
    ChildProgramHost host(ScriptEnv("PATH"), signals);
    return host.Run({.argv = {"sh", "-c", std::move(script)},
                     .directory = "/",
                     .time_limit = time_limit,
                     .stdout_only = stdout_only});
  }
};

TEST_F(ChildProgramHostTest, GivesTheOutputAndTheExitCode) {
  ASSERT_OK_AND_ASSIGN(ProgramOutcome outcome,
                       RunShell("pwd; echo problem >&2; exit 3"));
  EXPECT_EQ(outcome.exit_code, 3);
  EXPECT_EQ(outcome.output, "/\nproblem\n");
  ASSERT_OK_AND_ASSIGN(outcome,
                       RunShell("echo out; echo problem >&2", std::nullopt,
                                /*stdout_only=*/true));
  EXPECT_EQ(outcome.output, "out\n");
}

TEST_F(ChildProgramHostTest, EndsAProgramThatTakesTooLong) {
  ASSERT_OK_AND_ASSIGN(ProgramOutcome outcome,
                       RunShell("sleep 1000", absl::Seconds(1)));
  EXPECT_EQ(outcome.exit_code, kOutOfTime);
  EXPECT_THAT(outcome.output, HasSubstr("out of time after 1s"));
  // Another exit code stays with a limit too.
  ASSERT_OK_AND_ASSIGN(outcome, RunShell("exit 3", absl::Seconds(1000)));
  EXPECT_EQ(outcome.exit_code, 3);
}

// timeout(1) had to kill it.
TEST_F(ChildProgramHostTest, AKilledProgramWithALimitIsOutOfTime) {
  ASSERT_OK_AND_ASSIGN(ProgramOutcome outcome,
                       RunShell("exit 137", absl::Seconds(1000)));
  EXPECT_EQ(outcome.exit_code, kOutOfTime);
}

TEST_F(ChildProgramHostTest, NeedsAProgramAndAPath) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor signals, Signals());
  ChildProgramHost host(ScriptEnv("PATH"), signals);
  EXPECT_THAT(host.Run({.argv = {}, .directory = "/"}),
              StatusIs(absl::StatusCode::kInternal));
  ChildProgramHost lost("/nonesuch", signals);
  EXPECT_FALSE(lost.Run({.argv = {"true"}, .directory = "/"}).ok());
}

TEST_F(ChildProgramHostTest, ASignalEndsOneProgramAndNotTheNext) {
  // Blocked first.
  ASSERT_THAT(Signals(), IsOk());
  ASSERT_THAT(syscalls::kill(syscalls::getpid(), SIGTERM), IsOk());
  EXPECT_THAT(RunShell("sleep 1000"), StatusIs(absl::StatusCode::kCancelled));
  // The next one cleans up.
  ASSERT_OK_AND_ASSIGN(ProgramOutcome outcome, RunShell("echo clean"));
  EXPECT_EQ(outcome.output, "clean\n");
}

TEST_F(ChildProgramHostTest, OutputOfProgramNamesAProgramThatFails) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor signals, Signals());
  ChildProgramHost host(ScriptEnv("PATH"), signals);
  EXPECT_THAT(OutputOfProgram(host, {.argv = {"echo", "x"}, .directory = "/"}),
              IsOkAndHolds("x\n"));
  EXPECT_THAT(
      OutputOfProgram(
          host, {.argv = {"sh", "-c", "echo why; exit 4"}, .directory = "/"}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("exited 4: why")));
}

}  // namespace
}  // namespace dcfs
