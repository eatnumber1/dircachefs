// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A kernel bug with no dcfs in it: btrfs_destroy_inode warns when
// open_by_handle_at(2) fails to read a directory whose inode item was only
// updated in memory. The reproducer of
// tools/kernel_bugs/btrfs_failed_inode_read, whose README.md has the details.
#include <string>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/kernel_bug.h"

namespace dcfs {
namespace {

TEST(BtrfsFailedInodeReadTest, AFailedReadOfADirectoryIsNoWarning) {
  ASSERT_OK_AND_ASSIGN(std::string report, ReproduceKernelBug("handle_helper"));
  if (!report.empty()) GTEST_SKIP() << "a kernel bug: " << report;
}

}  // namespace
}  // namespace dcfs
