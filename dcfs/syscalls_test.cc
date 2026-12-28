// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/syscalls.h"

#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/ioctl_requests.h"           // IWYU pragma: keep

// include-cleaner attributes ENOTBLK to this header, not <cerrno>.
#include <asm-generic/errno-base.h>
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <elf.h>  // AT_PAGESZ
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/loop.h>
#include <linux/mount.h>
#include <linux/nsfs.h>
#include <linux/openat2.h>
#include <linux/prctl.h>
#include <linux/quota.h>
#include <linux/stat.h>
#include <sched.h>
#include <sys/auxv.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>

// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <future>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/syscalls_timerfd.h"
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
        tmpdir_, BackingOpenat(DirFd::kCwd, tmpdir, O_PATH | O_DIRECTORY));

    // Create a test file
    ASSERT_OK_AND_ASSIGN(
        file_, BackingOpenat(tmpdir_, "test_file", O_CREAT | O_RDWR, 0600));
  }

  FileDescriptor tmpdir_;
  FileDescriptor file_;
};

TEST_F(SyscallsTest, WriteAndReadRoundTrip) {
  const std::string data = "hello world";
  auto written_result = BackingWrite(file_, data.data(), data.size());
  ASSERT_THAT(written_result, IsOk());
  EXPECT_EQ(*written_result, data.size());

  auto pos_result = BackingLseek(file_, 0, SEEK_SET);
  ASSERT_THAT(pos_result, IsOk());
  EXPECT_EQ(*pos_result, 0);

  std::string buf(data.size(), '\0');
  auto read_result = BackingRead(file_, buf.data(), buf.size());
  ASSERT_THAT(read_result, IsOk());
  EXPECT_EQ(*read_result, data.size());
  EXPECT_EQ(buf, data);
}

TEST_F(SyscallsTest, PwriteAndPreadRoundTrip) {
  const std::string data = "test data";
  auto written_result = BackingPwrite(file_, data.data(), data.size(), 0);
  ASSERT_THAT(written_result, IsOk());
  EXPECT_EQ(*written_result, data.size());

  std::string buf(data.size(), '\0');
  auto read_result = BackingPread(file_, buf.data(), buf.size(), 0);
  ASSERT_THAT(read_result, IsOk());
  EXPECT_EQ(*read_result, data.size());
  EXPECT_EQ(buf, data);
}

// The vectored calls' tests scatter and gather two parts.
constexpr int kParts = 2;

// `buffer` as the two parts before and from `at`.
std::array<struct iovec, kParts> SplitAt(std::string &buffer, size_t at) {
  std::span<char> rest = std::span(buffer).subspan(at);
  return {{{.iov_base = buffer.data(), .iov_len = at},
           {.iov_base = rest.data(), .iov_len = rest.size()}}};
}

TEST_F(SyscallsTest, PwritevAndPreadvRoundTrip) {
  // pwritev(2) scatters two buffers into the file at a fixed offset and
  // preadv(2) gathers them back from it, leaving the file offset untouched.
  constexpr off_t offset = 17;
  std::string first = "hello ";
  std::string second = "vectored world";
  std::array<struct iovec, kParts> out = {
      {{.iov_base = first.data(), .iov_len = first.size()},
       {.iov_base = second.data(), .iov_len = second.size()}}};
  ASSERT_OK_AND_ASSIGN(size_t written,
                       BackingPwritev(file_, out.data(), kParts, offset));
  EXPECT_EQ(written, first.size() + second.size());
  // The write landed at the offset, not at zero: the file grew past it.
  ASSERT_OK_AND_ASSIGN(auto st, BackingFstat(file_));
  EXPECT_EQ(st.st_size, offset + first.size() + second.size());

  std::string got(first.size() + second.size(), '\0');
  std::array<struct iovec, kParts> in = SplitAt(got, first.size());
  ASSERT_OK_AND_ASSIGN(size_t n,
                       BackingPreadv(file_, in.data(), kParts, offset));
  EXPECT_EQ(n, got.size());
  EXPECT_EQ(got, first + second);
  // pwritev(2) and preadv(2) do not move the file offset.
  EXPECT_EQ(*BackingLseek(file_, 0, SEEK_CUR), 0);
}

TEST_F(SyscallsTest, FtruncateAndFstat) {
  const off_t new_size = 42;
  EXPECT_THAT(BackingFtruncate(file_, new_size), IsOk());

  auto st_result = BackingFstat(file_);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_EQ(st_result->st_size, new_size);
}

TEST_F(SyscallsTest, FallocateSkipIfNotSupported) {
  constexpr off_t kLength = 4096;
  absl::Status status = BackingFallocate(file_, 0, 0, kLength);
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
  ASSERT_THAT(BackingWrite(file_, data.data(), data.size()), IsOk());
  EXPECT_THAT(BackingFsync(file_), IsOk());
  EXPECT_THAT(BackingFdatasync(file_), IsOk());
}

// It writes and waits for the file's page, and a flag it does not know is
// EINVAL (fs/sync.c:ksys_sync_file_range).
TEST_F(SyscallsTest, SyncFileRange) {
  constexpr unsigned kUnknownFlag = 0x80;
  ASSERT_THAT(BackingWrite(file_, "x", 1), IsOk());
  EXPECT_THAT(BackingWriteOut(file_), IsOk());
  EXPECT_EQ(StatusToErrno(BackingSyncFileRange(file_, 0, 0, kUnknownFlag)),
            EINVAL);
}

TEST_F(SyscallsTest, FchmodAndFstatat) {
  const mode_t new_mode = 0644;
  EXPECT_THAT(BackingFchmod(file_, new_mode), IsOk());

  auto st_result = BackingFstatat(tmpdir_, "test_file", AT_SYMLINK_NOFOLLOW);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_EQ(st_result->st_mode & 0777, new_mode);
}

TEST_F(SyscallsTest, FutimensSetsMtime) {
  constexpr time_t kAtime = 1'000'000;
  constexpr time_t kMtime = 2'000'000;
  struct timespec times[2];
  times[0].tv_sec = kAtime;
  times[0].tv_nsec = 0;
  times[1].tv_sec = kMtime;
  times[1].tv_nsec = 0;

  EXPECT_THAT(BackingFutimens(file_, times), IsOk());

  auto st_result = BackingFstat(file_);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_EQ(st_result->st_mtime, kMtime);
}

TEST_F(SyscallsTest, MkdiratAndFstatat) {
  EXPECT_THAT(BackingMkdirat(tmpdir_, "test_dir", 0755), IsOk());

  auto st_result = BackingFstatat(tmpdir_, "test_dir", 0);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_TRUE(S_ISDIR(st_result->st_mode));
}

TEST_F(SyscallsTest, SymlinkatAndReadlinkat) {
  const std::string target = "test_file";
  EXPECT_THAT(BackingSymlinkat(target, tmpdir_, "test_link"), IsOk());

  constexpr size_t kMoreThanTheTarget = 64;
  char buf[kMoreThanTheTarget];
  auto n = BackingReadlinkat(tmpdir_, "test_link", buf, sizeof(buf));
  ASSERT_THAT(n, IsOk());
  EXPECT_EQ(std::string(buf, *n), target);
  // A full buffer is the caller's cue that the target may be longer.
  EXPECT_THAT(BackingReadlinkat(tmpdir_, "test_link", buf, 4),
              IsOkAndHolds(4u));
}

TEST_F(SyscallsTest, LinkatRaisesStNlink) {
  auto st_before = BackingFstat(file_);
  ASSERT_THAT(st_before, IsOk());

  EXPECT_THAT(BackingLinkat(tmpdir_, "test_file", tmpdir_, "test_link2", 0),
              IsOk());

  auto st_after = BackingFstat(file_);
  ASSERT_THAT(st_after, IsOk());
  EXPECT_EQ(st_after->st_nlink, st_before->st_nlink + 1);
}

TEST_F(SyscallsTest, Renameat2WithRenameNoreplace) {
  ASSERT_THAT(BackingOpenat(tmpdir_, "test_file2", O_CREAT | O_RDWR, 0600),
              IsOk());  // the descriptor closes at once

  absl::Status status = BackingRenameat2(tmpdir_, "test_file", tmpdir_,
                                         "test_file2", RENAME_NOREPLACE);
  EXPECT_FALSE(status.ok());
  auto errno_val = GetErrnoFromStatus(status);
  EXPECT_TRUE(errno_val.ok());
  EXPECT_EQ(*errno_val, EEXIST);

  EXPECT_THAT(BackingUnlinkat(tmpdir_, "test_file2", 0), IsOk());
}

TEST_F(SyscallsTest, Renameat2WithZeroFlags) {
  EXPECT_THAT(
      BackingRenameat2(tmpdir_, "test_file", tmpdir_, "test_file_renamed", 0),
      IsOk());

  EXPECT_THAT(BackingFstatat(tmpdir_, "test_file_renamed", AT_SYMLINK_NOFOLLOW),
              IsOk());
  EXPECT_THAT(BackingFstatat(tmpdir_, "test_file", AT_SYMLINK_NOFOLLOW),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(SyscallsTest, UnlinkatRemovesFile) {
  ASSERT_THAT(BackingFstatat(tmpdir_, "test_file", AT_SYMLINK_NOFOLLOW),
              IsOk());

  EXPECT_THAT(BackingUnlinkat(tmpdir_, "test_file", 0), IsOk());

  auto status_result =
      BackingFstatat(tmpdir_, "test_file", AT_SYMLINK_NOFOLLOW);
  EXPECT_FALSE(status_result.ok());
  auto errno_val = GetErrnoFromStatus(status_result.status());
  EXPECT_TRUE(errno_val.ok());
  EXPECT_EQ(*errno_val, ENOENT);
}

TEST_F(SyscallsTest, MknodatFIFO) {
  EXPECT_THAT(BackingMknodat(tmpdir_, "test_fifo", S_IFIFO | 0600, 0), IsOk());

  auto st_result = BackingFstatat(tmpdir_, "test_fifo", 0);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_TRUE(S_ISFIFO(st_result->st_mode));
}

TEST_F(SyscallsTest, FsetxattrFgetxattrFremovexattr) {
  const std::string attr_name = "user.dcfs_test";
  const std::string attr_value = "test_value";

  absl::Status set_status =
      BackingFsetxattr(file_, attr_name, BlobOf(attr_value), 0);
  if (!set_status.ok()) {
    auto errno_val = GetErrnoFromStatus(set_status);
    if (errno_val.ok() && (*errno_val == ENOTSUP || *errno_val == EOPNOTSUPP)) {
      GTEST_SKIP() << "Extended attributes not supported on this filesystem";
    }
  }
  EXPECT_THAT(set_status, IsOk());

  // A null buffer asks for the size; then read it.
  EXPECT_THAT(BackingFgetxattr(file_, attr_name, nullptr, 0),
              IsOkAndHolds(attr_value.size()));
  std::string retrieved(attr_value.size(), '\0');
  EXPECT_THAT(
      BackingFgetxattr(file_, attr_name, retrieved.data(), retrieved.size()),
      IsOkAndHolds(attr_value.size()));
  EXPECT_EQ(retrieved, attr_value);
  // A buffer that is too small is ERANGE (the caller's loop retries).
  char tiny[1];
  auto too_small = BackingFgetxattr(file_, attr_name, tiny, 1);
  ASSERT_FALSE(too_small.ok());
  EXPECT_EQ(GetErrnoFromStatus(too_small.status()).value_or(0), ERANGE);

  EXPECT_THAT(BackingFremovexattr(file_, attr_name), IsOk());
}

TEST_F(SyscallsTest, FlistxattrReturnsTheNulSeparatedList) {
  const std::string attr_name1 = "user.dcfs_test1";
  const std::string attr_name2 = "user.dcfs_test2";
  const std::string attr_value = "test";

  absl::Status set_status =
      BackingFsetxattr(file_, attr_name1, BlobOf(attr_value), 0);
  if (!set_status.ok()) {
    auto errno_val = GetErrnoFromStatus(set_status);
    if (errno_val.ok() && (*errno_val == ENOTSUP || *errno_val == EOPNOTSUPP)) {
      GTEST_SKIP() << "Extended attributes not supported on this filesystem";
    }
  }
  EXPECT_THAT(set_status, IsOk());

  absl::Status set_status2 =
      BackingFsetxattr(file_, attr_name2, BlobOf(attr_value), 0);
  EXPECT_THAT(set_status2, IsOk());

  auto size = BackingFlistxattr(file_, nullptr, 0);
  ASSERT_THAT(size, IsOk());
  std::string buf(*size, '\0');
  EXPECT_THAT(BackingFlistxattr(file_, buf.data(), buf.size()),
              IsOkAndHolds(*size));
  // The raw result: names, each followed by a NUL.
  const std::string_view list(buf);
  EXPECT_NE(list.find(attr_name1 + '\0'), std::string_view::npos);
  EXPECT_NE(list.find(attr_name2 + '\0'), std::string_view::npos);
}

TEST_F(SyscallsTest, FstatfsReturnsNonzeroFsize) {
  auto buf_result = BackingFstatfs(file_);
  ASSERT_THAT(buf_result, IsOk());
  EXPECT_NE(buf_result->f_bsize, 0);
}

TEST_F(SyscallsTest, Getdents64ListsCreatedNames) {
  ASSERT_THAT(BackingOpenat(tmpdir_, "file1", O_CREAT, 0600), IsOk());
  ASSERT_THAT(BackingOpenat(tmpdir_, "file2", O_CREAT, 0600), IsOk());

  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(tmpdir_, ".", O_DIRECTORY | O_RDONLY));

  constexpr size_t kMoreThanTheEntries = 4096;
  std::vector<char> dir_buf(kMoreThanTheEntries);
  auto nbytes_result = BackingGetdents64(dir, dir_buf.data(), dir_buf.size());
  ASSERT_THAT(nbytes_result, IsOk());

  std::vector<std::string> names;
  EXPECT_THAT(ForEachDirentName(
                  std::span(dir_buf).first(static_cast<size_t>(*nbytes_result)),
                  [&](std::string_view name) { names.emplace_back(name); }),
              IsOk());

  EXPECT_TRUE(absl::c_contains(names, "file1"));
  EXPECT_TRUE(absl::c_contains(names, "file2"));
}

using RandomBytes = std::array<uint8_t, sizeof(uint64_t) * 2>;

// Two halves of so many bytes are never the same, nor zero.
TEST(GetrandomTest, FillsAllBytes) {
  RandomBytes first = {};
  RandomBytes second = {};
  EXPECT_THAT(syscalls::getrandom(first), IsOk());
  EXPECT_THAT(syscalls::getrandom(second), IsOk());
  auto halves = [](const RandomBytes &bytes) {
    return std::bit_cast<std::array<uint64_t, 2>>(bytes);
  };
  std::vector<uint64_t> all = {0};
  absl::c_copy(halves(first), std::back_inserter(all));
  absl::c_copy(halves(second), std::back_inserter(all));
  absl::c_sort(all);
  EXPECT_EQ(absl::c_adjacent_find(all), all.end());
}

TEST_F(SyscallsTest, StatxAndFstat) {
  auto stx_result = BackingStatx(tmpdir_, "test_file", AT_SYMLINK_NOFOLLOW,
                                 STATX_BASIC_STATS);
  ASSERT_THAT(stx_result, IsOk());
  EXPECT_NE(stx_result->stx_ino, 0);

  auto st_result = BackingFstat(file_);
  ASSERT_THAT(st_result, IsOk());
  EXPECT_EQ(stx_result->stx_ino, static_cast<uint64_t>(st_result->st_ino));
}

// Regression test for the bug where BackingIoctl() built its failure
// via absl::ErrnoToStatus() (no errno payload) instead of
// bedrock::ErrnoToStatus(): without the payload, GetErrnoFromStatus() cannot
// recover ENOTTY here, and callers like ReadGeneration() that switch
// on the errno cannot tell "unsupported" apart from a real error. TEST_TMPDIR
// may be backed by a real disk (see test/qemu/guest/init), so this uses /tmp
// directly, which is always tmpfs in the QEMU guest and does not implement
// FS_IOC_GETVERSION.
TEST(SyscallsTmpfsTest, IoctlOnTmpfsIsEnottyWithTheErrnoPayload) {
  std::string path = "/tmp/dcfs_syscalls_test_tmpfs_XXXXXX";
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::mkstemp(path));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, path, 0), IsOk());

  uint32_t generation = 0;
  auto gen = BackingIoctl<FS_IOC_GETVERSION>(file, &generation);
  ASSERT_FALSE(gen.ok());
  auto errno_val = GetErrnoFromStatus(gen.status());
  ASSERT_THAT(errno_val, IsOk());
  EXPECT_EQ(*errno_val, ENOTTY);
}

// A refused typed ioctl names its request in the status, whichever it is,
// since the logged error is all that says which call was refused (a tmpfs
// file implements neither FS_IOC_GETVERSION nor BLKGETSIZE64).
TEST(SyscallsTmpfsTest, ARefusedTypedIoctlNamesItsRequest) {
  std::string path = "/tmp/dcfs_syscalls_test_named_XXXXXX";
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::mkstemp(path));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, path, 0), IsOk());

  uint32_t generation = 0;
  absl::StatusOr<int> version =
      BackingIoctl<FS_IOC_GETVERSION>(file, &generation);
  ASSERT_FALSE(version.ok());
  EXPECT_THAT(version,
              absl_testing::StatusIs(
                  ::testing::_, ::testing::HasSubstr("FS_IOC_GETVERSION")));

  uint64_t bytes = 0;
  absl::StatusOr<int> size = BackingIoctl<BLKGETSIZE64>(file, &bytes);
  ASSERT_FALSE(size.ok());
  EXPECT_THAT(size, absl_testing::StatusIs(
                        ::testing::_, ::testing::HasSubstr("BLKGETSIZE64")));

  // The request with a Prepare (it names a descriptor), one with no argument,
  // and one that opens a descriptor take other paths through the template.
  EXPECT_THAT(
      BackingIoctl<FUSE_DEV_IOC_BACKING_OPEN>(file, file),
      absl_testing::StatusIs(
          ::testing::_, ::testing::HasSubstr("FUSE_DEV_IOC_BACKING_OPEN")));
  EXPECT_THAT(BackingIoctl<LOOP_CTL_GET_FREE>(file),
              absl_testing::StatusIs(
                  ::testing::_, ::testing::HasSubstr("LOOP_CTL_GET_FREE")));
  EXPECT_THAT(BackingIoctl<NS_GET_PARENT>(file),
              absl_testing::StatusIs(::testing::_,
                                     ::testing::HasSubstr("NS_GET_PARENT")));
}

TEST_F(SyscallsTest, ErrorPathOpenatMissing) {
  auto status = BackingOpenat(tmpdir_, "missing_file", O_RDONLY);
  EXPECT_FALSE(status.ok());
  auto errno_val = GetErrnoFromStatus(status.status());
  EXPECT_TRUE(errno_val.ok());
  EXPECT_EQ(*errno_val, ENOENT);
}

TEST_F(SyscallsTest, Openat2OpensANameAsResolveAllows) {
  ASSERT_THAT(BackingSymlinkat("test_file", tmpdir_, "openat2_link"), IsOk());
  EXPECT_THAT(syscalls::openat2(tmpdir_, "openat2_link", O_PATH, 0), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::openat2(tmpdir_, "openat2_link", O_PATH,
                                            RESOLVE_NO_SYMLINKS)
                              .status()),
            ELOOP);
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
  int mount_id = 0;
  ASSERT_THAT(BackingNameToHandleAt(tmpdir_, "test_file", *handle, mount_id, 0),
              IsOk());

  // open_by_handle_at's mount_fd argument is resolved through the
  // kernel's non-raw fd class (fs/fhandle.c get_path_from_fd()), which
  // rejects O_PATH descriptors with EBADF -- tmpdir_ is O_PATH (see
  // SetUp), so a separate real fd is needed here.
  auto real_tmpdir_fd =
      BackingOpenat(DirFd::kCwd, ProcFdPath(tmpdir_), O_RDONLY | O_DIRECTORY);
  ASSERT_THAT(real_tmpdir_fd, IsOk());
  auto reopened_fd = BackingOpenByHandleAt(*real_tmpdir_fd, *handle, O_RDONLY);
  ASSERT_THAT(reopened_fd, IsOk());

  auto st_original = BackingFstat(file_);
  ASSERT_THAT(st_original, IsOk());

  auto st_reopened = BackingFstat(*reopened_fd);
  ASSERT_THAT(st_reopened, IsOk());

  EXPECT_EQ(st_original->st_ino, st_reopened->st_ino);
}

// The path-following variants, on the "/proc/self/fd/<fd>" path of an
// O_PATH descriptor (how backing.cc reaches objects it cannot open).
TEST_F(SyscallsTest, PathXattrCallsOnAProcFdPath) {
  const std::string value = "opath";
  if (absl::Status set =
          BackingFsetxattr(file_, "user.dcfs_opath", BlobOf(value), 0);
      !set.ok()) {
    GTEST_SKIP() << "user xattrs unsupported here: " << set;
  }
  const std::string path = ProcFdPath(file_);

  EXPECT_THAT(BackingGetxattr(path, "user.dcfs_opath", nullptr, 0),
              IsOkAndHolds(value.size()));
  std::string got(value.size(), '\0');
  EXPECT_THAT(BackingGetxattr(path, "user.dcfs_opath", got.data(), got.size()),
              IsOkAndHolds(value.size()));
  EXPECT_EQ(got, value);
  auto absent = BackingGetxattr(path, "user.dcfs_absent", nullptr, 0);
  ASSERT_FALSE(absent.ok());
  EXPECT_EQ(GetErrnoFromStatus(absent.status()).value_or(0), ENODATA);

  auto size = BackingListxattr(path, nullptr, 0);
  ASSERT_THAT(size, IsOk());
  std::string list(*size, '\0');
  EXPECT_THAT(BackingListxattr(path, list.data(), list.size()),
              IsOkAndHolds(*size));
  EXPECT_NE(list.find(std::string("user.dcfs_opath") + '\0'),
            std::string::npos);

  const std::string more = "more";
  EXPECT_THAT(BackingSetxattr(path, "user.dcfs_set", BlobOf(more), 0), IsOk());
  EXPECT_THAT(BackingGetxattr(path, "user.dcfs_set", nullptr, 0),
              IsOkAndHolds(more.size()));
  EXPECT_THAT(BackingRemovexattr(path, "user.dcfs_set"), IsOk());
  auto removed = BackingGetxattr(path, "user.dcfs_set", nullptr, 0);
  ASSERT_FALSE(removed.ok());
  EXPECT_EQ(GetErrnoFromStatus(removed.status()).value_or(0), ENODATA);
}

TEST_F(SyscallsTest, FchmodatAndUtimensatOnAProcFdPath) {
  const std::string path = ProcFdPath(file_);
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, path, 0640, 0), IsOk());
  auto st = BackingFstat(file_);
  ASSERT_THAT(st, IsOk());
  EXPECT_EQ(st->st_mode & 07777, 0640u);

  const struct timespec times[2] = {{.tv_sec = 1000, .tv_nsec = 0},
                                    {.tv_sec = 2000, .tv_nsec = 0}};
  ASSERT_THAT(BackingUtimensat(DirFd::kCwd, path, times, 0), IsOk());
  st = BackingFstat(file_);
  ASSERT_THAT(st, IsOk());
  EXPECT_EQ(st->st_atim.tv_sec, 1000);
  EXPECT_EQ(st->st_mtim.tv_sec, 2000);

  auto missing = BackingFchmodat(tmpdir_, "no_such_file", S_IRUSR | S_IWUSR, 0);
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(GetErrnoFromStatus(missing).value_or(0), ENOENT);
}

TEST_F(SyscallsTest, RealpathResolvesAndReportsMissing) {
  ASSERT_THAT(BackingSymlinkat("test_file", tmpdir_, "real_link"), IsOk());
  const std::string dir = ProcFdPath(tmpdir_);
  ASSERT_OK_AND_ASSIGN(std::string base, syscalls::realpath(dir));
  EXPECT_THAT(syscalls::realpath(dir + "/real_link"),
              IsOkAndHolds(base + "/test_file"));
  auto missing = syscalls::realpath(dir + "/no_such_file");
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(StatusToErrno(missing.status()), ENOENT);
}

TEST_F(SyscallsTest, MkdtempAndMkstempMakeFreshNames) {
  const std::string dir = ProcFdPath(tmpdir_);
  ASSERT_OK_AND_ASSIGN(std::string made,
                       syscalls::mkdtemp(dir + "/dtemp_XXXXXX"));
  EXPECT_NE(made, dir + "/dtemp_XXXXXX");
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, made), IsOk());
  std::string pattern = dir + "/ftemp_XXXXXX";
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::mkstemp(pattern));
  EXPECT_NE(pattern, dir + "/ftemp_XXXXXX");
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFD>(fd));
  EXPECT_NE(flags & FD_CLOEXEC, 0);
  std::string bad = "no_x_here";
  EXPECT_FALSE(syscalls::mkstemp(bad).ok());
  EXPECT_FALSE(syscalls::mkdtemp("no_x_here").ok());
}

// Whether syscalls::fcntl takes `kCommand` with one integer argument.
template <int kCommand>
concept FcntlTakesAnIntegerArgument =
    requires(const FileDescriptor &fd) { syscalls::fcntl<kCommand>(fd, 0); };

// Whether syscalls::fcntl takes `kCommand` and no argument.
template <int kCommand>
concept FcntlTakesNoArgument =
    requires(const FileDescriptor &fd) { syscalls::fcntl<kCommand>(fd); };

// A command that returns a new descriptor would leak it as a number: `dup`
// is the way to one, and no fcntl specialization takes it.
TEST_F(SyscallsTest, FcntlRefusesTheCommandsThatReturnADescriptor) {
  static_assert(FcntlTakesAnIntegerArgument<F_SETFL>);
  static_assert(!FcntlTakesAnIntegerArgument<F_DUPFD>);
  static_assert(!FcntlTakesAnIntegerArgument<F_DUPFD_CLOEXEC>);
  static_assert(FcntlTakesNoArgument<F_GETFD>);
  static_assert(!FcntlTakesNoArgument<F_DUPFD>);
  static_assert(!FcntlTakesNoArgument<F_DUPFD_CLOEXEC>);
}

// F_SETLEASE gives a write lease to the only descriptor of a file opened for
// reading, and EAGAIN while another is open; F_SETSIG takes a signal and
// refuses a number that is none.
TEST_F(SyscallsTest, FcntlTakesALeaseAndItsSignal) {
  std::string path = ProcFdPath(tmpdir_) + "/leased";
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(path, O_CREAT | O_RDWR, 0600));
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader, syscalls::open(path, O_RDONLY));
  EXPECT_THAT(syscalls::fcntl<F_SETSIG>(reader, 0), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::fcntl<F_SETSIG>(reader, -1)), EINVAL);
  EXPECT_EQ(StatusToErrno(syscalls::fcntl<F_SETLEASE>(reader, F_WRLCK)),
            EAGAIN);
  ASSERT_THAT(writer.Close(), IsOk());
  EXPECT_THAT(syscalls::fcntl<F_SETLEASE>(reader, F_WRLCK), IsOk());
  EXPECT_THAT(syscalls::fcntl<F_SETLEASE>(reader, F_UNLCK), IsOk());
}

TEST_F(SyscallsTest, RlimitFlockClockSleepAndPid) {
  ASSERT_OK_AND_ASSIGN(struct rlimit limit, syscalls::getrlimit(RLIMIT_NOFILE));
  EXPECT_GT(limit.rlim_cur, 0u);
  EXPECT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, limit), IsOk());
  EXPECT_FALSE(syscalls::getrlimit(-1).ok());
  EXPECT_EQ(StatusToErrno(syscalls::setrlimit(-1, limit)), EINVAL);

  EXPECT_THAT(syscalls::flock(file_, LOCK_EX | LOCK_NB), IsOk());
  EXPECT_THAT(syscalls::flock(file_, LOCK_UN), IsOk());
  EXPECT_FALSE(syscalls::flock(FileDescriptor(), LOCK_EX).ok());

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
  auto not_mounted = BackingUmount2(ProcFdPath(file_), 0);
  EXPECT_FALSE(not_mounted.ok());
  EXPECT_FALSE(BackingMount("tmpfs", "/no/such/dir", "tmpfs", 0, nullptr).ok());
}

// A FUSE mount's `fd=` option names the descriptor's own number, the one
// its /proc/self/fd link has.
TEST_F(SyscallsTest, FuseDeviceOptionIsTheDescriptorsNumber) {
  EXPECT_EQ(syscalls::FuseDeviceOption(file_),
            absl::StrCat(
                "fd=", absl::StripPrefix(ProcFdPath(file_), "/proc/self/fd/")));
}

TEST_F(SyscallsTest, DupIsCloexecAndSameFile) {
  auto duped = syscalls::dup(file_);
  ASSERT_THAT(duped, IsOk());
  EXPECT_NE(ProcFdPath(*duped), ProcFdPath(file_));
  ASSERT_OK_AND_ASSIGN(int fd_flags, syscalls::fcntl<F_GETFD>(*duped));
  EXPECT_NE(fd_flags & FD_CLOEXEC, 0);
  auto a = BackingFstat(file_);
  auto b = BackingFstat(*duped);
  ASSERT_THAT(a, IsOk());
  ASSERT_THAT(b, IsOk());
  EXPECT_EQ(a->st_ino, b->st_ino);
}

// fspick and fsconfig refuse with the errno and name the call: a path that
// is not there (ENOENT), a descriptor that is no filesystem context
// (fsconfig's EINVAL: fs/fsopen.c, Linux v7.3-rc7).
TEST(SyscallsMountApiTest, RefusalsCarryTheErrnoAndTheCall) {
  absl::StatusOr<FileDescriptor> picked =
      syscalls::fspick(DirFd::kCwd, "/no/such/mount", 0);
  EXPECT_EQ(StatusToErrno(picked.status()), ENOENT);
  EXPECT_THAT(picked, absl_testing::StatusIs(::testing::_,
                                             ::testing::HasSubstr("fspick")));
  std::string path = "/tmp/dcfs_syscalls_test_fsconfig_XXXXXX";
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::mkstemp(path));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, path, 0), IsOk());
  absl::Status keyless = syscalls::fsconfig(file, FSCONFIG_CMD_RECONFIGURE);
  EXPECT_EQ(StatusToErrno(keyless), EINVAL);
  EXPECT_THAT(keyless, absl_testing::StatusIs(
                           ::testing::_, ::testing::HasSubstr("fsconfig")));
  absl::Status keyed = syscalls::fsconfig(file, FSCONFIG_SET_FLAG, "rw");
  EXPECT_EQ(StatusToErrno(keyed), EINVAL);
  EXPECT_THAT(keyed,
              absl_testing::StatusIs(::testing::_, ::testing::HasSubstr("rw")));
  absl::Status valued =
      syscalls::fsconfig(file, FSCONFIG_SET_STRING, "source", "/dev/none");
  EXPECT_EQ(StatusToErrno(valued), EINVAL);
  EXPECT_THAT(valued, absl_testing::StatusIs(
                          ::testing::_, ::testing::HasSubstr("/dev/none")));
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

// The kernel's calls report no refusal: without the capability the id stays as
// it was, which must not pass for a change.
TEST(SyscallsCredentialsTest, AnIdThatDidNotTakeIsEperm) {
  constexpr uid_t kUid = 1234;  // chosen: none of the thread's
  constexpr gid_t kGid = 2345;  // chosen: none of the thread's
  std::thread([] {
    ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets sets, syscalls::capget());
    sets.effective.Remove(CAP_SETUID);
    sets.effective.Remove(CAP_SETGID);
    ASSERT_THAT(syscalls::capset(sets), IsOk());
    EXPECT_EQ(StatusToErrno(syscalls::setfsuid(kUid)), EPERM);
    EXPECT_EQ(syscalls::fsuid(), 0U);
    EXPECT_EQ(StatusToErrno(syscalls::setfsgid(kGid)), EPERM);
    EXPECT_EQ(syscalls::fsgid(), 0U);
  }).join();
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
    sets.effective = Without(sets.effective, CAP_FSETID);
    sets.permitted = Without(sets.permitted, CAP_FSETID);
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

// getppid is the process that forked this one: a child sees the test's pid.
TEST(SyscallsCredentialsTest, GetppidIsTheParentsPid) {
  pid_t parent = syscalls::getpid();
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) syscalls::_exit(syscalls::getppid() == parent ? 0 : 1);
  int wait_status = 0;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOk());
  EXPECT_TRUE(WIFEXITED(wait_status));
  EXPECT_EQ(WEXITSTATUS(wait_status), 0);
}

// PR_SET_PDEATHSIG refuses what is no signal (valid_signal, in
// kernel/sys.c:SYSCALL_DEFINE5(prctl)); a signal is set and cleared again
// without effect on this process while its parent lives.
TEST(SyscallsCredentialsTest, PrctlParentDeathSignalRefusesWhatIsNoSignal) {
  // chosen: far above the highest signal (64).
  constexpr int kNoSignal = 1000;
  EXPECT_EQ(StatusToErrno(syscalls::prctl<PR_SET_PDEATHSIG>(kNoSignal)),
            EINVAL);
  EXPECT_THAT(syscalls::prctl<PR_SET_PDEATHSIG>(0), IsOk());
}

// The mount namespace a descriptor of /proc/thread-self/ns/mnt names: its
// inode number (namespaces(7), "The /proc/[pid]/ns/ directory").
absl::StatusOr<ino_t> NamespaceOfThread() {
  ASSIGN_OR_RETURN(
      FileDescriptor ns,
      BackingOpenat(DirFd::kCwd, "/proc/thread-self/ns/mnt", O_RDONLY));
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(ns));
  return st.st_ino;
}

// setns(2) into a mount namespace needs a thread whose filesystem information
// is its own (fs/namespace.c:mntns_install, Linux v6.18: EINVAL while
// fs->users is not 1), so the entering thread unshares CLONE_FS first. The
// namespace is a new one, made by another thread that has ended; its
// descriptor keeps it.
TEST(SyscallsMountTest, SetnsEntersTheMountNamespaceOfTheDescriptor) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor ns,
      std::async(std::launch::async, []() -> absl::StatusOr<FileDescriptor> {
        RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
        return BackingOpenat(DirFd::kCwd, "/proc/thread-self/ns/mnt", O_RDONLY);
      }).get());
  ASSERT_OK_AND_ASSIGN(struct stat of_ns, BackingFstat(ns));
  ASSERT_OK_AND_ASSIGN(ino_t original, NamespaceOfThread());
  ASSERT_NE(of_ns.st_ino, original);

  EXPECT_THAT(std::async(std::launch::async,
                         [&ns]() -> absl::StatusOr<ino_t> {
                           RETURN_IF_ERROR(syscalls::unshare(CLONE_FS));
                           RETURN_IF_ERROR(syscalls::setns(ns, CLONE_NEWNS));
                           return NamespaceOfThread();
                         })
                  .get(),
              IsOkAndHolds(of_ns.st_ino));
}

// A descriptor that is neither a namespace file nor a pidfd is EINVAL
// (kernel/nsproxy.c:setns, Linux v6.18).
TEST(SyscallsMountTest, SetnsOfADescriptorOfNoNamespaceIsEinval) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(DirFd::kCwd, "/", O_RDONLY));
  absl::Status entered = syscalls::setns(dir, CLONE_NEWNS);
  EXPECT_EQ(StatusToErrno(entered), EINVAL);
  EXPECT_THAT(entered, StatusIs(::testing::_, ::testing::HasSubstr("setns(")));
}

TEST(SyscallsMountTest, OpenTreeReturnsTheDescriptorOfTheMountAtThePath) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor tree,
                       syscalls::open_tree(DirFd::kCwd, "/tmp", 0));
  ASSERT_OK_AND_ASSIGN(struct stat of_tree, BackingFstat(tree));
  ASSERT_OK_AND_ASSIGN(struct stat of_dir, BackingFstatat(DirFd::kCwd, "/tmp"));
  EXPECT_EQ(of_tree.st_dev, of_dir.st_dev);
  EXPECT_EQ(of_tree.st_ino, of_dir.st_ino);
  // OPEN_TREE_CLOEXEC is O_CLOEXEC (fs/namespace.c:vfs_open_tree, Linux
  // v6.18).
  EXPECT_THAT(syscalls::fcntl<F_GETFD>(tree), IsOkAndHolds(FD_CLOEXEC));
}

TEST(SyscallsMountTest, OpenTreeOfAMissingPathIsItsErrnoNamingTheCall) {
  absl::StatusOr<FileDescriptor> tree =
      syscalls::open_tree(DirFd::kCwd, "/tmp/no such directory", 0);
  EXPECT_EQ(StatusToErrno(tree.status()), ENOENT);
  EXPECT_THAT(tree, StatusIs(::testing::_, ::testing::HasSubstr("open_tree(")));
}

// A special file that is no block device is ENOTBLK (fs/quota/quota.c:
// quotactl_block, lookup_bdev; Linux v7.3-rc7): the wrapper returns the errno
// naming the call.
TEST(SyscallsMountTest, QuotactlOfANonBlockSpecialIsEnotblkNamingTheCall) {
  absl::Status status = syscalls::quotactl(QCMD(Q_GETFMT, USRQUOTA),
                                           "/proc/self/mountinfo", 0, nullptr);
  EXPECT_EQ(StatusToErrno(status), ENOTBLK);
  EXPECT_THAT(status, StatusIs(::testing::_, ::testing::HasSubstr("quotactl")));
}

// With no special file the call goes to no superblock: every command but
// Q_SYNC is ENODEV (fs/quota/quota.c, SYSCALL_DEFINE4(quotactl): `!special`),
// and Q_GETFMT reads and writes nothing.
TEST(SyscallsMountTest, QuotactlWithNoSpecialIsEnodevForAnyCommandButSync) {
  absl::Status status =
      syscalls::quotactl(QCMD(Q_GETFMT, USRQUOTA), std::nullopt, 0, nullptr);
  EXPECT_EQ(StatusToErrno(status), ENODEV);
  EXPECT_THAT(status, StatusIs(::testing::_, ::testing::HasSubstr("quotactl")));
}

TEST(SyscallsMountTest, MountSetattrMakesACloneOfTheMountPrivate) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::kCwd, "/tmp", OPEN_TREE_CLONE));
  EXPECT_THAT(syscalls::mount_setattr(clone, "", AT_EMPTY_PATH,
                                      {.attr_set = 0,
                                       .attr_clr = 0,
                                       .propagation = MS_PRIVATE,
                                       .userns_fd = 0}),
              IsOk());
}

// fsopen, fsconfig(FSCONFIG_CMD_CREATE) and fsmount make a detached mount of
// a new superblock: its descriptor reads the filesystem, both descriptors
// are close-on-exec, and nothing is mounted at any path (the mount is in no
// namespace's table: fs/namespace.c:SYSCALL_DEFINE3(fsmount) makes it in an
// anonymous namespace, Linux v7.3-rc7).
TEST(SyscallsMountTest, FsopenFsconfigFsmountMakeADetachedMount) {
  ASSERT_OK_AND_ASSIGN(std::string before,
                       ReadFileToString("/proc/self/mountinfo"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor context, syscalls::fsopen("tmpfs", 0));
  EXPECT_THAT(syscalls::fcntl<F_GETFD>(context), IsOkAndHolds(FD_CLOEXEC));
  ASSERT_THAT(syscalls::fsconfig(context, FSCONFIG_CMD_CREATE), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount,
      syscalls::fsmount(context, 0, MOUNT_ATTR_RDONLY | MOUNT_ATTR_NOEXEC));
  EXPECT_THAT(syscalls::fcntl<F_GETFD>(mount), IsOkAndHolds(FD_CLOEXEC));
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(mount));
  // include/uapi/linux/magic.h:TMPFS_MAGIC.
  constexpr int64_t kTmpfsMagic = 0x01021994;
  EXPECT_EQ(fs.f_type, kTmpfsMagic);
  // MOUNT_ATTR_RDONLY is the mount's ST_RDONLY (fs/statfs.c:flags_by_mnt).
  EXPECT_NE(fs.f_flags & ST_RDONLY, 0);
  EXPECT_THAT(ReadFileToString("/proc/self/mountinfo"), IsOkAndHolds(before));
}

// Each call's failure is its errno, naming the call: an unknown filesystem
// type is ENODEV (fs/filesystems.c:get_fs_type, via fs/fsopen.c:fsopen); a
// descriptor that is no filesystem context is EINVAL to fsconfig and to
// fsmount, and so is a context with no superblock yet to fsmount
// (fs/namespace.c:SYSCALL_DEFINE3(fsmount) tests fc->root; Linux v7.3-rc7).
TEST(SyscallsMountTest,
     FsopenFsconfigFsmountFailuresAreTheirErrnoNamingTheCall) {
  absl::StatusOr<FileDescriptor> unknown =
      syscalls::fsopen("no such filesystem", 0);
  EXPECT_EQ(StatusToErrno(unknown.status()), ENODEV);
  EXPECT_THAT(unknown, StatusIs(::testing::_, ::testing::HasSubstr("fsopen(")));

  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(DirFd::kCwd, "/", O_RDONLY));
  absl::Status config = syscalls::fsconfig(dir, FSCONFIG_CMD_CREATE);
  EXPECT_EQ(StatusToErrno(config), EINVAL);
  EXPECT_THAT(config,
              StatusIs(::testing::_, ::testing::HasSubstr("fsconfig(")));
  EXPECT_EQ(StatusToErrno(syscalls::fsmount(dir, 0, 0).status()), EINVAL);

  ASSERT_OK_AND_ASSIGN(FileDescriptor context, syscalls::fsopen("tmpfs", 0));
  absl::StatusOr<FileDescriptor> uncreated = syscalls::fsmount(context, 0, 0);
  EXPECT_EQ(StatusToErrno(uncreated.status()), EINVAL);
  EXPECT_THAT(uncreated,
              StatusIs(::testing::_, ::testing::HasSubstr("fsmount(")));
}

// A detached clone moved onto a directory is mounted there: the directory
// then has the clone's mount id.
TEST(SyscallsMountTest, MoveMountAttachesACloneOnADirectory) {
  ASSERT_OK_AND_ASSIGN(std::string target,
                       MakeTempDirectory("/tmp", "move_mount"));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::kCwd, "/tmp", OPEN_TREE_CLONE));
  ASSERT_OK_AND_ASSIGN(struct statx of_clone,
                       BackingStatx(clone, "", AT_EMPTY_PATH, STATX_MNT_ID));

  ASSERT_THAT(syscalls::move_mount(clone, "", DirFd::kCwd, target,
                                   MOVE_MOUNT_F_EMPTY_PATH),
              IsOk());
  // Whatever fails below, the clone of /tmp leaves `target` (EINVAL: the
  // umount2 below already took it), and only the empty directory is removed:
  // a recursive removal would walk into the clone and empty the guest's /tmp.
  absl::Cleanup unmount = [&target] {
    EXPECT_THAT(StatusToErrno(BackingUmount2(target, MNT_DETACH)),
                ::testing::AnyOf(0, EINVAL));
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, target, AT_REMOVEDIR), IsOk());
  };

  ASSERT_OK_AND_ASSIGN(struct statx of_target,
                       BackingStatx(DirFd::kCwd, target, 0, STATX_MNT_ID));
  EXPECT_EQ(of_target.stx_mnt_id, of_clone.stx_mnt_id);
  // The open clone is a reference to the mount, which umount2 counts.
  ASSERT_THAT(syscalls::close(std::move(clone)), IsOk());
  EXPECT_THAT(BackingUmount2(target, 0), IsOk());
}

// An empty source path without MOVE_MOUNT_F_EMPTY_PATH is ENOENT, as an empty
// path is to any path lookup (path_resolution(7)).
TEST(SyscallsMountTest, MoveMountOfAnEmptyPathIsItsErrnoNamingTheCall) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::kCwd, "/tmp", OPEN_TREE_CLONE));
  absl::Status moved = syscalls::move_mount(clone, "", DirFd::kCwd, "/tmp", 0);
  EXPECT_EQ(StatusToErrno(moved), ENOENT);
  EXPECT_THAT(moved,
              StatusIs(::testing::_, ::testing::HasSubstr("move_mount(")));
}

// Two propagation types at once are EINVAL (fs/namespace.c:build_mount_kattr,
// Linux v6.18).
TEST(SyscallsMountTest, MountSetattrOfTwoPropagationTypesIsEinval) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::kCwd, "/tmp", OPEN_TREE_CLONE));
  absl::Status set =
      syscalls::mount_setattr(clone, "", AT_EMPTY_PATH,
                              {.attr_set = 0,
                               .attr_clr = 0,
                               .propagation = MS_PRIVATE | MS_SHARED,
                               .userns_fd = 0});
  EXPECT_EQ(StatusToErrno(set), EINVAL);
  EXPECT_THAT(set,
              StatusIs(::testing::_, ::testing::HasSubstr("mount_setattr(")));
}

// --- The mount.dcfs wrapper's calls (phase 15) ----------------------------

// The size of a buffer for "hello", which leaves room to see more.
constexpr size_t kHelloBuffer = 16;

TEST(SyscallsWrapperTest, SocketpairCarriesBytesBothWays) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  const std::string_view hello = "hello";
  EXPECT_THAT(
      syscalls::send(pair.first, hello.data(), hello.size(), MSG_NOSIGNAL),
      IsOkAndHolds(hello.size()));
  char buf[kHelloBuffer];
  ASSERT_OK_AND_ASSIGN(size_t n, BackingRead(pair.second, buf, sizeof(buf)));
  EXPECT_EQ(std::string_view(buf, n), hello);
}

TEST(SyscallsWrapperTest, ReadReadsWhatWasSent) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(syscalls::send(pair.first, "hello", 5, 0), IsOk());
  char buf[kHelloBuffer];
  ASSERT_OK_AND_ASSIGN(size_t n, syscalls::read(pair.second, buf, sizeof(buf)));
  EXPECT_EQ(std::string_view(buf, n), "hello");
  pair.first.Close().IgnoreError();
  EXPECT_THAT(syscalls::read(pair.second, buf, sizeof(buf)), IsOkAndHolds(0u));
}

TEST(SyscallsWrapperTest, ReadOfADirectoryIsAStatus) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       syscalls::open("/", O_RDONLY | O_DIRECTORY));
  char buf[kHelloBuffer];
  EXPECT_EQ(StatusToErrno(syscalls::read(dir, buf, sizeof(buf)).status()),
            EISDIR);
}

TEST_F(SyscallsTest, WritevAndReadvRoundTrip) {
  // writev(2) scatters two buffers into the file, readv(2) gathers them back.
  std::string first = "hello ";
  std::string second = "vectored world";
  std::array<struct iovec, kParts> out = {
      {{.iov_base = first.data(), .iov_len = first.size()},
       {.iov_base = second.data(), .iov_len = second.size()}}};
  ASSERT_OK_AND_ASSIGN(size_t written,
                       BackingWritev(file_, out.data(), kParts));
  EXPECT_EQ(written, first.size() + second.size());
  ASSERT_OK_AND_ASSIGN(off_t at, BackingLseek(file_, 0, SEEK_SET));
  EXPECT_EQ(at, 0);

  std::string got(first.size() + second.size(), '\0');
  std::array<struct iovec, kParts> in = SplitAt(got, first.size());
  ASSERT_OK_AND_ASSIGN(size_t n, BackingReadv(file_, in.data(), kParts));
  EXPECT_EQ(n, got.size());
  EXPECT_EQ(got, first + second);
}

TEST_F(SyscallsTest, ReadvOnAWriteOnlyDescriptorIsAStatus) {
  ASSERT_OK_AND_ASSIGN(
      auto write_only,
      BackingOpenat(tmpdir_, "write_only", O_WRONLY | O_CREAT, 0600));
  char byte = 0;
  struct iovec iov = {.iov_base = &byte, .iov_len = 0};
  EXPECT_EQ(StatusToErrno(BackingReadv(write_only, &iov, 1).status()), EBADF);
}

TEST(SyscallsWrapperTest, SendOnAClosedPeerIsAStatusNotASignal) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(pair.second.Close(), IsOk());
  EXPECT_EQ(
      StatusToErrno(syscalls::send(pair.first, "x", 1, MSG_NOSIGNAL).status()),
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

// fchdir to a directory's O_PATH descriptor makes it the working directory,
// and one of a file is ENOTDIR; chroot of the root from itself keeps it, and
// of a missing path is ENOENT.
TEST(SyscallsWrapperTest, FchdirAndChroot) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       BackingOpenat(DirFd::kCwd, "/", O_PATH));
  EXPECT_THAT(syscalls::fchdir(root), IsOk());
  EXPECT_THAT(syscalls::getcwd(), IsOkAndHolds("/"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(DirFd::kCwd, "/proc/self/stat", O_RDONLY));
  EXPECT_EQ(StatusToErrno(syscalls::fchdir(file)), ENOTDIR);
  EXPECT_THAT(syscalls::chroot("."), IsOk());
  EXPECT_THAT(syscalls::getcwd(), IsOkAndHolds("/"));
  EXPECT_EQ(StatusToErrno(syscalls::chroot("/no/such/directory")), ENOENT);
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
  std::string path = ProcFdPath(file_);
  ASSERT_THAT(BackingTruncate(path, 3), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(file_));
  EXPECT_EQ(st.st_size, 3);
  EXPECT_EQ(StatusToErrno(BackingTruncate("/no/such/file", 0)), ENOENT);
}

TEST(SyscallsWrapperTest, PollOfSeveralDescriptorsSaysWhichAreReady) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  // One of no descriptor is ignored.
  FileDescriptor none;
  syscalls::PollEntry fds[] = {{.fd = pair.first, .events = POLLIN},
                               {.fd = pair.second, .events = POLLIN},
                               {.fd = none, .events = POLLIN}};
  EXPECT_THAT(syscalls::poll(fds, absl::ZeroDuration()), IsOkAndHolds(0));
  ASSERT_THAT(syscalls::send(pair.first, "x", 1, 0), IsOk());
  EXPECT_THAT(syscalls::poll(fds, absl::ZeroDuration()), IsOkAndHolds(1u));
  EXPECT_EQ(fds[0].revents, 0);
  EXPECT_EQ(fds[1].revents, POLLIN);
  EXPECT_EQ(fds[2].revents, 0);
}

TEST(SyscallsWrapperTest, PollWithAnInfiniteTimeoutWaitsForTheEvent) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(syscalls::send(pair.first, "x", 1, 0), IsOk());
  syscalls::PollEntry fds[1] = {{.fd = pair.second, .events = POLLIN}};
  EXPECT_THAT(syscalls::poll(fds, absl::InfiniteDuration()), IsOkAndHolds(1u));
}

TEST(SyscallsWrapperTest, PollWithATimeoutPollCannotTakeIsAnError) {
  syscalls::PollEntry fds[1] = {};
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
  constexpr size_t kOverTheLimit = 4;
  syscalls::PollEntry fds[kOverTheLimit] = {};
  absl::StatusOr<int> result = syscalls::poll(fds, absl::ZeroDuration());
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  EXPECT_EQ(StatusToErrno(result.status()), EINVAL);
}

TEST(SyscallsWrapperTest, PidfdOfAChildPollsReadableWhenItExits) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) syscalls::_exit(0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(child));
  EXPECT_THAT(syscalls::poll(pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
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
                       syscalls::pidfd_getfd(self, DescriptorNumber(other)));
  ASSERT_THAT(syscalls::send(mine, "x", 1, MSG_NOSIGNAL), IsOk());
  char byte = 0;
  EXPECT_THAT(syscalls::read(copy, &byte, 1), IsOkAndHolds(1u));
  EXPECT_EQ(byte, 'x');
  EXPECT_EQ(StatusToErrno(syscalls::pidfd_getfd(self, -1).status()), EBADF);
}

// In a child: the ids stay changed for the rest of the process's life.
TEST(SyscallsCredentialsTest, SetresidsDropRootForGoodAndFailWithEperm) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    constexpr uid_t kUser = 1000;
    constexpr gid_t kGroup = 2000;
    bool ok = syscalls::setresgid(kGroup, kGroup, kGroup).ok() &&
              syscalls::setresuid(kUser, kUser, kUser).ok() &&
              syscalls::getuid() == kUser;
    ok = ok && StatusToErrno(syscalls::setresuid(0, 0, 0)) == EPERM &&
         StatusToErrno(syscalls::setresgid(0, 0, 0)) == EPERM;
    syscalls::_exit(ok ? 0 : 1);
  }
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOkAndHolds(child));
  EXPECT_EQ(wait_status, 0);
}

// The by-path calls for dcfs's own files (the lock file), and their errors.
TEST_F(SyscallsTest, OwnFilesByPath) {
  std::string dir = ProcFdPath(tmpdir_) + "/own";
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

TEST_F(SyscallsTest, ChmodRenameRmdirAndStatfs) {
  const std::string dir = ProcFdPath(tmpdir_);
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
  ASSERT_THAT(BackingFtruncate(file_, kLength), IsOk());
  ASSERT_OK_AND_ASSIGN(void *map, syscalls::mmap(nullptr, kLength, PROT_READ,
                                                 MAP_SHARED, file_, 0));
  // Every bit set, so that what mincore(2) clears is seen.
  constexpr unsigned char kEveryBit = 0xff;
  unsigned char vec[1] = {kEveryBit};
  EXPECT_THAT(syscalls::mincore(map, kLength, vec), IsOk());
  EXPECT_THAT(syscalls::msync(map, kLength, MS_SYNC), IsOk());
  // msync(2): MS_SYNC and MS_ASYNC together are invalid (EINVAL).
  EXPECT_EQ(StatusToErrno(syscalls::msync(map, kLength, MS_SYNC | MS_ASYNC)),
            EINVAL);
  EXPECT_EQ(vec[0] & ~1, 0);  // only the residency bit is defined
  EXPECT_THAT(syscalls::munmap(map, kLength), IsOk());

  EXPECT_EQ(StatusToErrno(syscalls::mmap(nullptr, kLength, PROT_READ,
                                         MAP_SHARED, FileDescriptor(), 0)
                              .status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::munmap(map, 0)), EINVAL);
  EXPECT_EQ(StatusToErrno(syscalls::mincore(nullptr, kLength, vec)), ENOMEM);
}

// pwritev2(2) writes at the offset it is given; a descriptor not open for
// writing is EBADF (fs/read_write.c:vfs_writev, Linux v7.3-rc7).
TEST_F(SyscallsTest, Pwritev2) {
  ASSERT_THAT(BackingFtruncate(file_, 0), IsOk());
  char data[] = "abc";
  struct iovec iov[] = {{.iov_base = data, .iov_len = sizeof(data) - 1}};
  EXPECT_THAT(BackingPwritev2(file_, iov, 2, 0), IsOkAndHolds(3u));
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(file_));
  EXPECT_EQ(st.st_size, 5);
  ASSERT_OK_AND_ASSIGN(FileDescriptor read_only,
                       BackingOpenat(tmpdir_, "test_file", O_RDONLY));
  EXPECT_EQ(StatusToErrno(BackingPwritev2(read_only, iov, 0, 0).status()),
            EBADF);
}

TEST_F(SyscallsTest, InotifyInitAndAddWatch) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::inotify_init1(IN_NONBLOCK));
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFD>(fd));
  EXPECT_NE(flags & FD_CLOEXEC, 0);
  const std::string dir = ProcFdPath(tmpdir_);
  ASSERT_OK_AND_ASSIGN(int wd, syscalls::inotify_add_watch(fd, dir, IN_CREATE));
  EXPECT_GE(wd, 1);
  EXPECT_EQ(
      StatusToErrno(
          syscalls::inotify_add_watch(fd, dir + "/none", IN_CREATE).status()),
      ENOENT);
}

// The counter adds what is written and is taken whole by a read, which
// finds it 0 (EAGAIN) after; 2^64-1 cannot be written (eventfd(2)).
TEST_F(SyscallsTest, EventfdCountsWritesAndAReadTakesThem) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::eventfd(/*initval=*/0));
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFD>(fd));
  EXPECT_NE(flags & FD_CLOEXEC, 0);
  EXPECT_EQ(StatusToErrno(syscalls::eventfd_read(fd).status()), EAGAIN);
  EXPECT_THAT(syscalls::poll(fd, POLLIN, 0), IsOkAndHolds(0));
  ASSERT_THAT(syscalls::eventfd_write(fd, 1), IsOk());
  ASSERT_THAT(syscalls::eventfd_write(fd, 2), IsOk());
  EXPECT_THAT(syscalls::poll(fd, POLLIN, 0), IsOkAndHolds(POLLIN));
  EXPECT_THAT(syscalls::eventfd_read(fd), IsOkAndHolds(3u));
  EXPECT_EQ(StatusToErrno(syscalls::eventfd_read(fd).status()), EAGAIN);
  EXPECT_EQ(StatusToErrno(syscalls::eventfd_write(fd, UINT64_MAX)), EINVAL);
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

// The page size is the kernel's, which it passes every process in its
// auxiliary vector (getauxval(3), AT_PAGESZ).
TEST(SyscallsPageSizeTest, IsTheKernelsPageSize) {
  EXPECT_EQ(syscalls::page_size(), getauxval(AT_PAGESZ));
}

}  // namespace
}  // namespace dcfs
