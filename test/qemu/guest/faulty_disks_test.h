// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_FAULTY_DISKS_TEST_H_
#define TEST_QEMU_GUEST_FAULTY_DISKS_TEST_H_

// What the tests of failing disks share: dcfs over two disks that a test can
// make fail, the backing filesystem's and the cache's.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_replace.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

// Where the two filesystems and dcfs are mounted.
inline constexpr std::string_view kFaultySource = "/src";
inline constexpr std::string_view kFaultyCache = "/cache";
inline constexpr std::string_view kFaultyMount = "/mnt";
// The daemon's log of a start that found dirty rows, as a regular expression.
inline constexpr std::string_view kRecovered = "recovered [1-9][0-9]* dirty";

// "ok", or the errno's name.
std::string Outcome(const absl::Status &status);
// The outcome of a stat of `path`.
std::string Lookup(const std::string &path);
// The names in a directory with a space between them, or the errno's name.
std::string Names(const std::string &path);

// Makes a file in the filesystem of `directory` and syncs that. If its disk
// fails writes, this is where the filesystem finds out and gives up, so both
// may fail.
void CommitAJournal(std::string_view directory);

// The guest's three disks are TEST_TMPDIR, the backing filesystem and the
// ext4 cache. The disks outlive a test, so each test has a source and a
// cache database of its own on them. The kernel's writeback is quiet and no
// journal commits by the clock, so the disks hold what the test had synced. The
// target needs `dmsetup = True`, `modules = ["dm_flakey"]` and
// @bedrock//tools/base:testutil in its data.
class FaultyDisksTest : public ::testing::Test {
 protected:
  // `ext4_on_error` is what an ext4 of the source does on an error: "continue"
  // is what mke2fs makes one do.
  explicit FaultyDisksTest(std::string_view fstype,
                           std::string_view ext4_on_error = "remount-ro")
      : fstype_(fstype), ext4_on_error_(ext4_on_error) {}

  // Mounts both, with an empty source.
  void SetUp() override;
  void TearDown() override;

  absl::Status MountDisks();
  absl::Status UnmountDisks();

  absl::Status Start();
  // With the daemon gone: both disks healthy, both filesystems mounted afresh
  // from what the disks hold, and dcfs started again, as after a reboot.
  absl::Status HealAndStart();

  // dcfs serves what the backing filesystem has, by names and contents.
  void ExpectServedAsBacking() const;
  // Also by the access times of files. (dcfs stamps those of directories and
  // symlinks in its cache alone.) Says nothing of the file `except`.
  void ExpectServedWithTimes(std::string_view except = "") const;

  // A request that runs a sync point.
  static absl::Status SyncPoint();

  // The number that `sql` counts in the test's cache, read from a copy of it:
  // the daemon may be held in the middle of a change.
  absl::StatusOr<int64_t> Count(std::string_view sql) const;

  static std::string Served(std::string_view path);
  std::string Backing(std::string_view path) const;

  // Time-travel guests use virtio-blk in place of QEMU's SCSI controller.
  enum class Disks { kScsi, kVirtio };
  Disks disks_ = Disks::kScsi;
  std::string_view fstype_;
  std::string_view ext4_on_error_;
  // The test's, one word.
  std::string name_ = absl::StrReplaceAll(
      ::testing::UnitTest::GetInstance()->current_test_info()->name(),
      {{"/", "_"}});
  std::optional<QuietWriteback> writeback_;
  std::unique_ptr<FaultDisk> absl_nullable backing_disk_;
  std::unique_ptr<FaultDisk> absl_nullable cache_disk_;
  bool mounted_ = false;
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FAULTY_DISKS_TEST_H_
