// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef FUSEWIRE_FUSE_DEVICE_H_
#define FUSEWIRE_FUSE_DEVICE_H_

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>

#include <cstddef>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// Writes one message to `device`, the FUSE device: `parts` in order by one
// writev(2), whole or not at all (fs/fuse/dev.c:fuse_dev_do_write, Linux
// v7.3-rc7); OK, or the kernel's errno, its answer to the message.
absl::Status WriteFuseDevice(const FileDescriptor &device,
                             std::span<const struct iovec> parts);
// Reads one message from `device`, the FUSE device, into `buffer` by one
// read(2): its size (the kernel hands out a whole message or none:
// fs/fuse/dev.c:fuse_dev_do_read, Linux v7.3-rc7), or the kernel's errno.
absl::StatusOr<size_t> ReadFuseDevice(const FileDescriptor &device,
                                      std::span<char> buffer);

}  // namespace dcfs

#endif  // FUSEWIRE_FUSE_DEVICE_H_
