// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/i386_calls.h"

#include <asm/unistd_32.h>

namespace dcfs {

const I386Calls kI386Calls = {
    .chown = __NR_chown,
    .lchown = __NR_lchown,
    .fchown = __NR_fchown,
    .chown32 = __NR_chown32,
    .lchown32 = __NR_lchown32,
    .fchown32 = __NR_fchown32,
    .fchownat = __NR_fchownat,
    .write = __NR_write,
    .pwrite64 = __NR_pwrite64,
    .writev = __NR_writev,
};

}  // namespace dcfs
