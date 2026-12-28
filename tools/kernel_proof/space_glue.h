// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// What the proof of the stand-ins for fallocate and copy_file_range
// (harness_space_calls.cc) asks of the kernel's code (space_glue.c): C, which
// is read with the kernel's headers too, and those have no <stdint.h>.
#ifndef DCFS_TOOLS_KERNEL_PROOF_SPACE_GLUE_H_
#define DCFS_TOOLS_KERNEL_PROOF_SPACE_GLUE_H_

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include <linux/types.h>
#endif

// As space_calls.h has them. An int32_t is 0 or 1.
struct KernelProofSpaceFile {
  int32_t reads;
  int32_t writes;
  int32_t appends;
  int64_t size;
  int32_t append_only;
  int32_t immutable;
  int32_t swap;
  int64_t most;
};

struct KernelProofSpace {
  // The file that is copied from, and the one that is written.
  struct KernelProofSpaceFile in;
  struct KernelProofSpaceFile out;
  // The numbers of CopyFrom and CopyWay.
  uint32_t where;
  uint32_t way;
  int32_t allocates;
  uint64_t limit;
  int64_t refusal;
  uint64_t taken;
  int64_t shared;
};

// What the file system was asked for, and the size of `out` after it.
struct KernelProofSpaceDone {
  int32_t allocations;
  int32_t mode;
  int64_t offset;
  int64_t length;
  uint64_t bytes;
  int64_t from;
  int64_t to;
  int32_t shared;
  // Whether each file was the right one.
  int32_t of_the_files;
  int32_t signalled;
  int64_t size;
};

void kernel_proof_begin(const struct KernelProofSpace *_Nonnull all);
int64_t kernel_proof_fallocate(int32_t mode, int64_t offset, int64_t length);
int64_t kernel_proof_copy_file_range(int64_t from, int64_t to, uint64_t count,
                                     uint32_t flags);
void kernel_proof_read(struct KernelProofSpaceDone *_Nonnull all);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TOOLS_KERNEL_PROOF_SPACE_GLUE_H_
