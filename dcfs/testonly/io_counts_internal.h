// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_IO_COUNTS_INTERNAL_H_
#define DCFS_TESTONLY_IO_COUNTS_INTERNAL_H_

// What the libc wraps (io_counts_wraps.cc) and the SQLite VFS shim
// (io_counts_vfs.cc) call to count. The backing's: a call that returned `n`
// bytes (Read, Write) or `result` (Sync, Resize), counted unless muted. The
// cache's: what SQLite's VFS methods were asked (bytes for Read, Write).
#include <sys/types.h>

#include <cstdint>

namespace dcfs {

void IoCountBackingRead(ssize_t n);
void IoCountBackingWrite(ssize_t n);
void IoCountBackingSync(int result);
void IoCountBackingResize(int result);

void IoCountCacheRead(int64_t bytes);
void IoCountCacheWrite(int64_t bytes);
void IoCountCacheSync();
void IoCountCacheResize();

}  // namespace dcfs

#endif  // DCFS_TESTONLY_IO_COUNTS_INTERNAL_H_
