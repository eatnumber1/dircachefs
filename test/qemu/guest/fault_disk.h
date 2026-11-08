// SPDX-License-Identifier: MIT
#ifndef TEST_QEMU_GUEST_FAULT_DISK_H_
#define TEST_QEMU_GUEST_FAULT_DISK_H_

// A disk behind a device-mapper device that a guest test can make drop every
// write from now on: a power cut for that disk (guest/fault_lib.sh
// `fault_wrap` and `fault_mode`, in C++). The test target needs
// `dmsetup = True` and `modules = ["dm_flakey"]`.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

class FaultDisk {
 public:
  // Wraps the block device `device` (/dev/vdb) as /dev/mapper/`name`, healthy.
  static absl::StatusOr<std::unique_ptr<FaultDisk> absl_nonnull> Wrap(
      std::string_view name, std::string_view device);

  // Removes the dm device (unmount the filesystem first).
  ~FaultDisk();
  FaultDisk(const FaultDisk &) = delete;
  FaultDisk &operator=(const FaultDisk &) = delete;
  FaultDisk(FaultDisk &&) = delete;
  FaultDisk &operator=(FaultDisk &&) = delete;

  // /dev/mapper/<name>: mount the filesystem on this, never on the raw disk.
  std::string Path() const;

  // From now on writes complete and are lost (dm-flakey drop_writes).
  absl::Status DropWrites() { return Switch(/*drop_writes=*/true); }
  // Every I/O reaches the disk again; what was dropped stays lost.
  absl::Status Heal() { return Switch(/*drop_writes=*/false); }

 private:
  FaultDisk(std::string name, std::string device, uint64_t sectors);
  absl::Status Switch(bool drop_writes);

  std::string name_;
  std::string device_;
  uint64_t sectors_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FAULT_DISK_H_
