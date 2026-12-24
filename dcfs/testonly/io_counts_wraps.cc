// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The libc calls of io_counts.h, as `-Wl,--wrap=NAME` names them: each
// __wrap_NAME makes the real call and counts it. Linked only into the
// testonly checking daemon, with IO_COUNTS_WRAPS (dcfs/BUILD.bazel).
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <sys/types.h>

#include <cstddef>

#include "absl/base/nullability.h"
#include "dcfs/testonly/io_counts_internal.h"

// The libc calls, as `-Wl,--wrap=NAME` names them: each __wrap_NAME makes the
// real call and counts it.
extern "C" {
// The linker fixes the names `--wrap` makes: __real_NAME and __wrap_NAME.
// NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
ssize_t __real_pread(int fd, void *buf, size_t count, off_t offset);
ssize_t __real_pread64(int fd, void *buf, size_t count, off_t offset);
ssize_t __real_preadv(int fd, const struct iovec *iov, int iovcnt,
                      off_t offset);
ssize_t __real_pwrite(int fd, const void *buf, size_t count, off_t offset);
ssize_t __real_pwrite64(int fd, const void *buf, size_t count, off_t offset);
ssize_t __real_pwritev(int fd, const struct iovec *iov, int iovcnt,
                       off_t offset);
// pwritev2 is pwritev64v2 under _FILE_OFFSET_BITS=64, as pwrite is pwrite64.
ssize_t __real_pwritev64v2(int fd, const struct iovec *absl_nonnull iov,
                           int iovcnt, off_t offset, int flags);
int __real_fsync(int fd);
int __real_fdatasync(int fd);
int __real_syncfs(int fd);
int __real_ftruncate(int fd, off_t length);
int __real_fallocate(int fd, int mode, off_t offset, off_t len);
ssize_t __real_copy_file_range(int fd_in, off_t *off_in, int fd_out,
                               off_t *off_out, size_t len, unsigned flags);
// The prototype of each function the linker calls instead.
decltype(__real_pread) __wrap_pread;
decltype(__real_pread64) __wrap_pread64;
decltype(__real_preadv) __wrap_preadv;
decltype(__real_pwrite) __wrap_pwrite;
decltype(__real_pwrite64) __wrap_pwrite64;
decltype(__real_pwritev) __wrap_pwritev;
decltype(__real_pwritev64v2) __wrap_pwritev64v2;
decltype(__real_fsync) __wrap_fsync;
decltype(__real_fdatasync) __wrap_fdatasync;
decltype(__real_syncfs) __wrap_syncfs;
decltype(__real_ftruncate) __wrap_ftruncate;
decltype(__real_fallocate) __wrap_fallocate;
decltype(__real_copy_file_range) __wrap_copy_file_range;
// NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
}

extern "C" {
// The linker fixes the names `--wrap` makes: __real_NAME and __wrap_NAME.
// NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
ssize_t __wrap_pread(int fd, void *buf, size_t count, off_t offset) {
  ssize_t n = __real_pread(fd, buf, count, offset);
  dcfs::IoCountBackingRead(n);
  return n;
}
ssize_t __wrap_pread64(int fd, void *buf, size_t count, off_t offset) {
  ssize_t n = __real_pread64(fd, buf, count, offset);
  dcfs::IoCountBackingRead(n);
  return n;
}
ssize_t __wrap_preadv(int fd, const struct iovec *iov, int iovcnt,
                      off_t offset) {
  ssize_t n = __real_preadv(fd, iov, iovcnt, offset);
  dcfs::IoCountBackingRead(n);
  return n;
}
ssize_t __wrap_pwrite(int fd, const void *buf, size_t count, off_t offset) {
  ssize_t n = __real_pwrite(fd, buf, count, offset);
  dcfs::IoCountBackingWrite(n);
  return n;
}
ssize_t __wrap_pwrite64(int fd, const void *buf, size_t count, off_t offset) {
  ssize_t n = __real_pwrite64(fd, buf, count, offset);
  dcfs::IoCountBackingWrite(n);
  return n;
}
ssize_t __wrap_pwritev(int fd, const struct iovec *iov, int iovcnt,
                       off_t offset) {
  ssize_t n = __real_pwritev(fd, iov, iovcnt, offset);
  dcfs::IoCountBackingWrite(n);
  return n;
}
ssize_t __wrap_pwritev64v2(int fd, const struct iovec *absl_nonnull iov,
                           int iovcnt, off_t offset, int flags) {
  ssize_t n = __real_pwritev64v2(fd, iov, iovcnt, offset, flags);
  dcfs::IoCountBackingWrite(n);
  return n;
}
int __wrap_fsync(int fd) {
  int r = __real_fsync(fd);
  dcfs::IoCountBackingSync(r);
  return r;
}
int __wrap_fdatasync(int fd) {
  int r = __real_fdatasync(fd);
  dcfs::IoCountBackingSync(r);
  return r;
}
int __wrap_syncfs(int fd) {
  int r = __real_syncfs(fd);
  dcfs::IoCountBackingSync(r);
  return r;
}
int __wrap_ftruncate(int fd, off_t length) {
  int r = __real_ftruncate(fd, length);
  dcfs::IoCountBackingResize(r);
  return r;
}
int __wrap_fallocate(int fd, int mode, off_t offset, off_t len) {
  int r = __real_fallocate(fd, mode, offset, len);
  dcfs::IoCountBackingResize(r);
  return r;
}
ssize_t __wrap_copy_file_range(int fd_in, off_t *off_in, int fd_out,
                               off_t *off_out, size_t len, unsigned flags) {
  ssize_t n =
      __real_copy_file_range(fd_in, off_in, fd_out, off_out, len, flags);
  dcfs::IoCountBackingRead(n);
  dcfs::IoCountBackingWrite(n);
  return n;
}
// NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
}
