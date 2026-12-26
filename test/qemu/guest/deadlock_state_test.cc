// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's deadlock decision (guest/deadlock.h) over the real state of a
// guest kernel: a tree of the test's processes that wait in the ways a test
// does, and a looker, a process of its own standing in for the sampler, that
// reads /proc and /sys and decides. The same arrangement is a deadlock with
// the daemon waiting with no timeout (the control) and none with it waiting
// with a timeout. The real sampler runs beside them and must say nothing: the
// test passing at all says it did not end the guest. The looker's exit status
// is whether its decision has the words the test expects of it, and it says
// the decision itself on the console.
#include <poll.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/poll.h>
#include <sys/socket.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/deadlock.h"
#include "test/qemu/guest/mem_sampler.h"

namespace dcfs {
namespace {

constexpr int kTimeoutMs = 3600 * 1000;
constexpr absl::Duration kHour = absl::Hours(1);

// The looker: decides over the state of the guest once every task of the test
// is asleep (ReadSnapshot reads the rest only then, so it looks again while
// one runs: a task that has not yet reached its wait), and exits 0 if the
// decision is `expected` ("deadlocked", or words of the doubt).
[[noreturn]] void Look(std::string_view expected) {
  pid_t self = syscalls::getpid();
  // The sampler's mount of fusectl: detached, in no mount table.
  absl::StatusOr<FileDescriptor> control = MountFusectl();
  if (!control.ok()) {
    absl::FPrintF(stderr, "deadlock_state_test: fusectl: %v\n",
                  control.status());
    syscalls::_exit(1);
  }
  // The harness beside the test: the real sampler, found by its name here
  // (the detector itself never excludes by name), and the recorder's daemon.
  std::vector<int64_t> harness = HarnessTgids(self);
  for (const TaskFacts &task : ReadSnapshot("/proc", "/sys", harness).tasks) {
    if (task.name == "mem_sampler") harness.push_back(task.tgid);
  }
  for (;;) {
    Snapshot snapshot = ReadSnapshot("/proc", "/sys", harness, &*control);
    if (!snapshot.timers.has_value() || snapshot.tasks.empty()) continue;
    Decision decision = Decide(snapshot, harness);
    std::string text = decision.deadlocked ? "deadlocked" : decision.doubt;
    absl::FPrintF(stderr, "deadlock_state_test: decided: %s\n", text);
    syscalls::_exit(text.find(expected) != std::string::npos ? 0 : 1);
  }
}

// Whether the looker, run while the test waits for it, found `expected` of
// the state a daemon makes by running `wait` once it has begun.
bool Looked(std::string_view expected,
            absl::FunctionRef<void(const FileDescriptor &)> wait) {
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> mine =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  if (!mine.ok()) {
    ADD_FAILURE() << mine.status();
    return false;
  }
  absl::StatusOr<pid_t> daemon = syscalls::fork();
  if (!daemon.ok()) {
    ADD_FAILURE() << daemon.status();
    return false;
  }
  if (*daemon == 0) {
    wait(mine->first);
    syscalls::_exit(0);
  }
  absl::StatusOr<pid_t> looker = syscalls::fork();
  if (!looker.ok()) {
    ADD_FAILURE() << looker.status();
    return false;
  }
  if (*looker == 0) Look(expected);
  int looked = 0;
  absl::StatusOr<pid_t> waited = syscalls::waitpid(*looker, &looked, 0);
  int ended = 0;
  syscalls::kill(*daemon, SIGKILL).IgnoreError();
  syscalls::waitpid(*daemon, &ended, 0).IgnoreError();
  return waited.ok() && looked == 0;
}

void PollForEver(const FileDescriptor &fd) {
  std::array<syscalls::PollEntry, 1> entries = {
      syscalls::PollEntry{.fd = fd, .events = POLLIN}};
  syscalls::poll(entries, absl::InfiniteDuration()).status().IgnoreError();
}

// The control: the arrangement of the lost wake-up, which is a deadlock.
TEST(DeadlockState, ADaemonPollingWithNoTimeoutIsADeadlock) {
  EXPECT_TRUE(Looked("deadlocked", PollForEver));
}

// The same with a timeout an hour long: time will wake it.
TEST(DeadlockState, ADaemonPollingWithATimeoutIsNone) {
  EXPECT_TRUE(
      Looked("not a wait with no timeout", [](const FileDescriptor &fd) {
        syscalls::poll(fd, POLLIN, kTimeoutMs).status().IgnoreError();
      }));
}

TEST(DeadlockState, ADaemonSleepingIsNone) {
  EXPECT_TRUE(Looked("not a wait with no timeout", [](const FileDescriptor &) {
    syscalls::nanosleep(absl::ToTimespec(kHour)).IgnoreError();
  }));
}

// The sampler of this guest (the default: guest/init gives it no
// dcfs_no_sampler_fusectl), however late this test starts, holds fusectl from
// its own start, not from a look that found the connections unread: every guest
// begins with the same fusectl state, as a system with fusectl mounted at boot.
TEST(DeadlockState, TheSamplerHoldsFusectlFromItsStart) {
  int sampler = 0;
  for (const TaskFacts &task : ReadSnapshot("/proc", "/sys", {}).tasks) {
    if (task.name != "mem_sampler") continue;
    ++sampler;
    EXPECT_TRUE(HoldsFusectl("/proc", task.tgid)) << "pid " << task.tgid;
  }
  EXPECT_EQ(sampler, 1);
}

}  // namespace
}  // namespace dcfs
