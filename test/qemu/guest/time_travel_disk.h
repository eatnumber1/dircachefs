// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the guest tests of a `time-travel=ext` disk share (row F1540, step 7b):
// the latencies uml_runner put on the kernel command line, the guest's clock,
// and one direct-I/O request at a time to /dev/vda with its cost in guest
// time.
#ifndef TEST_QEMU_GUEST_TIME_TRAVEL_DISK_H_
#define TEST_QEMU_GUEST_TIME_TRAVEL_DISK_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// The disk's latency for each kind of request, in guest nanoseconds
// (dcfs_disk_read_ns= and its kin on the command line).
struct DiskLatencies {
  std::uint64_t read_ns = 0;
  std::uint64_t write_ns = 0;
  std::uint64_t flush_ns = 0;
};

// The three words of /proc/cmdline; NotFound for one that is missing, which is
// the guest of a kernel that was not given a disk by uml_runner.
absl::StatusOr<DiskLatencies> ReadDiskLatencies();

// CLOCK_MONOTONIC in nanoseconds.
absl::StatusOr<std::int64_t> GuestNanoseconds();

// Sleeps `nanoseconds` of guest time: what a pending timer is.
absl::Status SleepNanoseconds(std::int64_t nanoseconds);

// The bytes of one request, and the same size of buffer, aligned for O_DIRECT.
inline constexpr std::size_t kRequestBytes = 4096;

// The disk a test with one disk uses.
inline constexpr char kFirstDisk[] = "/dev/vda";

// The size of the disk /dev/`name` (such as "vdb") in bytes, from sysfs.
absl::StatusOr<std::uint64_t> DiskBytes(std::string_view name);

// A disk opened for direct reads and writes. Every call returns the guest
// nanoseconds the request took, the clock read before and after it.
class DirectDisk {
 public:
  static absl::StatusOr<std::unique_ptr<DirectDisk>> Open(
      std::string_view path = kFirstDisk);

  absl::StatusOr<std::int64_t> Write(std::uint64_t offset);
  absl::StatusOr<std::int64_t> Read(std::uint64_t offset);
  absl::StatusOr<std::int64_t> Flush();

 private:
  struct Free {
    void operator()(std::byte *pointer) const;
  };
  DirectDisk(FileDescriptor file, std::unique_ptr<std::byte, Free> buffer);

  FileDescriptor file_;
  std::unique_ptr<std::byte, Free> buffer_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_TIME_TRAVEL_DISK_H_
