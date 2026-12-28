// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A kernel bug with no dcfs in it: EXT4_IOC_SET_TUNE_SB_PARAM (Linux 6.18+)
// switches casefold on under a mounted ext4 without loading its encoding, and
// the next readdir of a chattr +F directory dereferences NULL. The reproducer
// of tools/kernel_bugs/ext4_casefold_tune, whose README.md has the details.
#include <string>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/kernel_bug.h"

namespace dcfs {
namespace {

TEST(CasefoldTuneOopsTest, ListsADirectoryMadeCaseInsensitiveOnline) {
  ASSERT_OK_AND_ASSIGN(std::string report,
                       ReproduceKernelBug("casefold_helper"));
  // An oops that finds the console's level at 0 leaves it there, and else
  // raises it and prints, which can stop the serial port (kernel_bug.cc). No
  // proof: this is what the kernel does, and crux has no kernel.
  ASSERT_OK_AND_ASSIGN(std::string levels,
                       ReadFileToString("/proc/sys/kernel/printk"));
  EXPECT_THAT(levels, testing::StartsWith("0\t"));
  if (!report.empty()) GTEST_SKIP() << "a kernel bug: " << report;
}

}  // namespace
}  // namespace dcfs
