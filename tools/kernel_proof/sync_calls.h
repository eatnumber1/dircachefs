// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// Stand-ins for the kernel's calls that write out what was changed (fsync,
// fdatasync, syncfs, sync_file_range), for proofs about programs that make
// them: which errors of the disk each tells, to which descriptor, and how
// often. Each answers as the kernel answers its caller, an errno as a negative
// number.
//
// harness_sync_calls.cc proves over the kernel's own code that whatever the
// kernel answers and leaves is what the stand-in answers and leaves.
// What these files may include: credential_calls.h.
//
// What they assume, and do not check:
// - the file is a regular one, on a file system that has an fsync, and each
//   descriptor of a SyncState is open on it, and not by O_PATH;
// - no more than half a million errors, each told to somebody, come between two
//   looks of one descriptor (lib/errseq.c counts them in 19 bits, and starts
//   again after the last).
//
// An answer of 0 says nothing of a write that failed before, if this descriptor
// was told of it, or if somebody was before this descriptor was opened: the
// kernel does not write that data again.

#ifndef DCFS_TOOLS_KERNEL_PROOF_SYNC_CALLS_H_
#define DCFS_TOOLS_KERNEL_PROOF_SYNC_CALLS_H_

#include <array>
#include <cstddef>
#include <cstdint>

namespace dcfs {

inline constexpr size_t kSyncDescriptors = 2;

// The errors of writes that the kernel made later than the caller asked.
struct LateErrors {
  // The last one, an errno as a negative number, or 0: there was none. Only it
  // is ever told: one that came before it is lost.
  int64_t last;
  // Whether some descriptor was told of it.
  bool told;
  // Whether a descriptor's next look finds an error.
  std::array<bool, kSyncDescriptors> owed;
};

struct SyncState {
  // Of the file's data, which fsync, fdatasync and sync_file_range tell.
  LateErrors file;
  // Of any file's data on the file system, which syncfs tells.
  LateErrors filesystem;
  bool read_only;
};

// What goes wrong while a call writes; a 0 is nothing. The errors are the last
// that came, of the file's data and of any on the file system (one of the file
// is both).
struct WriteFate {
  int64_t file_error;
  int64_t filesystem_error;
  // The answer of the first step that did not succeed.
  int64_t refusal;
};

// A write that nobody waits for fails: with `file_error` of the file, or
// another file's. `fate.refusal` is nobody's.
void KernelWriteFails(SyncState &state, const WriteFate &fate);
// The descriptor is opened anew. It is owed an error from before if nobody was
// told of that yet.
void KernelOpens(SyncState &state, size_t descriptor);

// fsync, and fdatasync, which leaves out only metadata that is not needed to
// read the data. If it answers 0, every step was done. `pages`, `inode` and
// `flush` are what goes wrong while it writes each: it looks for late errors
// after the first and after the second, so one that comes later is still owed,
// also where the answer is 0.
int64_t KernelFsync(SyncState &state, size_t descriptor, const WriteFate &pages,
                    const WriteFate &inode, const WriteFate &flush);
// syncfs. If it answers 0, every step was done, but on a read-only file system,
// where it asks for none.
int64_t KernelSyncfs(SyncState &state, size_t descriptor,
                     const WriteFate &fate);
// sync_file_range. `waiting` is what goes wrong while it waits for the writes
// that were under way (SYNC_FILE_RANGE_WAIT_BEFORE), and has no refusal;
// `writing`, after that.
int64_t KernelSyncFileRange(SyncState &state, size_t descriptor, int64_t offset,
                            int64_t length, uint32_t flags,
                            const WriteFate &waiting, const WriteFate &writing);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PROOF_SYNC_CALLS_H_
