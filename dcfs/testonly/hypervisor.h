// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_HYPERVISOR_H_
#define DCFS_TESTONLY_HYPERVISOR_H_

#include <cpuid.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <string>

namespace dcfs {

// The hypervisor signature x86 CPUID leaf 0x40000000 returns in EBX, ECX and
// EDX: "KVMKVMKVM" under KVM, "TCGTCGTCGTCG" under QEMU's TCG (QEMU's
// cpu_x86_cpuid in target/i386/cpu.c fills it), 12 bytes either way, and
// without trailing NULs in the returned string. Empty on a CPU without the
// hypervisor leaves.
inline std::string HypervisorSignature() {
  // The signature is three registers, EBX, ECX and EDX: Linux's
  // cpuid_base_hypervisor reads it into signature[3]
  // (arch/x86/include/asm/cpuid/api.h:197, Linux v7.3-rc7).
  constexpr size_t kSignatureRegisters = 3;
  unsigned int eax = 0;
  std::array<unsigned int, kSignatureRegisters> regs = {};
  __cpuid(0x40000000, eax, regs[0], regs[1], regs[2]);
  auto raw = std::bit_cast<std::array<char, sizeof(regs)>>(regs);
  return {raw.begin(), std::ranges::find(raw, '\0')};
}

}  // namespace dcfs

#endif  // DCFS_TESTONLY_HYPERVISOR_H_
