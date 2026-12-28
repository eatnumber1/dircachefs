// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_KERNEL_BUG_H_
#define TEST_QEMU_GUEST_KERNEL_BUG_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// Runs /test/data/reproduce.sh, a reproducer of tools/kernel_bugs, with
// `helper` beside it, on the formatted disk /dev/vdb, and passes its output on.
// The first line of the kernel's own report of the bug, or empty when the bug
// does not show; an error when the reproducer could not do its work. A line is
// also printed as "  would FAIL (kernel: LINE)": the host tolerates the
// kernel's failure only in a guest that says so (qemu_cc_test's
// kernel_failure).
// The kernel prints nothing on the console from here on.
absl::StatusOr<std::string> ReproduceKernelBug(std::string_view helper);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_KERNEL_BUG_H_
