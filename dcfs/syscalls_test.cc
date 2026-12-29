// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The wrappers that are dcfs's own. bedrock tests the others (its
// @bedrock//test/bedrock:syscalls_test).
#include "bedrock/syscalls.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/poll.h>
#include <sys/resource.h>

#include <cerrno>
#include <string>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/syscalls_timerfd.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

TEST(SyscallsFlockTest, LocksUnlocksAndRefusesNoDescriptor) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(DirFd::kCwd, testing::TempDir() + "/lock",
                                     O_CREAT | O_RDWR, 0600));
  EXPECT_THAT(syscalls::flock(file, LOCK_EX | LOCK_NB), IsOk());
  EXPECT_THAT(syscalls::flock(file, LOCK_UN), IsOk());
  EXPECT_FALSE(syscalls::flock(FileDescriptor(), LOCK_EX).ok());
}

// Set, it is readable once and tells one expiry; before, and after, it is not.
TEST(SyscallsTimerfdTest, ItComesOnce) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor timer, syscalls::timerfd_create());
  EXPECT_THAT(syscalls::timerfd_read(timer), IsOkAndHolds(0u));
  // (Zero would leave it unset: it comes as soon as it can.)
  ASSERT_THAT(syscalls::timerfd_settime(timer, absl::ZeroDuration()), IsOk());
  EXPECT_THAT(syscalls::poll(timer, POLLIN, -1), IsOkAndHolds(POLLIN));
  EXPECT_THAT(syscalls::timerfd_read(timer), IsOkAndHolds(1u));
  EXPECT_THAT(syscalls::poll(timer, POLLIN, 0), IsOkAndHolds(0));
}

// Only "no expiry" is no failure.
TEST(SyscallsTimerfdTest, AReadThatFailsSaysSo) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor directory,
                       syscalls::open("/", O_RDONLY | O_DIRECTORY));
  EXPECT_EQ(StatusToErrno(syscalls::timerfd_read(directory).status()), EISDIR);
}

// None is made past the limit of descriptors, and nothing else is set.
TEST(SyscallsTimerfdTest, AFailedCallSaysSo) {
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE,
                                  {.rlim_cur = 1, .rlim_max = saved.rlim_max}),
              IsOk());
  absl::StatusOr<FileDescriptor> none = syscalls::timerfd_create();
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  EXPECT_EQ(StatusToErrno(none.status()), EMFILE);
  ASSERT_OK_AND_ASSIGN(FileDescriptor other, syscalls::eventfd(0));
  EXPECT_EQ(StatusToErrno(syscalls::timerfd_settime(other, absl::Seconds(1))),
            EINVAL);
}

}  // namespace
}  // namespace dcfs
