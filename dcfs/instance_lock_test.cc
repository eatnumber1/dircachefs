// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The instance lock: one instance at a time takes it, a waiter sees it held
// until the instance lets go, and /proc/locks names its holder. That the
// umount helper waits for it end to end, killed daemon included, is
// test/qemu/guest/crashed_daemon_test.cc.
#include "dcfs/instance_lock.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cerrno>
#include <optional>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// A new descriptor of the cache database `name`, in the guest's /tmp (each
// guest boots empty).
FileDescriptor OpenCache(const std::string &name) {
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(absl::StrCat("/tmp/", name), O_RDWR | O_CREAT, 0600);
  EXPECT_THAT(fd, IsOk());
  return fd.ok() ? *std::move(fd) : FileDescriptor();
}

// The instance lock of `name`, on a new descriptor; FailedPrecondition if an
// instance holds it.
absl::StatusOr<InstanceLock> Acquire(const std::string &name) {
  absl::StatusOr<std::optional<InstanceLock>> lock =
      InstanceLock::TryAcquire(OpenCache(name));
  if (!lock.ok()) return lock.status();
  if (!lock->has_value()) {
    return absl::FailedPreconditionError(absl::StrCat(name, " is held"));
  }
  return **std::move(lock);
}

TEST(InstanceLockTest, OneInstanceAtATime) {
  absl::StatusOr<InstanceLock> first = Acquire("one.db");
  ASSERT_THAT(first, IsOk());
  EXPECT_THAT(Acquire("one.db"), StatusIs(absl::StatusCode::kFailedPrecondition,
                                          HasSubstr("held")));
  ASSERT_THAT(std::move(*first).Release(), IsOk());
  EXPECT_THAT(Acquire("one.db"), IsOk());
}

TEST(InstanceLockTest, AWaiterSeesItHeldUntilTheInstanceLetsGo) {
  absl::StatusOr<InstanceLock> instance = Acquire("wait.db");
  ASSERT_THAT(instance, IsOk());
  FileDescriptor waiter = OpenCache("wait.db");
  EXPECT_THAT(InstanceLock::Probe(waiter),
              IsOkAndHolds(InstanceLock::State::kHeld));
  ASSERT_THAT(std::move(*instance).Release(), IsOk());
  EXPECT_THAT(InstanceLock::Await(waiter), IsOk());
  EXPECT_THAT(InstanceLock::Probe(waiter),
              IsOkAndHolds(InstanceLock::State::kFree));
}

// The waiter's shared lock keeps an instance from starting until the waiter
// closes its descriptor, as the header says.
TEST(InstanceLockTest, AWaitersLockLastsUntilItsDescriptorCloses) {
  FileDescriptor waiter = OpenCache("probe.db");
  ASSERT_THAT(InstanceLock::Probe(waiter),
              IsOkAndHolds(InstanceLock::State::kFree));
  EXPECT_THAT(Acquire("probe.db"),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(waiter.Close(), IsOk());
  EXPECT_THAT(Acquire("probe.db"), IsOk());
}

// The holder of the instance lock, from /proc/locks: this process.
TEST(InstanceLockTest, TheHolderIsTheProcessThatTookIt) {
  absl::StatusOr<InstanceLock> instance = Acquire("holder.db");
  ASSERT_THAT(instance, IsOk());
  FileDescriptor waiter = OpenCache("holder.db");
  EXPECT_THAT(InstanceLock::Holder(waiter),
              IsOkAndHolds(std::optional<pid_t>(syscalls::getpid())));
  ASSERT_THAT(std::move(*instance).Release(), IsOk());
  EXPECT_THAT(InstanceLock::Holder(waiter),
              IsOkAndHolds(std::optional<pid_t>()));
}

// A descriptor whose mount is in no mount namespace has no line in
// /proc/self/mountinfo: a socket's, on sockfs's one mount, which kern_mount
// makes and attaches nowhere (Linux v7.3-rc7, net/socket.c:3412,
// fs/namespace.c:1256-1274).
TEST(LockDeviceTest, ADescriptorOfAMountInNoNamespaceIsAnError) {
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> sockets =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_THAT(sockets, IsOk());
  EXPECT_THAT(LockDevice(sockets->first),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no mount")));
}

// The lines of /proc/locks (fs/locks.c, lock_get_status): an exclusive flock
// of the file is its holder; a waiter ("->"), a shared lock, a POSIX lock and
// another file are not.
TEST(FlockHolderTest, ReadsTheExclusiveFlockOfTheFile) {
  dev_t dev = makedev(0xfd, 0x01);
  constexpr char kLocks[] =
      "1: POSIX  ADVISORY  WRITE 10 fd:01:1234 0 EOF\n"
      "2: FLOCK  ADVISORY  READ 11 fd:01:1234 0 EOF\n"
      "3: FLOCK  ADVISORY  WRITE 12 fd:01:999 0 EOF\n"
      "4: FLOCK  ADVISORY  WRITE 13 fd:01:1234 0 EOF\n"
      "4: -> FLOCK  ADVISORY  WRITE 14 fd:01:1234 0 EOF\n";
  EXPECT_EQ(FlockHolder(kLocks, dev, 1234), std::optional<pid_t>(13));
  EXPECT_EQ(FlockHolder(kLocks, dev, 4321), std::nullopt);
  EXPECT_EQ(FlockHolder("", dev, 1234), std::nullopt);
}

// flock(2)'s other failures are the caller's: a descriptor that is not open.
TEST(InstanceLockTest, AFlockFailureIsAnError) {
  EXPECT_EQ(StatusToErrno(InstanceLock::TryAcquire(FileDescriptor()).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(InstanceLock::Probe(FileDescriptor()).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(InstanceLock::Await(FileDescriptor())), EBADF);
  EXPECT_THAT(InstanceLock::Holder(FileDescriptor()), testing::Not(IsOk()));
}

}  // namespace
}  // namespace dcfs
