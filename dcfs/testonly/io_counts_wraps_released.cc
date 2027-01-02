// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The libc call that only a release makes (io_counts_wraps.cc has the others):
// its _FORTIFY_SOURCE makes a pread into a buffer of known size this one, which
// aborts if `count` is more than `size`. Without it a release's checking daemon
// counted no read of the backing.
#include <sys/types.h>

#include <cstddef>

#include "absl/base/nullability.h"
#include "dcfs/testonly/io_counts_internal.h"

extern "C" {
// The linker and glibc fix the names.
// NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
ssize_t __real___pread64_chk(int fd, void *absl_nonnull buf, size_t count,
                             off_t offset, size_t size);
decltype(__real___pread64_chk) __wrap___pread64_chk;
ssize_t __wrap___pread64_chk(int fd, void *absl_nonnull buf, size_t count,
                             off_t offset, size_t size) {
  ssize_t n = __real___pread64_chk(fd, buf, count, offset, size);
  dcfs::IoCountBackingRead(n);
  return n;
}
// NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
}
