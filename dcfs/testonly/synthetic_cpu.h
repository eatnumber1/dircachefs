// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The CPU a program sees by cpuid, in one line: under valgrind it is the
// synthetic CPU valgrind answers with (row F1640), which glibc picks its
// string functions by.
#ifndef DCFS_TESTONLY_SYNTHETIC_CPU_H_
#define DCFS_TESTONLY_SYNTHETIC_CPU_H_

#include <string>

namespace dcfs {

// The brand string, the feature words of leaf 1 (eax, ecx, edx) and of leaf 7
// (ebx, ecx, edx), as `BRAND leaf1=EAX,ECX,EDX leaf7=EBX,ECX,EDX` in hex.
std::string SyntheticCpu();

}  // namespace dcfs

#endif  // DCFS_TESTONLY_SYNTHETIC_CPU_H_
