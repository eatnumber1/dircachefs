// SPDX-License-Identifier: MIT
// Unit test of testutil progress: the line the boot scripts print to mark a
// step, in the format `date +%s.%N` gave the shell.

#include "tools/progress.h"

#include <ctime>
#include <string>

#include "gtest/gtest.h"

namespace {

TEST(ProgressLineTest, TagStepAndEpochWithNineDigitNanoseconds) {
  std::timespec now = {.tv_sec = 1761800000, .tv_nsec = 42};
  EXPECT_EQ(dcfs_tools::ProgressLine("boot1", "begin", now),
            "PROGRESS boot1 begin 1761800000.000000042");
}

TEST(ProgressLineTest, StepWithASpace) {
  std::timespec now = {.tv_sec = 5, .tv_nsec = 999999999};
  EXPECT_EQ(dcfs_tools::ProgressLine("boot1", "fd_setup done", now),
            "PROGRESS boot1 fd_setup done 5.999999999");
}

}  // namespace
