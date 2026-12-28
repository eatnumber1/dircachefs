// SPDX-License-Identifier: GPL-2.0-only
// What a glue whose kernel has ERROR_POINTER_EDITS (kernel_bitcode.bzl) defines
// for them: each such glue is one C file, which includes this.
#ifndef DCFS_TOOLS_KERNEL_PROOF_ERROR_POINTERS_H_
#define DCFS_TOOLS_KERNEL_PROOF_ERROR_POINTERS_H_

#include <linux/err.h>
#include <linux/types.h>

extern s64 crucible_int64_t(const char *name);

/* A pointer that is an errno (ERR_PTR) is a number at the end of the address
 * space, and the prover compares no pointer with a number but 0. So here it is
 * a pointer into this array (ERROR_POINTER_EDITS in kernel_bitcode.bzl has the
 * kernel call these three). No file defines the array: to read or write there
 * ends the proof with an error, as it would end the kernel.
 */
extern const char errors[MAX_ERRNO + 1];

void *kernel_proof_error(long error) {
  if (error < 0 && error >= -MAX_ERRNO) return (void *)&errors[-error];
  return (void *)error;
}
bool kernel_proof_is_error(const void *pointer) {
  static const char no_error;
  /* Only another address can be compared with one. */
  const char *at = pointer ? pointer : &no_error;

  return at >= errors && at <= errors + MAX_ERRNO;
}
/* The kernel asks for the errno of an address too, before it looks whether it
 * is one: that is any number.
 */
long kernel_proof_error_of(const void *pointer) {
  if (!pointer) return 0;
  if (kernel_proof_is_error(pointer)) return errors - (const char *)pointer;
  return crucible_int64_t("errno-of-an-address");
}

#endif  // DCFS_TOOLS_KERNEL_PROOF_ERROR_POINTERS_H_
