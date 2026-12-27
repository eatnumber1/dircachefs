// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests that a disk has served, for a test that asks whether a disk is
// idle: everybody's, the kernel's own too.
#ifndef TEST_QEMU_GUEST_DISK_REQUESTS_H_
#define TEST_QEMU_GUEST_DISK_REQUESTS_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs {

struct DiskRequests {
  uint64_t reads = 0;
  uint64_t writes = 0;

  friend bool operator==(const DiskRequests &, const DiskRequests &) = default;
};

// The reads and writes that the disk `name` has completed, from the text of
// /proc/diskstats that `read` gives, which is read again while a request is in
// flight on the disk. It does not sleep: the clock of a guest under time
// travel jumps over a sleep, and the host's answer to the request is then as
// far away as before.
absl::StatusOr<DiskRequests> RequestsOfQuietDisk(
    std::string_view name,
    absl::FunctionRef<absl::StatusOr<std::string>()> read);

// The name of the disk that is mounted at `mountpoint`, from the text of
// /proc/self/mounts: the last component of its device.
absl::StatusOr<std::string> DiskMountedAt(std::string_view mounts,
                                          std::string_view mountpoint);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DISK_REQUESTS_H_
