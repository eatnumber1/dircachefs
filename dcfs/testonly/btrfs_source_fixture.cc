// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/btrfs_source_fixture.h"

#include "absl/status/status_matchers.h"
#include "bedrock/backing_syscalls.h"
#include "dcfs/mount_fds.h"
#include "dcfs/testonly/backing_fixture.h"
#include "gmock/gmock.h"

namespace dcfs {

// Out of line, so that the vtable is emitted here alone (-Wweak-vtables).
//
// The clone holds the superblock: closed first. Unmounting the original
// mount needs only that no reference to it is left
// (kernel_facts_clone_test's C5). RemoveAll removes a subvolume as an
// rmdir does (fs/btrfs/inode.c:btrfs_rmdir).
void BtrfsSourceTest::TearDown() {
  BackingTest::TearDown();
  mounts_ = MountFds();
  if (mounted_) {
    EXPECT_THAT(BackingUmount2(mount_point_, 0), ::absl_testing::IsOk());
  }
}

}  // namespace dcfs
