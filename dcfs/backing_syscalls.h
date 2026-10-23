// SPDX-License-Identifier: MIT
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

absl::StatusOr<size_t> Read(int fd, void *buf, size_t count);

// O_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> Openat(int dirfd, std::string_view pathname,
                                      int flags = 0, mode_t mode = 0);

absl::StatusOr<struct statvfs> Fstatvfs(int fd);
absl::StatusOr<struct stat> Fstat(int fd);
absl::StatusOr<struct stat> Fstatat(int dirfd, std::string_view pathname,
                                    int flags = 0);

absl::Status NameToHandleAt(int dirfd, std::string_view pathname,
                            file_handle &handle, int &mount_id, int flags = 0);

// O_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> OpenByHandleAt(int mount_fd,
                                              const file_handle &handle,
                                              int flags = 0);

// ioctl(2), the request and its arguments passed on as they are.
absl::StatusOr<int> Ioctl(int fd, uint64_t request, auto &&...args) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::ioctl(fd, request, std::forward<decltype(args)>(args)...);
}

absl::StatusOr<ssize_t> Getdents64(int fd, void *dirp, size_t count);

absl::StatusOr<off_t> Lseek(int fd, off_t offset, int whence);

absl::StatusOr<struct statx> Statx(int dirfd, std::string_view path, int flags,
                                   unsigned int mask);
absl::StatusOr<struct statfs> Fstatfs(int fd);
// readlinkat(2): one call; returns how many bytes it wrote to `buf`. A
// result equal to `size` may be truncated (backing.cc grows the buffer).
absl::StatusOr<size_t> Readlinkat(int dirfd, std::string_view path, char *buf,
                                  size_t size);
// fgetxattr(2)/flistxattr(2): one call each, returning the size. A null
// `value`/`list` with size 0 asks for the size needed. The size-then-read
// loop (the value can grow in between) is backing.cc's.
absl::StatusOr<size_t> Fgetxattr(int fd, std::string_view name, void *value,
                                 size_t size);
absl::StatusOr<size_t> Flistxattr(int fd, char *list, size_t size);
absl::Status Fsetxattr(int fd, std::string_view name,
                       std::span<const uint8_t> value, int flags);
absl::Status Fremovexattr(int fd, std::string_view name);
// The path-following xattr, chmod and utimes calls. backing.cc uses them on
// "/proc/self/fd/<fd>" to reach an O_PATH descriptor's object.
absl::StatusOr<size_t> Getxattr(std::string_view path, std::string_view name,
                                void *value, size_t size);
absl::StatusOr<size_t> Listxattr(std::string_view path, char *list,
                                 size_t size);
absl::Status Setxattr(std::string_view path, std::string_view name,
                      std::span<const uint8_t> value, int flags);
absl::Status Removexattr(std::string_view path, std::string_view name);
absl::Status Fchmodat(int dirfd, std::string_view path, mode_t mode, int flags);
absl::Status Utimensat(int dirfd, std::string_view path,
                       const struct timespec times[2], int flags);

absl::Status Linkat(int olddirfd, std::string_view oldpath, int newdirfd,
                    std::string_view newpath, int flags);
absl::Status Unlinkat(int dirfd, std::string_view path, int flags);
absl::Status Renameat2(int olddirfd, std::string_view oldpath, int newdirfd,
                       std::string_view newpath, unsigned int flags);
absl::Status Mkdirat(int dirfd, std::string_view path, mode_t mode);
absl::Status Mknodat(int dirfd, std::string_view path, mode_t mode, dev_t dev);
absl::Status Symlinkat(std::string_view target, int newdirfd,
                       std::string_view linkpath);
absl::Status Fchmod(int fd, mode_t mode);
absl::Status Fchownat(int dirfd, std::string_view path, uid_t owner,
                      gid_t group, int flags);
absl::Status Futimens(int fd, const struct timespec times[2]);
absl::Status Ftruncate(int fd, off_t length);
// truncate(2): by path, which follows symlinks (an O_PATH descriptor's
// /proc/self/fd/<n> magic link included).
absl::Status Truncate(std::string_view path, off_t length);
absl::Status Fsync(int fd);
absl::Status Fdatasync(int fd);
// syncfs(2): writes back and flushes the whole filesystem `fd` is on.
absl::Status Syncfs(int fd);
absl::Status Fallocate(int fd, int mode, off_t offset, off_t len);
absl::StatusOr<size_t> Pread(int fd, void *buf, size_t count, off_t offset);
// copy_file_range(2) of up to `len` bytes from `fd_in` at `off_in` to
// `fd_out` at `off_out` (neither file's offset moves); returns how many
// bytes it copied (0 at the end of `fd_in`).
absl::StatusOr<size_t> CopyFileRange(int fd_in, off_t off_in, int fd_out,
                                     off_t off_out, size_t len,
                                     unsigned int flags);
absl::StatusOr<size_t> Pwrite(int fd, const void *buf, size_t count,
                              off_t offset);
absl::StatusOr<size_t> Write(int fd, const void *buf, size_t count);

// mount(2) and umount2(2). Null `source`, `fstype` and `data` are allowed.
absl::Status Mount(const char *source, std::string_view target,
                   const char *fstype, uint64_t flags, const void *data);
absl::Status Umount2(std::string_view target, int flags);

}  // namespace dcfs::backing

#endif  // DCFS_BACKING_SYSCALLS_H_
