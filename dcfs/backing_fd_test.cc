// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/backing_fd.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>

#include "absl/status/status_matchers.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/backing_adopt.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// A backing descriptor never comes from, or becomes, a number or a thin
// descriptor: the only way is BackingAccess.
TEST(BackingFdTest, IsMadeFromNothingButBackingAccess) {
  static_assert(!std::is_constructible_v<BackingFd, int>);
  static_assert(!std::is_constructible_v<BackingFd, FileDescriptor>);
  static_assert(!std::is_constructible_v<BackingFd, FileDescriptor &&>);
  static_assert(!std::is_constructible_v<BackingFd, DirFd>);
  static_assert(!std::is_constructible_v<BackingFd, const BorrowedFd &>);
  static_assert(!std::is_copy_constructible_v<BackingFd>);
  static_assert(!std::is_copy_assignable_v<BackingFd>);
  static_assert(std::is_nothrow_move_constructible_v<BackingFd>);
  static_assert(std::is_nothrow_move_assignable_v<BackingFd>);
}

TEST(BackingFdTest, DoesNotConvertToAThinDescriptor) {
  static_assert(!std::is_convertible_v<BackingFd, int>);
  static_assert(!std::is_convertible_v<const BackingFd &, int>);
  static_assert(!std::is_convertible_v<BackingFd, const FileDescriptor &>);
  static_assert(
      !std::is_convertible_v<const BackingFd &, const FileDescriptor &>);
  static_assert(!std::is_convertible_v<BackingFd, DirFd>);
  static_assert(!std::is_convertible_v<const BackingFd &, DirFd>);
  static_assert(!std::is_convertible_v<BackingFd, const BorrowedFd &>);
  static_assert(!std::is_convertible_v<const BackingFd &, const BorrowedFd &>);
  // Nor by an explicit conversion.
  static_assert(!std::is_constructible_v<int, const BackingFd &>);
  static_assert(!std::is_constructible_v<FileDescriptor, const BackingFd &>);
  static_assert(!std::is_constructible_v<DirFd, const BackingFd &>);
  static_assert(!std::is_constructible_v<DirFd, const BackingDirFd &>);
  static_assert(!std::is_constructible_v<BorrowedFd, const BackingFd &>);
  static_assert(!std::is_constructible_v<int, const BackingDirFd &>);
  static_assert(!std::is_constructible_v<FileDescriptor, const BackingDirFd &>);
  static_assert(!std::is_constructible_v<BorrowedFd, const BackingDirFd &>);
  // Nor to a reference: neither FileDescriptor nor BorrowedFd is copyable, so
  // only an explicit conversion operator could make these true.
  static_assert(
      !std::is_constructible_v<const FileDescriptor &, const BackingFd &>);
  static_assert(
      !std::is_constructible_v<const BorrowedFd &, const BackingFd &>);
  static_assert(
      !std::is_constructible_v<const FileDescriptor &, const BackingDirFd &>);
  static_assert(
      !std::is_constructible_v<const BorrowedFd &, const BackingDirFd &>);
  // The rvalue forms.
  static_assert(!std::is_constructible_v<int, BackingFd>);
  static_assert(!std::is_constructible_v<FileDescriptor, BackingFd>);
  static_assert(!std::is_constructible_v<DirFd, BackingFd>);
  static_assert(!std::is_constructible_v<BorrowedFd, BackingFd>);
  static_assert(!std::is_constructible_v<int, BackingDirFd>);
  static_assert(!std::is_constructible_v<FileDescriptor, BackingDirFd>);
  static_assert(!std::is_constructible_v<DirFd, BackingDirFd>);
  static_assert(!std::is_constructible_v<BorrowedFd, BackingDirFd>);
}

TEST(BackingDirFdTest, IsMadeFromABackingFdAndNothingElse) {
  static_assert(std::is_constructible_v<BackingDirFd, const BackingFd &>);
  static_assert(!std::is_convertible_v<const BackingFd &, BackingDirFd>);
  static_assert(!std::is_constructible_v<BackingDirFd, int>);
  static_assert(!std::is_constructible_v<BackingDirFd, const FileDescriptor &>);
  static_assert(!std::is_constructible_v<BackingDirFd, DirFd>);
  static_assert(!std::is_constructible_v<BackingDirFd, const BorrowedFd &>);
  static_assert(!std::is_convertible_v<BackingDirFd, DirFd>);
  static_assert(!std::is_convertible_v<DirFd, BackingDirFd>);
  static_assert(!std::is_default_constructible_v<BackingDirFd>);
}

// The thin calls of bedrock/syscalls.h do not accept a backing descriptor, so a
// raw call on one does not compile. Each check asks whether the thin
// function can be called with the argument; the one on a FileDescriptor (or
// DirFd) shows that the check would be true if the call were viable. The
// functions are named by their address, not called: a call of a thin
// function that has a Backing* twin is what thin_syscall_twin.query reports.
template <typename Fd>
concept ThinRead =
    std::is_invocable_v<decltype(&syscalls::read), const Fd &, void *, size_t>;
template <typename Fd>
concept ThinFcntlGetFl =
    requires(const Fd &fd) { syscalls::fcntl<F_GETFL>(fd); };
template <typename Fd>
concept ThinIoctl = std::is_invocable_v<decltype(&syscalls::ioctl<>),
                                        const Fd &, std::uint64_t>;
template <typename Dir>
concept ThinOpenat = std::is_invocable_v<decltype(&syscalls::openat), Dir,
                                         std::string_view, int, mode_t>;

TEST(BackingFdTest, TheThinCallsRefuseIt) {
  static_assert(ThinRead<FileDescriptor>);
  static_assert(!ThinRead<BackingFd>);
  static_assert(ThinFcntlGetFl<FileDescriptor>);
  static_assert(!ThinFcntlGetFl<BackingFd>);
  static_assert(ThinIoctl<FileDescriptor>);
  static_assert(!ThinIoctl<BackingFd>);
  static_assert(ThinOpenat<DirFd>);
  static_assert(!ThinOpenat<BackingDirFd>);
}

// One end of a socket pair is the backing descriptor; the other end tells
// whether it is still open: it polls POLLHUP once the backing end is closed,
// and not before. A zero timeout asks without waiting, and a poll that fails
// fails the test.
void ExpectPeerHangup(const FileDescriptor &peer, bool expected) {
  auto revents = syscalls::poll(peer, POLLIN, 0);
  ASSERT_THAT(revents, ::absl_testing::IsOk());
  EXPECT_EQ((*revents & POLLHUP) != 0, expected);
}

// The moves happen in a call, so that the moved-from descriptor can be asked
// about.
BackingFd Take(BackingFd &from) { return std::move(from); }

// The same, for an assignment: the source is an lvalue of the caller's.
void AssignFrom(BackingFd &target, BackingFd &source) {
  target = std::move(source);
}

TEST(BackingFdTest, DefaultIsInvalid) {
  BackingFd fd;
  EXPECT_FALSE(fd.valid());
}

TEST(BackingFdTest, CloseClosesIt) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  BackingFd fd = AdoptBacking(std::move(pair.first));
  ASSERT_TRUE(fd.valid());
  ExpectPeerHangup(pair.second, false);
  EXPECT_THAT(fd.Close(), ::absl_testing::IsOk());
  EXPECT_FALSE(fd.valid());
  ExpectPeerHangup(pair.second, true);
}

TEST(BackingFdTest, DestructorClosesIt) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  {
    BackingFd fd = AdoptBacking(std::move(pair.first));
    ASSERT_TRUE(fd.valid());
  }
  ExpectPeerHangup(pair.second, true);
}

TEST(BackingFdTest, MoveConstructionTransfersOwnership) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  BackingFd first = AdoptBacking(std::move(pair.first));
  {
    BackingFd second = Take(first);
    EXPECT_FALSE(first.valid());
    EXPECT_TRUE(second.valid());
  }
  ExpectPeerHangup(pair.second, true);
}

TEST(BackingFdTest, MoveAssignmentClosesTheOldAndTakesTheNew) {
  ASSERT_OK_AND_ASSIGN(auto old_pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(auto new_pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  BackingFd target = AdoptBacking(std::move(old_pair.first));
  BackingFd source = AdoptBacking(std::move(new_pair.first));
  target = Take(source);
  EXPECT_FALSE(source.valid());
  EXPECT_TRUE(target.valid());
  ExpectPeerHangup(old_pair.second, true);
  EXPECT_THAT(target.Close(), ::absl_testing::IsOk());
  ExpectPeerHangup(new_pair.second, true);
}

// The source is named, not a temporary: assigning from it must leave it
// holding nothing, not the old descriptor of the target.
TEST(BackingFdTest, MoveAssignmentFromAnLvalueLeavesNothingBehind) {
  ASSERT_OK_AND_ASSIGN(auto old_pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(auto new_pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  BackingFd target = AdoptBacking(std::move(old_pair.first));
  BackingFd source = AdoptBacking(std::move(new_pair.first));
  AssignFrom(target, source);
  EXPECT_FALSE(source.valid());
  EXPECT_TRUE(target.valid());
  ExpectPeerHangup(old_pair.second, true);
  ExpectPeerHangup(new_pair.second, false);
}

TEST(BackingDirFdTest, CwdBorrowsNothingAndAFdIsBorrowed) {
  static_assert(BackingDirFd::kCwd.descriptor() == nullptr);
  EXPECT_EQ(BackingDirFd::kCwd.descriptor(), nullptr);
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  BackingFd fd = AdoptBacking(std::move(pair.first));
  BackingDirFd dir(fd);
  EXPECT_EQ(dir.descriptor(), &fd);
  EXPECT_TRUE(fd.valid());
}

}  // namespace
}  // namespace dcfs
