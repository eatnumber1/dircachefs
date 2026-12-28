// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The instance lock: one instance at a time takes it, and the next takes it
// once the instance lets go, by Release or by its destruction.
#include "dcfs/instance_lock.h"

#include <fcntl.h>

#include <cerrno>
#include <optional>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// A new descriptor of the cache database `name`, in the guest's /tmp (each
// guest boots empty).
FileDescriptor OpenCache(const std::string &name) {
  constexpr mode_t kFileMode = 0600;
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(absl::StrCat("/tmp/", name), O_RDWR | O_CREAT, kFileMode);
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

// An instance destroyed lets go as it goes: a failed start's return, which
// the umount helper's return after an orderly exit rests on
// (formal/instance.tla, HelperReturnedMeansFree).
TEST(InstanceLockTest, ADestroyedInstanceLetsGo) {
  {
    absl::StatusOr<InstanceLock> instance = Acquire("gone.db");
    ASSERT_THAT(instance, IsOk());
    EXPECT_THAT(Acquire("gone.db"),
                StatusIs(absl::StatusCode::kFailedPrecondition));
  }
  EXPECT_THAT(Acquire("gone.db"), IsOk());
}

// flock(2)'s other failures are the caller's: a descriptor that is not open.
TEST(InstanceLockTest, AFlockFailureIsAnError) {
  EXPECT_EQ(StatusToErrno(InstanceLock::TryAcquire(FileDescriptor()).status()),
            EBADF);
}

}  // namespace
}  // namespace dcfs
