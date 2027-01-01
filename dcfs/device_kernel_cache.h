// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DEVICE_KERNEL_CACHE_H_
#define DCFS_DEVICE_KERNEL_CACHE_H_

#include <cstdint>

#include "absl/status/status.h"
#include "dcfs/fuse_request.h"
#include "dcfs/kernel_cache.h"

namespace dcfs {

// The kernel's cache of the mount that a FUSE device serves, over a ring too:
// the kernel takes notifications only on the device.
class DeviceKernelCache final : public KernelCache {
 public:
  // `device` outlives this. It keeps an error after which the connection has to
  // end (ReplySink::NotTaken), since the kernel then goes on to show the old
  // attributes.
  explicit DeviceKernelCache(ReplySink &device) : device_(device) {}

  // FUSE_NOTIFY_INVAL_INODE with a negative offset: the attributes only. It
  // takes no lock a request being served holds (fc->killsb shared,
  // fi->lock; no i_rwsem: fs/fuse/notify.c:fuse_notify_inval_inode,
  // fs/fuse/inode.c:fuse_reverse_inval_inode (Linux v7.3-rc7)), so it may be
  // sent from a handler of a request on `ino`. An inode the kernel does not
  // hold: OK. Fails with the write's errno: EINVAL of an aborted connection,
  // from Linux 7.2 on, or ENOMEM (NotTaken).
  // Pinned: FuseInvalInodeFactsTest.ItIsTakenWhileARequestOnTheInodeIsServed
  // Pinned: FuseInvalInodeFactsTest.AnInodeNotHeldIsEnoent
  // Pinned: FusectlFactsTest.AnAbortedConnectionTakesNoReplyAndReadsEnodev
  absl::Status DropAttributes(uint64_t ino) override;

 private:
  ReplySink &device_;
};

}  // namespace dcfs

#endif  // DCFS_DEVICE_KERNEL_CACHE_H_
