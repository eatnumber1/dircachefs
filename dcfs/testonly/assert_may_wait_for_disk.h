// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_ASSERT_MAY_WAIT_FOR_DISK_H_
#define DCFS_TESTONLY_ASSERT_MAY_WAIT_FOR_DISK_H_

#include "absl/base/thread_annotations.h"
#include "dcfs/disk_wait.h"

namespace dcfs {

// What the daemon's code says with a NoLockHeld, for a test or a proof: it
// serves nobody who could wait for it, and holds no write lock when it calls
// dcfs.
inline void AssertMayWaitForDisk() ABSL_ASSERT_EXCLUSIVE_LOCK(kMayWaitForDisk) {
}

}  // namespace dcfs

#endif  // DCFS_TESTONLY_ASSERT_MAY_WAIT_FOR_DISK_H_
