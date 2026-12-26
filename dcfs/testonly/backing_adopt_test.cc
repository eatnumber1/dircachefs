// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/backing_adopt.h"

#include <fcntl.h>
#include <sys/socket.h>

#include <utility>

#include "absl/status/status_matchers.h"
#include "bedrock/backing_fd.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// BackingAccess is how a descriptor goes in and comes out: Get shows the one
// inside without giving it up, Release gives it up.
TEST(BackingAdoptTest, GetShowsTheDescriptorAndReleaseGivesItBack) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  BackingFd adopted = AdoptBacking(std::move(pair.first));
  ASSERT_TRUE(adopted.valid());
  EXPECT_TRUE(BackingAccess::Get(adopted).valid());
  EXPECT_THAT(syscalls::fcntl<F_GETFD>(BackingAccess::Get(adopted)), IsOk());

  FileDescriptor released = BackingAccess::Release(std::move(adopted));
  EXPECT_TRUE(released.valid());
  EXPECT_THAT(syscalls::fcntl<F_GETFD>(released), IsOk());
  EXPECT_THAT(released.Close(), IsOk());
}

}  // namespace
}  // namespace dcfs
