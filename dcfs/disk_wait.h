// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who may wait for a disk of the source: whoever has the permission, which the
// write lock of the cache takes away. Otherwise each request that changes
// something waits for that disk too, which may have to spin up first.
#ifndef DCFS_DISK_WAIT_H_
#define DCFS_DISK_WAIT_H_

#include "absl/base/thread_annotations.h"

namespace dcfs {

// The permission to wait for a disk. It locks nothing: to clang alone it is a
// lock. A function that may reach the backing filesystem requires it, and so
// does each that calls it:
//   absl::Status SetAttr(Context &ctx, ...)
//       ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
class ABSL_LOCKABLE DiskWait {};
inline constexpr DiskWait kMayWaitForDisk;

// Says that the caller holds no lock, and so may wait for a disk from here on:
// for what nobody above it can say it, as what begins to serve a request.
inline void AssertMayWaitForDisk() ABSL_ASSERT_EXCLUSIVE_LOCK(kMayWaitForDisk) {
}

}  // namespace dcfs

#endif  // DCFS_DISK_WAIT_H_
