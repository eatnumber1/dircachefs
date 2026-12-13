// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The backing filesystem's door-guarded syscalls (docs/style.md 1.6b, 1.8):
// each is `RETURN_IF_ERROR(BackingDoor())` and then the thin call of the same
// name in dcfs::syscalls, so a poisoned door (backing_door.h) refuses every
// one. A library of its own, not backing.h: file_handle and device_id, which
// backing depends on, call them. Which targets may depend on it is the golden
// dcfs/backing_syscalls_users.txt.
#ifndef DCFS_BACKING_SYSCALLS_H_
#define DCFS_BACKING_SYSCALLS_H_

#include <fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <time.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_door.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs::backing {

absl::StatusOr<size_t> Read(const FileDescriptor &fd, void *buf, size_t count);

// readv(2): the bytes read into `iovcnt` iovecs; 0 at the end.
absl::StatusOr<size_t> Readv(const FileDescriptor &fd, const struct iovec *iov,
                             int iovcnt);

// O_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> Openat(DirFd dirfd, std::string_view pathname,
                                      int flags = 0, mode_t mode = 0);

absl::StatusOr<struct statvfs> Fstatvfs(const FileDescriptor &fd);
absl::StatusOr<struct stat> Fstat(const FileDescriptor &fd);
absl::StatusOr<struct stat> Fstatat(DirFd dirfd, std::string_view pathname,
                                    int flags = 0);

absl::Status NameToHandleAt(DirFd dirfd, std::string_view pathname,
                            file_handle &handle, int &mount_id, int flags = 0);

// O_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> OpenByHandleAt(const FileDescriptor &mount_fd,
                                              const file_handle &handle,
                                              int flags = 0);

// ioctl(2), the request and its arguments passed on as they are.
absl::StatusOr<int> Ioctl(const FileDescriptor &fd, uint64_t request,
                          auto &&...args) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::ioctl(fd, request, std::forward<decltype(args)>(args)...);
}

absl::StatusOr<ssize_t> Getdents64(const FileDescriptor &fd, void *dirp,
                                   size_t count);

// lseek(2)'s whence values for the next data and the next hole: what
// callers of Lseek ask for, named here so that they need not each include the
// header that defines them (include-cleaner finds that one by the first
// header of the translation unit that happens to).
inline constexpr int kSeekData = SEEK_DATA;
inline constexpr int kSeekHole = SEEK_HOLE;

absl::StatusOr<off_t> Lseek(const FileDescriptor &fd, off_t offset, int whence);

absl::StatusOr<struct statx> Statx(DirFd dirfd, std::string_view path,
                                   int flags, unsigned int mask);
absl::StatusOr<struct statfs> Fstatfs(const FileDescriptor &fd);
// readlinkat(2): one call; returns how many bytes it wrote to `buf`. A
// result equal to `size` may be truncated (backing.cc reports it).
absl::StatusOr<size_t> Readlinkat(DirFd dirfd, std::string_view path, char *buf,
                                  size_t size);
// fgetxattr(2)/flistxattr(2): one call each, returning the size. A null
// `value`/`list` with size 0 asks for the size needed. The size-then-read
// loop (the value can grow in between) is backing.cc's.
absl::StatusOr<size_t> Fgetxattr(const FileDescriptor &fd,
                                 std::string_view name, void *value,
                                 size_t size);
absl::StatusOr<size_t> Flistxattr(const FileDescriptor &fd, char *list,
                                  size_t size);
absl::Status Fsetxattr(const FileDescriptor &fd, std::string_view name,
                       std::span<const uint8_t> value, int flags);
absl::Status Fremovexattr(const FileDescriptor &fd, std::string_view name);
// The path-following xattr, chmod and utimes calls. backing.cc uses them on
// "/proc/self/fd/<fd>" to reach an O_PATH descriptor's object.
absl::StatusOr<size_t> Getxattr(std::string_view path, std::string_view name,
                                void *value, size_t size);
absl::StatusOr<size_t> Listxattr(std::string_view path, char *list,
                                 size_t size);
absl::Status Setxattr(std::string_view path, std::string_view name,
                      std::span<const uint8_t> value, int flags);
absl::Status Removexattr(std::string_view path, std::string_view name);
absl::Status Fchmodat(DirFd dirfd, std::string_view path, mode_t mode,
                      int flags);
absl::Status Utimensat(DirFd dirfd, std::string_view path,
                       const struct timespec times[2], int flags);

absl::Status Linkat(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd,
                    std::string_view newpath, int flags);
absl::Status Unlinkat(DirFd dirfd, std::string_view path, int flags);
absl::Status Renameat2(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd,
                       std::string_view newpath, unsigned int flags);
absl::Status Mkdirat(DirFd dirfd, std::string_view path, mode_t mode);
absl::Status Mknodat(DirFd dirfd, std::string_view path, mode_t mode,
                     dev_t dev);
absl::Status Symlinkat(std::string_view target, DirFd newdirfd,
                       std::string_view linkpath);
absl::Status Fchmod(const FileDescriptor &fd, mode_t mode);
absl::Status Fchownat(DirFd dirfd, std::string_view path, uid_t owner,
                      gid_t group, int flags);
absl::Status Futimens(const FileDescriptor &fd, const struct timespec times[2]);
absl::Status Ftruncate(const FileDescriptor &fd, off_t length);
// truncate(2): by path, which follows symlinks (an O_PATH descriptor's
// /proc/self/fd/<n> magic link included).
absl::Status Truncate(std::string_view path, off_t length);
absl::Status Fsync(const FileDescriptor &fd);
absl::Status Fdatasync(const FileDescriptor &fd);
// syncfs(2): writes back and flushes the whole filesystem `fd` is on.
absl::Status Syncfs(const FileDescriptor &fd);
absl::Status Fallocate(const FileDescriptor &fd, int mode, off_t offset,
                       off_t len);
absl::StatusOr<size_t> Pread(const FileDescriptor &fd, void *buf, size_t count,
                             off_t offset);

// preadv(2): the bytes read into `iovcnt` iovecs at `offset`; 0 at the end.
absl::StatusOr<size_t> Preadv(const FileDescriptor &fd, const struct iovec *iov,
                              int iovcnt, off_t offset);

// copy_file_range(2) of up to `len` bytes from `fd_in` at `off_in` to
// `fd_out` at `off_out` (neither file's offset moves); returns how many
// bytes it copied (0 at the end of `fd_in`).
absl::StatusOr<size_t> CopyFileRange(const FileDescriptor &fd_in, off_t off_in,
                                     const FileDescriptor &fd_out,
                                     off_t off_out, size_t len,
                                     unsigned int flags);
absl::StatusOr<size_t> Pwrite(const FileDescriptor &fd, const void *buf,
                              size_t count, off_t offset);

// pwritev(2): the bytes written from `iovcnt` iovecs at `offset`.
absl::StatusOr<size_t> Pwritev(const FileDescriptor &fd,
                               const struct iovec *iov, int iovcnt,
                               off_t offset);

absl::StatusOr<size_t> Write(const FileDescriptor &fd, const void *buf,
                             size_t count);

// writev(2): the bytes written from `iovcnt` iovecs.
absl::StatusOr<size_t> Writev(const FileDescriptor &fd, const struct iovec *iov,
                              int iovcnt);

// mount(2) and umount2(2). Null `source`, `fstype` and `data` are allowed.
absl::Status Mount(const char *source, std::string_view target,
                   const char *fstype, uint64_t flags, const void *data);
absl::Status Umount2(std::string_view target, int flags);

}  // namespace dcfs::backing

#endif  // DCFS_BACKING_SYSCALLS_H_
