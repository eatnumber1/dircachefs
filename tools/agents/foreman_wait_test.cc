// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_wait.h"

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <string>
#include <thread>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman_children.h"
#include "tools/agents/foreman_owner.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// A pid file as the launcher writes it: the pid and its start time.
std::string OwnerPidText(pid_t pid, const std::string &ticks) {
  return absl::StrCat(pid, " ", ticks, "\n");
}

class WaitTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/wait.XXXXXX"));
  }

  void TearDown() override { testonly::RemoveAll(root_); }

  static void Write(const std::string &path, const std::string &text) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
    ASSERT_THAT(backing::Write(fd, text.data(), text.size()).status(), IsOk());
    ASSERT_THAT(backing::Fsync(fd), IsOk());
  }

  std::string root_;
};

TEST_F(WaitTest, ImmediateOutcomeWhenRunAlreadyComplete) {
  Write(absl::StrCat(root_, "/", kJournalFile),
        "[\"admit\",1,\"\",\"\"]\n"
        "[\"complete\",1,\"\",\"\"]\n"
        "[\"release\",1,\"\",\"\"]\n");

  ASSERT_OK_AND_ASSIGN(WaitResult result,
                       WaitForRun({.run_dir = root_, .until_state = ""}));
  EXPECT_EQ(result.outcome, "complete");
}

TEST_F(WaitTest, ImmediateOutcomeWhenRunAlreadyStopped) {
  Write(absl::StrCat(root_, "/", kJournalFile),
        "[\"admit\",1,\"\",\"\"]\n"
        "[\"stop\",1,\"\",\"\"]\n"
        "[\"stopped\",1,\"\",\"\"]\n"
        "[\"release\",1,\"\",\"\"]\n");

  ASSERT_OK_AND_ASSIGN(WaitResult result,
                       WaitForRun({.run_dir = root_, .until_state = ""}));
  EXPECT_EQ(result.outcome, "stopped");
}

TEST_F(WaitTest, FailsWhenOwnerExitedWithoutCompletion) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    syscalls::_exit(0);
  }
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(child, &status, 0), IsOk());

  Write(absl::StrCat(root_, "/", kJournalFile), "[\"admit\",1,\"\",\"\"]\n");
  Write(absl::StrCat(root_, "/", kOwnerPidFile), OwnerPidText(child, "1"));

  EXPECT_THAT(WaitForRun({.run_dir = root_, .until_state = ""}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("exited without recording completion")));
}

// A pid reused by an unrelated live process must not stand for the owner: the
// start time recorded with the pid (proc_pid_stat(5) field 22) differs.
TEST_F(WaitTest, FailsWhenTheOwnerPidNowBelongsToAnotherProcess) {
  Write(absl::StrCat(root_, "/", kJournalFile), "[\"admit\",1,\"\",\"\"]\n");
  Write(absl::StrCat(root_, "/", kOwnerPidFile),
        OwnerPidText(getpid(), "1"));

  EXPECT_THAT(WaitForRun({.run_dir = root_, .until_state = ""}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("exited without recording completion")));
}

// An owner.pid with no pid is a corrupt file, not an absent owner.
TEST_F(WaitTest, AnEmptyOwnerPidFileIsCorrupt) {
  Write(absl::StrCat(root_, "/", kJournalFile),
        "[\"admit\",1,\"\",\"\"]\n[\"complete\",1,\"\",\"\"]\n");
  Write(absl::StrCat(root_, "/", kOwnerPidFile), "");

  EXPECT_THAT(WaitForRun({.run_dir = root_, .until_state = ""}),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(WaitTest, AMalformedOwnerPidFileIsCorrupt) {
  Write(absl::StrCat(root_, "/", kJournalFile), "[\"admit\",1,\"\",\"\"]\n");
  Write(absl::StrCat(root_, "/", kOwnerPidFile), "not-a-pid\n");

  EXPECT_THAT(WaitForRun({.run_dir = root_, .until_state = ""}),
              StatusIs(absl::StatusCode::kDataLoss));
}

// A wait that starts in the launcher's window between the fork and the pid
// file must pick the owner up when the file appears (inotify on the run
// directory), and then see it die without a completion. Without that the wait
// blocks for ever.
TEST_F(WaitTest, AWaitStartedBeforeTheOwnerPidFileExistsFollowsTheOwner) {
  Write(absl::StrCat(root_, "/", kJournalFile), "[\"admit\",1,\"\",\"\"]\n");
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    pause();
    syscalls::_exit(0);
  }
  ASSERT_OK_AND_ASSIGN(std::string ticks, ProcessStartTicks(child));

  absl::StatusOr<WaitResult> result;
  std::thread waiter([&] {
    result = WaitForRun({.run_dir = root_, .until_state = ""});
  });
  // Atomic, as the launcher writes it: the waiter never sees a torn file.
  Write(absl::StrCat(root_, "/pid.tmp"), OwnerPidText(child, ticks));
  ASSERT_THAT(syscalls::rename(absl::StrCat(root_, "/pid.tmp"),
                               absl::StrCat(root_, "/", kOwnerPidFile)),
              IsOk());
  ASSERT_THAT(syscalls::kill(child, SIGKILL), IsOk());
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(child, &status, 0), IsOk());
  waiter.join();

  EXPECT_THAT(result,
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("exited without recording completion")));
}

TEST_F(WaitTest, UnblocksWhenRequestedStateAppears) {
  Write(absl::StrCat(root_, "/", kJournalFile),
        "[\"admit\",1,\"\",\"\"]\n"
        "[\"reserve\",1,\"worker\",\"\"]\n");

  ASSERT_OK_AND_ASSIGN(WaitResult result,
                       WaitForRun({.run_dir = root_, .until_state = "worker"}));
  EXPECT_EQ(result.outcome, "reserve");
}

TEST_F(WaitTest, NonexistentRunDirectoryFails) {
  EXPECT_THAT(WaitForRun({.run_dir = absl::StrCat(root_, "/missing"),
                          .until_state = ""}),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs::foreman
