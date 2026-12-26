// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test that spins, in time-travel=ext mode, on a system call that
// fails with a definitive errno (kill(2) of a process that is not there,
// ESRCH) until a second thread's timed sleep ends. That is the loop 0004 and
// 0006 accept to hang: the spinner holds the CPU and virtual time stands
// still, so the sleep, a timer of the virtual clock, never fires. The kernel's
// bound (third_party/linux/0008) charges a step after a count of calls with
// none, the sleep ends and the test passes; its log has the "tt-bound:" line
// that names the spinner and the call, which the target declares
// (expect_bound).
#include <sys/types.h>

#include <atomic>
#include <ctime>
#include <thread>

#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// More than the guest's pid_max: no such process.
constexpr pid_t kNoSuchPid = 2000000;
constexpr timespec kSleep = {.tv_sec = 0, .tv_nsec = 1000000};

std::atomic<bool> sleeper_done = false;

void Sleep() {
  syscalls::nanosleep(kSleep).IgnoreError();
  sleeper_done = true;
}

TEST(TtBoundGuest, ASpinnerWaitingForATimedSleepIsLetThrough) {
  std::thread sleeper(Sleep);
  while (!sleeper_done) {
    ASSERT_FALSE(syscalls::kill(kNoSuchPid, 0).ok());
  }
  sleeper.join();
}

}  // namespace
}  // namespace dcfs
