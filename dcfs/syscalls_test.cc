// SPDX-License-Identifier: MIT
#include "dcfs/syscalls.h"

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/limits.h>
#include <linux/prctl.h>
#include <linux/stat.h>
#include <sched.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syslog.h>
#include <sys/types.h>
#include <syslog.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/fixed_array.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/backing_door.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls_backing.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/capabilities.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

class SyscallsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char *tmpdir = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmpdir, nullptr);
    ASSERT_OK_AND_ASSIGN(
        tmpdir_, syscalls::openat(AT_FDCWD, tmpdir, O_PATH | O_DIRECTORY));
    tmpdir_fd_ = *tmpdir_;

    // Create a test file
    ASSERT_OK_AND_ASSIGN(file_, syscalls::openat(tmpdir_fd_, "test_file",
                                                 O_CREAT | O_RDWR, 0600));
    file_fd_ = *file_;
  }

  FileDescriptor tmpdir_;
  FileDescriptor file_;
  int tmpdir_fd_ = -1;
  int file_fd_ = -1;
};

TEST_F(SyscallsTest, WriteAndReadRoundTrip) {
  const std::string data = "hello world";
  auto written_result = syscalls::write(file_fd_, data.data(), data.size());
  ASSERT_THAT(written_result, IsOk());
  EXPECT_EQ(*written_result, data.size());

  auto pos_result = syscalls::lseek(file_fd_, 0, SEEK_SET);
  ASSERT_THAT(pos_result, IsOk());
  EXPECT_EQ(*pos_result, 0);

  std::string buf(data.size(), '\0');
  auto read_result = syscalls::read(file_fd_, buf.data(), buf.size());
  ASSERT_THAT(read_result, IsOk());
  EXPECT_EQ(*read_result, data.size());
  EXPECT_EQ(buf, data);
}

TEST_F(SyscallsTest, PwriteAndPreadRoundTrip) {
  const std::string data = "test data";
  auto written_result = syscalls::pwrite(file_fd_, data.data(), data.size(), 0);
  ASSERT_THAT(written_result, IsOk());
  EXPECT_EQ(*written_result, data.size());

  std::string buf(data.size(), '\0');
  auto read_result = syscalls::pread(file_fd_, buf.data(), buf.size(), 0);
  ASSERT_THAT(read_result, IsOk());
  EXPECT_EQ(*read_result, data.size());
  EXPECT_EQ(buf, data);
}

TEST_F(SyscallsTest, FtruncateAndFstat) {
  const off_t new_size = 42;
  EXPECT_THAT(syscalls::ftruncate(file_fd_, new_size), IsOk());

  auto st_result = syscalls::fstat(file_fd_);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_EQ(st_result->st_size, new_size);
}

TEST_F(SyscallsTest, FallocateSkipIfNotSupported) {
  absl::Status status = syscalls::fallocate(file_fd_, 0, 0, 4096);
  if (!status.ok()) {
    auto errno_val = GetErrnoFromStatus(status);
    if (errno_val.ok() && (*errno_val == EOPNOTSUPP || *errno_val == ENOTSUP)) {
      GTEST_SKIP() << "fallocate not supported on this filesystem";
    }
  }
  EXPECT_THAT(status, IsOk());
}

TEST_F(SyscallsTest, FsyncAndFdatasync) {
  const std::string data = "sync test";
  ASSERT_THAT(syscalls::write(file_fd_, data.data(), data.size()), IsOk());
  EXPECT_THAT(syscalls::fsync(file_fd_), IsOk());
  EXPECT_THAT(syscalls::fdatasync(file_fd_), IsOk());
}

TEST_F(SyscallsTest, FchmodAndFstatat) {
  const mode_t new_mode = 0644;
  EXPECT_THAT(syscalls::fchmod(file_fd_, new_mode), IsOk());

  auto st_result =
      syscalls::fstatat(tmpdir_fd_, "test_file", AT_SYMLINK_NOFOLLOW);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_EQ(st_result->st_mode & 0777, new_mode);
}

TEST_F(SyscallsTest, FutimensSetsMtime) {
  struct timespec times[2];
  times[0].tv_sec = 1000000;
  times[0].tv_nsec = 0;
  times[1].tv_sec = 2000000;
  times[1].tv_nsec = 0;

  EXPECT_THAT(syscalls::futimens(file_fd_, times), IsOk());

  auto st_result = syscalls::fstat(file_fd_);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_EQ(st_result->st_mtime, 2000000);
}

TEST_F(SyscallsTest, MkdiratAndFstatat) {
  EXPECT_THAT(syscalls::mkdirat(tmpdir_fd_, "test_dir", 0755), IsOk());

  auto st_result = syscalls::fstatat(tmpdir_fd_, "test_dir", 0);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_TRUE(S_ISDIR(st_result->st_mode));
}

TEST_F(SyscallsTest, SymlinkatAndReadlinkat) {
  const std::string target = "test_file";
  EXPECT_THAT(syscalls::symlinkat(target, tmpdir_fd_, "test_link"), IsOk());

  char buf[64];
  auto n = syscalls::readlinkat(tmpdir_fd_, "test_link", buf, sizeof(buf));
  ASSERT_THAT(n, IsOk());
  EXPECT_EQ(std::string(buf, *n), target);
  // A full buffer is the caller's cue that the target may be longer.
  EXPECT_THAT(syscalls::readlinkat(tmpdir_fd_, "test_link", buf, 4),
              IsOkAndHolds(4u));
}

TEST_F(SyscallsTest, LinkatRaisesStNlink) {
  auto st_before = syscalls::fstat(file_fd_);
  ASSERT_THAT(st_before, IsOk());

  EXPECT_THAT(
      syscalls::linkat(tmpdir_fd_, "test_file", tmpdir_fd_, "test_link2", 0),
      IsOk());

  auto st_after = syscalls::fstat(file_fd_);
  ASSERT_THAT(st_after, IsOk());
  EXPECT_EQ(st_after->st_nlink, st_before->st_nlink + 1);
}

TEST_F(SyscallsTest, Renameat2WithRenameNoreplace) {
  ASSERT_THAT(
      syscalls::openat(tmpdir_fd_, "test_file2", O_CREAT | O_RDWR, 0600),
      IsOk());  // the descriptor closes at once

  absl::Status status = syscalls::renameat2(tmpdir_fd_, "test_file", tmpdir_fd_,
                                            "test_file2", RENAME_NOREPLACE);
  EXPECT_FALSE(status.ok());
  auto errno_val = GetErrnoFromStatus(status);
  EXPECT_TRUE(errno_val.ok());
  EXPECT_EQ(*errno_val, EEXIST);

  EXPECT_THAT(syscalls::unlinkat(tmpdir_fd_, "test_file2", 0), IsOk());
}

TEST_F(SyscallsTest, Renameat2WithZeroFlags) {
  EXPECT_THAT(syscalls::renameat2(tmpdir_fd_, "test_file", tmpdir_fd_,
                                  "test_file_renamed", 0),
              IsOk());

  EXPECT_THAT(
      syscalls::fstatat(tmpdir_fd_, "test_file_renamed", AT_SYMLINK_NOFOLLOW),
      IsOk());
  EXPECT_THAT(syscalls::fstatat(tmpdir_fd_, "test_file", AT_SYMLINK_NOFOLLOW),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(SyscallsTest, UnlinkatRemovesFile) {
  ASSERT_THAT(syscalls::fstatat(tmpdir_fd_, "test_file", AT_SYMLINK_NOFOLLOW),
              IsOk());

  EXPECT_THAT(syscalls::unlinkat(tmpdir_fd_, "test_file", 0), IsOk());

  auto status_result =
      syscalls::fstatat(tmpdir_fd_, "test_file", AT_SYMLINK_NOFOLLOW);
  EXPECT_FALSE(status_result.ok());
  auto errno_val = GetErrnoFromStatus(status_result.status());
  EXPECT_TRUE(errno_val.ok());
  EXPECT_EQ(*errno_val, ENOENT);
}

TEST_F(SyscallsTest, MknodatFIFO) {
  EXPECT_THAT(syscalls::mknodat(tmpdir_fd_, "test_fifo", S_IFIFO | 0600, 0),
              IsOk());

  auto st_result = syscalls::fstatat(tmpdir_fd_, "test_fifo", 0);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_TRUE(S_ISFIFO(st_result->st_mode));
}

TEST_F(SyscallsTest, FsetxattrFgetxattrFremovexattr) {
  const std::string attr_name = "user.dcfs_test";
  const std::string attr_value = "test_value";

  absl::Status set_status = syscalls::fsetxattr(
      file_fd_, attr_name,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(attr_value.data()),
          attr_value.size()),
      0);
  if (!set_status.ok()) {
    auto errno_val = GetErrnoFromStatus(set_status);
    if (errno_val.ok() && (*errno_val == ENOTSUP || *errno_val == EOPNOTSUPP)) {
      GTEST_SKIP() << "Extended attributes not supported on this filesystem";
    }
  }
  EXPECT_THAT(set_status, IsOk());

  // A null buffer asks for the size; then read it.
  EXPECT_THAT(syscalls::fgetxattr(file_fd_, attr_name, nullptr, 0),
              IsOkAndHolds(attr_value.size()));
  std::string retrieved(attr_value.size(), '\0');
  EXPECT_THAT(syscalls::fgetxattr(file_fd_, attr_name, retrieved.data(),
                                  retrieved.size()),
              IsOkAndHolds(attr_value.size()));
  EXPECT_EQ(retrieved, attr_value);
  // A buffer that is too small is ERANGE (the caller's loop retries).
  char tiny[1];
  auto too_small = syscalls::fgetxattr(file_fd_, attr_name, tiny, 1);
  ASSERT_FALSE(too_small.ok());
  EXPECT_EQ(GetErrnoFromStatus(too_small.status()).value_or(0), ERANGE);

  EXPECT_THAT(syscalls::fremovexattr(file_fd_, attr_name), IsOk());
}

TEST_F(SyscallsTest, FlistxattrReturnsTheNulSeparatedList) {
  const std::string attr_name1 = "user.dcfs_test1";
  const std::string attr_name2 = "user.dcfs_test2";
  const std::string attr_value = "test";

  absl::Status set_status = syscalls::fsetxattr(
      file_fd_, attr_name1,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(attr_value.data()),
          attr_value.size()),
      0);
  if (!set_status.ok()) {
    auto errno_val = GetErrnoFromStatus(set_status);
    if (errno_val.ok() && (*errno_val == ENOTSUP || *errno_val == EOPNOTSUPP)) {
      GTEST_SKIP() << "Extended attributes not supported on this filesystem";
    }
  }
  EXPECT_THAT(set_status, IsOk());

  absl::Status set_status2 = syscalls::fsetxattr(
      file_fd_, attr_name2,
      std::span<const uint8_t>(
          reinterpret_cast<const uint8_t *>(attr_value.data()),
          attr_value.size()),
      0);
  EXPECT_THAT(set_status2, IsOk());

  auto size = syscalls::flistxattr(file_fd_, nullptr, 0);
  ASSERT_THAT(size, IsOk());
  std::string buf(*size, '\0');
  EXPECT_THAT(syscalls::flistxattr(file_fd_, buf.data(), buf.size()),
              IsOkAndHolds(*size));
  // The raw result: names, each followed by a NUL.
  const std::string_view list(buf);
  EXPECT_NE(list.find(attr_name1 + '\0'), std::string_view::npos);
  EXPECT_NE(list.find(attr_name2 + '\0'), std::string_view::npos);
}

TEST_F(SyscallsTest, FstatfsReturnsNonzeroFsize) {
  auto buf_result = syscalls::fstatfs(file_fd_);
  ASSERT_THAT(buf_result, IsOk());
  EXPECT_NE(buf_result->f_bsize, 0);
}

TEST_F(SyscallsTest, Getdents64ListsCreatedNames) {
  ASSERT_THAT(syscalls::openat(tmpdir_fd_, "file1", O_CREAT, 0600), IsOk());
  ASSERT_THAT(syscalls::openat(tmpdir_fd_, "file2", O_CREAT, 0600), IsOk());

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      syscalls::openat(tmpdir_fd_, ".", O_DIRECTORY | O_RDONLY));
  const int dir_fd = *dir;

  std::vector<uint8_t> dir_buf(4096);
  auto nbytes_result =
      syscalls::getdents64(dir_fd, dir_buf.data(), dir_buf.size());
  ASSERT_THAT(nbytes_result, IsOk());

  std::vector<std::string> names;
  for (int64_t pos = 0; pos < *nbytes_result;) {
    const auto *entry = reinterpret_cast<const syscalls::linux_dirent64 *>(
        dir_buf.data() + pos);
    names.emplace_back(entry->d_name);
    pos += entry->d_reclen;
  }

  EXPECT_TRUE(absl::c_contains(names, "file1"));
  EXPECT_TRUE(absl::c_contains(names, "file2"));
}

TEST_F(SyscallsTest, StatxAndFstat) {
  auto stx_result = syscalls::statx(tmpdir_fd_, "test_file",
                                    AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS);
  ASSERT_THAT(stx_result, IsOk());
  EXPECT_NE(stx_result->stx_ino, 0);

  auto st_result = syscalls::fstat(file_fd_);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_EQ(stx_result->stx_ino, static_cast<uint64_t>(st_result->st_ino));
}

// Regression test for the bug where syscalls::ioctl() built its failure via
// absl::ErrnoToStatus() (no errno payload) instead of dcfs::ErrnoToStatus():
// without the payload, GetErrnoFromStatus() cannot recover ENOTTY here, and
// callers like backing::ReadGeneration() that switch on the errno cannot
// tell "unsupported" apart from a real error. TEST_TMPDIR may be backed by
// a real disk (see test/qemu/guest/init), so this uses /tmp directly, which
// is always tmpfs in the QEMU guest and does not implement
// FS_IOC_GETVERSION.
TEST(SyscallsTmpfsTest, IoctlOnTmpfsIsEnottyWithTheErrnoPayload) {
  std::string path = "/tmp/dcfs_syscalls_test_tmpfs_XXXXXX";
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::mkstemp(path));
  const int fd = *file;
  ASSERT_THAT(syscalls::unlinkat(AT_FDCWD, path, 0), IsOk());

  uint32_t generation = 0;
  auto gen = syscalls::ioctl(fd, FS_IOC_GETVERSION, &generation);
  ASSERT_FALSE(gen.ok());
  auto errno_val = GetErrnoFromStatus(gen.status());
  ASSERT_THAT(errno_val, IsOk());
  EXPECT_EQ(*errno_val, ENOTTY);
}

TEST_F(SyscallsTest, ErrorPathOpenatMissing) {
  auto status = syscalls::openat(tmpdir_fd_, "missing_file", O_RDONLY);
  EXPECT_FALSE(status.ok());
  auto errno_val = GetErrnoFromStatus(status.status());
  EXPECT_TRUE(errno_val.ok());
  EXPECT_EQ(*errno_val, ENOENT);
}

TEST_F(SyscallsTest, NameToHandleAtRoundTrip) {
  // struct file_handle is variable-length (a handle_bytes-sized flexible
  // array member beyond the fixed header); a bare stack `file_handle`
  // provides storage for the header only, and its handle_bytes starts
  // uninitialized. Both bugs together used to make this call fail with
  // EINVAL (handle_bytes read as garbage > MAX_HANDLE_SZ) or, worse,
  // overflow the stack variable when it didn't -- undetected until this
  // test actually ran (it used to be skipped unconditionally on an
  // unprivileged host). Allocate real storage and set handle_bytes first,
  // as dcfs/file_handle.cc itself does.
  absl::FixedArray<uint8_t> handle_buf(sizeof(file_handle) + MAX_HANDLE_SZ);
  auto *handle = reinterpret_cast<file_handle *>(handle_buf.data());
  handle->handle_bytes = MAX_HANDLE_SZ;
  int mount_id;
  ASSERT_THAT(syscalls::name_to_handle_at(tmpdir_fd_, "test_file", *handle,
                                          mount_id, 0),
              IsOk());

  // open_by_handle_at's mount_fd argument is resolved through the
  // kernel's non-raw fd class (fs/fhandle.c get_path_from_fd()), which
  // rejects O_PATH descriptors with EBADF -- tmpdir_fd_ is O_PATH (see
  // SetUp), so a separate real fd is needed here.
  auto real_tmpdir_fd =
      syscalls::openat(AT_FDCWD, "/proc/self/fd/" + std::to_string(tmpdir_fd_),
                       O_RDONLY | O_DIRECTORY);
  ASSERT_THAT(real_tmpdir_fd, IsOk());
  auto reopened_fd =
      syscalls::open_by_handle_at(**real_tmpdir_fd, *handle, O_RDONLY);
  ASSERT_THAT(reopened_fd, IsOk());

  auto st_original = syscalls::fstat(file_fd_);
  ASSERT_THAT(st_original, IsOk());

  auto st_reopened = syscalls::fstat(**reopened_fd);
  ASSERT_THAT(st_reopened, IsOk());

  EXPECT_EQ(st_original->st_ino, st_reopened->st_ino);
}

// The path-following variants, on the "/proc/self/fd/<fd>" path of an
// O_PATH descriptor (how backing.cc reaches objects it cannot open).
TEST_F(SyscallsTest, PathXattrCallsOnAProcFdPath) {
  const std::string value = "opath";
  if (absl::Status set = syscalls::fsetxattr(
          file_fd_, "user.dcfs_opath",
          std::span<const uint8_t>(
              reinterpret_cast<const uint8_t *>(value.data()), value.size()),
          0);
      !set.ok()) {
    GTEST_SKIP() << "user xattrs unsupported here: " << set;
  }
  const std::string path = "/proc/self/fd/" + std::to_string(file_fd_);

  EXPECT_THAT(syscalls::getxattr(path, "user.dcfs_opath", nullptr, 0),
              IsOkAndHolds(value.size()));
  std::string got(value.size(), '\0');
  EXPECT_THAT(
      syscalls::getxattr(path, "user.dcfs_opath", got.data(), got.size()),
      IsOkAndHolds(value.size()));
  EXPECT_EQ(got, value);
  auto absent = syscalls::getxattr(path, "user.dcfs_absent", nullptr, 0);
  ASSERT_FALSE(absent.ok());
  EXPECT_EQ(GetErrnoFromStatus(absent.status()).value_or(0), ENODATA);

  auto size = syscalls::listxattr(path, nullptr, 0);
  ASSERT_THAT(size, IsOk());
  std::string list(*size, '\0');
  EXPECT_THAT(syscalls::listxattr(path, list.data(), list.size()),
              IsOkAndHolds(*size));
  EXPECT_NE(list.find(std::string("user.dcfs_opath") + '\0'),
            std::string::npos);

  const std::string more = "more";
  EXPECT_THAT(
      syscalls::setxattr(
          path, "user.dcfs_set",
          std::span<const uint8_t>(
              reinterpret_cast<const uint8_t *>(more.data()), more.size()),
          0),
      IsOk());
  EXPECT_THAT(syscalls::getxattr(path, "user.dcfs_set", nullptr, 0),
              IsOkAndHolds(more.size()));
  EXPECT_THAT(syscalls::removexattr(path, "user.dcfs_set"), IsOk());
  auto removed = syscalls::getxattr(path, "user.dcfs_set", nullptr, 0);
  ASSERT_FALSE(removed.ok());
  EXPECT_EQ(GetErrnoFromStatus(removed.status()).value_or(0), ENODATA);
}

TEST_F(SyscallsTest, FchmodatAndUtimensatOnAProcFdPath) {
  const std::string path = "/proc/self/fd/" + std::to_string(file_fd_);
  ASSERT_THAT(syscalls::fchmodat(AT_FDCWD, path, 0640, 0), IsOk());
  auto st = syscalls::fstat(file_fd_);
  ASSERT_THAT(st, IsOk());
  EXPECT_EQ(st->st_mode & 07777, 0640u);

  const struct timespec times[2] = {{.tv_sec = 1000, .tv_nsec = 0},
                                    {.tv_sec = 2000, .tv_nsec = 0}};
  ASSERT_THAT(syscalls::utimensat(AT_FDCWD, path, times, 0), IsOk());
  st = syscalls::fstat(file_fd_);
  ASSERT_THAT(st, IsOk());
  EXPECT_EQ(st->st_atim.tv_sec, 1000);
  EXPECT_EQ(st->st_mtim.tv_sec, 2000);

  auto missing = syscalls::fchmodat(tmpdir_fd_, "no_such_file", 0600, 0);
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(GetErrnoFromStatus(missing).value_or(0), ENOENT);
}

TEST_F(SyscallsTest, RealpathResolvesAndReportsMissing) {
  ASSERT_THAT(syscalls::symlinkat("test_file", tmpdir_fd_, "real_link"),
              IsOk());
  const std::string dir = "/proc/self/fd/" + std::to_string(tmpdir_fd_);
  ASSERT_OK_AND_ASSIGN(std::string base, syscalls::realpath(dir));
  EXPECT_THAT(syscalls::realpath(dir + "/real_link"),
              IsOkAndHolds(base + "/test_file"));
  auto missing = syscalls::realpath(dir + "/no_such_file");
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(StatusToErrno(missing.status()), ENOENT);
}

TEST_F(SyscallsTest, MkdtempAndMkstempMakeFreshNames) {
  const std::string dir = "/proc/self/fd/" + std::to_string(tmpdir_fd_);
  ASSERT_OK_AND_ASSIGN(std::string made,
                       syscalls::mkdtemp(dir + "/dtemp_XXXXXX"));
  EXPECT_NE(made, dir + "/dtemp_XXXXXX");
  EXPECT_THAT(syscalls::fstatat(AT_FDCWD, made), IsOk());
  std::string pattern = dir + "/ftemp_XXXXXX";
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::mkstemp(pattern));
  EXPECT_NE(pattern, dir + "/ftemp_XXXXXX");
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl(*fd, F_GETFD));
  EXPECT_NE(flags & FD_CLOEXEC, 0);
  std::string bad = "no_x_here";
  EXPECT_FALSE(syscalls::mkstemp(bad).ok());
  EXPECT_FALSE(syscalls::mkdtemp("no_x_here").ok());
}

TEST_F(SyscallsTest, RlimitFlockClockSleepAndPid) {
  ASSERT_OK_AND_ASSIGN(struct rlimit limit, syscalls::getrlimit(RLIMIT_NOFILE));
  EXPECT_GT(limit.rlim_cur, 0u);
  EXPECT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, limit), IsOk());
  EXPECT_FALSE(syscalls::getrlimit(-1).ok());
  EXPECT_EQ(StatusToErrno(syscalls::setrlimit(-1, limit)), EINVAL);

  EXPECT_THAT(syscalls::flock(file_fd_, LOCK_EX | LOCK_NB), IsOk());
  EXPECT_THAT(syscalls::flock(file_fd_, LOCK_UN), IsOk());
  EXPECT_FALSE(syscalls::flock(-1, LOCK_EX).ok());

  ASSERT_OK_AND_ASSIGN(struct timespec before,
                       syscalls::clock_gettime(CLOCK_MONOTONIC));
  const struct timespec nap = {.tv_sec = 0, .tv_nsec = 5'000'000};
  ASSERT_THAT(syscalls::nanosleep(nap), IsOk());
  ASSERT_OK_AND_ASSIGN(struct timespec after,
                       syscalls::clock_gettime(CLOCK_MONOTONIC));
  EXPECT_GE((after.tv_sec - before.tv_sec) * 1'000'000'000L +
                (after.tv_nsec - before.tv_nsec),
            5'000'000L);
  EXPECT_FALSE(syscalls::clock_gettime(static_cast<clockid_t>(-5)).ok());
  const struct timespec not_a_time = {.tv_sec = 0, .tv_nsec = 2'000'000'000};
  EXPECT_EQ(StatusToErrno(syscalls::nanosleep(not_a_time)), EINVAL);
  EXPECT_GT(syscalls::getpid(), 0);
  // The test's main thread is its thread group's leader.
  EXPECT_EQ(syscalls::gettid(), syscalls::getpid());
}

TEST_F(SyscallsTest, MountAndUmountReportTheirErrors) {
  // Nothing is mounted on the test file, which is not a directory.
  auto not_mounted =
      syscalls::umount2("/proc/self/fd/" + std::to_string(file_fd_), 0);
  EXPECT_FALSE(not_mounted.ok());
  EXPECT_FALSE(
      syscalls::mount("tmpfs", "/no/such/dir", "tmpfs", 0, nullptr).ok());
}

TEST_F(SyscallsTest, DupIsCloexecAndSameFile) {
  auto duped = syscalls::dup(file_fd_);
  ASSERT_THAT(duped, IsOk());
  EXPECT_NE(**duped, file_fd_);
  ASSERT_OK_AND_ASSIGN(int fd_flags, syscalls::fcntl(**duped, F_GETFD));
  EXPECT_NE(fd_flags & FD_CLOEXEC, 0);
  auto a = syscalls::fstat(file_fd_);
  auto b = syscalls::fstat(**duped);
  ASSERT_THAT(a, IsOk());
  ASSERT_THAT(b, IsOk());
  EXPECT_EQ(a->st_ino, b->st_ino);
}

TEST(SyscallsCredentialsTest, SetfsuidSetsAndFsuidReadsBack) {
  ASSERT_EQ(syscalls::fsuid(), 0u);
  EXPECT_THAT(syscalls::setfsuid(1000), IsOk());
  EXPECT_EQ(syscalls::fsuid(), 1000u);
  EXPECT_THAT(syscalls::setfsuid(0), IsOk());
  EXPECT_EQ(syscalls::fsuid(), 0u);
}

TEST(SyscallsCredentialsTest, SetfsgidSetsAndFsgidReadsBack) {
  ASSERT_EQ(syscalls::fsgid(), 0u);
  EXPECT_THAT(syscalls::setfsgid(1000), IsOk());
  EXPECT_EQ(syscalls::fsgid(), 1000u);
  EXPECT_THAT(syscalls::setfsgid(0), IsOk());
  EXPECT_EQ(syscalls::fsgid(), 0u);
}

TEST(SyscallsCredentialsTest, TheQuerySentinelIsNotAnId) {
  EXPECT_EQ(StatusToErrno(syscalls::setfsuid(static_cast<uid_t>(-1))), EINVAL);
  EXPECT_EQ(StatusToErrno(syscalls::setfsgid(static_cast<gid_t>(-1))), EINVAL);
  EXPECT_EQ(syscalls::fsuid(), 0u);
  EXPECT_EQ(syscalls::fsgid(), 0u);
}

// A nonzero fsuid takes the filesystem capabilities, CAP_FSETID among them,
// out of the effective set (cap_task_fix_setuid,
// security/commoncap.c:1179-1183 (Linux v7.3-rc7)); capset raises one from
// the permitted set again, and fails with EPERM for one the thread no longer
// has. In a thread of its own, which nothing uses after it drops one.
TEST(SyscallsCredentialsTest, CapsetRaisesOnlyAPermittedCapability) {
  std::thread([] {
    ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets root, syscalls::capget());
    EXPECT_TRUE(root.effective.Has(CAP_FSETID));
    // Root's capabilities above 31 (CAP_SYSLOG 34 to CAP_CHECKPOINT_RESTORE
    // 40) are in the second 32-bit word, which both calls carry.
    EXPECT_TRUE(root.permitted.Has(CAP_CHECKPOINT_RESTORE));
    ASSERT_THAT(syscalls::setfsuid(1000), IsOk());
    ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets sets, syscalls::capget());
    EXPECT_FALSE(sets.effective.Has(CAP_FSETID));
    EXPECT_EQ(sets.permitted.ToKernel(), root.permitted.ToKernel());
    EXPECT_EQ(sets.inheritable.ToKernel(), root.inheritable.ToKernel());
    sets.effective.Add(CAP_FSETID);
    ASSERT_THAT(syscalls::capset(sets), IsOk());
    ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets raised, syscalls::capget());
    EXPECT_TRUE(raised.effective.Has(CAP_FSETID));
    EXPECT_EQ(raised.permitted.ToKernel(), root.permitted.ToKernel());
    EXPECT_EQ(raised.inheritable.ToKernel(), root.inheritable.ToKernel());
    sets.effective = testonly::Without(sets.effective, CAP_FSETID);
    sets.permitted = testonly::Without(sets.permitted, CAP_FSETID);
    ASSERT_THAT(syscalls::capset(sets), IsOk());
    sets.effective.Add(CAP_FSETID);
    EXPECT_EQ(StatusToErrno(syscalls::capset(sets)), EPERM);
  }).join();
}

// What each refuses (the calls themselves are irreversible for the process,
// so test/qemu/guest/caller_capabilities_test makes them in children): a
// capability past CAP_LAST_CAP (cap_prctl_drop's cap_valid,
// security/commoncap.c:1276), and a flag unshare(2) does not know
// (check_unshare_flags, kernel/fork.c:3168-3171 (Linux v7.3-rc7)).
TEST(SyscallsCredentialsTest, PrctlAndUnshareRefuseWhatTheKernelDoes) {
  EXPECT_EQ(StatusToErrno(syscalls::prctl<PR_CAPBSET_DROP>(CAP_LAST_CAP + 1)),
            EINVAL);
  EXPECT_EQ(StatusToErrno(syscalls::unshare(CLONE_PARENT)), EINVAL);
}

// --- The mount.dcfs wrapper's calls (phase 15) ----------------------------

TEST(SyscallsWrapperTest, SocketpairCarriesBytesBothWays) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  const std::string_view hello = "hello";
  EXPECT_THAT(
      syscalls::send(*pair.first, hello.data(), hello.size(), MSG_NOSIGNAL),
      IsOkAndHolds(hello.size()));
  char buf[16];
  ASSERT_OK_AND_ASSIGN(size_t n,
                       syscalls::read(*pair.second, buf, sizeof(buf)));
  EXPECT_EQ(std::string_view(buf, n), hello);
}

TEST(SyscallsWrapperTest, ReadOwnReadsWhatWasSent) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(syscalls::send(*pair.first, "hello", 5, 0), IsOk());
  char buf[16];
  ASSERT_OK_AND_ASSIGN(size_t n,
                       syscalls::read_own(*pair.second, buf, sizeof(buf)));
  EXPECT_EQ(std::string_view(buf, n), "hello");
  pair.first.Close().IgnoreError();
  EXPECT_THAT(syscalls::read_own(*pair.second, buf, sizeof(buf)),
              IsOkAndHolds(0u));
}

TEST(SyscallsWrapperTest, ReadOwnOfADirectoryIsAStatus) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       syscalls::open("/", O_RDONLY | O_DIRECTORY));
  char buf[16];
  EXPECT_EQ(StatusToErrno(syscalls::read_own(*dir, buf, sizeof(buf)).status()),
            EISDIR);
}

TEST(SyscallsWrapperTest, SendOnAClosedPeerIsAStatusNotASignal) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(pair.second.Close(), IsOk());
  EXPECT_EQ(
      StatusToErrno(syscalls::send(*pair.first, "x", 1, MSG_NOSIGNAL).status()),
      EPIPE);
}

TEST(SyscallsWrapperTest, ChdirAndGetuid) {
  EXPECT_EQ(syscalls::getuid(), 0u);  // the guests run as root
  EXPECT_EQ(syscalls::geteuid(), 0u);
  EXPECT_EQ(syscalls::getgid(), 0u);
  EXPECT_EQ(syscalls::getegid(), 0u);
  EXPECT_THAT(syscalls::chdir("/"), IsOk());
  EXPECT_THAT(syscalls::getcwd(), IsOkAndHolds("/"));
  EXPECT_EQ(StatusToErrno(syscalls::chdir("/no/such/directory")), ENOENT);
}

TEST(SyscallsWrapperTest, FailuresCarryTheErrno) {
  // More groups than the kernel takes.
  const std::vector<gid_t> too_many(70'000, 0);
  EXPECT_EQ(StatusToErrno(syscalls::setgroups(too_many)), EINVAL);
  EXPECT_EQ(StatusToErrno(syscalls::socketpair(-1, SOCK_STREAM, 0).status()),
            EAFNOSUPPORT);
  // No process has the largest pid, and signal 0 only asks.
  EXPECT_EQ(StatusToErrno(syscalls::kill(INT32_MAX, 0)), ESRCH);
}

TEST_F(SyscallsTest, TruncateByPathSetsTheSizeAndReportsAMissingPath) {
  std::string path = "/proc/self/fd/" + std::to_string(file_fd_);
  ASSERT_THAT(syscalls::truncate(path, 3), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::fstat(file_fd_));
  EXPECT_EQ(st.st_size, 3);
  EXPECT_EQ(StatusToErrno(syscalls::truncate("/no/such/file", 0)), ENOENT);
}

TEST(SyscallsWrapperTest, PollOfSeveralDescriptorsSaysWhichAreReady) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  struct pollfd fds[2] = {{.fd = *pair.first, .events = POLLIN},
                          {.fd = *pair.second, .events = POLLIN}};
  EXPECT_THAT(syscalls::poll(fds, absl::ZeroDuration()), IsOkAndHolds(0));
  ASSERT_THAT(syscalls::send(*pair.first, "x", 1, 0), IsOk());
  EXPECT_THAT(syscalls::poll(fds, absl::ZeroDuration()), IsOkAndHolds(1));
  EXPECT_EQ(fds[0].revents, 0);
  EXPECT_EQ(fds[1].revents, POLLIN);
}

TEST(SyscallsWrapperTest, PollWithAnInfiniteTimeoutWaitsForTheEvent) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(syscalls::send(*pair.first, "x", 1, 0), IsOk());
  struct pollfd fds[1] = {{.fd = *pair.second, .events = POLLIN}};
  EXPECT_THAT(syscalls::poll(fds, absl::InfiniteDuration()), IsOkAndHolds(1));
}

TEST(SyscallsWrapperTest, PollWithATimeoutPollCannotTakeIsAnError) {
  struct pollfd fds[1] = {};
  EXPECT_THAT(syscalls::poll(fds, -absl::Milliseconds(1)),
              StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(syscalls::poll(fds, absl::Hours(24 * 30)),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(SyscallsWrapperTest, PollFailsWithEinvalForMoreDescriptorsThanTheLimit) {
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE,
                                  {.rlim_cur = 1, .rlim_max = saved.rlim_max}),
              IsOk());
  struct pollfd fds[4] = {};
  absl::StatusOr<int> result = syscalls::poll(fds, absl::ZeroDuration());
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  EXPECT_EQ(StatusToErrno(result.status()), EINVAL);
}

TEST(SyscallsWrapperTest, PidfdOfAChildPollsReadableWhenItExits) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) syscalls::_exit(0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(child));
  EXPECT_THAT(syscalls::poll(*pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
  EXPECT_THAT(syscalls::waitpid(child, nullptr, 0), IsOkAndHolds(child));
  EXPECT_EQ(StatusToErrno(syscalls::pidfd_open(-1).status()), EINVAL);
}

// The copy is of the same open file: a byte written through the original is
// read through the copy. A descriptor the process does not have is EBADF.
TEST(SyscallsWrapperTest, PidfdGetfdCopiesADescriptorOfThisProcess) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[mine, other] = pair;
  ASSERT_OK_AND_ASSIGN(FileDescriptor self,
                       syscalls::pidfd_open(syscalls::getpid()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor copy,
                       syscalls::pidfd_getfd(*self, *other));
  ASSERT_THAT(syscalls::send(*mine, "x", 1, MSG_NOSIGNAL), IsOk());
  char byte = 0;
  EXPECT_THAT(syscalls::read_own(*copy, &byte, 1), IsOkAndHolds(1u));
  EXPECT_EQ(byte, 'x');
  EXPECT_EQ(StatusToErrno(syscalls::pidfd_getfd(*self, -1).status()), EBADF);
}

// In a child: the ids stay changed for the rest of the process's life.
TEST(SyscallsCredentialsTest, SetresidsDropRootForGoodAndFailWithEperm) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    bool ok = syscalls::setresgid(2000, 2000, 2000).ok() &&
              syscalls::setresuid(1000, 1000, 1000).ok() &&
              syscalls::getuid() == 1000;
    ok = ok && StatusToErrno(syscalls::setresuid(0, 0, 0)) == EPERM &&
         StatusToErrno(syscalls::setresgid(0, 0, 0)) == EPERM;
    syscalls::_exit(ok ? 0 : 1);
  }
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOkAndHolds(child));
  EXPECT_EQ(wait_status, 0);
}

// The backing wrappers answer a failed syscall with its errno: a descriptor
// that is not open, a path that does not exist.
TEST(SyscallsBackingTest, FailedSyscallsCarryTheErrno) {
  char buf[16];
  const std::span<const uint8_t> value;
  EXPECT_EQ(StatusToErrno(syscalls::read(-1, buf, sizeof buf).status()), EBADF);
  EXPECT_EQ(
      StatusToErrno(syscalls::setxattr("/no/such/file", "user.x", value, 0)),
      ENOENT);
  EXPECT_EQ(StatusToErrno(syscalls::removexattr("/no/such/file", "user.x")),
            ENOENT);
  EXPECT_EQ(StatusToErrno(syscalls::mknodat(-1, "x", S_IFREG | 0600, 0)),
            EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::fchownat(-1, "x", 0, 0, 0)), EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::ftruncate(-1, 0)), EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::fallocate(-1, 0, 0, 1)), EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::pread(-1, buf, sizeof buf, 0).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::pwrite(-1, buf, sizeof buf, 0).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::write(-1, buf, sizeof buf).status()),
            EBADF);
}

TEST(SyscallsWrapperTest, SyslogNeverFails) {
  syscalls::openlog("dcfs-test", LOG_PID, LOG_DAEMON);
  syscalls::syslog(LOG_INFO, "syscalls_test: a message with a %s in it");
}

// The by-path calls for dcfs's own files (the lock file), and their errors.
TEST_F(SyscallsTest, OwnFilesByPath) {
  std::string dir = "/proc/self/fd/" + std::to_string(tmpdir_fd_) + "/own";
  std::string file = dir + "/f";
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::mkdir(dir, 0700)), EEXIST);
  EXPECT_EQ(StatusToErrno(syscalls::open(file, O_RDWR).status()), ENOENT);
  ASSERT_THAT(syscalls::open(file, O_RDWR | O_CREAT, 0600), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(file));
  EXPECT_TRUE(S_ISREG(st.st_mode));
  std::string link = dir + "/l";
  ASSERT_THAT(syscalls::symlink(file, link), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat through_link, syscalls::stat(link));
  EXPECT_EQ(through_link.st_ino, st.st_ino);
  EXPECT_EQ(StatusToErrno(syscalls::symlink(file, link)), EEXIST);
  EXPECT_THAT(syscalls::readlink(link), IsOkAndHolds(file));
  // A target with a space, and of the longest length a link holds.
  std::string text_link = dir + "/t";
  std::string text = "1234 5678";
  ASSERT_THAT(syscalls::symlink(text, text_link), IsOk());
  EXPECT_THAT(syscalls::readlink(text_link), IsOkAndHolds(text));
  EXPECT_THAT(syscalls::unlink(text_link), IsOk());
  std::string longest(PATH_MAX - 1, 'x');
  ASSERT_THAT(syscalls::symlink(longest, text_link), IsOk());
  EXPECT_THAT(syscalls::readlink(text_link), IsOkAndHolds(longest));
  EXPECT_THAT(syscalls::unlink(text_link), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::readlink(file).status()), EINVAL);
  EXPECT_THAT(syscalls::unlink(link), IsOk());
  EXPECT_THAT(syscalls::unlink(file), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::unlink(file)), ENOENT);
  EXPECT_EQ(StatusToErrno(syscalls::stat(file).status()), ENOENT);
}

// Every wrapper of syscalls_backing.h, by name, called with arguments it
// cannot act on (descriptor -1, a path that does not exist): what it
// returned. A wrapper added to syscalls_backing.h belongs here.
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
      {"openat", syscalls::openat(-1, "x").status()},
      {"read", syscalls::read(-1, buf, sizeof(buf)).status()},
      {"fstatvfs", syscalls::fstatvfs(-1).status()},
      {"fstat", syscalls::fstat(-1).status()},
      {"fstatat", syscalls::fstatat(-1, "x").status()},
      {"name_to_handle_at",
       syscalls::name_to_handle_at(-1, "x", *handle, mount_id)},
      {"open_by_handle_at", syscalls::open_by_handle_at(-1, *handle).status()},
      {"ioctl", syscalls::ioctl(-1, FS_IOC_GETVERSION, &version).status()},
      {"getdents64", syscalls::getdents64(-1, buf, sizeof(buf)).status()},
      {"lseek", syscalls::lseek(-1, 0, SEEK_SET).status()},
      {"statx", syscalls::statx(-1, "x", 0, STATX_BASIC_STATS).status()},
      {"fstatfs", syscalls::fstatfs(-1).status()},
      {"readlinkat", syscalls::readlinkat(-1, "x", buf, sizeof(buf)).status()},
      {"fgetxattr",
       syscalls::fgetxattr(-1, "user.x", buf, sizeof(buf)).status()},
      {"flistxattr", syscalls::flistxattr(-1, buf, sizeof(buf)).status()},
      {"fsetxattr", syscalls::fsetxattr(-1, "user.x", value, 0)},
      {"fremovexattr", syscalls::fremovexattr(-1, "user.x")},
      {"getxattr",
       syscalls::getxattr(kNoPath, "user.x", buf, sizeof(buf)).status()},
      {"listxattr", syscalls::listxattr(kNoPath, buf, sizeof(buf)).status()},
      {"setxattr", syscalls::setxattr(kNoPath, "user.x", value, 0)},
      {"removexattr", syscalls::removexattr(kNoPath, "user.x")},
      {"fchmodat", syscalls::fchmodat(-1, "x", 0600, 0)},
      {"utimensat", syscalls::utimensat(-1, "x", times, 0)},
      {"linkat", syscalls::linkat(-1, "x", -1, "y", 0)},
      {"unlinkat", syscalls::unlinkat(-1, "x", 0)},
      {"renameat2", syscalls::renameat2(-1, "x", -1, "y", 0)},
      {"mkdirat", syscalls::mkdirat(-1, "x", 0700)},
      {"mknodat", syscalls::mknodat(-1, "x", S_IFIFO | 0600, 0)},
      {"symlinkat", syscalls::symlinkat("x", -1, "y")},
      {"fchmod", syscalls::fchmod(-1, 0600)},
      {"fchownat", syscalls::fchownat(-1, "x", 0, 0, 0)},
      {"futimens", syscalls::futimens(-1, times)},
      {"ftruncate", syscalls::ftruncate(-1, 0)},
      {"truncate", syscalls::truncate(kNoPath, 0)},
      {"fsync", syscalls::fsync(-1)},
      {"fdatasync", syscalls::fdatasync(-1)},
      {"syncfs", syscalls::syncfs(-1)},
      {"fallocate", syscalls::fallocate(-1, 0, 0, 1)},
      {"pread", syscalls::pread(-1, buf, sizeof(buf), 0).status()},
      {"copy_file_range",
       syscalls::copy_file_range(-1, 0, -1, 0, sizeof(buf), 0).status()},
      {"pwrite", syscalls::pwrite(-1, buf, sizeof(buf), 0).status()},
      {"write", syscalls::write(-1, buf, sizeof(buf)).status()},
      {"mount", syscalls::mount(nullptr, kNoPath, nullptr, 0, nullptr)},
      {"umount2", syscalls::umount2(kNoPath, 0)},
  };
}

// The control for the next test: before the door is poisoned every wrapper
// reaches the kernel, which refuses the descriptor or the path (the door's
// refusal is EIO).
TEST(SyscallsBackingTest, NoWrapperRefusesBeforeTheDoorIsPoisoned) {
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
TEST(SyscallsBackingTest, EveryWrapperRefusesOnceTheDoorIsPoisoned) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) PoisonAndCallEveryBackingWrapper();
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOkAndHolds(child));
  // 0: exited with status 0, every wrapper refused (the child logs any other).
  EXPECT_EQ(wait_status, 0);
}

TEST_F(SyscallsTest, ChmodRenameRmdirAndStatfs) {
  const std::string dir = "/proc/self/fd/" + std::to_string(tmpdir_fd_);
  const std::string sub = dir + "/sub";
  ASSERT_THAT(syscalls::mkdir(sub, 0755), IsOk());
  EXPECT_THAT(syscalls::chmod(sub, 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(sub));
  EXPECT_EQ(st.st_mode & 07777, 0700u);
  EXPECT_EQ(StatusToErrno(syscalls::chmod(dir + "/none", 0700)), ENOENT);

  const std::string moved = dir + "/moved";
  EXPECT_THAT(syscalls::rename(sub, moved), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::stat(sub).status()), ENOENT);
  EXPECT_THAT(syscalls::stat(moved), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::rename(sub, moved)), ENOENT);

  EXPECT_THAT(syscalls::rmdir(moved), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::rmdir(moved)), ENOENT);

  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(dir));
  EXPECT_GT(fs.f_bsize, 0);
  EXPECT_EQ(StatusToErrno(syscalls::statfs(dir + "/none").status()), ENOENT);
}

TEST_F(SyscallsTest, MmapMincoreAndMunmap) {
  constexpr size_t kLength = 4096;
  ASSERT_THAT(syscalls::ftruncate(file_fd_, kLength), IsOk());
  ASSERT_OK_AND_ASSIGN(void *map, syscalls::mmap(nullptr, kLength, PROT_READ,
                                                 MAP_SHARED, file_fd_, 0));
  unsigned char vec[1] = {0xff};
  EXPECT_THAT(syscalls::mincore(map, kLength, vec), IsOk());
  EXPECT_EQ(vec[0] & ~1, 0);  // only the residency bit is defined
  EXPECT_THAT(syscalls::munmap(map, kLength), IsOk());

  EXPECT_EQ(StatusToErrno(
                syscalls::mmap(nullptr, kLength, PROT_READ, MAP_SHARED, -1, 0)
                    .status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::munmap(map, 0)), EINVAL);
  EXPECT_EQ(StatusToErrno(syscalls::mincore(nullptr, kLength, vec)), ENOMEM);
}

TEST_F(SyscallsTest, InotifyInitAndAddWatch) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::inotify_init1(IN_NONBLOCK));
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl(*fd, F_GETFD));
  EXPECT_NE(flags & FD_CLOEXEC, 0);
  const std::string dir = "/proc/self/fd/" + std::to_string(tmpdir_fd_);
  ASSERT_OK_AND_ASSIGN(int wd,
                       syscalls::inotify_add_watch(*fd, dir, IN_CREATE));
  EXPECT_GE(wd, 1);
  EXPECT_EQ(
      StatusToErrno(
          syscalls::inotify_add_watch(*fd, dir + "/none", IN_CREATE).status()),
      ENOENT);
}

}  // namespace
}  // namespace dcfs
