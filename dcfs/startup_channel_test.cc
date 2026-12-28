// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/startup_channel.h"

#include <fcntl.h>
#include <sys/socket.h>

#include <array>
#include <cstddef>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/exit_status.h"
#include "dcfs/mount_dcfs.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

// The wrapper's end of a channel: everything the reporter sent.
std::string ReadAll(const FileDescriptor &fd) {
  // What one read takes; a longer report takes more reads.
  constexpr size_t kReadSize = 256;
  std::string bytes;
  char buf[kReadSize];
  while (true) {
    absl::StatusOr<size_t> n = BackingRead(fd, buf, sizeof(buf));
    if (!n.ok() || *n == 0) return bytes;
    bytes.append(buf, *n);
  }
}

// What a test sends as the daemon's mount where nobody attaches it.
FileDescriptor AnyDescriptor() {
  absl::StatusOr<FileDescriptor> null =
      BackingOpenat(DirFd::kCwd, "/dev/null", O_RDONLY);
  EXPECT_THAT(null, IsOk());
  return *std::move(null);
}

// The mount comes with the word that dcfs serves, and the daemon keeps no
// descriptor of it, which would make its umount fail with EBUSY: one end
// of a socket pair stands for it, whose peer sees the end once the last is
// closed.
TEST(StartupReporterTest, ReadyHandsTheMountOver) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(auto mount,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  StartupReporter reporter(std::move(pair.first));
  EXPECT_THAT(reporter.Ready(std::move(mount.first)), IsOk());
  {
    constexpr size_t kMoreThanSent = 8;
    std::array<std::byte, kMoreThanSent> bytes = {};
    ASSERT_OK_AND_ASSIGN(syscalls::ReceivedMessage message,
                         syscalls::recvmsg(pair.second, bytes, 1));
    EXPECT_EQ(message.size, 1);
    ASSERT_EQ(message.fds.size(), 1);
    char byte = 'm';
    EXPECT_THAT(BackingWrite(message.fds[0], &byte, 1), IsOk());
    EXPECT_THAT(BackingRead(mount.second, &byte, 1),
                absl_testing::IsOkAndHolds(1));
  }
  EXPECT_EQ(ReadAll(mount.second), "");
}

TEST(StartupReporterTest, ReadyIsReportedOnceAndClosesTheChannel) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  StartupReporter reporter(std::move(pair.first));
  EXPECT_TRUE(reporter.pending());
  EXPECT_THAT(reporter.Ready(AnyDescriptor()), IsOk());
  EXPECT_FALSE(reporter.pending());
  reporter.Fail(absl::InternalError("too late"));  // no-op
  StartupReport report = DecodeStartupReport(ReadAll(pair.second));
  EXPECT_TRUE(report.ready);
}

TEST(StartupReporterTest, FailureCarriesTheMessageAndExitStatus) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  StartupReporter reporter(std::move(pair.first));
  reporter.Fail(NativeMountError(kMountExitFailure, "mount: wrong fs type"));
  EXPECT_FALSE(reporter.pending());
  EXPECT_THAT(reporter.Ready(AnyDescriptor()), IsOk());  // no-op
  StartupReport report = DecodeStartupReport(ReadAll(pair.second));
  EXPECT_FALSE(report.ready);
  EXPECT_EQ(report.exit_status, kMountExitFailure);
  EXPECT_THAT(report.message, HasSubstr("wrong fs type"));
}

// A warning goes to the wrapper while the report is pending, ahead of it,
// and leaves the report pending; once reported, a warning is not sent.
TEST(StartupReporterTest, AWarningGoesAheadOfTheReport) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  StartupReporter reporter(std::move(pair.first));
  reporter.Warn("the daemon's log is lost");
  EXPECT_TRUE(reporter.pending());
  EXPECT_THAT(reporter.Ready(AnyDescriptor()), IsOk());
  reporter.Warn("too late");  // no-op
  StartupReport report = DecodeStartupReport(ReadAll(pair.second));
  EXPECT_TRUE(report.ready);
  EXPECT_THAT(report.warnings,
              testing::ElementsAre("the daemon's log is lost"));
}

TEST(StartupReporterTest, AnInertReporterReportsNothing) {
  StartupReporter reporter;
  EXPECT_FALSE(reporter.pending());
  EXPECT_THAT(reporter.Ready(AnyDescriptor()), IsOk());
  reporter.Fail(absl::InternalError("nobody to tell"));
}

TEST(StartupReporterTest, AWrapperThatIsGoneIsNotFatal) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  StartupReporter reporter(std::move(pair.first));
  ASSERT_THAT(pair.second.Close(), absl_testing::IsOk());
  EXPECT_THAT(reporter.Ready(AnyDescriptor()), IsOk());  // EPIPE, not SIGPIPE
  EXPECT_FALSE(reporter.pending());
}

// A wrapper that closed with the warning unread is gone as well: the send
// gets EPIPE, as for any closed peer (the shutdown is looked at first).
TEST(StartupReporterTest, AWrapperThatClosedWithTheWarningUnreadIsGone) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  StartupReporter reporter(std::move(pair.first));
  reporter.Warn("the daemon's log is lost");
  ASSERT_THAT(pair.second.Close(), IsOk());
  EXPECT_THAT(reporter.Ready(AnyDescriptor()), IsOk());
  EXPECT_FALSE(reporter.pending());
}

}  // namespace
}  // namespace dcfs
