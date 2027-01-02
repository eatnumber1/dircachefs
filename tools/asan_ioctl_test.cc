// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// ASan checks the buffer of an ioctl(2) only with handle_ioctl=1, which is off
// by default. A host test takes the option from .bazelrc: this shows that it
// reaches the run. Only built under --config=asan.
#include <asm-generic/ioctls.h>
#include <fcntl.h>

#include <memory>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::bedrock::BackingIoctl;
using ::bedrock::BackingOpenat;
using ::bedrock::DirFd;
using ::bedrock::FileDescriptor;

// FIONREAD of a regular file writes an int in every kernel and file system.
// No proof: none tried, as the claim is of what ASan's runtime and the kernel
// do while the program runs; no prover here models either.
TEST(AsanIoctlTest, ReportsABufferTooSmallForWhatTheKernelWrites) {
  absl::StatusOr<FileDescriptor> file =
      BackingOpenat(DirFd::kCwd, "/proc/self/exe", O_RDONLY);
  ASSERT_THAT(file, IsOk());
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(
      {
        auto buffer = std::make_unique<char[]>(sizeof(int) - 1);
        EXPECT_THAT(BackingIoctl(*file, FIONREAD, buffer.get()), IsOk());
      },
      "heap-buffer-overflow");
}

}  // namespace
}  // namespace dcfs
