// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// What the proof of the stand-ins for the calls that change attributes
// (harness_attribute_calls.cc) asks of the kernel's code (attribute_glue.c): C,
// which is read with the kernel's headers too, and those have no <stdint.h>.
#ifndef DCFS_TOOLS_KERNEL_PROOF_ATTRIBUTE_GLUE_H_
#define DCFS_TOOLS_KERNEL_PROOF_ATTRIBUTE_GLUE_H_

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include <linux/types.h>
#endif

struct KernelProofTime {
  int64_t seconds;
  int64_t nanoseconds;
};

// The object, its file system and the caller, as attribute_calls.h has them.
// An int32_t is 0 or 1; an int64_t refusal is what is refused with, or 0.
struct KernelProofAttributes {
  uint32_t mode;
  uint32_t owner;
  uint32_t group;
  int64_t size;
  struct KernelProofTime atime;
  struct KernelProofTime mtime;
  struct KernelProofTime ctime;
  int32_t has_capability;
  int32_t immutable;
  int32_t append_only;
  int32_t verity;
  int32_t swap;
  int32_t executed;
  int64_t mount_refusal;
  int64_t largest;
  int64_t earliest;
  int64_t latest;
  int32_t whole_seconds;
  uint32_t fsuid;
  uint32_t fsgid;
  uint32_t other_group;
  int32_t cap_chown;
  int32_t cap_fowner;
  int32_t cap_fsetid;
  int64_t write_refusal;
  uint64_t size_limit;
  int32_t size_signal;
  struct KernelProofTime now;
  int64_t refusal;
  int32_t writable;
};
void kernel_proof_begin(const struct KernelProofAttributes *_Nonnull all);
void kernel_proof_read(struct KernelProofAttributes *_Nonnull all);
// Whether truncate(2) asks the mount before the permission bits in this
// release.
int32_t kernel_proof_truncate_asks_the_mount_first(void);

int64_t kernel_proof_fchmodat2(uint32_t mode, uint32_t flags);
int64_t kernel_proof_fchownat(uint32_t owner, uint32_t group, uint32_t flags);
// Two times, or null.
int64_t kernel_proof_utimensat(const struct KernelProofTime *_Nullable times,
                               uint32_t flags);
int64_t kernel_proof_truncate(int64_t size);
int64_t kernel_proof_ftruncate(int64_t size);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TOOLS_KERNEL_PROOF_ATTRIBUTE_GLUE_H_
