// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// What the proof of the stand-in for statx (harness_stat_calls.cc) asks of the
// kernel's code (stat_glue.c): C, which is read with the kernel's headers too,
// and those have no <stdint.h>.
#ifndef DCFS_TOOLS_KERNEL_PROOF_STAT_GLUE_H_
#define DCFS_TOOLS_KERNEL_PROOF_STAT_GLUE_H_

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include <linux/types.h>
#endif

struct KernelProofTime {
  int64_t seconds;
  uint32_t nanoseconds;
};

// The object, its file system and its mount, as stat_calls.h has them. An
// int32_t is 0 or 1.
struct KernelProofStat {
  uint32_t mode;
  uint32_t links;
  uint32_t owner;
  uint32_t group;
  uint64_t number;
  uint64_t size;
  uint64_t blocks;
  uint32_t block_size;
  struct KernelProofTime atime;
  struct KernelProofTime btime;
  struct KernelProofTime ctime;
  struct KernelProofTime mtime;
  // As the kernel has them, in one number.
  uint32_t device;
  uint32_t rdev;
  int32_t automount;
  int32_t verity;
  int32_t without_atime;
  uint32_t told;
  uint64_t attributes;
  uint64_t known_attributes;
  uint32_t mount_number;
  uint64_t unique_mount_number;
  int32_t is_mount_root;
  // What the file system refuses with, or 0.
  int64_t refusal;
};
void kernel_proof_begin(const struct KernelProofStat *_Nonnull all);
uint32_t kernel_proof_major(uint32_t device);
uint32_t kernel_proof_minor(uint32_t device);

// `path` ends with a NUL. `to` has room for a struct statx.
int64_t kernel_proof_statx(const void *_Nonnull path, uint32_t flags,
                           uint32_t mask, void *_Nonnull to);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TOOLS_KERNEL_PROOF_STAT_GLUE_H_
