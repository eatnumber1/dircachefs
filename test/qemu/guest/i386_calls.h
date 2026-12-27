// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_I386_CALLS_H_
#define TEST_QEMU_GUEST_I386_CALLS_H_

#include <cstdint>

namespace dcfs {

// The numbers of i386's system calls. Not beside code that names the native
// ones: <asm/unistd_32.h> gives its own the same names.
struct I386Calls {
  int64_t chown;
  int64_t lchown;
  int64_t fchown;
  int64_t chown32;
  int64_t lchown32;
  int64_t fchown32;
  int64_t fchownat;
  int64_t write;
  int64_t pwrite64;
  int64_t writev;
};
extern const I386Calls kI386Calls;

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_I386_CALLS_H_
