// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_OWN_REQUEST_H_
#define DCFS_TESTONLY_OWN_REQUEST_H_

#include "absl/base/thread_annotations.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"

namespace dcfs {

// What a test passes as the request to the functions that it calls itself. It
// asserts what the daemon has to have (kMayWaitForDisk): a test serves nobody
// who could wait for it, and holds no write lock when it calls dcfs. A Request
// asserts nothing, and no code of the daemon can use this, which is testonly.
class OwnRequest {
 public:
  // NOLINTNEXTLINE(google-explicit-constructor): a test passes it as a Request.
  operator Request &() ABSL_ASSERT_EXCLUSIVE_LOCK(kMayWaitForDisk) {
    return request_;
  }

 private:
  Request request_;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_OWN_REQUEST_H_
