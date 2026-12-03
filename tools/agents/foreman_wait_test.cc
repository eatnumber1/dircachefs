// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/foreman_wait.h"

#include <fcntl.h>
#include <linux/limits.h>  // NAME_MAX
#include <poll.h>
#include <sys/inotify.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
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
  Write(absl::StrCat(root_, "/", kOwnerPidFile), OwnerPidText(getpid(), "1"));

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

// Reads inotify events from `inotify` (one blocking read, or the queued ones
// when the descriptor is non-blocking) as (mask, name) pairs, per inotify(7).
std::vector<std::pair<uint32_t, std::string>> ReadEvents(
    const FileDescriptor &inotify) {
  std::vector<std::pair<uint32_t, std::string>> events;
  std::array<char, sizeof(struct inotify_event) + NAME_MAX + 1> buf{};
  absl::StatusOr<ssize_t> n = backing::Read(inotify, buf.data(), buf.size());
  if (!n.ok()) return events;
  for (ssize_t pos = 0; pos < *n;) {
    struct inotify_event event;
    std::memcpy(&event, buf.data() + pos, sizeof(event));
    events.emplace_back(
        event.mask,
        std::string(buf.data() + pos + sizeof(event)));  // NUL-padded name
    pos += static_cast<ssize_t>(sizeof(event) + event.len);
  }
  return events;
}

// A wait that starts in the launcher's window between the fork and the pid
// file must pick the owner up when the file appears (inotify on the run
// directory). The test watches the run directory too: the wait's read of
// journal.jsonl (IN_ACCESS) comes after its first look for owner.pid, so once
// the test has seen it the wait is past that look and owner.pid appears in the
// window. The test then renames owner.pid into place and appends a completion,
// which ends the wait either way; that the wait opened owner.pid (IN_OPEN) is
// what tells the fixed code from the unfixed one.
TEST_F(WaitTest, AWaitStartedBeforeTheOwnerPidFileExistsFollowsTheOwner) {
  Write(absl::StrCat(root_, "/", kJournalFile), "[\"admit\",1,\"\",\"\"]\n");
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    pause();
    syscalls::_exit(0);
  }
  ASSERT_OK_AND_ASSIGN(std::string ticks, ProcessStartTicks(child));

  ASSERT_OK_AND_ASSIGN(FileDescriptor watcher,
                       syscalls::inotify_init1(IN_NONBLOCK));
  ASSERT_THAT(syscalls::inotify_add_watch(watcher, root_,
                                          IN_ACCESS | IN_OPEN | IN_CREATE),
              IsOk());
  const std::string journal_path = absl::StrCat(root_, "/", kJournalFile);
  const std::string done_path = absl::StrCat(root_, "/waiter.done");
  absl::StatusOr<WaitResult> result;
  std::thread waiter([&] {
    result = WaitForRun({.run_dir = root_, .until_state = ""});
    // Tells the test the wait returned, so that a wait that ends early fails
    // the test instead of leaving it blocked below.
    Write(done_path, "");
  });
  // On every path the wait is ended (a completion in the journal), the thread
  // joined and the child reaped: a joinable thread at scope exit would
  // terminate the test binary.
  auto cleanup = absl::MakeCleanup([&] {
    if (absl::StatusOr<FileDescriptor> journal =
            syscalls::open(journal_path, O_WRONLY | O_APPEND);
        journal.ok()) {
      const std::string complete = "[\"complete\",1,\"\",\"\"]\n";
      backing::Write(*journal, complete.data(), complete.size()).IgnoreError();
    }
    if (waiter.joinable()) waiter.join();
    syscalls::kill(child, SIGKILL).IgnoreError();
    int reaped = 0;
    syscalls::waitpid(child, &reaped, 0).IgnoreError();
  });

  // Blocks until the wait has read the journal, or has returned. The
  // descriptor is non-blocking for the drain below, so poll(2) with no
  // timeout waits for each batch.
  std::vector<std::pair<uint32_t, std::string>> seen;
  bool read_journal = false;
  bool returned = false;
  while (!read_journal && !returned) {
    std::vector<syscalls::PollEntry> entries = {
        {.fd = watcher, .events = POLLIN}};
    ASSERT_THAT(syscalls::poll(entries, absl::InfiniteDuration()), IsOk());
    for (auto &event : ReadEvents(watcher)) {
      read_journal |=
          (event.first & IN_ACCESS) != 0 && event.second == kJournalFile;
      returned |=
          (event.first & IN_CREATE) != 0 && event.second == "waiter.done";
      seen.push_back(std::move(event));
    }
  }
  if (!read_journal) {
    waiter.join();
    FAIL() << "the wait returned before it read the journal: "
           << result.status();
  }

  // Atomic, as the launcher writes it: the waiter never sees a torn file.
  Write(absl::StrCat(root_, "/pid.tmp"), OwnerPidText(child, ticks));
  ASSERT_THAT(syscalls::rename(absl::StrCat(root_, "/pid.tmp"),
                               absl::StrCat(root_, "/", kOwnerPidFile)),
              IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor journal,
                         syscalls::open(journal_path, O_WRONLY | O_APPEND));
    const std::string complete = "[\"complete\",1,\"\",\"\"]\n";
    ASSERT_THAT(backing::Write(journal, complete.data(), complete.size()),
                IsOk());
  }
  waiter.join();

  ASSERT_OK_AND_ASSIGN(WaitResult done, result);
  EXPECT_EQ(done.outcome, "complete");
  for (auto &event : ReadEvents(watcher)) seen.push_back(std::move(event));
  EXPECT_TRUE(absl::c_any_of(seen, [](const auto &event) {
    return (event.first & IN_OPEN) != 0 && event.second == kOwnerPidFile;
  })) << "the wait never opened owner.pid after it appeared";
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
