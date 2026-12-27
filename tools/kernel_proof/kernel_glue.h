// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// What the proof of the stand-ins (harness_credential_calls.cc) asks of the
// kernel's code (kernel_glue.c): C, which is read
// with the kernel's headers too, and those have no <stdint.h>.
#ifndef DCFS_TOOLS_KERNEL_PROOF_KERNEL_GLUE_H_
#define DCFS_TOOLS_KERNEL_PROOF_KERNEL_GLUE_H_

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include <linux/types.h>
#endif

// The credentials of the kernel's current task that its calls read or change.
struct KernelProofThread {
  uint32_t fsuid;
  uint32_t fsgid;
  uint32_t group_count;
  uint32_t group;
  uint32_t umask;
  uint64_t effective;
  uint64_t permitted;
  // What no call here changes, 1 if it is as the boot left it.
  int32_t rest_unchanged;
};

// The boot task, which is root's, with these credentials. From here on an
// allocation may be refused, each time as the prover likes.
void kernel_proof_begin(const struct KernelProofThread *_Nonnull thread);
void kernel_proof_read(struct KernelProofThread *_Nonnull thread);
// Whether an allocation was refused.
int32_t kernel_proof_refused(void);

// The calls, entered as from the system call table: every argument a long.
int64_t kernel_proof_setfsuid(int64_t uid);
int64_t kernel_proof_setfsgid(int64_t gid);
int64_t kernel_proof_setgroups(int64_t count, const void *_Nonnull groups);
int64_t kernel_proof_getgroups(int64_t size, void *_Nullable groups);
int64_t kernel_proof_umask(int64_t mask);
int64_t kernel_proof_capget(void *_Nonnull header, void *_Nonnull data);
int64_t kernel_proof_capset(void *_Nonnull header, const void *_Nonnull data);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TOOLS_KERNEL_PROOF_KERNEL_GLUE_H_
