// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/kernel_release.h"

#include <linux/magic.h>

#include <cstdint>
#include <string_view>

#include "gtest/gtest.h"

namespace dcfs {
namespace {

// The release is uname(2)'s: Alpine's 6.12 predates the change, and every
// release from 6.13.0-rc1 on has it.
TEST(SyncfsReportsStoppedExt4Test, FromLinux6Point13On) {
  EXPECT_FALSE(SyncfsReportsStoppedExt4("6.12.114-0-virt"));
  EXPECT_FALSE(SyncfsReportsStoppedExt4("6.12.0"));
  EXPECT_FALSE(SyncfsReportsStoppedExt4("6.1.0"));
  EXPECT_FALSE(SyncfsReportsStoppedExt4("5.15.0-91-generic"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("6.13.0-rc1"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("6.13.0"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("6.18.58-0-virt"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("6.100.0"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("7.0.0"));
  EXPECT_TRUE(SyncfsReportsStoppedExt4("7.3.0-rc7"));
}

// What does not start with a major and a minor number is not known to have
// the change, so a sync point keeps its fsync.
TEST(SyncfsReportsStoppedExt4Test, NotAReleaseIsNotKnownToHaveIt) {
  for (std::string_view release :
       {"", "7", "7.", ".13", "x.13", "6.x", "7-rc1", "seven.0", "7-0", "6-13",
        "+7.0", " 7.0", "7.+0", "7. 0", "-7.0",
        // Only digits, but more than an int holds.
        "99999999999.1", "6.99999999999"}) {
    EXPECT_FALSE(SyncfsReportsStoppedExt4(release)) << release;
  }
}

// A stopped xfs fails syncfs from Linux 5.17 (2d86293c7075 and
// 5679897eb104, both in v5.17-rc3), well below the floor's 6.12.
TEST(SyncfsReportsStoppedXfsTest, FromLinux5Point17On) {
  EXPECT_FALSE(SyncfsReportsStoppedXfs("5.16.20"));
  EXPECT_FALSE(SyncfsReportsStoppedXfs("4.19.0"));
  EXPECT_TRUE(SyncfsReportsStoppedXfs("5.17.0-rc3"));
  EXPECT_TRUE(SyncfsReportsStoppedXfs("5.17.0"));
  EXPECT_TRUE(SyncfsReportsStoppedXfs("6.12.114-0-virt"));
  EXPECT_TRUE(SyncfsReportsStoppedXfs("6.18.58-0-virt"));
  EXPECT_TRUE(SyncfsReportsStoppedXfs("7.3.0-rc7"));
  for (std::string_view release : {"", "7", ".13", "x.13", "6.x", "+7.0"}) {
    EXPECT_FALSE(SyncfsReportsStoppedXfs(release)) << release;
  }
}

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
