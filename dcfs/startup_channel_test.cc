// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/startup_channel.h"

#include <fcntl.h>
#include <sys/socket.h>

#include <utility>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// What a test sends as the daemon's mount where nobody attaches it.
FileDescriptor AnyDescriptor() {
  absl::StatusOr<FileDescriptor> null =
      BackingOpenat(DirFd::kCwd, "/dev/null", O_RDONLY);
  EXPECT_THAT(null, IsOk());
  return *std::move(null);
}

// Both ask the kernel what a send to a closed peer answers, which a proof over
// a stand-in of sendmsg(2) takes as given: the rest of the channel is proved
// (tools/parser_proof/proof_only/harness_startup_channel.cc).

TEST(StartupReporterTest, AWrapperThatIsGoneIsNotFatal) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  StartupReporter reporter(std::move(pair.first));
  ASSERT_THAT(pair.second.Close(), IsOk());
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
