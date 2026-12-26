// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/fuse_device.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>

#include <cstddef>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"

namespace dcfs {

absl::Status WriteFuseDevice(const FileDescriptor &device,
                             std::span<const struct iovec> parts) {
  return BackingWritev(device, parts.data(), static_cast<int>(parts.size()))
      .status();
}

absl::StatusOr<size_t> ReadFuseDevice(const FileDescriptor &device,
                                      std::span<char> buffer) {
  return BackingRead(device, buffer.data(), buffer.size());
}

}  // namespace dcfs
