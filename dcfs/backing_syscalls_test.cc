// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/backing_syscalls.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/mount.h>
#include <linux/nsfs.h>
#include <linux/stat.h>
#include <linux/xattr.h>
#include <sys/inotify.h>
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

#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_fd.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/ioctl_requests.h"           // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace bedrock {

// Instantiated in backing_syscalls.cc, which alone has its definition.
extern template absl::StatusOr<int> syscalls::ioctl<FUSE_DEV_IOC_BACKING_OPEN>(
    const FileDescriptor &device, const BackingFd &backing);

}  // namespace bedrock

namespace dcfs {

namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// The modes of what the tests make.
constexpr mode_t kFileMode = 0600;
constexpr mode_t kDirMode = 0700;
// The size of a buffer that no call here fills.
constexpr size_t kSmallBuffer = 16;

// The backing wrappers answer a failed syscall with its errno: a descriptor
// that is not open, a path that does not exist.
TEST(BackingSyscallsTest, FailedSyscallsCarryTheErrno) {
  FileDescriptor not_open;
  char buf[kSmallBuffer];
  const std::span<const uint8_t> value;
  EXPECT_EQ(StatusToErrno(BackingRead(not_open, buf, sizeof buf).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(BackingSetxattr("/no/such/file", "user.x", value, 0)),
            ENOENT);
  EXPECT_EQ(StatusToErrno(BackingRemovexattr("/no/such/file", "user.x")),
            ENOENT);
  EXPECT_EQ(
      StatusToErrno(BackingMknodat(not_open, "x", S_IFREG | kFileMode, 0)),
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
  char buf[kSmallBuffer] = {};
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
      {"Fchmodat", BackingFchmodat(not_open, "x", kFileMode, 0)},
      {"Fchmodat2", BackingFchmodat2(not_open, "x", S_IRUSR | S_IWUSR, 0)},
      {"Utimensat", BackingUtimensat(not_open, "x", times, 0)},
      {"Linkat", BackingLinkat(not_open, "x", not_open, "y", 0)},
      {"Unlinkat", BackingUnlinkat(not_open, "x", 0)},
      {"Renameat2", BackingRenameat2(not_open, "x", not_open, "y", 0)},
      {"Mkdirat", BackingMkdirat(not_open, "x", kDirMode)},
      {"Mknodat", BackingMknodat(not_open, "x", S_IFIFO | kFileMode, 0)},
      {"Symlinkat", BackingSymlinkat("x", not_open, "y")},
      {"Fchmod", BackingFchmod(not_open, kFileMode)},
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
      {"Pwritev2",
       BackingPwritev2(not_open, std::span(&iov, 1), 0, 0).status()},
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
constexpr mode_t kChangedMode = 0640;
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
// The size of a FUSE request buffer: at least FUSE_MIN_READ_BUFFER.
constexpr size_t kFuseRequestBuffer = 1 << 17;
// FUSE_INIT's flags2 are the upper 32 bits of the capability flags.
constexpr int kFlags2Shift = 32;

class BackingOverloadsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string path,
                         MakeTempDirectory(::testing::TempDir(), "overloads"));
    ASSERT_OK_AND_ASSIGN(dir_, syscalls::openat(BackingDirFd::kCwd, path,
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

  // The names in `dir_` but "." and "..", by getdents64.
  std::vector<std::string> Names() {
    std::vector<char> buf(kDirentBufferSize);
    absl::StatusOr<ssize_t> bytes =
        syscalls::getdents64(dir_, buf.data(), buf.size());
    EXPECT_THAT(bytes, IsOk());
    std::vector<std::string> names;
    EXPECT_THAT(
        ForEachDirentName(
            std::span(buf).first(static_cast<size_t>(bytes.value_or(0))),
            [&](std::string_view name) { names.emplace_back(name); }),
        IsOk());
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

// The calls with no Backing* twin, on an O_PATH descriptor where they act
// through its magic link: the f* calls refuse such a descriptor, so a wrong
// callee fails, and each result is read back by another call.
class BackingNewCallsTest : public BackingOverloadsTest {
 protected:
  void SetUp() override {
    BackingOverloadsTest::SetUp();
    ASSERT_OK_AND_ASSIGN(opath_,
                         syscalls::openat(BackingDirFd(dir_), "f", O_PATH));
  }

  BackingFd opath_;
};

TEST_F(BackingNewCallsTest, TheXattrCallsActOnTheObjectOfAnOPathDescriptor) {
  std::vector<uint8_t> value = {1, 2};
  std::string name(kAttrName);
  ASSERT_THAT(syscalls::setxattr(opath_, name, value, 0), IsOk());
  // XATTR_CREATE refuses to replace the attribute that is there.
  EXPECT_EQ(
      StatusToErrno(syscalls::setxattr(opath_, name, value, XATTR_CREATE)),
      EEXIST);
  // The attribute is the file's: its own descriptor reads it.
  std::vector<uint8_t> by_file(value.size());
  ASSERT_THAT(syscalls::fgetxattr(file_, name, by_file.data(), by_file.size()),
              IsOkAndHolds(value.size()));
  EXPECT_EQ(by_file, value);
  ASSERT_OK_AND_ASSIGN(size_t size,
                       syscalls::getxattr(opath_, name, nullptr, 0));
  EXPECT_EQ(size, value.size());
  std::vector<uint8_t> fetched(size);
  ASSERT_THAT(syscalls::getxattr(opath_, name, fetched.data(), fetched.size()),
              IsOkAndHolds(value.size()));
  EXPECT_EQ(fetched, value);
  ASSERT_OK_AND_ASSIGN(size_t list_size,
                       syscalls::listxattr(opath_, nullptr, 0));
  std::string list(list_size, '\0');
  ASSERT_THAT(syscalls::listxattr(opath_, list.data(), list.size()),
              IsOkAndHolds(list_size));
  EXPECT_THAT(list, ::testing::HasSubstr(name));
  ASSERT_THAT(syscalls::removexattr(opath_, name), IsOk());
  EXPECT_EQ(
      StatusToErrno(syscalls::fgetxattr(file_, name, nullptr, 0).status()),
      ENODATA);
}

TEST_F(BackingNewCallsTest, TruncateSetsTheSizeOfTheObject) {
  ASSERT_THAT(syscalls::write(file_, kText.data(), kText.size()), IsOk());
  ASSERT_THAT(syscalls::truncate(opath_, kShortLength), IsOk());
  EXPECT_EQ(FileStat().st_size, kShortLength);
  ASSERT_THAT(syscalls::truncate(opath_, kAllocatedLength), IsOk());
  EXPECT_EQ(FileStat().st_size, kAllocatedLength);
}

TEST_F(BackingNewCallsTest, OpenMakesACloseOnExecDescriptorWithTheFlagsGiven) {
  ASSERT_THAT(syscalls::write(file_, kText.data(), kText.size()), IsOk());
  ASSERT_OK_AND_ASSIGN(BackingFd append,
                       syscalls::open(opath_, O_WRONLY | O_APPEND));
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFL>(append));
  EXPECT_EQ(flags & O_ACCMODE, O_WRONLY);
  EXPECT_NE(flags & O_APPEND, 0);
  ASSERT_OK_AND_ASSIGN(int descriptor_flags, syscalls::fcntl<F_GETFD>(append));
  EXPECT_NE(descriptor_flags & FD_CLOEXEC, 0);
  // The write lands after the text, as O_APPEND says, and the descriptor is
  // of the file: another descriptor of it reads the bytes.
  ASSERT_THAT(syscalls::write(append, "!", 1), IsOk());
  EXPECT_EQ(ReadAt(0, kText.size() + 1), std::string(kText) + "!");
  // Read-only, it refuses a write.
  ASSERT_OK_AND_ASSIGN(BackingFd read_only, syscalls::open(opath_, O_RDONLY));
  EXPECT_EQ(StatusToErrno(syscalls::write(read_only, "?", 1).status()), EBADF);
}

TEST_F(BackingNewCallsTest, FchmodatAndUtimensatChangeTheObject) {
  ASSERT_THAT(syscalls::fchmodat(opath_, kChangedMode), IsOk());
  EXPECT_EQ(FileStat().st_mode & kPermissionBits, kChangedMode);
  struct timespec times[2] = {{.tv_sec = kAccessTime, .tv_nsec = 0},
                              {.tv_sec = kModifyTime, .tv_nsec = 0}};
  ASSERT_THAT(syscalls::utimensat(opath_, times), IsOk());
  EXPECT_EQ(FileStat().st_atim.tv_sec, kAccessTime);
  EXPECT_EQ(FileStat().st_mtim.tv_sec, kModifyTime);
}

// The descriptor directory, opened as CloneSource opens it:
// /proc/thread-self/fd as a descriptor, through which the link of a descriptor
// is read from the root the directory was opened under.
TEST_F(BackingNewCallsTest, ReadlinkIsThePathOfTheObject) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fds,
      BackingOpenat(DirFd::kCwd, "/proc/thread-self/fd", O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(std::string dir_path, syscalls::readlink(fds, dir_));
  ASSERT_OK_AND_ASSIGN(std::string file_path, syscalls::readlink(fds, opath_));
  EXPECT_EQ(file_path, dir_path + "/f");
  // Of a symbolic link opened as itself, the link's own path, not its target.
  ASSERT_THAT(syscalls::symlinkat("f", BackingDirFd(dir_), "ln"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      BackingFd link,
      syscalls::openat(BackingDirFd(dir_), "ln", O_PATH | O_NOFOLLOW));
  EXPECT_THAT(syscalls::readlink(fds, link), IsOkAndHolds(dir_path + "/ln"));
  // The same file as the descriptor's: the path names it.
  ASSERT_OK_AND_ASSIGN(struct stat by_path, syscalls::stat(file_path));
  EXPECT_EQ(by_path.st_ino, FileStat().st_ino);
  // The name is the descriptor's: another descriptor of the same directory has
  // a link of its own to the same path, and a link that is not there fails.
  ASSERT_OK_AND_ASSIGN(
      BackingFd again,
      syscalls::openat(BackingDirFd(dir_), ".", O_PATH | O_DIRECTORY));
  EXPECT_THAT(syscalls::readlink(fds, again), IsOkAndHolds(dir_path));
  BackingFd not_open;
  EXPECT_EQ(StatusToErrno(syscalls::readlink(fds, not_open).status()), ENOENT);
  // An object that was unlinked: d_path adds " (deleted)".
  ASSERT_THAT(syscalls::unlinkat(BackingDirFd(dir_), "f", 0), IsOk());
  EXPECT_THAT(syscalls::readlink(fds, opath_),
              IsOkAndHolds(file_path + " (deleted)"));
}

// IN_DONT_FOLLOW would watch the magic link's own inode and never report the
// object's events: refused, whatever else the mask holds.
TEST_F(BackingNewCallsTest, InotifyAddWatchRefusesInDontFollow) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify, syscalls::inotify_init1(0));
  EXPECT_THAT(
      syscalls::inotify_add_watch(inotify, dir_, IN_CREATE | IN_DONT_FOLLOW),
      StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(syscalls::inotify_add_watch(inotify, dir_, IN_CREATE), IsOk());
}

// O_NOFOLLOW (fs/open.c:build_open_flags leaves out LOOKUP_FOLLOW, so the open
// is of the magic link's own inode: with O_PATH a descriptor that is not of the
// backing object) and O_CREAT with O_EXCL (build_open_flags adds O_NOFOLLOW,
// and the link exists) are refused. O_CREAT alone and O_TMPFILE follow the
// link (fs/namei.c:do_tmpfile makes an unnamed file in the directory it
// reaches), so they open the object.
TEST_F(BackingNewCallsTest, OpenRefusesWhatStopsAtTheLinkAndAcceptsTheRest) {
  for (int flags : {O_PATH | O_NOFOLLOW, O_RDONLY | O_NOFOLLOW,
                    O_RDWR | O_CREAT | O_EXCL}) {
    EXPECT_THAT(syscalls::open(opath_, flags),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << flags;
  }
  EXPECT_THAT(syscalls::open(opath_, O_PATH), IsOk());
  EXPECT_THAT(syscalls::open(dir_, O_RDONLY | O_DIRECTORY), IsOk());

  // O_CREAT alone, and O_EXCL alone, open the file that is there, and read
  // what it holds.
  ASSERT_THAT(syscalls::write(file_, kText.data(), kText.size()), IsOk());
  for (int flags : {O_RDONLY | O_CREAT, O_RDONLY | O_EXCL}) {
    ASSERT_OK_AND_ASSIGN(BackingFd existing, syscalls::open(opath_, flags));
    std::string buf(kText.size(), '\0');
    ASSERT_THAT(syscalls::read(existing, buf.data(), buf.size()),
                IsOkAndHolds(kText.size()))
        << flags;
    EXPECT_EQ(buf, kText) << flags;
  }

  // O_TMPFILE makes an unnamed file in the directory the descriptor is of.
  ASSERT_OK_AND_ASSIGN(BackingFd unnamed,
                       syscalls::open(dir_, O_TMPFILE | O_RDWR, kFileMode));
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::fstat(unnamed));
  EXPECT_TRUE(S_ISREG(st.st_mode));
  EXPECT_EQ(st.st_nlink, 0u);
  EXPECT_EQ(st.st_mode & kPermissionBits, kFileMode);
}

TEST_F(BackingNewCallsTest, OpenTreeOpensTheMountAtThePath) {
  ASSERT_THAT(syscalls::mkdirat(BackingDirFd(dir_), "sub", kDirMode), IsOk());
  ASSERT_OK_AND_ASSIGN(
      BackingFd sub,
      syscalls::openat(BackingDirFd(dir_), "sub", O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(
      syscalls::openat(BackingDirFd(sub), "inner", O_CREAT | O_RDWR, kFileMode),
      IsOk());
  // A clone of "sub" relative to the directory: the path, not the descriptor,
  // is what it copies, and it holds the file made inside.
  ASSERT_OK_AND_ASSIGN(BackingFd clone,
                       syscalls::open_tree(dir_, "sub", OPEN_TREE_CLONE));
  EXPECT_THAT(syscalls::fstatat(BackingDirFd(clone), "inner"), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::fstatat(BackingDirFd(clone), "f").status()),
            ENOENT);
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFD>(clone));
  EXPECT_NE(flags & FD_CLOEXEC, 0);

  // With AT_EMPTY_PATH and no path, the descriptor's own: a clone is a mount
  // of its own, and without OPEN_TREE_CLONE it is the descriptor's mount.
  auto mount_id = [](const BackingFd &fd) -> uint64_t {
    absl::StatusOr<struct statx> stx =
        syscalls::statx(BackingDirFd(fd), "", AT_EMPTY_PATH, STATX_MNT_ID);
    EXPECT_THAT(stx, IsOk());
    return stx.ok() ? stx->stx_mnt_id : 0;
  };
  ASSERT_OK_AND_ASSIGN(
      BackingFd copy,
      syscalls::open_tree(dir_, "", OPEN_TREE_CLONE | AT_EMPTY_PATH));
  ASSERT_OK_AND_ASSIGN(BackingFd same,
                       syscalls::open_tree(dir_, "", AT_EMPTY_PATH));
  EXPECT_NE(mount_id(copy), mount_id(dir_));
  EXPECT_EQ(mount_id(same), mount_id(dir_));
  EXPECT_THAT(syscalls::fstatat(BackingDirFd(copy), "f"), IsOk());
}

TEST_F(BackingNewCallsTest, InotifyAddWatchWatchesTheObjectOfTheDescriptor) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor inotify, syscalls::inotify_init1(0));
  // IN_ONLYDIR refuses a watch of the file.
  EXPECT_EQ(StatusToErrno(syscalls::inotify_add_watch(inotify, opath_,
                                                      IN_CREATE | IN_ONLYDIR)
                              .status()),
            ENOTDIR);
  ASSERT_OK_AND_ASSIGN(int watch, syscalls::inotify_add_watch(
                                      inotify, dir_, IN_CREATE | IN_ONLYDIR));
  // A creation is reported, and a deletion, which the mask leaves out, is not:
  // one event is all the instance holds.
  ASSERT_THAT(
      syscalls::openat(BackingDirFd(dir_), "made", O_CREAT | O_RDWR, kFileMode),
      IsOk());
  ASSERT_THAT(syscalls::unlinkat(BackingDirFd(dir_), "f", 0), IsOk());
  alignas(struct inotify_event) char buf[kDirentBufferSize];
  ASSERT_OK_AND_ASSIGN(size_t got, BackingRead(inotify, buf, sizeof buf));
  ASSERT_GE(got, sizeof(struct inotify_event));
  auto event = Load<struct inotify_event>(buf);
  EXPECT_EQ(event.wd, watch);
  EXPECT_EQ(event.mask, static_cast<uint32_t>(IN_CREATE));
  EXPECT_EQ(got, sizeof event + event.len);
  EXPECT_STREQ(std::span(buf).subspan(sizeof event).data(), "made");
}

// The kernel's FUSE passthrough registration (fs/fuse/backing.c:
// fuse_backing_open, Linux v7.3-rc7) on a connection of the test's own: the
// INIT reply grants FUSE_PASSTHROUGH, so that the registration of a regular
// file succeeds with a backing id, and of the directory, which has the
// descriptor's number, fails with EISDIR (a wrong descriptor would not).
TEST_F(BackingOverloadsTest, FuseBackingOpenRegistersTheDescriptorGiven) {
  ASSERT_OK_AND_ASSIGN(std::string mountpoint,
                       MakeTempDirectory(::testing::TempDir(), "fuse"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  ASSERT_THAT(
      BackingMount("overloads-fuse", mountpoint, "fuse", 0, data.c_str()),
      IsOk());
  absl::Cleanup unmount = [&] {
    EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
  };

  // The INIT request, at least the size of the largest request header.
  std::vector<char> request(kFuseRequestBuffer);
  ASSERT_OK_AND_ASSIGN(size_t read_size,
                       BackingRead(device, request.data(), request.size()));
  ASSERT_GE(read_size, sizeof(fuse_in_header) + sizeof(fuse_init_in));
  auto header = Load<fuse_in_header>(request);
  auto in = Load<fuse_init_in>(std::span(request).subspan(sizeof header));
  ASSERT_EQ(header.opcode, static_cast<uint32_t>(FUSE_INIT));
  ASSERT_NE(in.flags & FUSE_INIT_EXT, 0u);
  ASSERT_NE(
      (static_cast<uint64_t>(in.flags2) << kFlags2Shift) & FUSE_PASSTHROUGH,
      0u);
  struct {
    fuse_out_header header;
    fuse_init_out body;
  } reply = {};
  reply.header.len = sizeof reply;
  reply.header.unique = header.unique;
  reply.body.major = FUSE_KERNEL_VERSION;
  reply.body.minor = in.minor;
  reply.body.flags = FUSE_INIT_EXT;
  reply.body.flags2 = static_cast<uint32_t>(FUSE_PASSTHROUGH >> kFlags2Shift);
  reply.body.max_stack_depth = 1;
  ASSERT_THAT(BackingWrite(device, &reply, sizeof reply),
              IsOkAndHolds(sizeof reply));

  ASSERT_OK_AND_ASSIGN(
      int first, syscalls::ioctl<FUSE_DEV_IOC_BACKING_OPEN>(device, file_));
  ASSERT_OK_AND_ASSIGN(
      int second, syscalls::ioctl<FUSE_DEV_IOC_BACKING_OPEN>(device, file_));
  EXPECT_GT(first, 0);
  EXPECT_NE(first, second);
  EXPECT_EQ(
      StatusToErrno(
          syscalls::ioctl<FUSE_DEV_IOC_BACKING_OPEN>(device, dir_).status()),
      EISDIR);
}

// The two calls that make a descriptor return a backing one: valid, closed on
// exec.
TEST_F(BackingOverloadsTest, OpenatMakesAValidCloseOnExecDescriptor) {
  absl::StatusOr<BackingFd> opened = syscalls::openat(
      BackingDirFd::kCwd, ::testing::TempDir(), O_RDONLY | O_DIRECTORY);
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
