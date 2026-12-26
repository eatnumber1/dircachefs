// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_KERNEL_MODE_H_
#define TEST_QEMU_GUEST_KERNEL_MODE_H_

// The two kernel modes of a guest, as the one check that quiet_kernel_test.cc
// (the default) and noisy_kernel_test.cc (DCFS_NOISY=1) share: a guest in one
// mode is told from a guest in the other, so neither passes for a wrong reason.

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

enum class KernelMode {
  // guest/init set the sysctls that take the kernel's spontaneous activity away
  // (guest/quiet_kernel_main.cc), and the guest has one vCPU.
  kQuiet,
  // DCFS_NOISY=1 reached run-qemu.sh, which put dcfs_noisy=1 on the kernel
  // command line and gave the guest two vCPUs; guest/init left the sysctls at
  // the kernel's defaults.
  kNoisy,
};

// What is not as `mode` says, one line each; none if the guest is in it. `root`
// has the guest's /proc: empty for the running kernel's.
std::vector<std::string> KernelModeProblems(KernelMode mode,
                                            std::string_view root = "");

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_KERNEL_MODE_H_
