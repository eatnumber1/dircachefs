// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// What the proof of the stand-ins for the calls on names
// (harness_name_calls.cc) asks of the kernel's code (name_glue.c): C, which is
// read with the kernel's headers too, and those have no <stdint.h>.
#ifndef DCFS_TOOLS_KERNEL_PROOF_NAME_GLUE_H_
#define DCFS_TOOLS_KERNEL_PROOF_NAME_GLUE_H_

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include <linux/types.h>
#endif

// Starts the kernel's file system code, with an empty ramfs at "/".
void kernel_proof_boot(void);
// From here on an allocation may be refused, each time as the prover likes.
void kernel_proof_may_refuse(void);
// Whether one was.
int32_t kernel_proof_refused(void);

// What the file system holds, read from its own records and not by a call. An
// object is a number that stays its own, 0 for none, also once it is removed.
uint64_t kernel_proof_root(void);
// The object at a name of one letter.
uint64_t kernel_proof_object_in(uint64_t directory, const void *_Nonnull name);
uint32_t kernel_proof_names_in(uint64_t object);
uint32_t kernel_proof_links(uint64_t object);
uint32_t kernel_proof_mode(uint64_t object);
// The object that a descriptor is open on.
uint64_t kernel_proof_opened(int64_t descriptor);

// The calls, entered as from the system call table: every number a long.
int64_t kernel_proof_openat(int64_t directory, const void *_Nonnull path,
                            int64_t flags, int64_t mode);
int64_t kernel_proof_mkdirat(int64_t directory, const void *_Nonnull path,
                             int64_t mode);
int64_t kernel_proof_mknodat(int64_t directory, const void *_Nonnull path,
                             int64_t mode, int64_t device);
int64_t kernel_proof_symlinkat(const void *_Nonnull target, int64_t directory,
                               const void *_Nonnull path);
int64_t kernel_proof_linkat(int64_t from, const void *_Nonnull path, int64_t to,
                            const void *_Nonnull name, int64_t flags);
int64_t kernel_proof_unlinkat(int64_t directory, const void *_Nonnull path,
                              int64_t flags);
int64_t kernel_proof_renameat2(int64_t from, const void *_Nonnull path,
                               int64_t to, const void *_Nonnull name,
                               int64_t flags);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TOOLS_KERNEL_PROOF_NAME_GLUE_H_
