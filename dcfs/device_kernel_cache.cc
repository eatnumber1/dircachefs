// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/device_kernel_cache.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>

#include <array>
#include <cerrno>
#include <cstdint>

#include "absl/status/status.h"
#include "bedrock/status.h"
#include "fusewire/fuse_wire.h"

namespace dcfs {

absl::Status DeviceKernelCache::DropAttributes(uint64_t ino) {
  // A negative offset: the attributes alone
  // (fs/fuse/inode.c:fuse_reverse_inval_inode, Linux v7.3-rc7).
  // Pinned: FuseInvalInodeFactsTest.ANegativeOffsetDropsTheAttributesAlone
  constexpr int64_t kAttributesOnly = -1;
  WireBytes<kFuseInvalInodeSize> notification =
      EncodeInvalInode(ino, kAttributesOnly, /*length=*/0);
  std::array<struct iovec, 1> parts = {
      {{.iov_base = notification.data(), .iov_len = notification.size()}}};
  // ENOENT: the kernel holds no inode of `ino`, so it caches nothing of it
  // (fs/fuse/inode.c:fuse_reverse_inval_inode's fuse_ilookup, Linux
  // v7.3-rc7): an object a change replaced or removed that the kernel never
  // looked up, or has forgotten. Nothing is left to drop.
  // Pinned: FuseInvalInodeFactsTest.AnInodeNotHeldIsEnoent
  absl::Status written = device_.Write(parts);
  if (written.ok() || StatusToErrno(written) == ENOENT) return absl::OkStatus();
  // Not kept if it is EINVAL: the connection was aborted, which ends the
  // serving by itself.
  device_.NotTaken(written);
  return written;
}

}  // namespace dcfs
