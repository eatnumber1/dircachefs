// SPDX-License-Identifier: MIT
// Fault-injection tests for the xattr and group reads in dcfs/backing.cc: the
// value or the list of xattrs can grow between the size query and the read
// that follows (and a thread's group list between getgroups(2)'s count and
// its read), and no real filesystem can be made to do that
// deterministically; for a symlink target longer than any this kernel's test
// filesystems hold, or that fills its buffer; and for a capget(2) that
// fails, which only an LSM policy makes it do. A separate binary (see
// BUILD.bazel) because its link-time symbol wrapping (-Wl,--wrap=...) rewrites
// every reference to the wrapped symbols in the whole binary it links into.
//
// Each wrapped libc function (__wrap_X below) is a thin, test-local fake:
// by default it forwards straight to the real implementation (__real_X),
// and only deviates when a test has armed FaultState for the specific path
// it cares about. No production code is touched by any of this.

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/limits.h>
#include <linux/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "dcfs/backing.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/credentials.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Field;
using ::testing::Optional;

// Shared, test-local state the __wrap_* functions below consult. Reset by
// BackingFaultTest::TearDown() after every test, so tests never leak their
// fault into one another.
struct FaultState {
  // getxattr: once this path/name pair is seen on a size-query call
  // (value == nullptr, size == 0), setxattr()s `grow_value` onto it for
  // real -- between the query and the read that immediately follows -- so
  // the subsequent read call gets a genuine ERANGE from the kernel.
  std::string getxattr_path;
  std::string getxattr_name;
  std::string grow_value;
  bool grown = false;
  // The calls on that path (and name) so far, sizing and reading alike.
  int getxattr_calls = 0;
  int listxattr_calls = 0;

  // listxattr: once this path is seen on a size-query call, setxattr()s a
  // brand new xattr (name `grow_new_name`) onto it for real, growing the
  // list between the query and the read that immediately follows.
  std::string listxattr_path;
  std::string grow_new_name;

  // readlinkat and statx: for this descriptor (read with an empty path), the
  // symlink's target is `fake_target`, truncated to the buffer as the kernel
  // does, never delegating to the real readlinkat(2). With
  // `fake_statx_size` set, statx reports that size for it, as a filesystem
  // whose targets are longer than any this kernel's test filesystems hold
  // would.
  int fake_link_fd = -1;
  std::string fake_target;
  std::optional<uint64_t> fake_statx_size;

  // capget: if nonzero, fails every call with this errno, as an LSM's
  // security_capget can (kernel/capability.c:123 (Linux v7.3-rc7); SELinux's
  // PROCESS__GETCAP check, security/selinux/hooks.c:2179).
  int capget_errno = 0;

  // getgroups: if set, the call after the first (the read that follows the
  // count) fails with EINVAL, as the kernel's does when the list has grown
  // past the buffer (kernel/groups.c:177 (Linux v7.3-rc7)); it does not
  // look at the size, since a process with no supplementary groups counts 0
  // and reads with size 0. `getgroups_calls` counts every call.
  bool getgroups_list_grew = false;
  int getgroups_calls = 0;
};

FaultState &GetFaultState() {
  static FaultState *state = new FaultState();
  return *state;
}

}  // namespace
}  // namespace dcfs

extern "C" {

ssize_t __real_getxattr(const char *path, const char *name, void *value,
                        size_t size);
ssize_t __real_listxattr(const char *path, char *list, size_t size);

ssize_t __wrap_getxattr(const char *path, const char *name, void *value,
                        size_t size) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  ssize_t rc = __real_getxattr(path, name, value, size);
  if (path != nullptr && name != nullptr && st.getxattr_path == path &&
      st.getxattr_name == name) {
    ++st.getxattr_calls;
  }
  // Only the size-query shape triggers the fault, and only once.
  if (!st.grown && value == nullptr && size == 0 && path != nullptr &&
      st.getxattr_path == path && name != nullptr && st.getxattr_name == name) {
    st.grown = true;
    EXPECT_THAT(dcfs::backing::Setxattr(
                    path, name,
                    std::span<const uint8_t>(
                        reinterpret_cast<const uint8_t *>(st.grow_value.data()),
                        st.grow_value.size()),
                    0),
                ::absl_testing::IsOk())
        << "test setup: setxattr to grow " << name;
  }
  return rc;
}

ssize_t __wrap_listxattr(const char *path, char *list, size_t size) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  ssize_t rc = __real_listxattr(path, list, size);
  if (path != nullptr && st.listxattr_path == path) ++st.listxattr_calls;
  if (!st.grown && list == nullptr && size == 0 && path != nullptr &&
      st.listxattr_path == path) {
    st.grown = true;
    const std::string value = "v";
    EXPECT_THAT(
        dcfs::backing::Setxattr(
            path, st.grow_new_name,
            std::span<const uint8_t>(
                reinterpret_cast<const uint8_t *>(value.data()), value.size()),
            0),
        ::absl_testing::IsOk())
        << "test setup: setxattr to grow the list failed";
  }
  return rc;
}

ssize_t __real_readlinkat(int dirfd, const char *pathname, char *buf,
                          size_t bufsize);
int __real_statx(int dirfd, const char *pathname, int flags, unsigned int mask,
                 struct statx *statxbuf);

ssize_t __wrap_readlinkat(int dirfd, const char *pathname, char *buf,
                          size_t bufsize) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  if (dirfd == st.fake_link_fd && pathname != nullptr &&
      std::string_view(pathname).empty()) {
    size_t n = std::min(bufsize, st.fake_target.size());
    std::copy_n(st.fake_target.data(), n, buf);
    return static_cast<ssize_t>(n);
  }
  return __real_readlinkat(dirfd, pathname, buf, bufsize);
}

int __wrap_statx(int dirfd, const char *pathname, int flags, unsigned int mask,
                 struct statx *statxbuf) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  int rc = __real_statx(dirfd, pathname, flags, mask, statxbuf);
  if (rc == 0 && st.fake_statx_size.has_value() && dirfd == st.fake_link_fd &&
      pathname != nullptr && std::string_view(pathname).empty()) {
    statxbuf->stx_size = *st.fake_statx_size;
  }
  return rc;
}

int __real_getgroups(int size, gid_t *list);

int __wrap_getgroups(int size, gid_t *list) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  ++st.getgroups_calls;
  if (st.getgroups_list_grew && st.getgroups_calls == 2) {
    st.getgroups_list_grew = false;
    errno = EINVAL;
    return -1;
  }
  return __real_getgroups(size, list);
}

int __real_capget(cap_user_header_t header, cap_user_data_t data);

int __wrap_capget(cap_user_header_t header, cap_user_data_t data) {
  if (int err = dcfs::GetFaultState().capget_errno; err != 0) {
    errno = err;
    return -1;
  }
  return __real_capget(header, data);
}

}  // extern "C"

namespace dcfs {
namespace {

class BackingFaultTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char *tmpdir = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmpdir, nullptr);
    ASSERT_OK_AND_ASSIGN(tmpdir_fd_, backing::Openat(DirFd::Cwd(), tmpdir,
                                                     O_PATH | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(file_fd_, backing::Openat(tmpdir_fd_, "test_file",
                                                   O_CREAT | O_RDWR, 0600));
  }

  void TearDown() override { GetFaultState() = FaultState(); }

  std::string ProcPath() const { return ProcFdPath(file_fd_); }

  absl::Status SetXattr(std::string_view name, std::string_view value) {
    return backing::Fsetxattr(
        file_fd_, name,
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t *>(value.data()), value.size()),
        0);
  }

  FileDescriptor tmpdir_fd_;
  FileDescriptor file_fd_;
};

// getxattr(2): a value that grew between the size query and the read is
// ERANGE, and the program asks again; dcfs does not ask again for it. The
// backing alone answers ERANGE to the same two calls, and a client's two
// requests through dcfs's function make exactly those two.
// __wrap_getxattr (above) grows the value for real in that window, so the
// read gets a genuine ERANGE from the kernel -- no timing dependency at all.
TEST_F(BackingFaultTest, AValueThatGrewAfterItsSizingIsErangeOnce) {
  const std::string grown_value(256, 'y');
  if (absl::Status set = SetXattr("user.dcfs_native", "x"); !set.ok()) {
    GTEST_SKIP() << "user xattrs unsupported here: " << set;
  }
  ASSERT_THAT(SetXattr("user.dcfs_erange", "x"), IsOk());
  FaultState &st = GetFaultState();
  st.getxattr_path = ProcPath();
  st.getxattr_name = "user.dcfs_native";
  st.grow_value = grown_value;
  absl::StatusOr<size_t> size =
      backing::Getxattr(ProcPath(), "user.dcfs_native", nullptr, 0);
  ASSERT_THAT(size, IsOkAndHolds(1u));
  char buf[1];
  absl::StatusOr<size_t> read =
      backing::Getxattr(ProcPath(), "user.dcfs_native", buf, *size);
  EXPECT_EQ(StatusToErrno(read.status()), ERANGE) << read.status();

  st = FaultState();
  st.getxattr_path = ProcPath();
  st.getxattr_name = "user.dcfs_erange";
  st.grow_value = grown_value;
  ASSERT_THAT(backing::ReadXattrFdSized(file_fd_, "user.dcfs_erange", 0),
              IsOkAndHolds(Optional(Field(&backing::XattrBytes::length, 1u))));
  auto value = backing::ReadXattrFdSized(file_fd_, "user.dcfs_erange", 1);
  EXPECT_EQ(StatusToErrno(value.status()), ERANGE) << value.status();
  EXPECT_EQ(st.getxattr_calls, 2) << "one sizing and one read";
}

// As AValueThatGrewAfterItsSizingIsErangeOnce, for the list: a new xattr
// appears between the size query and the read.
TEST_F(BackingFaultTest, AListThatGrewAfterItsSizingIsErangeOnce) {
  if (absl::Status set = SetXattr("user.dcfs_list_a", "v"); !set.ok()) {
    GTEST_SKIP() << "user xattrs unsupported here: " << set;
  }
  FaultState &st = GetFaultState();
  st.listxattr_path = ProcPath();
  st.grow_new_name = "user.dcfs_list_b";
  absl::StatusOr<size_t> size = backing::Listxattr(ProcPath(), nullptr, 0);
  ASSERT_THAT(size, IsOk());
  absl::FixedArray<char> buf(*size);
  absl::StatusOr<size_t> read =
      backing::Listxattr(ProcPath(), buf.data(), buf.size());
  EXPECT_EQ(StatusToErrno(read.status()), ERANGE) << read.status();

  st = FaultState();
  st.listxattr_path = ProcPath();
  st.grow_new_name = "user.dcfs_list_c";
  ASSERT_THAT(backing::ListXattrsFdSized(file_fd_, 0), IsOk());
  auto names = backing::ListXattrsFdSized(file_fd_, *size);
  EXPECT_EQ(StatusToErrno(names.status()), ERANGE) << names.status();
  EXPECT_EQ(st.listxattr_calls, 2) << "one sizing and one read";
}

// getgroups(2): EINVAL when the list has grown past the buffer. A thread's
// own list cannot change under it, so this only happens to a fake; it is
// reported, not asked about again.
TEST_F(BackingFaultTest, AGroupListThatGrewAfterItsCountIsEinvalOnce) {
  FaultState &st = GetFaultState();
  st.getgroups_list_grew = true;
  absl::StatusOr<std::vector<gid_t>> groups = backing::GetGroups();
  EXPECT_EQ(StatusToErrno(groups.status()), EINVAL) << groups.status();
  EXPECT_EQ(st.getgroups_calls, 2) << "one count and one read";
}

// A symlink target longer than the old PATH_MAX*4 read cap is read whole,
// sized from the size the filesystem reports. Real filesystems hold such a
// target only where FUSE's folios are large; statx and readlinkat are faked.
TEST_F(BackingFaultTest, ASymlinkTargetLongerThanTheOldCapIsReadWhole) {
  std::string target;
  for (size_t i = 0; i < 20000; ++i) {
    target += static_cast<char>('a' + (i % 26));
  }
  ASSERT_THAT(backing::Symlinkat("x", tmpdir_fd_, "long_link"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      backing::Openat(tmpdir_fd_, "long_link", O_PATH | O_NOFOLLOW));
  FaultState &st = GetFaultState();
  st.fake_link_fd = testonly::DescriptorNumber(link);
  st.fake_target = target;
  st.fake_statx_size = target.size();

  EXPECT_THAT(backing::ReadSymlinkFd(link), IsOkAndHolds(target));
}

// readlinkat(2) filling the buffer sized from the symlink's size plus one
// means the target is not the one that size described: ERANGE, as for an
// xattr that grew between the size query and the read.
TEST_F(BackingFaultTest, ASymlinkTargetThatFillsTheBufferIsReportedChanged) {
  ASSERT_THAT(backing::Symlinkat("abc", tmpdir_fd_, "full_link"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      backing::Openat(tmpdir_fd_, "full_link", O_PATH | O_NOFOLLOW));
  FaultState &st = GetFaultState();
  st.fake_link_fd = testonly::DescriptorNumber(link);
  st.fake_target = "abcdefgh";

  absl::StatusOr<std::string> target = backing::ReadSymlinkFd(link);
  EXPECT_EQ(StatusToErrno(target.status()), ERANGE) << target.status();
}

// A link that reports size 0 is read into a PATH_MAX buffer; a target that
// fills it is reported as not fitting, not as longer than "0 bytes".
TEST_F(BackingFaultTest, ASizeZeroLinkThatFillsTheBufferSaysItDoesNotFit) {
  ASSERT_THAT(backing::Symlinkat("x", tmpdir_fd_, "zero_link"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      backing::Openat(tmpdir_fd_, "zero_link", O_PATH | O_NOFOLLOW));
  FaultState &st = GetFaultState();
  st.fake_link_fd = testonly::DescriptorNumber(link);
  st.fake_target = std::string(PATH_MAX, 'a');
  st.fake_statx_size = 0;

  absl::StatusOr<std::string> target = backing::ReadSymlinkFd(link);
  EXPECT_EQ(StatusToErrno(target.status()), ERANGE) << target.status();
  EXPECT_THAT(target.status(),
              StatusIs(::testing::_,
                       ::testing::AllOf(
                           ::testing::HasSubstr("PATH_MAX"),
                           ::testing::Not(::testing::HasSubstr("0 bytes")))));
}

// A backing call that keeps CAP_FSETID reads the thread's capabilities
// first; where capget(2) fails, the call fails with its errno and makes no
// backing syscall.
TEST_F(BackingFaultTest, AFallocateFailsWhereCapgetFails) {
  GetFaultState().capget_errno = EACCES;
  absl::Status fallocated =
      backing::FallocateFd(Credentials{.uid = 1000, .gid = 1000, .groups = {}},
                           file_fd_, 0, 0, 4096);
  GetFaultState().capget_errno = 0;
  EXPECT_EQ(StatusToErrno(fallocated), EACCES) << fallocated;
  ASSERT_OK_AND_ASSIGN(struct stat st, backing::Fstat(file_fd_));
  EXPECT_EQ(st.st_size, 0);
}

// The startup check reads the same capabilities: where capget(2) fails, it
// fails with capget's errno, not with a verdict on CAP_FSETID.
TEST_F(BackingFaultTest, TheCapFsetidCheckFailsWhereCapgetFails) {
  EXPECT_THAT(backing::RequireCapFsetid("dcfs"), IsOk());
  GetFaultState().capget_errno = EACCES;
  absl::Status checked = backing::RequireCapFsetid("dcfs");
  GetFaultState().capget_errno = 0;
  EXPECT_EQ(StatusToErrno(checked), EACCES) << checked;
}

}  // namespace
}  // namespace dcfs
