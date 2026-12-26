// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/fsync_facts.h"

#include <fcntl.h>
#include <linux/fs.h>  // FIBMAP
#include <linux/magic.h>
#include <sys/statfs.h>
#include <sys/utsname.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (FIBMAP's)
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/dm_device.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_log.h"

namespace dcfs {
namespace {

// The device's tables: every I/O reaches the disk; then every write fails and
// reads work.
constexpr std::string_view kWorks = "/dev/vdc 0";
constexpr std::string_view kFailsWrites = "/dev/vdc 0 0 1 1 error_writes";
constexpr std::string_view kDropsWrites = "/dev/vdc 0 0 1 1 drop_writes";

}  // namespace

std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

absl::StatusOr<bool> KernelIsAtLeast(int major, int minor) {
  ASSIGN_OR_RETURN(struct utsname uts, syscalls::uname());
  std::vector<std::string_view> parts =
      absl::StrSplit(uts.release, absl::ByAnyChar(".-"));
  int running_major = 0;
  int running_minor = 0;
  if (parts.size() < 2 || !absl::SimpleAtoi(parts[0], &running_major) ||
      !absl::SimpleAtoi(parts[1], &running_minor)) {
    return absl::InternalError(absl::StrCat("kernel release ", uts.release));
  }
  return running_major > major ||
         (running_major == major && running_minor >= minor);
}

absl::StatusOr<std::string> VariantFilesystem() {
  ASSIGN_OR_RETURN(struct statfs fs, syscalls::statfs(TestTmp()));
  switch (static_cast<uint32_t>(fs.f_type)) {
    case EXT4_SUPER_MAGIC:
      return "ext4";
    case XFS_SUPER_MAGIC:
      return "xfs";
    case BTRFS_SUPER_MAGIC:
      return "btrfs";
    default:
      return absl::FailedPreconditionError(
          absl::StrCat("TestTmp() is on filesystem ", fs.f_type));
  }
}

std::string MountOptions(std::string_view filesystem) {
  return filesystem == "btrfs" ? "commit=3600" : "";
}

void FailingDiskTest::SetUp() {
  ASSERT_OK_AND_ASSIGN(std::string cache,
                       ReadFileToString("/sys/block/vdc/queue/write_cache"));
  ASSERT_EQ(cache, "write back\n");
  ASSERT_OK_AND_ASSIGN(uint64_t sectors, DiskSectors("vdc"));
  ASSERT_OK_AND_ASSIGN(
      DmDevice dm, DmDevice::Create("failing_disk", sectors, "linear", kWorks));
  dm_ = std::make_unique<DmDevice>(std::move(dm));
  ASSERT_OK_AND_ASSIGN(mount_point_, syscalls::mkdtemp(absl::StrCat(
                                         TestTmp(), "/failing_disk_XXXXXX")));
}

void FailingDiskTest::TearDown() {
  if (dm_ != nullptr) EXPECT_THAT(dm_->Remove(), absl_testing::IsOk());
}

absl::Status FailingDiskTest::Mount(std::string_view fstype,
                                    std::string_view options) const {
  absl::Status mounted = BackingMount(dm_->path().c_str(), mount_point_,
                                      std::string(fstype).c_str(), 0,
                                      std::string(options).c_str());
  if (mounted.ok()) return mounted;
  // What a filesystem found wrong only the kernel's log says.
  absl::StatusOr<std::string> log = KernelLog();
  return absl::StatusBuilder(mounted)
         << "the kernel's log: " << (log.ok() ? *log : log.status().ToString());
}

absl::Status FailingDiskTest::Unmount() const {
  return BackingUmount2(mount_point_, 0);
}

absl::Status FailingDiskTest::FailWrites() {
  return dm_->Switch("flakey", kFailsWrites);
}

absl::StatusOr<DiskRange> FailingDiskTest::BlockOf(const std::string &path) {
  constexpr uint64_t kSector = 512;
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  ASSIGN_OR_RETURN(struct statfs fs, syscalls::statfs(path));
  // In: the file's first block; out: the filesystem's, 0 for a hole.
  int block = 0;
  RETURN_IF_ERROR(BackingIoctl<FIBMAP>(file, &block).status());
  if (block <= 0) return InternalErrorBuilder() << "no block: " << path;
  uint64_t length = static_cast<uint64_t>(fs.f_bsize) / kSector;
  return DiskRange{.start = static_cast<uint64_t>(block) * length,
                   .length = length};
}

absl::Status FailingDiskTest::FailRange(const DiskRange &range) {
  ASSIGN_OR_RETURN(uint64_t disk, DiskSectors("vdc"));
  uint64_t end = range.start + range.length;
  return dm_->Switch(
      {{.sectors = range.start, .type = "linear", .params = "/dev/vdc 0"},
       // Not flakey, which has a share in every flush of the device and fails
       // it too, the log's with it (drivers/md/dm-flakey.c:flakey_ctr,
       // num_flush_bios; Linux v6.12, v6.18, v7.3-rc7).
       {.sectors = range.length, .type = "error"},
       {.sectors = disk - end,
        .type = "linear",
        .params = absl::StrCat("/dev/vdc ", end)}});
}

absl::Status FailingDiskTest::DropWrites() {
  return dm_->Switch("flakey", kDropsWrites);
}

absl::Status FailingDiskTest::Works() { return dm_->Switch("linear", kWorks); }

}  // namespace dcfs
