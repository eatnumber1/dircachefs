// SPDX-License-Identifier: MIT
#include "dcfs/backing_syscalls.h"

#include <fcntl.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "dcfs/backing_door.h"
#include "dcfs/status.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// The backing wrappers answer a failed syscall with its errno: a descriptor
// that is not open, a path that does not exist.
TEST(BackingSyscallsTest, FailedSyscallsCarryTheErrno) {
  char buf[16];
  const std::span<const uint8_t> value;
  EXPECT_EQ(StatusToErrno(backing::Read(-1, buf, sizeof buf).status()), EBADF);
  EXPECT_EQ(
      StatusToErrno(backing::Setxattr("/no/such/file", "user.x", value, 0)),
      ENOENT);
  EXPECT_EQ(StatusToErrno(backing::Removexattr("/no/such/file", "user.x")),
            ENOENT);
  EXPECT_EQ(StatusToErrno(backing::Mknodat(-1, "x", S_IFREG | 0600, 0)), EBADF);
  EXPECT_EQ(StatusToErrno(backing::Fchownat(-1, "x", 0, 0, 0)), EBADF);
  EXPECT_EQ(StatusToErrno(backing::Ftruncate(-1, 0)), EBADF);
  EXPECT_EQ(StatusToErrno(backing::Fallocate(-1, 0, 0, 1)), EBADF);
  EXPECT_EQ(StatusToErrno(backing::Pread(-1, buf, sizeof buf, 0).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(backing::Pwrite(-1, buf, sizeof buf, 0).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(backing::Write(-1, buf, sizeof buf).status()), EBADF);
}

// Every door-guarded function of backing_syscalls.h, by name, called with
// arguments it cannot act on (descriptor -1, a path that does not exist): what
// it returned. A function added to backing_syscalls.h belongs here.
std::vector<std::pair<std::string, absl::Status>> CallEveryBackingWrapper() {
  constexpr std::string_view kNoPath = "/nonexistent/dcfs-poison";
  char buf[16] = {};
  uint8_t value[] = {1};
  struct timespec times[2] = {};
  absl::FixedArray<uint8_t> handle_buf(sizeof(file_handle) + MAX_HANDLE_SZ);
  auto *handle = reinterpret_cast<file_handle *>(handle_buf.data());
  handle->handle_bytes = MAX_HANDLE_SZ;
  int mount_id = 0;
  int version = 0;
  return {
      {"Openat", backing::Openat(-1, "x").status()},
      {"Read", backing::Read(-1, buf, sizeof(buf)).status()},
      {"Fstatvfs", backing::Fstatvfs(-1).status()},
      {"Fstat", backing::Fstat(-1).status()},
      {"Fstatat", backing::Fstatat(-1, "x").status()},
      {"NameToHandleAt", backing::NameToHandleAt(-1, "x", *handle, mount_id)},
      {"OpenByHandleAt", backing::OpenByHandleAt(-1, *handle).status()},
      {"Ioctl", backing::Ioctl(-1, FS_IOC_GETVERSION, &version).status()},
      {"Getdents64", backing::Getdents64(-1, buf, sizeof(buf)).status()},
      {"Lseek", backing::Lseek(-1, 0, SEEK_SET).status()},
      {"Statx", backing::Statx(-1, "x", 0, STATX_BASIC_STATS).status()},
      {"Fstatfs", backing::Fstatfs(-1).status()},
      {"Readlinkat", backing::Readlinkat(-1, "x", buf, sizeof(buf)).status()},
      {"Fgetxattr",
       backing::Fgetxattr(-1, "user.x", buf, sizeof(buf)).status()},
      {"Flistxattr", backing::Flistxattr(-1, buf, sizeof(buf)).status()},
      {"Fsetxattr", backing::Fsetxattr(-1, "user.x", value, 0)},
      {"Fremovexattr", backing::Fremovexattr(-1, "user.x")},
      {"Getxattr",
       backing::Getxattr(kNoPath, "user.x", buf, sizeof(buf)).status()},
      {"Listxattr", backing::Listxattr(kNoPath, buf, sizeof(buf)).status()},
      {"Setxattr", backing::Setxattr(kNoPath, "user.x", value, 0)},
      {"Removexattr", backing::Removexattr(kNoPath, "user.x")},
      {"Fchmodat", backing::Fchmodat(-1, "x", 0600, 0)},
      {"Utimensat", backing::Utimensat(-1, "x", times, 0)},
      {"Linkat", backing::Linkat(-1, "x", -1, "y", 0)},
      {"Unlinkat", backing::Unlinkat(-1, "x", 0)},
      {"Renameat2", backing::Renameat2(-1, "x", -1, "y", 0)},
      {"Mkdirat", backing::Mkdirat(-1, "x", 0700)},
      {"Mknodat", backing::Mknodat(-1, "x", S_IFIFO | 0600, 0)},
      {"Symlinkat", backing::Symlinkat("x", -1, "y")},
      {"Fchmod", backing::Fchmod(-1, 0600)},
      {"Fchownat", backing::Fchownat(-1, "x", 0, 0, 0)},
      {"Futimens", backing::Futimens(-1, times)},
      {"Ftruncate", backing::Ftruncate(-1, 0)},
      {"Truncate", backing::Truncate(kNoPath, 0)},
      {"Fsync", backing::Fsync(-1)},
      {"Fdatasync", backing::Fdatasync(-1)},
      {"Syncfs", backing::Syncfs(-1)},
      {"Fallocate", backing::Fallocate(-1, 0, 0, 1)},
      {"Pread", backing::Pread(-1, buf, sizeof(buf), 0).status()},
      {"CopyFileRange",
       backing::CopyFileRange(-1, 0, -1, 0, sizeof(buf), 0).status()},
      {"Pwrite", backing::Pwrite(-1, buf, sizeof(buf), 0).status()},
      {"Write", backing::Write(-1, buf, sizeof(buf)).status()},
      {"Mount", backing::Mount(nullptr, kNoPath, nullptr, 0, nullptr)},
      {"Umount2", backing::Umount2(kNoPath, 0)},
  };
}

// The control for the next test: before the door is poisoned every wrapper
// reaches the kernel, which refuses the descriptor or the path (the door's
// refusal is EIO).
TEST(BackingSyscallsTest, NoWrapperRefusesBeforeTheDoorIsPoisoned) {
  ASSERT_THAT(BackingDoor(), IsOk());
  for (const auto &[name, status] : CallEveryBackingWrapper()) {
    EXPECT_THAT(GetErrnoFromStatus(status),
                IsOkAndHolds(::testing::AnyOf(EBADF, ENOENT)))
        << name << ": " << status;
  }
}

// Poisons the door, calls every wrapper, logs each that was not refused with
// the door's status, and exits with how many there were.
[[noreturn]] void PoisonAndCallEveryBackingWrapper() {
  PoisonBacking();
  int let_through = 0;
  for (const auto &[name, status] : CallEveryBackingWrapper()) {
    if (status == BackingDoor()) continue;
    LOG(ERROR) << name << " was not refused: " << status;
    ++let_through;
  }
  syscalls::_exit(let_through);
}

// Once poisoned, every wrapper refuses with the door's status. In a child:
// the door stays poisoned for the rest of the process's life.
TEST(BackingSyscallsTest, EveryWrapperRefusesOnceTheDoorIsPoisoned) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) PoisonAndCallEveryBackingWrapper();
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOkAndHolds(child));
  // 0: exited with status 0, every wrapper refused (the child logs any other).
  EXPECT_EQ(wait_status, 0);
}

}  // namespace
}  // namespace dcfs
