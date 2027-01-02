// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel-facts tests of the fsync scheme share
// (docs/plan/notes/fsync-without-spinups-2026-12-23.md): the answer of a call
// as a word, and vdc under a device-mapper device whose writes the test makes
// fail, as AbortedJournalFactsTest (kernel_facts_test.cc) does for ext4.
#ifndef TEST_QEMU_GUEST_FSYNC_FACTS_H_
#define TEST_QEMU_GUEST_FSYNC_FACTS_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/dm_device.h"
#include "gtest/gtest.h"

namespace dcfs {

// "ok", or the errno's name.
std::string Result(const absl::Status &status);

// The variant's filesystem ("ext4", "xfs" or "btrfs"): vdb's, where TestTmp()
// lives, which vdc shares.
absl::StatusOr<std::string> VariantFilesystem();

// The mount options of the variant's filesystem for these tests: btrfs gets a
// commit interval that no test outlasts (an hour), so that no commit but the
// ones the test asks for happens on its own.
std::string_view MountOptions(std::string_view filesystem);

// Sectors of a disk.
struct DiskRange {
  uint64_t start = 0;
  uint64_t length = 0;
};

// A disk, vdc unless the test names a SCSI one, under a device-mapper device
// that works until FailWrites, mounted by the test with Mount. The disk is
// formatted by the BUILD target; each test checks its magic itself, as the
// fixtures of kernel_facts_test.cc do.
class FailingDiskTest : public ::testing::Test {
 protected:
  FailingDiskTest() = default;
  // `scsi_disk` is its name in BUILD.bazel, as "sda".
  explicit FailingDiskTest(std::string scsi_disk)
      : scsi_disk_(std::move(scsi_disk)) {}

  // Makes the device over the disk, which needs a write-back cache: a flush
  // that fails is what a failed commit leaves.
  void SetUp() override;
  // After the test's own unmounts: nothing may have the device open.
  void TearDown() override;

  // Mounts the device at mount_point_ as `fstype` with `options`.
  absl::Status Mount(std::string_view fstype, std::string_view options) const;
  absl::Status Unmount() const;

  // From now on every write fails and reads work (dm-flakey in its down
  // interval for good).
  absl::Status FailWrites();
  // Where the one block of the file `path` lies. (Asking writes the file's
  // data out first, fs/iomap/fiemap.c:iomap_bmap, Linux v6.18.)
  static absl::StatusOr<DiskRange> BlockOf(const std::string &path);
  // From now on I/O of that range alone fails: the filesystem's own writes, its
  // log's among them, reach the disk.
  absl::Status FailRange(const DiskRange &range);
  // From now on a flush of the disk's write cache fails, and with it each write
  // that asks for one, as does a write to the disk's last page. Every other
  // write reaches the disk.
  absl::Status FailFlushes();
  // From now on every write is acknowledged and dropped, and reads work: the
  // disk as a power cut leaves it (dm-flakey's drop_writes). What the
  // filesystem writes after this, an unmount included, is lost; Works, then a
  // new mount, shows what was on the disk at this call.
  absl::Status DropWrites();
  // From now on every I/O reaches the disk.
  absl::Status Works();

  std::string mount_point_;

 private:
  // The table of a target that hands the disk every I/O.
  std::string WholeDisk() const;

  std::string scsi_disk_;  // none: vdc
  std::string disk_;       // the kernel's name of it
  absl_nullable std::unique_ptr<DmDevice> dm_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FSYNC_FACTS_H_
