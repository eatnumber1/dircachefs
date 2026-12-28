// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_FAULT_DISK_H_
#define TEST_QEMU_GUEST_FAULT_DISK_H_

// A disk behind a device-mapper device that a guest test can make drop every
// write from now on (a power cut for that disk), or fail every read, every
// write or both (guest/fault_lib.sh `fault_wrap` and `fault_mode`, in C++,
// with error_writes added). The test target
// needs `dmsetup = True` and `modules = ["dm_flakey"]`.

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
  // What the disk does with I/O from a switch on.
  enum class Mode {
    kHealthy,      // every I/O reaches the disk
    kDropWrites,   // writes complete and are lost (dm-flakey drop_writes)
    kErrorReads,   // reads fail with EIO, writes reach the disk (error_reads)
    kErrorWrites,  // writes fail with EIO, reads reach the disk (error_writes)
    kErrorIo,      // reads and writes fail with EIO (both features)
    kDead,         // every I/O fails (dm-error)
  };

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

  // From now on writes complete and are lost.
  absl::Status DropWrites() { return Switch(Mode::kDropWrites); }
  // From now on every read fails.
  absl::Status ErrorReads() { return Switch(Mode::kErrorReads); }
  // From now on every write fails.
  absl::Status ErrorWrites() { return Switch(Mode::kErrorWrites); }
  // From now on every read and every write fails, of a disk that is there.
  absl::Status ErrorReadsAndWrites() { return Switch(Mode::kErrorIo); }
  // From now on every I/O fails: no disk is there.
  absl::Status Kill() { return Switch(Mode::kDead); }
  // Every I/O reaches the disk again; what was dropped stays lost.
  absl::Status Heal() { return Switch(Mode::kHealthy); }

 private:
  FaultDisk(std::string name, std::string device, uint64_t sectors);
  absl::Status Switch(Mode mode);

  std::string name_;
  std::string device_;
  uint64_t sectors_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FAULT_DISK_H_
