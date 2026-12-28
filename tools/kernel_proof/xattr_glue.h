// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// What the proof of the stand-ins for the calls on extended attributes
// (harness_xattr_calls.cc) asks of the kernel's code (xattr_glue.c): C, which
// is read with the kernel's headers too, and those have no <stdint.h>.
#ifndef DCFS_TOOLS_KERNEL_PROOF_XATTR_GLUE_H_
#define DCFS_TOOLS_KERNEL_PROOF_XATTR_GLUE_H_

#ifdef __cplusplus
#include <cstdint>

extern "C" {
#else
#include <linux/types.h>
#endif

// A value or a list: its length and its first two bytes (kXattrBytes).
struct KernelProofBytes {
  uint64_t length;
  char first[2];
};

// The object, its file system and the caller. An int32_t is 0 or 1; an int64_t
// is what is refused with, or 0.
struct KernelProofXattrs {
  uint32_t mode;
  int32_t immutable;
  int32_t append_only;
  int64_t mount_refusal;
  int32_t has_xattrs;
  int32_t has_prefix;
  int32_t there;
  struct KernelProofBytes value;
  struct KernelProofBytes names;
  int32_t admin;
  int32_t owner;
  int64_t read_refusal;
  int64_t write_refusal;
  int32_t no_memory;
  int64_t refusal;
};
// The xattr that is named is `prefix` and then `rest`; without one of the
// kernel's prefixes, `prefix` is "". Each ends with a NUL.
void kernel_proof_begin(const struct KernelProofXattrs *_Nonnull xattrs,
                        const void *_Nonnull prefix, const void *_Nonnull rest);
void kernel_proof_read(struct KernelProofXattrs *_Nonnull xattrs);
// Whether a socket may have "user." xattrs in this release.
int32_t kernel_proof_sockets_have_users(void);

// The calls, by a descriptor. The addresses are the caller's: a name's NUL is
// there, and `value` has two bytes, whatever `size` says.
int64_t kernel_proof_getxattr(const void *_Nonnull name, void *_Nonnull value,
                              uint64_t size);
int64_t kernel_proof_setxattr(const void *_Nonnull name,
                              const void *_Nonnull value, uint64_t size,
                              uint32_t flags);
int64_t kernel_proof_removexattr(const void *_Nonnull name);
int64_t kernel_proof_listxattr(void *_Nonnull names, uint64_t size);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TOOLS_KERNEL_PROOF_XATTR_GLUE_H_
