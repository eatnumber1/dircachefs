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
  // The power goes as this sync since NoteWrites begins (from 0), before the
  // disk has any of it. The program does not notice: what it does from then on
  // is as if undone (LosePower).
  int64_t cut_at_sync = std::numeric_limits<int64_t>::max();
  // The first of the writes to that file since its last sync that the disk then
  // lacks (from 0). It has all of those before it.
  uint64_t lost = 0;
  // Of that one it has any bytes, and not its first half or nothing.
  bool lost_is_any = false;
  // This sync since NoteWrites says EIO, and does nothing.
  int64_t fail_at_sync = std::numeric_limits<int64_t>::max();
  // The syncs since NoteWrites, and the writes that were not synced when the
  // power went.
  int64_t syncs = 0;
  uint64_t unsynced_writes = 0;
};

extern OsGhost g_os;

// Whether each file has been synced since the last write to it while `armed`.
// (One through a mapping does not count: only the index of the log has any,
// which SQLite makes again after a crash.)
bool AllSynced();

// From here on the writes are kept apart, each until its file is synced.
void NoteWrites();

// The files are as the disk has them if the power went when `cut_at_sync` says,
// or else now, and the index of the log is gone. Where a write after the one
// numbered `lost` was, the disk has any bytes: so any of them, or of their
// sectors, may be there, in any combination. The file ends as if none of them
// were there, or all. Writes to two files that are both not synced fail the
// check `two-files-not-synced`.
void LosePower();

}  // namespace dcfs

#endif  // TOOLS_SQLITE_PROOF_PROOF_ONLY_OS_GHOST_H_
