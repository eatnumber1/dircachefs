// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DISK_COUNTERS_H_
#define DCFS_DISK_COUNTERS_H_

// Whether the disks under the source filesystem do I/O, whoever asks for it:
// the kernel's counters of each whole disk, /sys/block/DISK/stat. To read them
// sends nothing to a disk, so it wakes none (block/genhd.c:part_stat_show adds
// up numbers in memory, Linux v7.3-rc7).
// Read, not pinned: if reading them did I/O, dcfs would keep the disks awake,
// which the spin-up tests through dcfs would show
//
// The files are found and opened at the start, by path in sysfs, and read by
// descriptor after it.

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

struct DiskIos {
  // How many reads, writes, discards and flushes the disks have completed.
  uint64_t completed = 0;
  // Whether one is under way.
  bool in_flight = false;

  friend bool operator==(const DiskIos &, const DiskIos &) = default;
};

// What the text of one stat file of /sys/block says.
// InvalidArgument for a text that is not one.
absl::StatusOr<DiskIos> ParseDiskStat(std::string_view text);

class DiskCounters {
 public:
  // The whole disks under the filesystem whose st_dev is `device`: those of a
  // partition, and those below a device made of others (LVM, LUKS, md). A btrfs
  // has a device number of no disk and names its disks by `uuid`, its fsid as
  // the kernel prints it. NotFound for a filesystem that has no disk here.
  // `sysfs` is where sysfs is mounted.
  static absl::StatusOr<DiskCounters> Of(dev_t device, std::string_view uuid,
                                         std::string_view sysfs = "/sys");

  // The disks' counts together.
  absl::StatusOr<DiskIos> Read() const;

  size_t disks() const { return disks_.size(); }

 private:
  struct Disk {
    std::string number;  // "8:0"
    FileDescriptor stat;
  };
  explicit DiskCounters(std::vector<Disk> disks) : disks_(std::move(disks)) {}
  // Adds the disks under the block device whose sysfs directory is `device`.
  static absl::Status Add(FileDescriptor device, std::vector<Disk> &disks);

  std::vector<Disk> disks_;
};

}  // namespace dcfs

#endif  // DCFS_DISK_COUNTERS_H_
