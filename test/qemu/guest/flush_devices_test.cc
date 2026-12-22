// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/flush_devices.h"

#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// A guest's mountinfo: the initramfs root, a plain disk, a device-mapper
// device (the flakey table of a fault test), the same disk mounted a second
// time, a loop device, and mounts that sit on no block device.
constexpr std::string_view kMountinfo =
    "1 1 0:1 / / rw - rootfs rootfs rw\n"
    "20 1 254:0 / /mnt/fault rw,relatime shared:3 - ext4 /dev/mapper/flakey "
    "rw\n"
    "21 1 253:16 / /mnt/src rw,relatime - ext4 /dev/vdb rw\n"
    "22 1 253:16 /sub /mnt/again rw,relatime - ext4 /dev/vdb rw\n"
    "23 1 7:0 / /mnt/loop rw - xfs /dev/loop0 rw\n"
    "24 1 0:30 / /proc rw - proc proc rw\n"
    "25 1 0:40 / /mnt/dcfs rw - fuse.dcfs dcfs rw,user_id=0\n";

bool DmIsMajor254(std::string_view major_minor) {
  return major_minor.starts_with("254:");
}

TEST(DevicesToFlushTest, ABlockDeviceThatHoldsAMountedFilesystemIsFlushedOnce) {
  EXPECT_THAT(DevicesToFlush(kMountinfo, DmIsMajor254),
              ElementsAre("/dev/vdb", "/dev/loop0"));
}

TEST(DevicesToFlushTest, ADeviceMapperDeviceIsLeftAlone) {
  EXPECT_THAT(
      DevicesToFlush("20 1 254:0 / /mnt rw - ext4 /dev/mapper/flakey rw\n",
                     DmIsMajor254),
      IsEmpty());
}

TEST(DevicesToFlushTest, AMountOnNoDeviceNodeIsLeftAlone) {
  EXPECT_THAT(
      DevicesToFlush("24 1 0:30 / /proc rw - proc proc rw\n", DmIsMajor254),
      IsEmpty());
}

TEST(DevicesToFlushTest, AMalformedLineIsSkipped) {
  EXPECT_THAT(DevicesToFlush("21 1 253:16 / /mnt rw ext4 /dev/vdb rw\n"
                             "21 1\n"
                             "21 1 253:16 / /mnt rw - ext4\n",
                             DmIsMajor254),
              IsEmpty());
}

TEST(KernelIsSmpTest, AnSmpKernelsVersionHasTheSmpWord) {
  EXPECT_TRUE(
      KernelIsSmp("#1 SMP PREEMPT_DYNAMIC Tue Dec 22 00:00:00 UTC 2026\n"));
  EXPECT_TRUE(KernelIsSmp("#1 SMP Tue Dec 22 00:00:00 UTC 2026\n"));
}

TEST(KernelIsSmpTest, AKernelWithoutSmpHasNoSmpWord) {
  EXPECT_FALSE(KernelIsSmp("#1 Tue Dec 22 00:00:00 UTC 2026\n"));
  EXPECT_FALSE(KernelIsSmp("#1 PREEMPT Tue Dec 22 00:00:00 UTC 2026\n"));
}

TEST(KernelIsSmpTest, OnlyTheWholeWordCounts) {
  EXPECT_FALSE(KernelIsSmp("#1 SMPX NOSMP Tue Dec 22 2026\n"));
}

TEST(KernelIsSmpTest, AnEmptyVersionIsNotTakenForSmp) {
  EXPECT_FALSE(KernelIsSmp(""));
  EXPECT_FALSE(KernelIsSmp("\n"));
}

}  // namespace
}  // namespace dcfs
