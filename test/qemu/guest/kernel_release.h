// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which Linux the guest runs, for tests whose expected values differ by it.
#ifndef TEST_QEMU_GUEST_KERNEL_RELEASE_H_
#define TEST_QEMU_GUEST_KERNEL_RELEASE_H_

#include "absl/status/statusor.h"

namespace dcfs {

// Whether the running kernel is Linux `major`.`minor` or later, by uname(2)'s
// release.
absl::StatusOr<bool> KernelIsAtLeast(int major, int minor);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_KERNEL_RELEASE_H_
