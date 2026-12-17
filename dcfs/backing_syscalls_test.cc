// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/backing_syscalls.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <linux/nsfs.h>
#include <linux/stat.h>
#include <linux/xattr.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "dcfs/backing_fd.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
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
  EXPECT_EQ(StatusToErrno(BackingRead(not_open, buf, sizeof buf).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(BackingSetxattr("/no/such/file", "user.x", value, 0)),
            ENOENT);
  EXPECT_EQ(StatusToErrno(BackingRemovexattr("/no/such/file", "user.x")),
            ENOENT);
  EXPECT_EQ(StatusToErrno(BackingMknodat(not_open, "x", S_IFREG | 0600, 0)),
            EBADF);
  EXPECT_EQ(StatusToErrno(BackingFchownat(not_open, "x", 0, 0, 0)), EBADF);
  EXPECT_EQ(StatusToErrno(BackingFtruncate(not_open, 0)), EBADF);
  EXPECT_EQ(StatusToErrno(BackingFallocate(not_open, 0, 0, 1)), EBADF);
  EXPECT_EQ(StatusToErrno(BackingPread(not_open, buf, sizeof buf, 0).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(BackingPwrite(not_open, buf, sizeof buf, 0).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(BackingWrite(not_open, buf, sizeof buf).status()),
            EBADF);
}

// Every function of backing_syscalls.h, by name, called with
// arguments it cannot act on (descriptor -1, a path that does not exist): what
// it returned. A function added to backing_syscalls.h belongs here.
std::vector<std::pair<std::string, absl::Status>> CallEveryBackingWrapper() {
  constexpr std::string_view kNoPath = "/nonexistent/dcfs-no-such-file";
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
  uint32_t version = 0;
  return {
      {"Openat", BackingOpenat(not_open, "x").status()},
      {"Read", BackingRead(not_open, buf, sizeof(buf)).status()},
      {"Readv", BackingReadv(not_open, &iov, 1).status()},
      {"Fstatvfs", BackingFstatvfs(not_open).status()},
      {"Fstat", BackingFstat(not_open).status()},
      {"Fstatat", BackingFstatat(not_open, "x").status()},
      {"NameToHandleAt",
       BackingNameToHandleAt(not_open, "x", *handle, mount_id)},
      {"OpenByHandleAt", BackingOpenByHandleAt(not_open, *handle).status()},
      {"Ioctl", BackingIoctl<FS_IOC_GETVERSION>(not_open, &version).status()},
      {"Getdents64", BackingGetdents64(not_open, buf, sizeof(buf)).status()},
      {"Lseek", BackingLseek(not_open, 0, SEEK_SET).status()},
      {"Statx", BackingStatx(not_open, "x", 0, STATX_BASIC_STATS).status()},
      {"Fstatfs", BackingFstatfs(not_open).status()},
      {"Readlinkat",
       BackingReadlinkat(not_open, "x", buf, sizeof(buf)).status()},
      {"Fgetxattr",
       BackingFgetxattr(not_open, "user.x", buf, sizeof(buf)).status()},
      {"Flistxattr", BackingFlistxattr(not_open, buf, sizeof(buf)).status()},
      {"Fsetxattr", BackingFsetxattr(not_open, "user.x", value, 0)},
      {"Fremovexattr", BackingFremovexattr(not_open, "user.x")},
      {"Getxattr",
       BackingGetxattr(kNoPath, "user.x", buf, sizeof(buf)).status()},
      {"Listxattr", BackingListxattr(kNoPath, buf, sizeof(buf)).status()},
      {"Setxattr", BackingSetxattr(kNoPath, "user.x", value, 0)},
      {"Removexattr", BackingRemovexattr(kNoPath, "user.x")},
      {"Fchmodat", BackingFchmodat(not_open, "x", 0600, 0)},
      {"Utimensat", BackingUtimensat(not_open, "x", times, 0)},
      {"Linkat", BackingLinkat(not_open, "x", not_open, "y", 0)},
      {"Unlinkat", BackingUnlinkat(not_open, "x", 0)},
      {"Renameat2", BackingRenameat2(not_open, "x", not_open, "y", 0)},
      {"Mkdirat", BackingMkdirat(not_open, "x", 0700)},
      {"Mknodat", BackingMknodat(not_open, "x", S_IFIFO | 0600, 0)},
      {"Symlinkat", BackingSymlinkat("x", not_open, "y")},
      {"Fchmod", BackingFchmod(not_open, 0600)},
      {"Fchownat", BackingFchownat(not_open, "x", 0, 0, 0)},
      {"Futimens", BackingFutimens(not_open, times)},
      {"Ftruncate", BackingFtruncate(not_open, 0)},
      {"Truncate", BackingTruncate(kNoPath, 0)},
      {"Fsync", BackingFsync(not_open)},
      {"Fdatasync", BackingFdatasync(not_open)},
      {"Syncfs", BackingSyncfs(not_open)},
      {"Fallocate", BackingFallocate(not_open, 0, 0, 1)},
      {"Pread", BackingPread(not_open, buf, sizeof(buf), 0).status()},
      {"Preadv", BackingPreadv(not_open, &iov, 1, 0).status()},
      {"CopyFileRange",
       BackingCopyFileRange(not_open, 0, not_open, 0, sizeof(buf), 0).status()},
      {"Pwrite", BackingPwrite(not_open, buf, sizeof(buf), 0).status()},
      {"Pwritev", BackingPwritev(not_open, &iov, 1, 0).status()},
      {"Write", BackingWrite(not_open, buf, sizeof(buf)).status()},
      {"Writev", BackingWritev(not_open, &iov, 1).status()},
      {"Mount", BackingMount(nullptr, kNoPath, nullptr, 0, nullptr)},
      {"Umount2", BackingUmount2(kNoPath, 0)},
  };
}

// The overloads on the backing types, on real objects of an ext4 directory
// made through them: each result is checked against what the call did (the
// bytes, the stat fields, the link, the xattr), so a wrong thin callee or
// swapped arguments fails.
constexpr mode_t kPermissionBits = 07777;
constexpr mode_t kFileMode = 0600;
constexpr mode_t kChangedMode = 0640;
constexpr mode_t kDirMode = 0700;
constexpr std::string_view kText = "hello world";
constexpr off_t kOffset = 8;
constexpr off_t kShortLength = 5;
constexpr off_t kCopyFrom = 6;
constexpr uid_t kUid = 1;
constexpr gid_t kGid = 2;
constexpr off_t kAllocatedLength = 4096;
constexpr size_t kDirentBufferSize = 4096;
constexpr uint64_t kExt4Magic = 0xEF53;
constexpr uint64_t kExt4NameMax = 255;
constexpr time_t kAccessTime = 100;
constexpr time_t kModifyTime = 200;
constexpr time_t kOtherAccessTime = 300;
constexpr time_t kOtherModifyTime = 400;
constexpr std::string_view kAttrName = "user.dcfs_overload";

class BackingOverloadsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string path,
                         MakeTempDirectory(::testing::TempDir(), "overloads"));
    ASSERT_OK_AND_ASSIGN(dir_, syscalls::openat(BackingDirFd::Cwd(), path,
                                                O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(file_, syscalls::openat(BackingDirFd(dir_), "f",
                                                 O_CREAT | O_RDWR, kFileMode));
  }

  // The bytes of the file at `offset`, `length` of them.
  std::string ReadAt(off_t offset, size_t length) {
    std::string buf(length, '\0');
    absl::StatusOr<size_t> got =
        syscalls::pread(file_, buf.data(), buf.size(), offset);
    EXPECT_THAT(got, IsOkAndHolds(length));
    return buf;
  }

  // The file's stat, from its descriptor.
  struct stat FileStat() {
    absl::StatusOr<struct stat> st = syscalls::fstat(file_);
    EXPECT_THAT(st, IsOk());
    struct stat none = {};
    return st.value_or(none);
  }

  // The names in `dir_`, by getdents64.
  std::vector<std::string> Names() {
    std::vector<char> buf(kDirentBufferSize);
    absl::StatusOr<ssize_t> bytes =
        syscalls::getdents64(dir_, buf.data(), buf.size());
    EXPECT_THAT(bytes, IsOk());
    std::vector<std::string> names;
    for (ssize_t at = 0; bytes.ok() && at < *bytes;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + at);
      names.emplace_back(entry->d_name);
      at += entry->d_reclen;
    }
    return names;
  }

  BackingFd dir_;
  BackingFd file_;
};

TEST_F(BackingOverloadsTest, WriteLseekAndReadRoundTrip) {
  ASSERT_OK_AND_ASSIGN(size_t written,
                       syscalls::write(file_, kText.data(), kText.size()));
  EXPECT_EQ(written, kText.size());
  EXPECT_THAT(syscalls::lseek(file_, 0, SEEK_SET), IsOkAndHolds(0));
  std::string buf(kText.size(), '\0');
  ASSERT_OK_AND_ASSIGN(size_t got,
                       syscalls::read(file_, buf.data(), buf.size()));
  EXPECT_EQ(got, kText.size());
  EXPECT_EQ(buf, kText);
  // A nonzero offset and each whence.
  EXPECT_THAT(syscalls::lseek(file_, kShortLength, SEEK_SET),
              IsOkAndHolds(kShortLength));
  EXPECT_THAT(syscalls::lseek(file_, 0, SEEK_END),
              IsOkAndHolds(static_cast<off_t>(kText.size())));
  EXPECT_THAT(syscalls::fsync(file_), IsOk());
  EXPECT_THAT(syscalls::fdatasync(file_), IsOk());
  EXPECT_THAT(syscalls::syncfs(file_), IsOk());
}

TEST_F(BackingOverloadsTest, FtruncateAndFallocateSetTheSize) {
  ASSERT_THAT(syscalls::write(file_, kText.data(), kText.size()), IsOk());
  EXPECT_EQ(FileStat().st_size, static_cast<off_t>(kText.size()));
  ASSERT_THAT(syscalls::ftruncate(file_, kShortLength), IsOk());
  EXPECT_EQ(FileStat().st_size, kShortLength);
  // KEEP_SIZE allocates without growing the file.
  ASSERT_THAT(
      syscalls::fallocate(file_, FALLOC_FL_KEEP_SIZE, 0, kAllocatedLength),
      IsOk());
  EXPECT_EQ(FileStat().st_size, kShortLength);
  ASSERT_THAT(syscalls::fallocate(file_, 0, kOffset, kAllocatedLength), IsOk());
  EXPECT_EQ(FileStat().st_size, kOffset + kAllocatedLength);
}

TEST_F(BackingOverloadsTest, PwriteAndPreadUseTheirOffset) {
  std::string data = "abcd";
  ASSERT_OK_AND_ASSIGN(size_t written, syscalls::pwrite(file_, data.data(),
                                                        data.size(), kOffset));
  EXPECT_EQ(written, data.size());
  EXPECT_EQ(ReadAt(kOffset, data.size()), data);
  EXPECT_EQ(FileStat().st_size, kOffset + static_cast<off_t>(data.size()));
}

TEST_F(BackingOverloadsTest, VectoredCallsMoveAllTheirBuffers) {
  std::string first = "ab";
  std::string second = "cde";
  struct iovec out[2] = {{.iov_base = first.data(), .iov_len = first.size()},
                         {.iov_base = second.data(), .iov_len = second.size()}};
  size_t total = first.size() + second.size();
  ASSERT_OK_AND_ASSIGN(size_t written, syscalls::writev(file_, out, 2));
  EXPECT_EQ(written, total);
  ASSERT_THAT(syscalls::lseek(file_, 0, SEEK_SET), IsOk());
  std::string in_first(first.size(), '\0');
  std::string in_second(second.size(), '\0');
  struct iovec in[2] = {
      {.iov_base = in_first.data(), .iov_len = in_first.size()},
      {.iov_base = in_second.data(), .iov_len = in_second.size()}};
  ASSERT_OK_AND_ASSIGN(size_t got, syscalls::readv(file_, in, 2));
  EXPECT_EQ(got, total);
  EXPECT_EQ(in_first, first);
  EXPECT_EQ(in_second, second);

  // Other bytes, at an offset: a preadv that ignored its offset would read
  // what readv left the file offset at, and find none of these.
  std::string other_first = "xy";
  std::string other_second = "zwv";
  struct iovec other_out[2] = {
      {.iov_base = other_first.data(), .iov_len = other_first.size()},
      {.iov_base = other_second.data(), .iov_len = other_second.size()}};
  ASSERT_OK_AND_ASSIGN(written,
                       syscalls::pwritev(file_, other_out, 2, kOffset));
  EXPECT_EQ(written, total);
  std::ranges::fill(in_first, '\0');
  std::ranges::fill(in_second, '\0');
  ASSERT_OK_AND_ASSIGN(got, syscalls::preadv(file_, in, 2, kOffset));
  EXPECT_EQ(got, total);
  EXPECT_EQ(in_first, other_first);
  EXPECT_EQ(in_second, other_second);
}

TEST_F(BackingOverloadsTest, CopyFileRangeCopiesFromTheFirstToTheSecond) {
  ASSERT_THAT(syscalls::write(file_, kText.data(), kText.size()), IsOk());
  ASSERT_OK_AND_ASSIGN(BackingFd copy,
                       syscalls::openat(BackingDirFd(dir_), "copy",
                                        O_CREAT | O_RDWR, kFileMode));
  // From one offset of the first to another of the second.
  size_t length = kText.size() - kCopyFrom;
  ASSERT_OK_AND_ASSIGN(
      size_t copied,
      syscalls::copy_file_range(file_, kCopyFrom, copy, kOffset, length, 0));
  EXPECT_EQ(copied, length);
  std::string buf(length, '\0');
  ASSERT_THAT(syscalls::pread(copy, buf.data(), buf.size(), kOffset), IsOk());
  EXPECT_EQ(buf, kText.substr(kCopyFrom));
}

TEST_F(BackingOverloadsTest, TheStatCallsAnswerForTheSameFile) {
  ASSERT_THAT(syscalls::write(file_, kText.data(), kText.size()), IsOk());
  struct stat st = FileStat();
  EXPECT_TRUE(S_ISREG(st.st_mode));
  EXPECT_EQ(st.st_mode & kPermissionBits, kFileMode);
  ASSERT_OK_AND_ASSIGN(struct stat by_name,
                       syscalls::fstatat(BackingDirFd(dir_), "f"));
  EXPECT_EQ(by_name.st_ino, st.st_ino);
  ASSERT_OK_AND_ASSIGN(
      struct statx extended,
      syscalls::statx(BackingDirFd(dir_), "f", 0, STATX_SIZE | STATX_INO));
  EXPECT_EQ(extended.stx_size, kText.size());
  EXPECT_EQ(extended.stx_ino, st.st_ino);
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::fstatfs(file_));
  EXPECT_EQ(static_cast<uint64_t>(fs.f_type), kExt4Magic);
  ASSERT_OK_AND_ASSIGN(struct statvfs vfs, syscalls::fstatvfs(file_));
  EXPECT_EQ(vfs.f_namemax, kExt4NameMax);
}

TEST_F(BackingOverloadsTest, TheNameCallsMakeLinkRenameAndRemove) {
  BackingDirFd dir(dir_);
  ASSERT_THAT(syscalls::mkdirat(dir, "sub", kDirMode), IsOk());
  ASSERT_THAT(syscalls::mknodat(dir, "fifo", S_IFIFO | kFileMode, 0), IsOk());
  ASSERT_THAT(syscalls::symlinkat("f", dir, "ln"), IsOk());
  EXPECT_THAT(Names(), ::testing::IsSupersetOf({"f", "sub", "fifo", "ln"}));
  ASSERT_OK_AND_ASSIGN(struct stat sub_stat, syscalls::fstatat(dir, "sub"));
  EXPECT_TRUE(S_ISDIR(sub_stat.st_mode));
  EXPECT_EQ(sub_stat.st_mode & kPermissionBits, kDirMode);
  ASSERT_OK_AND_ASSIGN(struct stat fifo, syscalls::fstatat(dir, "fifo"));
  EXPECT_TRUE(S_ISFIFO(fifo.st_mode));
  // Without following the link, the link; following it, the file.
  ASSERT_OK_AND_ASSIGN(struct stat link,
                       syscalls::fstatat(dir, "ln", AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISLNK(link.st_mode));
  ASSERT_OK_AND_ASSIGN(struct stat followed, syscalls::fstatat(dir, "ln"));
  EXPECT_TRUE(S_ISREG(followed.st_mode));
  char target[2] = {};
  ASSERT_OK_AND_ASSIGN(size_t length,
                       syscalls::readlinkat(dir, "ln", target, sizeof target));
  EXPECT_EQ(std::string_view(target, length), "f");

  // The two directories are told apart: the old name is in the first, the new
  // name in the second.
  ASSERT_OK_AND_ASSIGN(BackingFd sub,
                       syscalls::openat(dir, "sub", O_RDONLY | O_DIRECTORY));
  BackingDirFd sub_dir(sub);
  ASSERT_THAT(syscalls::linkat(dir, "f", sub_dir, "hard", 0), IsOk());
  EXPECT_EQ(FileStat().st_nlink, 2u);
  EXPECT_THAT(syscalls::fstatat(sub_dir, "hard"), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::fstatat(dir, "hard").status()), ENOENT);
  // RENAME_NOREPLACE refuses to replace the file that is there.
  EXPECT_EQ(StatusToErrno(syscalls::renameat2(sub_dir, "hard", dir, "f",
                                              RENAME_NOREPLACE)),
            EEXIST);
  ASSERT_THAT(syscalls::renameat2(sub_dir, "hard", dir, "moved", 0), IsOk());
  EXPECT_THAT(syscalls::fstatat(dir, "moved"), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::fstatat(sub_dir, "hard").status()), ENOENT);
  ASSERT_THAT(syscalls::unlinkat(dir, "moved", 0), IsOk());
  EXPECT_EQ(FileStat().st_nlink, 1u);
  ASSERT_THAT(syscalls::unlinkat(dir, "sub", AT_REMOVEDIR), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::fstatat(dir, "sub").status()), ENOENT);
}

TEST_F(BackingOverloadsTest, TheAttributeCallsChangeWhatTheyName) {
  BackingDirFd dir(dir_);
  ASSERT_THAT(syscalls::fchmod(file_, kChangedMode), IsOk());
  EXPECT_EQ(FileStat().st_mode & kPermissionBits, kChangedMode);
  ASSERT_THAT(syscalls::fchmodat(dir, "f", kFileMode, 0), IsOk());
  EXPECT_EQ(FileStat().st_mode & kPermissionBits, kFileMode);

  struct timespec times[2] = {{.tv_sec = kAccessTime, .tv_nsec = 0},
                              {.tv_sec = kModifyTime, .tv_nsec = 0}};
  ASSERT_THAT(syscalls::futimens(file_, times), IsOk());
  EXPECT_EQ(FileStat().st_atim.tv_sec, kAccessTime);
  EXPECT_EQ(FileStat().st_mtim.tv_sec, kModifyTime);
  struct timespec other[2] = {{.tv_sec = kOtherAccessTime, .tv_nsec = 0},
                              {.tv_sec = kOtherModifyTime, .tv_nsec = 0}};
  ASSERT_THAT(syscalls::utimensat(dir, "f", other, 0), IsOk());
  EXPECT_EQ(FileStat().st_atim.tv_sec, kOtherAccessTime);
  EXPECT_EQ(FileStat().st_mtim.tv_sec, kOtherModifyTime);

  // Distinct ids (the test runs as root).
  ASSERT_THAT(syscalls::fchownat(dir, "f", kUid, kGid, 0), IsOk());
  EXPECT_EQ(FileStat().st_uid, kUid);
  EXPECT_EQ(FileStat().st_gid, kGid);

  // On a symlink, AT_SYMLINK_NOFOLLOW acts on the link and not on the file.
  ASSERT_THAT(syscalls::symlinkat("f", dir, "ln"), IsOk());
  ASSERT_THAT(syscalls::fchownat(dir, "ln", kGid, kUid, AT_SYMLINK_NOFOLLOW),
              IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat link,
                       syscalls::fstatat(dir, "ln", AT_SYMLINK_NOFOLLOW));
  EXPECT_EQ(link.st_uid, kGid);
  EXPECT_EQ(link.st_gid, kUid);
  EXPECT_EQ(FileStat().st_uid, kUid);
  struct timespec link_times[2] = {{.tv_sec = kOtherModifyTime, .tv_nsec = 0},
                                   {.tv_sec = kOtherAccessTime, .tv_nsec = 0}};
  ASSERT_THAT(syscalls::utimensat(dir, "ln", link_times, AT_SYMLINK_NOFOLLOW),
              IsOk());
  ASSERT_OK_AND_ASSIGN(link, syscalls::fstatat(dir, "ln", AT_SYMLINK_NOFOLLOW));
  EXPECT_EQ(link.st_mtim.tv_sec, kOtherAccessTime);
  EXPECT_EQ(FileStat().st_mtim.tv_sec, kOtherModifyTime);
}

TEST_F(BackingOverloadsTest, TheXattrCallsSetListGetAndRemove) {
  std::vector<uint8_t> value = {1, 2};
  std::string name(kAttrName);
  ASSERT_THAT(syscalls::fsetxattr(file_, name, value, 0), IsOk());
  // XATTR_CREATE refuses to replace the attribute that is there.
  EXPECT_EQ(
      StatusToErrno(syscalls::fsetxattr(file_, name, value, XATTR_CREATE)),
      EEXIST);
  ASSERT_OK_AND_ASSIGN(size_t size,
                       syscalls::fgetxattr(file_, name, nullptr, 0));
  EXPECT_EQ(size, value.size());
  std::vector<uint8_t> fetched(size);
  ASSERT_THAT(syscalls::fgetxattr(file_, name, fetched.data(), fetched.size()),
              IsOkAndHolds(value.size()));
  EXPECT_EQ(fetched, value);
  ASSERT_OK_AND_ASSIGN(size_t list_size,
                       syscalls::flistxattr(file_, nullptr, 0));
  std::string list(list_size, '\0');
  ASSERT_THAT(syscalls::flistxattr(file_, list.data(), list.size()),
              IsOkAndHolds(list_size));
  EXPECT_THAT(list, ::testing::HasSubstr(name));
  ASSERT_THAT(syscalls::fremovexattr(file_, name), IsOk());
  EXPECT_EQ(
      StatusToErrno(syscalls::fgetxattr(file_, name, nullptr, 0).status()),
      ENODATA);
}

// The two calls that make a descriptor return a backing one: valid, closed on
// exec.
TEST_F(BackingOverloadsTest, OpenatMakesAValidCloseOnExecDescriptor) {
  absl::StatusOr<BackingFd> opened = syscalls::openat(
      BackingDirFd::Cwd(), ::testing::TempDir(), O_RDONLY | O_DIRECTORY);
  ASSERT_THAT(opened, IsOk());
  EXPECT_TRUE(opened->valid());
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFD>(*opened));
  EXPECT_NE(flags & FD_CLOEXEC, 0);
}

TEST_F(BackingOverloadsTest, OpenByHandleAtOpensTheNamedFileCloseOnExec) {
  absl::FixedArray<uint8_t> handle_buf(sizeof(file_handle) + MAX_HANDLE_SZ, 0);
  auto *handle = reinterpret_cast<file_handle *>(handle_buf.data());
  handle->handle_bytes = MAX_HANDLE_SZ;
  int mount_id = 0;
  ASSERT_THAT(
      syscalls::name_to_handle_at(BackingDirFd(dir_), "f", *handle, mount_id),
      IsOk());
  ASSERT_OK_AND_ASSIGN(BackingFd opened,
                       syscalls::open_by_handle_at(dir_, *handle, O_RDONLY));
  EXPECT_TRUE(opened.valid());
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFD>(opened));
  EXPECT_NE(flags & FD_CLOEXEC, 0);
  ASSERT_OK_AND_ASSIGN(struct stat by_handle, syscalls::fstat(opened));
  EXPECT_EQ(by_handle.st_ino, FileStat().st_ino);
}

TEST_F(BackingOverloadsTest, IoctlAndFcntlActOnTheDescriptor) {
  uint32_t typed = 0;
  uint32_t untyped = 0;
  ASSERT_THAT(syscalls::ioctl<FS_IOC_GETVERSION>(file_, &typed), IsOk());
  ASSERT_THAT(syscalls::ioctl(file_, FS_IOC_GETVERSION, &untyped), IsOk());
  EXPECT_EQ(typed, untyped);
  // The form without an argument: ext4 has no btrfs sync.
  EXPECT_EQ(StatusToErrno(syscalls::ioctl<BTRFS_IOC_SYNC>(dir_).status()),
            ENOTTY);

  ASSERT_THAT(syscalls::fcntl<F_SETFL>(file_, O_APPEND), IsOk());
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFL>(file_));
  EXPECT_NE(flags & O_APPEND, 0);
}

TEST_F(BackingOverloadsTest, FailuresCarryTheErrno) {
  EXPECT_EQ(StatusToErrno(
                syscalls::openat(BackingDirFd(dir_), "nonexistent").status()),
            ENOENT);
  BackingFd not_open;
  char buf[1];
  EXPECT_EQ(StatusToErrno(syscalls::read(not_open, buf, sizeof buf).status()),
            EBADF);
}

// A call on a BackingFd resolves to the overload, which the thin functions do
// not accept: the same shapes as backing_fd_test's refusals, now viable.
template <typename Fd>
concept ReadViable =
    requires(const Fd &fd, void *buf) { syscalls::read(fd, buf, 1); };
template <typename Dir>
concept OpenatViable = requires(Dir dir) { syscalls::openat(dir, "x"); };
template <typename Fd>
concept FcntlGetFlViable =
    requires(const Fd &fd) { syscalls::fcntl<F_GETFL>(fd); };
template <typename Fd>
concept IoctlViable = requires(const Fd &fd, uint32_t *version) {
  syscalls::ioctl<FS_IOC_GETVERSION>(fd, version);
};

// A request that opens a descriptor is not made on a backing one.
template <typename Fd>
concept ParentIoctlViable =
    requires(const Fd &fd) { syscalls::ioctl<NS_GET_PARENT>(fd); };

TEST(BackingSyscallsTest, TheOverloadsAreViableForTheBackingTypes) {
  static_assert(ParentIoctlViable<FileDescriptor>);
  static_assert(!ParentIoctlViable<BackingFd>);
  static_assert(ReadViable<BackingFd>);
  static_assert(ReadViable<FileDescriptor>);
  static_assert(OpenatViable<BackingDirFd>);
  static_assert(OpenatViable<DirFd>);
  static_assert(FcntlGetFlViable<BackingFd>);
  static_assert(IoctlViable<BackingFd>);
}

// Every wrapper reaches the kernel, which refuses the descriptor or the path.
TEST(BackingSyscallsTest, EveryWrapperReachesTheKernel) {
  for (const auto &[name, status] : CallEveryBackingWrapper()) {
    EXPECT_THAT(GetErrnoFromStatus(status),
                IsOkAndHolds(::testing::AnyOf(EBADF, ENOENT)))
        << name << ": " << status;
  }
}

}  // namespace
}  // namespace dcfs
