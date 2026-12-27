// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_RECLAIM_H_
#define TEST_QEMU_GUEST_RECLAIM_H_

#include "absl/status/status.h"

namespace dcfs {

// OK if the kernel has reclaimed no memory since guest/init counted it at the
// start (RECLAIM_BASE): what guest/lib.sh's require_no_reclaim checks, for a
// test whose meaning depends on nothing being evicted. Call it at the end. Its
// error says how to give the guest more memory. The test has
// //tools/base:testutil in its data.
absl::Status NothingReclaimed();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_RECLAIM_H_
