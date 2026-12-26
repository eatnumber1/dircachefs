// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The noisy run took effect: under DCFS_NOISY=1 this guest's kernel is noisy.
// It fails without the knob, which is the point: a noisy job in which it passes
// is one whose guests were noisy (.github/workflows/ci.yml, job noisy). The
// flusher's own writeback is not waited for, as there is no event to wait on;
// the sysctls that it follows are read back.
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/kernel_mode.h"

namespace dcfs {
namespace {

TEST(NoisyKernelTest, TheKernelIsNoisy) {
  EXPECT_THAT(KernelModeProblems(KernelMode::kNoisy), testing::IsEmpty())
      << "is DCFS_NOISY=1 set for this test (--test_env=DCFS_NOISY=1)?";
}

}  // namespace
}  // namespace dcfs
