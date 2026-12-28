// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_SQLITE_PROOF_PROOF_ONLY_OS_GHOST_H_
#define TOOLS_SQLITE_PROOF_PROOF_ONLY_OS_GHOST_H_

#include <cstdint>
#include <limits>

namespace dcfs {

// What a harness says to the system calls of os_stubs.cc, and reads of them.
// While `armed`, each read, write, truncation, sync and lock of a file is
// counted, and the one numbered `fail_at` (from 0) does nothing and says EIO,
// ENOMEM if `no_memory`, or EAGAIN if `not_now`. None does until a harness sets
// it.
struct OsGhost {
  bool armed = false;
  bool failed = false;
  int64_t calls = 0;
  int64_t fail_at = std::numeric_limits<int64_t>::max();
  bool no_memory = false;
  bool not_now = false;
  // The call that failed was to give back an exclusive lock on a read mark of
  // the log's index. SQLite ignores that, and counts the lock as held: no
  // connection of the process reads any more.
  bool mark_kept_locked = false;
};

extern OsGhost g_os;

// Whether each file has been synced since the last write to it while `armed`.
// (One through a mapping does not count: only the index of the log has any,
// which SQLite makes again after a crash.)
bool AllSynced();

}  // namespace dcfs

#endif  // TOOLS_SQLITE_PROOF_PROOF_ONLY_OS_GHOST_H_
