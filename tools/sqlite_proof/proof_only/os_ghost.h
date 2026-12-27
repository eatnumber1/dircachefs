// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_SQLITE_PROOF_PROOF_ONLY_OS_GHOST_H_
#define TOOLS_SQLITE_PROOF_PROOF_ONLY_OS_GHOST_H_

#include <cstdint>

namespace dcfs {

// What a harness says to the system calls of os_stubs.cc, and reads of them.
// While `armed`, each read, write, truncation, sync and lock of a file is
// counted, and the one numbered `fail_at` (from 0) does nothing and says EIO,
// or ENOMEM if `no_memory`.
struct OsGhost {
  bool armed = false;
  bool failed = false;
  int64_t calls = 0;
  int64_t fail_at = 0;
  bool no_memory = false;
};

extern OsGhost g_os;

}  // namespace dcfs

#endif  // TOOLS_SQLITE_PROOF_PROOF_ONLY_OS_GHOST_H_
