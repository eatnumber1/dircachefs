// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That a test of the ThreadSanitizer build fails on a data race. Only built
// with --config=tsan (BUILD.bazel).
#include <sched.h>

#include <functional>
#include <thread>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

namespace syscalls = ::bedrock::syscalls;
using ::absl_testing::IsOkAndHolds;

void Set(int &value) { value = 1; }

void Race() {
  int raced = 0;
  std::thread other(Set, std::ref(raced));
  Set(raced);
  other.join();
}

TEST(TsanRuntimeTest, ADataRaceEndsTheTest) {
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(Race(), "ThreadSanitizer: data race");
}

// How a forked child ends: 0 if it has one thread. unshare(2) of CLONE_THREAD
// fails in a process of two.
absl::StatusOr<int> EndOfAForkedChild() {
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    syscalls::_exit(syscalls::unshare(CLONE_THREAD).ok() ? 0 : 1);
  }
  int status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(pid, &status, 0).status());
  return status;
}

// ThreadSanitizer starts a thread of its own beside a program's first one, and
// in each forked child whether the program has had one or not.
TEST(TsanRuntimeTest, AForkedChildHasOneThread) {
  EXPECT_THAT(EndOfAForkedChild(), IsOkAndHolds(0));
  std::thread([] {}).join();
  EXPECT_THAT(EndOfAForkedChild(), IsOkAndHolds(0));
}

}  // namespace
}  // namespace dcfs
