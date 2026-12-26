// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The two calls on the FUSE device, against a socket that keeps the bounds of
// messages as the device does: a writev(2) is one message, and a read(2) takes
// one.
#include "fusewire/fuse_device.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

TEST(FuseDeviceTest, AMessageIsWrittenAndReadWhole) {
  ASSERT_OK_AND_ASSIGN(auto ends,
                       syscalls::socketpair(AF_UNIX, SOCK_SEQPACKET, 0));
  auto &[kernel, device] = ends;
  std::string header = "header";
  std::string body = "body";
  std::array<struct iovec, 2> parts = {
      iovec{.iov_base = header.data(), .iov_len = header.size()},
      iovec{.iov_base = body.data(), .iov_len = body.size()}};
  ASSERT_THAT(WriteFuseDevice(device, parts), IsOk());
  ASSERT_THAT(WriteFuseDevice(kernel, parts), IsOk());
  ASSERT_THAT(WriteFuseDevice(kernel, parts), IsOk());
  constexpr std::string_view kWhole = "headerbody";
  for (const FileDescriptor *end : {&kernel, &device, &device}) {
    std::array<char, 2 * kWhole.size()> buffer = {};
    ASSERT_THAT(ReadFuseDevice(*end, buffer), IsOkAndHolds(kWhole.size()));
    EXPECT_EQ(std::string_view(buffer.data(), kWhole.size()), kWhole);
  }
}

TEST(FuseDeviceTest, AFailureKeepsItsErrno) {
  FileDescriptor none;
  std::array<char, 1> buffer = {};
  EXPECT_THAT(GetErrnoFromStatus(ReadFuseDevice(none, buffer).status()),
              IsOkAndHolds(EBADF));
  EXPECT_THAT(GetErrnoFromStatus(WriteFuseDevice(none, {})),
              IsOkAndHolds(EBADF));
}

}  // namespace
}  // namespace dcfs
