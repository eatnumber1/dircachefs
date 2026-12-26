// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a connected AF_UNIX datagram socket does when its peer's socket is
// closed and a new one is bound at the name: what SyslogSink
// (dcfs/syslog_sink.h) rests on to reach a logger that restarted.

#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

sockaddr_un AddressOf(std::string_view path) {
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  path.copy(address.sun_path, sizeof(address.sun_path) - 1);
  return address;
}

absl::Status Bind(const FileDescriptor &fd, std::string_view path) {
  sockaddr_un address = AddressOf(path);
  return syscalls::bind(fd, reinterpret_cast<const sockaddr &>(address),
                        sizeof(address));
}

absl::Status Connect(const FileDescriptor &fd, std::string_view path) {
  sockaddr_un address = AddressOf(path);
  return syscalls::connect(fd, reinterpret_cast<const sockaddr &>(address),
                           sizeof(address));
}

// The errno of a send of one byte that does not wait, or 0.
int SendErrno(const FileDescriptor &fd) {
  return StatusToErrno(
      syscalls::send(fd, "x", 1, MSG_NOSIGNAL | MSG_DONTWAIT).status());
}

// The first send after the peer closed is ECONNREFUSED and drops the
// connection, so the next is ENOTCONN. The same socket connects again, through
// the magic link of an O_PATH descriptor of the new socket's name. On tmpfs,
// openat2 with RESOLVE_CACHED finds that name even after the caches are
// dropped: its dentry is the only copy of it. connect(2) to a new peer whose
// queue is already full does not wait either; the send says EAGAIN.
TEST(UnixSocketFactsTest, ADatagramSocketConnectsAgainToANewPeer) {
  ASSERT_OK_AND_ASSIGN(std::string dir,
                       syscalls::mkdtemp("/dev/unix-socket-XXXXXX"));
  std::string path = absl::StrCat(dir, "/log");
  ASSERT_OK_AND_ASSIGN(FileDescriptor directory,
                       BackingOpenat(DirFd::kCwd, dir, O_PATH));
  ASSERT_OK_AND_ASSIGN(FileDescriptor peer,
                       syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  ASSERT_THAT(Bind(peer, path), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor sender,
                       syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  EXPECT_EQ(SendErrno(sender), ENOTCONN);
  ASSERT_THAT(Connect(sender, path), IsOk());
  EXPECT_EQ(SendErrno(sender), 0);

  peer = FileDescriptor();
  ASSERT_THAT(syscalls::unlink(path), IsOk());
  EXPECT_EQ(SendErrno(sender), ECONNREFUSED);
  EXPECT_EQ(SendErrno(sender), ENOTCONN);

  ASSERT_OK_AND_ASSIGN(peer, syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  ASSERT_THAT(Bind(peer, path), IsOk());
  // Another sender fills the new peer's queue.
  ASSERT_OK_AND_ASSIGN(FileDescriptor other,
                       syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  ASSERT_THAT(Connect(other, path), IsOk());
  while (SendErrno(other) == 0) {
  }
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor drop,
      BackingOpenat(DirFd::kCwd, "/proc/sys/vm/drop_caches", O_WRONLY));
  ASSERT_THAT(BackingWrite(drop, "3", 1), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor name,
                       syscalls::openat2(directory, "log", O_PATH,
                                         RESOLVE_CACHED | RESOLVE_NO_XDEV |
                                             RESOLVE_NO_SYMLINKS));
  ASSERT_THAT(Connect(sender, ProcFdPath(name)), IsOk());
  EXPECT_EQ(SendErrno(sender), EAGAIN);
  std::array<char, 2> byte{};
  ASSERT_THAT(BackingRead(peer, byte.data(), byte.size()), IsOkAndHolds(1));
  EXPECT_EQ(SendErrno(sender), 0);

  ASSERT_THAT(syscalls::unlink(path), IsOk());
  EXPECT_THAT(syscalls::rmdir(dir), IsOk());
}

// A read whose peer has closed is the end of the file, and ECONNRESET only
// where the peer left data unread (net/unix/af_unix.c:unix_release_sock).
TEST(UnixSocketFactsTest, OnlyAPeerThatLeftDataUnreadResets) {
  for (bool unread : {false, true}) {
    ASSERT_OK_AND_ASSIGN(auto ends,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    auto &[reader, peer] = ends;
    if (unread) ASSERT_EQ(SendErrno(reader), 0);
    peer = FileDescriptor();
    char byte = 0;
    absl::StatusOr<size_t> got = BackingRead(reader, &byte, 1);
    if (unread) {
      EXPECT_EQ(StatusToErrno(got.status()), ECONNRESET);
    } else {
      EXPECT_THAT(got, IsOkAndHolds(0));
    }
  }
}

}  // namespace
}  // namespace dcfs
