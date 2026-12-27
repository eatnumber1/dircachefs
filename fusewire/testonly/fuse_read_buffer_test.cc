// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/testonly/fuse_read_buffer.h"

#include <sys/socket.h>
#include <sys/types.h>

#include <span>

#include "absl/status/status_matchers.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;

// What a child of a fork reads into the buffer is in the parent's: the fork
// made no copy of it.
TEST(FuseReadBufferTest, AForkDoesNotCopyIt) {
  ASSERT_OK_AND_ASSIGN(FuseReadBuffer buffer, FuseReadBuffer::OfSize(1));
  ASSERT_OK_AND_ASSIGN(auto ends,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[device, kernel] = ends;
  ASSERT_THAT(BackingWrite(kernel, "ab", 2), IsOkAndHolds(2));
  ASSERT_OK_AND_ASSIGN(std::span<const char> read, buffer.Read(device));
  EXPECT_THAT(read, ElementsAre('a'));
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) syscalls::_exit(buffer.Read(device).ok() ? 0 : 1);
  int ended = -1;
  ASSERT_THAT(syscalls::waitpid(child, &ended, 0), IsOkAndHolds(child));
  ASSERT_EQ(ended, 0) << DescribeWaitStatus(ended);
  EXPECT_THAT(read, ElementsAre('b'));
}

}  // namespace
}  // namespace dcfs
