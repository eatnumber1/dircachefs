// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/backing_filesystem.h"

#include <linux/magic.h>

#include <cstdint>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;

constexpr std::string_view kNewKernel = "6.18.58-0-virt";
constexpr std::string_view kReleases[] = {kNewKernel, "7.0.0", "5.0.0", ""};

// Every question BackingFilesystem asks has a generic answer, and a file
// system dcfs has never heard of gets it, on any kernel. The structured
// binding names every member: a question added without a line here does not
// compile.
TEST(BackingFilesystemTest, AFileSystemNotNamedGetsTheGenericAnswers) {
  for (int64_t f_type : {int64_t{0}, int64_t{-1}, int64_t{0x12345678},
                         int64_t{F2FS_SUPER_MAGIC}, int64_t{TMPFS_MAGIC},
                         int64_t{NFS_SUPER_MAGIC}, int64_t{PROC_SUPER_MAGIC}}) {
    for (std::string_view release : kReleases) {
      auto [identity, syncfs_fails_when_stopped] =
          BackingFilesystemFor(f_type, release);
      EXPECT_EQ(identity, DeviceIdentity::kFsUuid) << f_type;
      EXPECT_FALSE(syncfs_fails_when_stopped) << f_type << " " << release;
    }
  }
}

TEST(BackingFilesystemTest, TheDefaultsAreTheGenericAnswers) {
  BackingFilesystem generic;
  EXPECT_EQ(generic.identity, DeviceIdentity::kFsUuid);
  EXPECT_FALSE(generic.syncfs_fails_when_stopped);
}

// Ext4's syncfs reports a stopped file system from 150c174a6053 (v6.13-rc1),
// where 6.12's returns 0. The release is uname(2)'s.
TEST(BackingFilesystemTest, ExtFourSyncfsReportsAStopFromLinux6Point13) {
  for (std::string_view release :
       {"6.12.114-0-virt", "6.12.0", "6.1.0", "5.15.0-91-generic"}) {
    EXPECT_FALSE(BackingFilesystemFor(EXT4_SUPER_MAGIC, release)
                     .syncfs_fails_when_stopped)
        << release;
  }
  for (std::string_view release : {"6.13.0-rc1", "6.13.0", "6.18.58-0-virt",
                                   "6.100.0", "7.0.0", "7.3.0-rc7"}) {
    EXPECT_TRUE(BackingFilesystemFor(EXT4_SUPER_MAGIC, release)
                    .syncfs_fails_when_stopped)
        << release;
  }
}

// Xfs's, from 2d86293c7075 and 5679897eb104 (both v5.17-rc3), well below the
// floor's 6.12.
TEST(BackingFilesystemTest, XfsSyncfsReportsAStopFromLinux5Point17) {
  for (std::string_view release : {"5.16.20", "4.19.0"}) {
    EXPECT_FALSE(BackingFilesystemFor(XFS_SUPER_MAGIC, release)
                     .syncfs_fails_when_stopped)
        << release;
  }
  for (std::string_view release : {"5.17.0-rc3", "5.17.0", "6.12.114-0-virt",
                                   "6.18.58-0-virt", "7.3.0-rc7"}) {
    EXPECT_TRUE(BackingFilesystemFor(XFS_SUPER_MAGIC, release)
                    .syncfs_fails_when_stopped)
        << release;
  }
}

// What does not start with a major and a minor number is not known to have the
// change, so a sync point keeps its fsync.
TEST(BackingFilesystemTest, NotAReleaseIsNotKnownToHaveTheChange) {
  for (int64_t f_type : {int64_t{EXT4_SUPER_MAGIC}, int64_t{XFS_SUPER_MAGIC}}) {
    for (std::string_view release :
         {"", "7", "7.", ".13", "x.13", "6.x", "7-rc1", "seven.0", "7-0",
          "6-13", "+7.0", " 7.0", "7.+0", "7. 0", "-7.0",
          // Only digits, but more than an int holds.
          "99999999999.1", "6.99999999999"}) {
      EXPECT_FALSE(
          BackingFilesystemFor(f_type, release).syncfs_fails_when_stopped)
          << f_type << " " << release;
    }
  }
}

// Btrfs has no FS_IOC_GETFSUUID (no file under fs/btrfs/ calls
// super_set_uuid()), so its identity is its own ioctls'.
TEST(BackingFilesystemTest, BtrfsHasItsOwnIdentity) {
  BackingFilesystem btrfs = BackingFilesystemFor(BTRFS_SUPER_MAGIC, kNewKernel);
  EXPECT_EQ(btrfs.identity, DeviceIdentity::kBtrfsFsInfo);
  EXPECT_FALSE(btrfs.syncfs_fails_when_stopped);
  EXPECT_EQ(BackingFilesystemFor(EXT4_SUPER_MAGIC, kNewKernel).identity,
            DeviceIdentity::kFsUuid);
  EXPECT_EQ(BackingFilesystemFor(XFS_SUPER_MAGIC, kNewKernel).identity,
            DeviceIdentity::kFsUuid);
}

TEST(BackingFilesystemTest, FstypeNameKnown) {
  EXPECT_EQ(FstypeName(0xEF53), "ext2/3/4");
  EXPECT_EQ(FstypeName(0x58465342), "xfs");
  EXPECT_EQ(FstypeName(0x9123683E), "btrfs");
  EXPECT_EQ(FstypeName(0x01021994), "tmpfs");
  EXPECT_EQ(FstypeName(0x2FC12FC1), "zfs");
  EXPECT_EQ(FstypeName(0x6969), "nfs");
  EXPECT_EQ(FstypeName(0x65735546), "fuse");
  EXPECT_EQ(FstypeName(0x794C7630), "overlayfs");
  EXPECT_EQ(FstypeName(0x9FA0), "proc");
  EXPECT_EQ(FstypeName(0x62656572), "sysfs");
  EXPECT_EQ(FstypeName(0x858458F6), "ramfs");
  EXPECT_EQ(FstypeName(0x4D44), "vfat");
  EXPECT_EQ(FstypeName(0x2011BAB0), "exfat");
  EXPECT_EQ(FstypeName(0xF2F52010), "f2fs");
  EXPECT_EQ(FstypeName(0xCA451A4E), "bcachefs");
}

TEST(BackingFilesystemTest, FstypeNameUnknown) {
  EXPECT_THAT(FstypeName(0x12345678), HasSubstr("0x12345678"));
}

}  // namespace
}  // namespace dcfs
