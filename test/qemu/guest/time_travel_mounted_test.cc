// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a mounted file system does on its disk at a seeded `time-travel=ext`
// guest's clock (row F1540, the disk-image step): vda is a file system the
// guest's init mounted, whose background work (ext4lazyinit's inode tables,
// xfs's and btrfs's own) moves the disk's counters at times that depend on
// what mkfs wrote. The test logs the guest's clock at each change of
// /sys/block/vda/stat as a `TT-LOG` line; uml_runner boots the target
// uml_boots times and the boots must log the same bytes, which they can only
// do from the same image (uml_images.h, UmlMakeImage).
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_file.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/time_travel_disk.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr std::int64_t kNsPerMillisecond = 1'000'000;
// The watch covers more than the 5 s of delay ext4lazyinit starts after
// (EXT4_DEF_LI_MAX_START_DELAY); what happens later is not logged.
constexpr int kWatchSteps = 120;
constexpr std::size_t kBlockBytes = 4096;
// What 0644 spells.
constexpr mode_t kFileMode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;
constexpr std::int64_t kWatchStepNs = 100 * kNsPerMillisecond;

absl::StatusOr<std::string> OneLine(std::string_view path) {
  ASSIGN_OR_RETURN(std::string text, ReadProcFile(path));
  return std::string(absl::StripAsciiWhitespace(text));
}

// What mkfs drew at random or took from the clock and the file system keeps:
// the root inode's generation (FS_IOC_GETVERSION) and times (statx), and a
// btrfs's FS tree uuid and time of mkfs (BTRFS_IOC_GET_SUBVOL_INFO). They are
// asked of the mount root and logged with the ioctls' outcomes (the other file
// system's answer ENOTTY): the boots log the same bytes only when they start
// from the same image. It is the first test, before any file is made.
TEST(TimeTravelMountedTest, WhatMkfsDrewAtRandomIsTheSameInEveryBoot) {
  constexpr std::string_view kRoot = "/tmp/test_tmpdir";
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, kRoot, O_RDONLY | O_DIRECTORY));
  std::uint32_t generation = 0;
  absl::StatusOr<int> version =
      BackingIoctl<FS_IOC_GETVERSION>(root, &generation);
  absl::PrintF("TT-LOG root version ok=%d generation=%d\n", version.ok(),
               generation);
  struct btrfs_ioctl_get_subvol_info_args subvolume = {};
  absl::StatusOr<int> info =
      BackingIoctl<BTRFS_IOC_GET_SUBVOL_INFO>(root, &subvolume);
  absl::PrintF("TT-LOG root subvolume ok=%d uuid=%s otime=%d.%d\n", info.ok(),
               absl::BytesToHexString(std::string_view(
                   reinterpret_cast<const char *>(subvolume.uuid),
                   sizeof(subvolume.uuid))),
               subvolume.otime.sec, subvolume.otime.nsec);
  EXPECT_TRUE(version.ok() || info.ok());
  // The root inode's times are the time of mkfs, to the nanosecond.
  ASSERT_OK_AND_ASSIGN(
      struct statx root_times,
      BackingStatx(root, "", AT_EMPTY_PATH, STATX_BASIC_STATS | STATX_BTIME));
  absl::PrintF("TT-LOG root times ctime=%d.%d mtime=%d.%d btime=%d.%d\n",
               root_times.stx_ctime.tv_sec, root_times.stx_ctime.tv_nsec,
               root_times.stx_mtime.tv_sec, root_times.stx_mtime.tv_nsec,
               root_times.stx_btime.tv_sec, root_times.stx_btime.tv_nsec);
}

// A burst of work on the file system: each file made, written and fsynced,
// then a syncfs; each step's cost in guest time and the counters after it are
// logged.
TEST(TimeTravelMountedTest, AMountedDiskTakesTheSameTimeForTheSameWork) {
  constexpr int kFiles = 40;
  constexpr std::string_view kRoot = "/tmp/test_tmpdir";
  std::string block(kBlockBytes, 'x');
  ASSERT_OK_AND_ASSIGN(std::int64_t start, GuestNanoseconds());
  for (int file = 0; file < kFiles; ++file) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        BackingOpenat(DirFd::kCwd, absl::StrCat(kRoot, "/f", file),
                      O_WRONLY | O_CREAT | O_EXCL, kFileMode));
    ASSERT_THAT(BackingWrite(fd, block.data(), block.size()), IsOk());
    ASSERT_THAT(BackingFsync(fd), IsOk());
    ASSERT_OK_AND_ASSIGN(std::int64_t now, GuestNanoseconds());
    ASSERT_OK_AND_ASSIGN(std::string stat, OneLine("/sys/block/vda/stat"));
    absl::PrintF("TT-LOG work file=%d at_ns=%d: %s\n", file, now - start, stat);
  }
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, kRoot, O_RDONLY | O_DIRECTORY));
  ASSERT_THAT(BackingSyncfs(root), IsOk());
  ASSERT_OK_AND_ASSIGN(std::int64_t end, GuestNanoseconds());
  ASSERT_OK_AND_ASSIGN(std::string stat, OneLine("/sys/block/vda/stat"));
  absl::PrintF("TT-LOG synced at_ns=%d: %s\n", end - start, stat);
}

TEST(TimeTravelMountedTest, AMountedDiskWorksAtTheSameGuestTimes) {
  ASSERT_OK_AND_ASSIGN(std::int64_t start, GuestNanoseconds());
  std::string last;
  int changes = 0;
  for (int step = 0; step < kWatchSteps; ++step) {
    ASSERT_OK_AND_ASSIGN(std::string stat, OneLine("/sys/block/vda/stat"));
    if (stat != last) {
      ASSERT_OK_AND_ASSIGN(std::int64_t now, GuestNanoseconds());
      absl::PrintF("TT-LOG vda stat at_ns=%d: %s\n", now - start, stat);
      last = stat;
      ++changes;
    }
    // cannot signal: nothing tells of a change of the disk's counters. The
    // interval, of guest time, bounds how late one is seen, the same in each
    // run.
    ASSERT_THAT(SleepNanoseconds(kWatchStepNs), IsOk());
  }
  EXPECT_GE(changes, 1);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
