// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of how the presubmit ends the processes it started: a process is
// signalled only while it is still the child it was found to be.
#include "tools/presubmit_child.h"

// WIFSIGNALED and WTERMSIG: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/types.h>

// The signal names are defined here.
// NOLINTNEXTLINE(modernize-deprecated-headers): the names are defined here.
#include <signal.h>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// A child that waits for a signal.
pid_t Sleeper() {
  absl::StatusOr<pid_t> child = syscalls::fork();
  if (*child == 0) {
    while (true) syscalls::pause().IgnoreError();
  }
  return *child;
}

// How the child ended, reaped now: 0 if it is still running after a SIGKILL
// was not needed, else the signal that ended it.
int EndedBy(pid_t child, bool kill_it) {
  if (kill_it) syscalls::kill(child, SIGKILL).IgnoreError();
  int status = 0;
  syscalls::waitpid(child, &status, 0).IgnoreError();
  return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

TEST(PresubmitChildTest, ParentOfIsTheProcessThatStartedIt) {
  pid_t child = Sleeper();
  EXPECT_EQ(ProcessParentOf(child), syscalls::getpid());
  EndedBy(child, true);
  EXPECT_EQ(ProcessParentOf(child), 0) << "a reaped process has a parent";
}

TEST(PresubmitChildTest, AChildOfTheParentIsSignalled) {
  pid_t child = Sleeper();
  EXPECT_THAT(SignalChildOf(child, syscalls::getpid(), SIGTERM), IsOk());
  EXPECT_EQ(EndedBy(child, false), SIGTERM);
}

TEST(PresubmitChildTest, APidWhoseParentDiffersIsNotSignalled) {
  pid_t child = Sleeper();
  EXPECT_THAT(SignalChildOf(child, syscalls::getpid() + 1, SIGTERM), IsOk());
  EXPECT_EQ(EndedBy(child, true), SIGKILL)
      << "a pid recorded under another parent was signalled";
}

TEST(PresubmitChildTest, AProcessThatIsGoneIsNoError) {
  pid_t child = Sleeper();
  EndedBy(child, true);
  EXPECT_THAT(SignalChildOf(child, syscalls::getpid(), SIGTERM), IsOk());
}

}  // namespace
}  // namespace dcfs
