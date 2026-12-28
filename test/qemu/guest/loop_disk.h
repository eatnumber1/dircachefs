// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_LOOP_DISK_H_
#define TEST_QEMU_GUEST_LOOP_DISK_H_

#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The path of a new loop device over `file`, which is made `bytes` long and
// keeps what it has. The test has the module `loop`.
absl::StatusOr<std::string> LoopOver(const std::string &file, off_t bytes);

// The size of a block device.
absl::StatusOr<uint64_t> BytesOf(std::string_view device);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_LOOP_DISK_H_
