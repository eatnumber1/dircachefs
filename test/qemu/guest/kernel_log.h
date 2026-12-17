// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest kernel's ring buffer as dmesg(1) prints it, for kernel_oops (the
// binary guest/init and guest/lib.sh run) and ArmCut (guest/cut_arm.h).
#ifndef TEST_QEMU_GUEST_KERNEL_LOG_H_
#define TEST_QEMU_GUEST_KERNEL_LOG_H_

#include <string>

#include "absl/status/statusor.h"

namespace dcfs {

// klogctl's SIZE_BUFFER, then READ_ALL into a buffer of that size, with each
// message's "<level>" prefix taken off (StripLogLevels). The kernel's error
// when the ring buffer cannot be read.
absl::StatusOr<std::string> KernelLog();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_KERNEL_LOG_H_
