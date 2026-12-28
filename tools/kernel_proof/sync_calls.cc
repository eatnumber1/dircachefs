// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
#include "tools/kernel_proof/sync_calls.h"

#include <linux/fs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace dcfs {
namespace {

// lib/errseq.c:errseq_set
void Record(LateErrors &errors, int64_t error) {
  if (error == 0) return;
  errors.last = error;
  errors.told = false;
  for (bool &owed : errors.owed) owed = true;
}

// lib/errseq.c:errseq_check_and_advance
int64_t Look(LateErrors &errors, size_t descriptor) {
  if (!errors.owed[descriptor]) return 0;
  errors.owed[descriptor] = false;
  errors.told = true;
  return errors.last;
}

// Whether the bytes from `offset` on are ones that a file can have.
bool IsRange(int64_t offset, int64_t length) {
  int64_t end = 0;
  return !__builtin_add_overflow(offset, length, &end) && offset >= 0 &&
         length >= 0;
}

}  // namespace

// include/linux/pagemap.h:mapping_set_error
void KernelWriteFails(SyncState &state, const WriteFate &fate) {
  Record(state.file, fate.file_error);
  Record(state.filesystem, fate.filesystem_error);
}

// fs/open.c:do_dentry_open, lib/errseq.c:errseq_sample
void KernelOpens(SyncState &state, size_t descriptor) {
  for (LateErrors *errors : {&state.file, &state.filesystem}) {
    errors->owed[descriptor] = errors->last != 0 && !errors->told;
  }
}

// fs/sync.c:do_fsync, and of the file system fs/libfs.c:generic_file_fsync
// (simple_fsync from 7.0 on), mm/filemap.c:file_write_and_wait_range
int64_t KernelFsync(SyncState &state, size_t descriptor, const WriteFate &pages,
                    const WriteFate &inode, const WriteFate &flush) {
  for (const WriteFate *fate : {&pages, &inode}) {
    KernelWriteFails(state, *fate);
    int64_t told = Look(state.file, descriptor);
    if (fate->refusal != 0) return fate->refusal;
    if (told != 0) return told;
  }
  KernelWriteFails(state, flush);
  return flush.refusal;
}

// fs/sync.c:SYSCALL_DEFINE1(syncfs) and sync_filesystem
int64_t KernelSyncfs(SyncState &state, size_t descriptor,
                     const WriteFate &fate) {
  if (state.read_only) return Look(state.filesystem, descriptor);
  KernelWriteFails(state, fate);
  int64_t told = Look(state.filesystem, descriptor);
  return fate.refusal != 0 ? fate.refusal : told;
}

// fs/sync.c:sync_file_range, mm/filemap.c:file_fdatawait_range
int64_t KernelSyncFileRange(SyncState &state, size_t descriptor, int64_t offset,
                            int64_t length, uint32_t flags,
                            const WriteFate &waiting,
                            const WriteFate &writing) {
  constexpr uint32_t kKnown = SYNC_FILE_RANGE_WAIT_BEFORE |
                              SYNC_FILE_RANGE_WRITE |
                              SYNC_FILE_RANGE_WAIT_AFTER;
  if ((flags & ~kKnown) != 0 || !IsRange(offset, length)) return -EINVAL;
  if ((flags & SYNC_FILE_RANGE_WAIT_BEFORE) != 0) {
    KernelWriteFails(state, waiting);
    int64_t told = Look(state.file, descriptor);
    if (told != 0) return told;
  }
  KernelWriteFails(state, writing);
  if (writing.refusal != 0) return writing.refusal;
  if ((flags & SYNC_FILE_RANGE_WAIT_AFTER) == 0) return 0;
  return Look(state.file, descriptor);
}

}  // namespace dcfs
