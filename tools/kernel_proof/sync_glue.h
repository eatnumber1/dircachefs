// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// What the proof of the stand-ins for the calls that write out
// (harness_sync_calls.cc) asks of the kernel's code (sync_glue.c): C, which is
// read with the kernel's headers too, and those have no <stdint.h>.
#ifndef DCFS_TOOLS_KERNEL_PROOF_SYNC_GLUE_H_
#define DCFS_TOOLS_KERNEL_PROOF_SYNC_GLUE_H_

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include <linux/types.h>
#endif

// One file, open twice, with the descriptors 0 and 1 (kSyncDescriptors), as the
// kernel's records of late errors have it (errseq_t).
struct KernelProofErrors {
  uint32_t of_file;
  uint32_t of_filesystem;
  uint32_t file_seen[2];
  uint32_t filesystem_seen[2];
};
void kernel_proof_begin(const struct KernelProofErrors *_Nonnull errors,
                        int32_t read_only);
void kernel_proof_read(struct KernelProofErrors *_Nonnull errors);

// What went wrong in a part of a call, below the code that is proved: the last
// late errors that were recorded, of the file and of the file system, and the
// first answer of a step that was not 0.
struct KernelProofFate {
  int64_t file_error;
  int64_t filesystem_error;
  int64_t refusal;
};
// The parts of a call. fsync has the pages, the inode and the disk;
// sync_file_range, the wait before all else (SYNC_FILE_RANGE_WAIT_BEFORE) and
// the rest; the others only the first.
struct KernelProofFates {
  struct KernelProofFate first;
  struct KernelProofFate second;
  struct KernelProofFate third;
  // Whether any step was asked for.
  int32_t asked;
};
void kernel_proof_fates(struct KernelProofFates *_Nonnull fates);
// Whether, since the start, the file's data and what is needed to read it were
// written; the rest of its metadata too; and all that the file system has.
int32_t kernel_proof_data_written(void);
int32_t kernel_proof_file_written(void);
int32_t kernel_proof_filesystem_written(void);

// A step without a call: a write that nobody waits for. It has no answer.
void kernel_proof_write(void);
// What an open does with the records of errors.
void kernel_proof_open(int64_t descriptor);

// The calls, entered as from the system call table: every number a long.
int64_t kernel_proof_fsync(int64_t descriptor);
int64_t kernel_proof_fdatasync(int64_t descriptor);
int64_t kernel_proof_syncfs(int64_t descriptor);
int64_t kernel_proof_sync_file_range(int64_t descriptor, int64_t offset,
                                     int64_t length, int64_t flags);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TOOLS_KERNEL_PROOF_SYNC_GLUE_H_
