// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// Stand-ins for the kernel's pread(2), pwrite(2) and pwritev2(2) of a file, for
// proofs about programs that call them. Each answers as the kernel answers its
// caller, an errno as a negative number, and says which bytes went where.
//
// harness_io_calls.cc proves over the kernel's own code that whatever the
// kernel answers and leaves is what the stand-in answers and leaves. What these
// files may include: credential_calls.h.
//
// What they assume, and do not check:
// - the descriptor is one of a regular file, open (not with O_PATH), and has
//   O_LARGEFILE, as each has that a 64-bit program opened;
// - the caller's memory is there: `count` bytes, and pwritev2's one iovec. More
//   than the address space holds is no such count;
// - the file system looks at a write by the kernel's common code before any of
//   it is taken (generic_write_checks; ext4, xfs and btrfs do), and syncs it so
//   after (generic_write_sync). NFS syncs in a way of its own;
// - an error of the file system says that it took no byte. That is so of the
//   page cache (mm/filemap.c:generic_perform_write). O_DIRECT can fail with a
//   part of the bytes in the file;
// - pwritev2 has no flag but the four of its proof, and no offset -1, which
//   asks for the descriptor's own position;
// - no security module and no fanotify(7) listener is asked;
// - nobody else changes the file meanwhile.

#ifndef DCFS_TOOLS_KERNEL_PROOF_IO_CALLS_H_
#define DCFS_TOOLS_KERNEL_PROOF_IO_CALLS_H_

#include <cstdint>

namespace dcfs {

// A descriptor and its file.
struct IoFile {
  // How it was opened: to read, to write, and which of O_APPEND, O_DSYNC and
  // O_SYNC it has (fcntl(2)'s F_GETFL).
  bool reads;
  bool writes;
  uint32_t status;
  // stat(2)'s
  int64_t size;
  // chattr(1)'s +a
  bool append_only;
  // Whether each write is synced (chattr(1)'s +S, a mount with "sync").
  bool written_through;
  // Whether it is swap space in use.
  bool swap;
  // The size that no file of its file system can pass.
  int64_t most;
};

// What the file system does with the bytes that it is asked for.
struct IoFate {
  // What it refuses with before it takes or gives a byte: 0 or a negative
  // errno, never -EIOCBQUEUED (include/linux/errno.h, 529), which the kernel
  // stops at for a call that waits. So is `sync_refusal`.
  int64_t refusal;
  // The bytes that it takes or gives, if it is asked for as many.
  uint64_t taken;
  // What the sync of a write that has one is refused with, or 0.
  int64_t sync_refusal;
};

// What a call did: also one that failed, whose sync was refused.
struct IoDone {
  // The bytes of the caller's memory, from its first on, that are the file's
  // from `place` on; or that a read has from there.
  uint64_t bytes;
  int64_t place;
  // Whether those are on the disk (a write's).
  bool synced;
  // Whether the caller got SIGXFSZ.
  bool signalled;
};

int64_t KernelPread(const IoFile &file, uint64_t count, int64_t offset,
                    const IoFate &fate, IoDone &done);

// `limit`: getrlimit(2)'s of RLIMIT_FSIZE.
int64_t KernelPwrite(IoFile &file, uint64_t limit, uint64_t count,
                     int64_t offset, const IoFate &fate, IoDone &done);

// Of one iovec. `flags`: of RWF_DSYNC, RWF_SYNC, RWF_APPEND and RWF_NOAPPEND.
int64_t KernelPwritev2(IoFile &file, uint64_t limit, uint64_t count,
                       int64_t offset, uint32_t flags, const IoFate &fate,
                       IoDone &done);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PROOF_IO_CALLS_H_
