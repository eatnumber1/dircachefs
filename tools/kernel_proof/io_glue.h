// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// What the proof of the stand-ins for reads and writes (harness_io_calls.cc)
// asks of the kernel's code (io_glue.c): C, which is read with the kernel's
// headers too, and those have no <stdint.h>.
#ifndef DCFS_TOOLS_KERNEL_PROOF_IO_GLUE_H_
#define DCFS_TOOLS_KERNEL_PROOF_IO_GLUE_H_

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include <linux/types.h>
#endif

// The descriptor, its file, the caller's RLIMIT_FSIZE and what the file system
// does, as io_calls.h has them. An int32_t is 0 or 1.
struct KernelProofIo {
  int32_t reads;
  int32_t writes;
  uint32_t status;
  int64_t size;
  int32_t append_only;
  int32_t written_through;
  int32_t swap;
  int64_t most;
  uint64_t limit;
  int64_t refusal;
  uint64_t taken;
  int64_t sync_refusal;
};

// What a call did, and the file's size after it.
struct KernelProofIoDone {
  uint64_t bytes;
  int64_t place;
  // Whether the bytes are the caller's, from the first on.
  int32_t of_the_caller;
  // Whether a sync of all of the bytes was asked for, and answered 0; and
  // whether it was one of the data alone.
  int32_t synced;
  int32_t data_alone;
  int32_t signalled;
  int64_t size;
};

void kernel_proof_begin(const struct KernelProofIo *_Nonnull all);
int64_t kernel_proof_pread(uint64_t count, int64_t offset);
int64_t kernel_proof_pwrite(uint64_t count, int64_t offset);
int64_t kernel_proof_pwritev2(uint64_t count, int64_t offset, uint32_t flags);
void kernel_proof_read(struct KernelProofIoDone *_Nonnull all);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TOOLS_KERNEL_PROOF_IO_GLUE_H_
