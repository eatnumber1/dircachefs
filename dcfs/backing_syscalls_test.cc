// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/backing_syscalls.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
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
#include "dcfs/fd.h"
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
  FileDescriptor not_open;
  char buf[16];
  const std::span<const uint8_t> value;
  EXPECT_EQ(
      StatusToErrno(backing::BackingRead(not_open, buf, sizeof buf).status()),
      EBADF);
  EXPECT_EQ(StatusToErrno(
                backing::BackingSetxattr("/no/such/file", "user.x", value, 0)),
            ENOENT);
  EXPECT_EQ(
      StatusToErrno(backing::BackingRemovexattr("/no/such/file", "user.x")),
      ENOENT);
  EXPECT_EQ(
      StatusToErrno(backing::BackingMknodat(not_open, "x", S_IFREG | 0600, 0)),
      EBADF);
  EXPECT_EQ(StatusToErrno(backing::BackingFchownat(not_open, "x", 0, 0, 0)),
            EBADF);
  EXPECT_EQ(StatusToErrno(backing::BackingFtruncate(not_open, 0)), EBADF);
  EXPECT_EQ(StatusToErrno(backing::BackingFallocate(not_open, 0, 0, 1)), EBADF);
  EXPECT_EQ(StatusToErrno(
                backing::BackingPread(not_open, buf, sizeof buf, 0).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(
                backing::BackingPwrite(not_open, buf, sizeof buf, 0).status()),
            EBADF);
  EXPECT_EQ(
      StatusToErrno(backing::BackingWrite(not_open, buf, sizeof buf).status()),
      EBADF);
}

// Every door-guarded function of backing_syscalls.h, by name, called with
// arguments it cannot act on (descriptor -1, a path that does not exist): what
// it returned. A function added to backing_syscalls.h belongs here.
std::vector<std::pair<std::string, absl::Status>> CallEveryBackingWrapper() {
  constexpr std::string_view kNoPath = "/nonexistent/dcfs-poison";
  FileDescriptor not_open;
  char buf[16] = {};
  uint8_t value[] = {1};
  struct timespec times[2] = {};
  struct iovec iov = {.iov_base = buf, .iov_len = sizeof(buf)};
  // Zeroed: open_by_handle_at(2) rejects an undefined handle_type with
  // EINVAL before it looks up the descriptor.
  absl::FixedArray<uint8_t> handle_buf(sizeof(file_handle) + MAX_HANDLE_SZ, 0);
  auto *handle = reinterpret_cast<file_handle *>(handle_buf.data());
  handle->handle_bytes = MAX_HANDLE_SZ;
  int mount_id = 0;
  int version = 0;
  return {
      {"Openat", backing::BackingOpenat(not_open, "x").status()},
      {"Read", backing::BackingRead(not_open, buf, sizeof(buf)).status()},
      {"Readv", backing::BackingReadv(not_open, &iov, 1).status()},
      {"Fstatvfs", backing::BackingFstatvfs(not_open).status()},
      {"Fstat", backing::BackingFstat(not_open).status()},
      {"Fstatat", backing::BackingFstatat(not_open, "x").status()},
      {"NameToHandleAt",
       backing::BackingNameToHandleAt(not_open, "x", *handle, mount_id)},
      {"OpenByHandleAt",
       backing::BackingOpenByHandleAt(not_open, *handle).status()},
      {"Ioctl",
       backing::BackingIoctl(not_open, FS_IOC_GETVERSION, &version).status()},
      {"Getdents64",
       backing::BackingGetdents64(not_open, buf, sizeof(buf)).status()},
      {"Lseek", backing::BackingLseek(not_open, 0, SEEK_SET).status()},
      {"Statx",
       backing::BackingStatx(not_open, "x", 0, STATX_BASIC_STATS).status()},
      {"Fstatfs", backing::BackingFstatfs(not_open).status()},
      {"Readlinkat",
       backing::BackingReadlinkat(not_open, "x", buf, sizeof(buf)).status()},
      {"Fgetxattr",
       backing::BackingFgetxattr(not_open, "user.x", buf, sizeof(buf))
           .status()},
      {"Flistxattr",
       backing::BackingFlistxattr(not_open, buf, sizeof(buf)).status()},
      {"Fsetxattr", backing::BackingFsetxattr(not_open, "user.x", value, 0)},
      {"Fremovexattr", backing::BackingFremovexattr(not_open, "user.x")},
      {"Getxattr",
       backing::BackingGetxattr(kNoPath, "user.x", buf, sizeof(buf)).status()},
      {"Listxattr",
       backing::BackingListxattr(kNoPath, buf, sizeof(buf)).status()},
      {"Setxattr", backing::BackingSetxattr(kNoPath, "user.x", value, 0)},
      {"Removexattr", backing::BackingRemovexattr(kNoPath, "user.x")},
      {"Fchmodat", backing::BackingFchmodat(not_open, "x", 0600, 0)},
      {"Utimensat", backing::BackingUtimensat(not_open, "x", times, 0)},
      {"Linkat", backing::BackingLinkat(not_open, "x", not_open, "y", 0)},
      {"Unlinkat", backing::BackingUnlinkat(not_open, "x", 0)},
      {"Renameat2", backing::BackingRenameat2(not_open, "x", not_open, "y", 0)},
      {"Mkdirat", backing::BackingMkdirat(not_open, "x", 0700)},
      {"Mknodat", backing::BackingMknodat(not_open, "x", S_IFIFO | 0600, 0)},
      {"Symlinkat", backing::BackingSymlinkat("x", not_open, "y")},
      {"Fchmod", backing::BackingFchmod(not_open, 0600)},
      {"Fchownat", backing::BackingFchownat(not_open, "x", 0, 0, 0)},
      {"Futimens", backing::BackingFutimens(not_open, times)},
      {"Ftruncate", backing::BackingFtruncate(not_open, 0)},
      {"Truncate", backing::BackingTruncate(kNoPath, 0)},
      {"Fsync", backing::BackingFsync(not_open)},
      {"Fdatasync", backing::BackingFdatasync(not_open)},
      {"Syncfs", backing::BackingSyncfs(not_open)},
      {"Fallocate", backing::BackingFallocate(not_open, 0, 0, 1)},
      {"Pread", backing::BackingPread(not_open, buf, sizeof(buf), 0).status()},
      {"Preadv", backing::BackingPreadv(not_open, &iov, 1, 0).status()},
      {"CopyFileRange",
       backing::BackingCopyFileRange(not_open, 0, not_open, 0, sizeof(buf), 0)
           .status()},
      {"Pwrite",
       backing::BackingPwrite(not_open, buf, sizeof(buf), 0).status()},
      {"Pwritev", backing::BackingPwritev(not_open, &iov, 1, 0).status()},
      {"Write", backing::BackingWrite(not_open, buf, sizeof(buf)).status()},
      {"Writev", backing::BackingWritev(not_open, &iov, 1).status()},
      {"Mount", backing::BackingMount(nullptr, kNoPath, nullptr, 0, nullptr)},
      {"Umount2", backing::BackingUmount2(kNoPath, 0)},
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
