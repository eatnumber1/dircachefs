// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/kernel_release.h"

#include <linux/magic.h>

#include <cstdint>
#include <string_view>

#include "gtest/gtest.h"

namespace dcfs {
namespace {

// The sync point may skip its fsync only for a filesystem known to fail
// syncfs once stopped: ext4 from 6.13, xfs from 5.17. A stopped f2fs answers
// syncfs with 0 (f2fs_sync_fs, fs/f2fs/super.c:2139-2140, Linux v7.3-rc7) and
// fails fsync, so on any kernel it keeps the fsync; so does every filesystem
// not known.
TEST(SyncfsFailsOnStoppedSourceTest, OnlyExt4AndXfsWithTheChange) {
  EXPECT_TRUE(SyncfsFailsOnStoppedSource("6.18.58-0-virt", EXT4_SUPER_MAGIC));
  EXPECT_TRUE(SyncfsFailsOnStoppedSource("6.13.0", EXT4_SUPER_MAGIC));
  EXPECT_FALSE(SyncfsFailsOnStoppedSource("6.12.114-0-virt", EXT4_SUPER_MAGIC));
  EXPECT_TRUE(SyncfsFailsOnStoppedSource("6.18.58-0-virt", XFS_SUPER_MAGIC));
  EXPECT_TRUE(SyncfsFailsOnStoppedSource("6.12.114-0-virt", XFS_SUPER_MAGIC));
  EXPECT_FALSE(SyncfsFailsOnStoppedSource("5.16.20", XFS_SUPER_MAGIC));
  EXPECT_FALSE(SyncfsFailsOnStoppedSource("not a release", XFS_SUPER_MAGIC));
  for (int64_t f_type : {int64_t{F2FS_SUPER_MAGIC}, int64_t{BTRFS_SUPER_MAGIC},
                         int64_t{TMPFS_MAGIC}, int64_t{0}}) {
    EXPECT_FALSE(SyncfsFailsOnStoppedSource("6.18.58-0-virt", f_type))
        << f_type;
    EXPECT_FALSE(SyncfsFailsOnStoppedSource("7.0.0", f_type)) << f_type;
  }
}

}  // namespace
}  // namespace dcfs
