// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/backing_syscalls.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs {

absl::StatusOr<size_t> BackingRead(const FileDescriptor &fd, void *buf,
                                   size_t count) {
  return syscalls::read(fd, buf, count);
}

absl::StatusOr<size_t> BackingReadv(const FileDescriptor &fd,
                                    const struct iovec *iov, int iovcnt) {
  return syscalls::readv(fd, iov, iovcnt);
}

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd,
                                             std::string_view pathname,
                                             int flags, mode_t mode) {
  return syscalls::openat(dirfd, pathname, flags, mode);
}

absl::StatusOr<struct statvfs> BackingFstatvfs(const FileDescriptor &fd) {
  return syscalls::fstatvfs(fd);
}

absl::StatusOr<struct stat> BackingFstat(const FileDescriptor &fd) {
  return syscalls::fstat(fd);
}

absl::StatusOr<struct stat> BackingFstatat(DirFd dirfd,
                                           std::string_view pathname,
                                           int flags) {
  return syscalls::fstatat(dirfd, pathname, flags);
}

absl::Status BackingNameToHandleAt(DirFd dirfd, std::string_view pathname,
                                   file_handle &handle, int &mount_id,
                                   int flags) {
  return syscalls::name_to_handle_at(dirfd, pathname, handle, mount_id, flags);
}

absl::StatusOr<FileDescriptor> BackingOpenByHandleAt(
    const FileDescriptor &mount_fd, const file_handle &handle, int flags) {
  return syscalls::open_by_handle_at(mount_fd, handle, flags);
}

absl::StatusOr<ssize_t> BackingGetdents64(const FileDescriptor &fd, void *dirp,
                                          size_t count) {
  return syscalls::getdents64(fd, dirp, count);
}

absl::StatusOr<off_t> BackingLseek(const FileDescriptor &fd, off_t offset,
                                   int whence) {
  return syscalls::lseek(fd, offset, whence);
}

absl::StatusOr<struct statx> BackingStatx(DirFd dirfd, std::string_view path,
                                          int flags, unsigned int mask) {
  return syscalls::statx(dirfd, path, flags, mask);
}

absl::StatusOr<struct statfs> BackingFstatfs(const FileDescriptor &fd) {
  return syscalls::fstatfs(fd);
}

absl::StatusOr<size_t> BackingReadlinkat(DirFd dirfd, std::string_view path,
                                         char *buf, size_t size) {
  return syscalls::readlinkat(dirfd, path, buf, size);
}

absl::StatusOr<size_t> BackingFgetxattr(const FileDescriptor &fd,
                                        std::string_view name, void *value,
                                        size_t size) {
  return syscalls::fgetxattr(fd, name, value, size);
}

absl::StatusOr<size_t> BackingFlistxattr(const FileDescriptor &fd, char *list,
                                         size_t size) {
  return syscalls::flistxattr(fd, list, size);
}

absl::Status BackingFsetxattr(const FileDescriptor &fd, std::string_view name,
                              std::span<const uint8_t> value, int flags) {
  return syscalls::fsetxattr(fd, name, value, flags);
}

absl::Status BackingFremovexattr(const FileDescriptor &fd,
                                 std::string_view name) {
  return syscalls::fremovexattr(fd, name);
}

absl::StatusOr<size_t> BackingGetxattr(std::string_view path,
                                       std::string_view name, void *value,
                                       size_t size) {
  return syscalls::getxattr(path, name, value, size);
}

absl::StatusOr<size_t> BackingListxattr(std::string_view path, char *list,
                                        size_t size) {
  return syscalls::listxattr(path, list, size);
}

absl::Status BackingSetxattr(std::string_view path, std::string_view name,
                             std::span<const uint8_t> value, int flags) {
  return syscalls::setxattr(path, name, value, flags);
}

absl::Status BackingRemovexattr(std::string_view path, std::string_view name) {
  return syscalls::removexattr(path, name);
}

absl::Status BackingFchmodat(DirFd dirfd, std::string_view path, mode_t mode,
                             int flags) {
  return syscalls::fchmodat(dirfd, path, mode, flags);
}

absl::Status BackingUtimensat(DirFd dirfd, std::string_view path,
                              const struct timespec times[2], int flags) {
  return syscalls::utimensat(dirfd, path, times, flags);
}

absl::Status BackingLinkat(DirFd olddirfd, std::string_view oldpath,
                           DirFd newdirfd, std::string_view newpath,
                           int flags) {
  return syscalls::linkat(olddirfd, oldpath, newdirfd, newpath, flags);
}

absl::Status BackingUnlinkat(DirFd dirfd, std::string_view path, int flags) {
  return syscalls::unlinkat(dirfd, path, flags);
}

absl::Status BackingRenameat2(DirFd olddirfd, std::string_view oldpath,
                              DirFd newdirfd, std::string_view newpath,
                              unsigned int flags) {
  return syscalls::renameat2(olddirfd, oldpath, newdirfd, newpath, flags);
}

absl::Status BackingMkdirat(DirFd dirfd, std::string_view path, mode_t mode) {
  return syscalls::mkdirat(dirfd, path, mode);
}

absl::Status BackingMknodat(DirFd dirfd, std::string_view path, mode_t mode,
                            dev_t dev) {
  return syscalls::mknodat(dirfd, path, mode, dev);
}

absl::Status BackingSymlinkat(std::string_view target, DirFd newdirfd,
                              std::string_view linkpath) {
  return syscalls::symlinkat(target, newdirfd, linkpath);
}

absl::Status BackingFchmod(const FileDescriptor &fd, mode_t mode) {
  return syscalls::fchmod(fd, mode);
}

absl::Status BackingFchownat(DirFd dirfd, std::string_view path, uid_t owner,
                             gid_t group, int flags) {
  return syscalls::fchownat(dirfd, path, owner, group, flags);
}

absl::Status BackingFutimens(const FileDescriptor &fd,
                             const struct timespec times[2]) {
  return syscalls::futimens(fd, times);
}

absl::Status BackingFtruncate(const FileDescriptor &fd, off_t length) {
  return syscalls::ftruncate(fd, length);
}

absl::Status BackingTruncate(std::string_view path, off_t length) {
  return syscalls::truncate(path, length);
}

absl::Status BackingFsync(const FileDescriptor &fd) {
  return syscalls::fsync(fd);
}

absl::Status BackingFdatasync(const FileDescriptor &fd) {
  return syscalls::fdatasync(fd);
}

absl::Status BackingSyncfs(const FileDescriptor &fd) {
  return syscalls::syncfs(fd);
}

absl::Status BackingFallocate(const FileDescriptor &fd, int mode, off_t offset,
                              off_t len) {
  return syscalls::fallocate(fd, mode, offset, len);
}

absl::StatusOr<size_t> BackingPread(const FileDescriptor &fd, void *buf,
                                    size_t count, off_t offset) {
  return syscalls::pread(fd, buf, count, offset);
}

absl::StatusOr<size_t> BackingPreadv(const FileDescriptor &fd,
                                     const struct iovec *iov, int iovcnt,
                                     off_t offset) {
  return syscalls::preadv(fd, iov, iovcnt, offset);
}

absl::StatusOr<size_t> BackingCopyFileRange(const FileDescriptor &fd_in,
                                            off_t off_in,
                                            const FileDescriptor &fd_out,
                                            off_t off_out, size_t len,
                                            unsigned int flags) {
  return syscalls::copy_file_range(fd_in, off_in, fd_out, off_out, len, flags);
}

absl::StatusOr<size_t> BackingPwrite(const FileDescriptor &fd, const void *buf,
                                     size_t count, off_t offset) {
  return syscalls::pwrite(fd, buf, count, offset);
}

absl::StatusOr<size_t> BackingPwritev(const FileDescriptor &fd,
                                      const struct iovec *iov, int iovcnt,
                                      off_t offset) {
  return syscalls::pwritev(fd, iov, iovcnt, offset);
}

absl::StatusOr<size_t> BackingWrite(const FileDescriptor &fd, const void *buf,
                                    size_t count) {
  return syscalls::write(fd, buf, count);
}

absl::StatusOr<size_t> BackingWritev(const FileDescriptor &fd,
                                     const struct iovec *iov, int iovcnt) {
  return syscalls::writev(fd, iov, iovcnt);
}

absl::Status BackingMount(const char *source, std::string_view target,
                          const char *fstype, uint64_t flags,
                          const void *data) {
  return syscalls::mount(source, target, fstype, flags, data);
}

absl::Status BackingUmount2(std::string_view target, int flags) {
  return syscalls::umount2(target, flags);
}

}  // namespace dcfs
