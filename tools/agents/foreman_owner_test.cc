// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The run owner when the kernel will not let it reap a child that has
// exited: the run must still end and release the lane.
#include "tools/agents/foreman_owner.h"

#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <cerrno>
#include <string>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_journal.h"
#include "tools/agents/foreman_wait.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// waitid(2) of a child the kernel has already reaped (the process ignores
// SIGCHLD): ECHILD, while the child's pidfd still says it exited.
absl::StatusOr<syscalls::WaitIdResult> WaitFindsNoChild(pid_t /*pid*/,
                                                        int /*options*/) {
  return absl::FailedPreconditionError("waitid: No child processes");
}

// prlimit(2) of the process `pid`. There is no syscalls:: wrapper for it:
// only this test needs it, and tools/agents is not scanned by
// tools/raw_syscalls_test.py.
absl::Status LowerLimitOf(pid_t pid, const struct rlimit &limit) {
  if (::prlimit(pid, RLIMIT_NOFILE, &limit, nullptr) == -1) {
    return ErrnoToStatus(errno, "prlimit");
  }
  return absl::OkStatus();
}

int CountLines(const std::string &text, std::string_view prefix) {
  return static_cast<int>(absl::c_count_if(
      absl::StrSplit(text, '\n'),
      [&](std::string_view line) { return absl::StartsWith(line, prefix); }));
}

TEST(OwnerTest, ARunWhoseChildCannotBeReapedStillEndsAndRecordsTheExit) {
  ASSERT_OK_AND_ASSIGN(std::string run_dir,
                       syscalls::mkdtemp("/tmp/owner.XXXXXX"));
  ASSERT_THAT(syscalls::mkdir(run_dir + "/control", 0755), IsOk());
  ASSERT_OK_AND_ASSIGN(
      Journal journal,
      Journal::OpenFile(run_dir + "/journal.jsonl", Journal::Open::kCreate));
  LaunchSpec launch;
  launch.set_worker_command("true");
  launch.set_reviewer_command("true");

  EXPECT_THAT(
      RunOwner(launch, run_dir, std::move(journal), WaitFindsNoChild, {}),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               HasSubstr("No child processes")));

  // The exit the pidfd reported is recorded though the reap failed, and the
  // run released the lane instead of polling the same pidfd again.
  ASSERT_OK_AND_ASSIGN(std::string text,
                       testonly::ReadFileToString(run_dir + "/journal.jsonl"));
  EXPECT_THAT(text, HasSubstr("[\"exit\",1,\"worker\""));
  EXPECT_THAT(text, HasSubstr("[\"release\",1,"));
  testonly::RemoveAll(run_dir);
}

// poll(2), ERRORS: "EINVAL The nfds value exceeds the RLIMIT_NOFILE value."
// Another process can lower the owner's limit under the descriptors it holds
// (prlimit(2); setrlimit(2) does not close any), so the next poll of even one
// pidfd fails. The owner runs in a child of the test for that reason, and the
// test lowers the limit once the journal says the worker is spawned. EINTR
// needs a signal handler (signal(7): poll is never restarted) and the owner
// installs none; EFAULT needs a bad array, and the owner's is a FixedArray.
TEST(OwnerTest, AStopWhosePollFailsStillWaitsForTheChildAndEndsTheRun) {
  ASSERT_OK_AND_ASSIGN(std::string run_dir,
                       syscalls::mkdtemp("/tmp/owner.XXXXXX"));
  ASSERT_THAT(syscalls::mkdir(run_dir + "/control", 0755), IsOk());
  ASSERT_OK_AND_ASSIGN(
      Journal journal,
      Journal::OpenFile(run_dir + "/journal.jsonl", Journal::Open::kCreate));
  LaunchSpec launch;
  launch.set_worker_command("sleep 600");
  launch.set_reviewer_command("true");

  ASSERT_OK_AND_ASSIGN(pid_t owner, syscalls::fork());
  if (owner == 0) {
    absl::Status status =
        RunOwner(launch, run_dir, std::move(journal), syscalls::waitid, {});
    // The failed poll is the error the run returns.
    syscalls::_exit(absl::IsInvalidArgument(status) ? 0 : 1);
  }
  ASSERT_OK_AND_ASSIGN(
      WaitResult spawned,
      WaitForRun({.run_dir = run_dir, .until_state = "spawn"}));
  ASSERT_EQ(spawned.outcome, "spawn");
  ASSERT_OK_AND_ASSIGN(struct rlimit limit, syscalls::getrlimit(RLIMIT_NOFILE));
  limit.rlim_cur = 0;
  ASSERT_THAT(LowerLimitOf(owner, limit), IsOk());
  // A directory needs no descriptor to make, and the owner's inotify watch on
  // the control directory sees it.
  ASSERT_THAT(syscalls::mkdir(run_dir + "/control/stop", 0755), IsOk());
  int wait_status = 0;
  ASSERT_THAT(syscalls::waitpid(owner, &wait_status, 0), IsOk());
  EXPECT_TRUE(WIFEXITED(wait_status));
  EXPECT_EQ(WEXITSTATUS(wait_status), 0);

  // The child was signaled, reaped and recorded, and the run released the lane.
  ASSERT_OK_AND_ASSIGN(std::string text,
                       testonly::ReadFileToString(run_dir + "/journal.jsonl"));
  EXPECT_THAT(text, HasSubstr("[\"exit\",1,\"worker\""));
  EXPECT_THAT(text, HasSubstr("[\"stopped\",1,"));
  EXPECT_THAT(text, HasSubstr("[\"release\",1,"));
  // The stop is journaled once: the run's error path must not stop again
  // (StopExact: a second signal to the same child is not sent).
  EXPECT_EQ(CountLines(text, "[\"stop\","), 1);
  EXPECT_EQ(CountLines(text, "[\"signal\","), 1);
  EXPECT_EQ(CountLines(text, "[\"release\","), 1);
  testonly::RemoveAll(run_dir);
}

}  // namespace
}  // namespace dcfs::foreman
