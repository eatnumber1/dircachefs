// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_KERNEL_WARNING_H_
#define TEST_QEMU_KERNEL_WARNING_H_

#include <string_view>

namespace dcfs {

// True if `text` starts with the first line of a kernel WARN, in the two
// forms kernel/panic.c's __warn prints:
//   up to Linux 6.18: "WARNING: CPU: N PID: N at FILE:LINE FUNC+0x../0x.."
//                     (or "... at FUNC+0x../0x.." without a file);
//   from Linux 6.19:  "WARNING: FILE:LINE at FUNC+0x../0x.., CPU#N: COMM/PID"
//                     (or "WARNING: at FUNC+0x../0x.., CPU#N: COMM/PID").
// Not absl's "WARNING: All log messages before ...", nor the CPU mitigation
// advisories ("Spectre V2 : WARNING: ...") that a line may end in.
// test/qemu/scripts/run-qemu.sh's KERNEL_FAIL_RE spells the same two forms
// as a regular expression; kernel_failure_patterns_test checks the two agree.
bool StartsWithKernelWarning(std::string_view text);

}  // namespace dcfs

#endif  // TEST_QEMU_KERNEL_WARNING_H_
