// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// What the proof of the stand-in for openat (harness_open_calls.cc) asks of the
// kernel's code (open_glue.c): C, which is read with the kernel's headers too,
// and those have no <stdint.h>.
#ifndef DCFS_TOOLS_KERNEL_PROOF_OPEN_GLUE_H_
#define DCFS_TOOLS_KERNEL_PROOF_OPEN_GLUE_H_

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include <linux/types.h>
#endif

// The object, its file system and the caller, as open_calls.h has them. An
// int32_t is 0 or 1, but for `writers`; an int64_t refusal is what is refused
// with, or 0.
struct KernelProofOpen {
  uint32_t mode;
  uint32_t owner;
  uint32_t group;
  int32_t immutable;
  int32_t append_only;
  int32_t writers;
  int32_t read_only;
  int64_t mount_refusal;
  int32_t no_devices;
  uint32_t fsuid;
  uint32_t fsgid;
  uint32_t other_group;
  int32_t cap_dac_override;
  int32_t cap_dac_read_search;
  int32_t cap_fowner;
  int32_t no_descriptor;
  int64_t refusal;
  int32_t direct;
  int64_t truncate_refusal;
};

// What a call left: the file that descriptor 0 stands for, and the object.
struct KernelProofOpened {
  int32_t open;
  uint32_t status;
  int32_t reads;
  int32_t writes;
  int32_t path_only;
  int32_t close_on_exec;
  int32_t truncated;
  int32_t writers;
};

void kernel_proof_begin(const struct KernelProofOpen *_Nonnull all);
int64_t kernel_proof_openat(uint32_t flags, uint32_t mode);
void kernel_proof_read(struct KernelProofOpened *_Nonnull all);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TOOLS_KERNEL_PROOF_OPEN_GLUE_H_
