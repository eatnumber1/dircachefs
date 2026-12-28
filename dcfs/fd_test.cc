// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/fd.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <type_traits>
#include <utility>

#include "absl/base/log_severity.h"
#include "absl/log/check.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd_raw.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::HasSubstr;

// There is nothing to retry; the descriptor is gone either way.
TEST(FileDescriptorTest, DestructorLogsACloseThatFails) {
  absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kError, testing::_,
                       AllOf(HasSubstr("close(1000000)"),
                             HasSubstr("Bad file descriptor"))));
  log.StartCapturingLogs();
  // Past any limit on descriptors that the guest has.
  constexpr int kNeverOpen = 1'000'000;
  FileDescriptor not_open = FdAccess::Wrap(kNeverOpen);
}

TEST(FileDescriptorTest, DefaultConstructedInvalid) {
  FileDescriptor fd;
  EXPECT_FALSE(fd.valid());
}

// An O_PATH descriptor on TEST_TMPDIR, as a plain int the test owns (the
// tests below hand it to a FileDescriptor and take it back).
int OpenTmpdir() {
  const char *tmpdir = std::getenv("TEST_TMPDIR");
  CHECK(tmpdir != nullptr);
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, tmpdir, O_PATH | O_DIRECTORY);
  CHECK_OK(fd);
  return FdAccess::Release(std::move(*fd));
}

// A number a library owns must not become a FileDescriptor by a plain
// conversion: it would close it a second time (BorrowedFd is for that).
TEST(FileDescriptorTest, ANumberDoesNotConvertToOne) {
  static_assert(!std::is_constructible_v<FileDescriptor, int>);
  static_assert(!std::is_convertible_v<int, FileDescriptor>);
}

TEST(DirFdTest, TheCurrentDirectoryIsAConstant) {
  static_assert(DirFd::kCwd.descriptor() == nullptr);
  EXPECT_EQ(FdAccess::Get(DirFd::kCwd), AT_FDCWD);
}

TEST(FileDescriptorTest, ConstructedWithFdIsValid) {
  FileDescriptor fd = FdAccess::Wrap(STDOUT_FILENO);
  EXPECT_TRUE(fd.valid());
  EXPECT_EQ(FdAccess::Get(fd), STDOUT_FILENO);
  FdAccess::Release(std::move(fd));  // Prevent close in destructor
}

TEST(FileDescriptorTest, MoveConstructorTransfersOwnership) {
  const int tmp_fd = OpenTmpdir();
  ASSERT_GE(tmp_fd, 0);

  FileDescriptor fd1 = FdAccess::Wrap(tmp_fd);
  EXPECT_TRUE(fd1.valid());
  EXPECT_EQ(FdAccess::Get(fd1), tmp_fd);

  FileDescriptor fd2(std::move(fd1));
  EXPECT_FALSE(fd1.valid());
  EXPECT_TRUE(fd2.valid());
  EXPECT_EQ(FdAccess::Get(fd2), tmp_fd);

  FdAccess::Release(std::move(fd2));  // Prevent close in destructor
  EXPECT_THAT(syscalls::close(FdAccess::Wrap(tmp_fd)), IsOk());
}

TEST(FileDescriptorTest, MoveAssignmentTransfersOwnership) {
  const int tmp_fd = OpenTmpdir();
  ASSERT_GE(tmp_fd, 0);

  FileDescriptor fd1 = FdAccess::Wrap(tmp_fd);
  EXPECT_TRUE(fd1.valid());
  FileDescriptor fd2;
  EXPECT_FALSE(fd2.valid());

  fd2 = std::move(fd1);
  EXPECT_FALSE(fd1.valid());
  EXPECT_TRUE(fd2.valid());
  EXPECT_EQ(FdAccess::Get(fd2), tmp_fd);

  FdAccess::Release(std::move(fd2));  // Prevent close in destructor
  EXPECT_THAT(syscalls::close(FdAccess::Wrap(tmp_fd)), IsOk());
}

TEST(FileDescriptorTest, ReleaseStopsDestructorFromClosing) {
  const int tmp_fd = OpenTmpdir();
  ASSERT_GE(tmp_fd, 0);

  FileDescriptor fd = FdAccess::Wrap(tmp_fd);
  int released_fd = FdAccess::Release(std::move(fd));
  EXPECT_EQ(released_fd, tmp_fd);

  // Verify the fd is still valid (destructor didn't close it)
  EXPECT_THAT(syscalls::fcntl<F_GETFD>(BorrowedFd(tmp_fd).get()), IsOk());

  // Manual cleanup
  EXPECT_THAT(syscalls::close(FdAccess::Wrap(tmp_fd)), IsOk());
}

// A socket pair's other end polls POLLHUP once this end is closed, and not
// before. A zero timeout asks without waiting.
void ExpectPeerHangup(const FileDescriptor &peer, bool expected) {
  auto revents = syscalls::poll(peer, POLLIN, 0);
  ASSERT_THAT(revents, IsOk());
  EXPECT_EQ((*revents & POLLHUP) != 0, expected);
}

// The source is named, not a temporary: assigning from it must leave it
// holding nothing, and close the descriptor the target held at once.
TEST(FileDescriptorTest, MoveAssignmentFromAnLvalueClosesTheOldAndEmptiesIt) {
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> old_pair =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_THAT(old_pair, IsOk());
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> new_pair =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_THAT(new_pair, IsOk());
  FileDescriptor target = std::move(old_pair->first);
  FileDescriptor source = std::move(new_pair->first);
  const FileDescriptor &source_after = source;
  target = std::move(source);
  EXPECT_FALSE(source_after.valid());
  EXPECT_TRUE(target.valid());
  ExpectPeerHangup(old_pair->second, true);
  ExpectPeerHangup(new_pair->second, false);
}

// Moving a descriptor onto itself leaves it open and valid.
TEST(FileDescriptorTest, SelfMoveAssignmentKeepsTheDescriptor) {
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> pair =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_THAT(pair, IsOk());
  FileDescriptor fd = std::move(pair->first);
  FileDescriptor &same = fd;
  fd = std::move(same);
  EXPECT_TRUE(fd.valid());
  ExpectPeerHangup(pair->second, false);
}

TEST(FileDescriptorTest, CloseIsIdempotent) {
  const int tmp_fd = OpenTmpdir();
  ASSERT_GE(tmp_fd, 0);

  FileDescriptor fd = FdAccess::Wrap(tmp_fd);
  // First Close() should succeed
  EXPECT_THAT(fd.Close(), IsOk());
  EXPECT_FALSE(fd.valid());
  // Second Close() should also succeed (idempotent)
  EXPECT_THAT(fd.Close(), IsOk());
  EXPECT_FALSE(fd.valid());
}

TEST(FileDescriptorTest, DestructorClosesValidFd) {
  const int tmp_fd = OpenTmpdir();
  ASSERT_GE(tmp_fd, 0);

  {
    FileDescriptor fd = FdAccess::Wrap(tmp_fd);
    EXPECT_TRUE(fd.valid());
  }
  // After destructor, the fd should be closed
  auto flags = syscalls::fcntl<F_GETFD>(BorrowedFd(tmp_fd).get());
  ASSERT_FALSE(flags.ok());
  EXPECT_EQ(StatusToErrno(flags.status()), EBADF);
}

TEST(FileDescriptorTest, DefaultDestructorDoesNotClosePreviouslyReleasedFd) {
  const int tmp_fd = OpenTmpdir();
  ASSERT_GE(tmp_fd, 0);

  int released_fd = -1;
  {
    FileDescriptor fd = FdAccess::Wrap(tmp_fd);
    released_fd = FdAccess::Release(std::move(fd));
  }
  // Destructor ran but didn't close because fd was released

  // Verify the fd is still valid
  EXPECT_THAT(syscalls::fcntl<F_GETFD>(BorrowedFd(released_fd).get()), IsOk());

  // Manual cleanup
  EXPECT_THAT(syscalls::close(FdAccess::Wrap(released_fd)), IsOk());
}

}  // namespace
}  // namespace dcfs
