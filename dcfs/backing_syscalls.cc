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
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_door.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs::backing {

absl::StatusOr<size_t> BackingRead(const FileDescriptor &fd, void *buf,
                                   size_t count) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::read(fd, buf, count);
}

absl::StatusOr<size_t> BackingReadv(const FileDescriptor &fd,
                                    const struct iovec *iov, int iovcnt) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::readv(fd, iov, iovcnt);
}

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd,
                                             std::string_view pathname,
                                             int flags, mode_t mode) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::openat(dirfd, pathname, flags, mode);
}

absl::StatusOr<struct statvfs> BackingFstatvfs(const FileDescriptor &fd) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fstatvfs(fd);
}

absl::StatusOr<struct stat> BackingFstat(const FileDescriptor &fd) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fstat(fd);
}

absl::StatusOr<struct stat> BackingFstatat(DirFd dirfd,
                                           std::string_view pathname,
                                           int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fstatat(dirfd, pathname, flags);
}

absl::Status BackingNameToHandleAt(DirFd dirfd, std::string_view pathname,
                                   file_handle &handle, int &mount_id,
                                   int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::name_to_handle_at(dirfd, pathname, handle, mount_id, flags);
}

absl::StatusOr<FileDescriptor> BackingOpenByHandleAt(
    const FileDescriptor &mount_fd, const file_handle &handle, int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::open_by_handle_at(mount_fd, handle, flags);
}

absl::StatusOr<ssize_t> BackingGetdents64(const FileDescriptor &fd, void *dirp,
                                          size_t count) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::getdents64(fd, dirp, count);
}

absl::StatusOr<off_t> BackingLseek(const FileDescriptor &fd, off_t offset,
                                   int whence) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::lseek(fd, offset, whence);
}

absl::StatusOr<struct statx> BackingStatx(DirFd dirfd, std::string_view path,
                                          int flags, unsigned int mask) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::statx(dirfd, path, flags, mask);
}

absl::StatusOr<struct statfs> BackingFstatfs(const FileDescriptor &fd) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fstatfs(fd);
}

absl::StatusOr<size_t> BackingReadlinkat(DirFd dirfd, std::string_view path,
                                         char *buf, size_t size) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::readlinkat(dirfd, path, buf, size);
}

absl::StatusOr<size_t> BackingFgetxattr(const FileDescriptor &fd,
                                        std::string_view name, void *value,
                                        size_t size) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fgetxattr(fd, name, value, size);
}

absl::StatusOr<size_t> BackingFlistxattr(const FileDescriptor &fd, char *list,
                                         size_t size) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::flistxattr(fd, list, size);
}

absl::Status BackingFsetxattr(const FileDescriptor &fd, std::string_view name,
                              std::span<const uint8_t> value, int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fsetxattr(fd, name, value, flags);
}

absl::Status BackingFremovexattr(const FileDescriptor &fd,
                                 std::string_view name) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fremovexattr(fd, name);
}

absl::StatusOr<size_t> BackingGetxattr(std::string_view path,
                                       std::string_view name, void *value,
                                       size_t size) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::getxattr(path, name, value, size);
}

absl::StatusOr<size_t> BackingListxattr(std::string_view path, char *list,
                                        size_t size) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::listxattr(path, list, size);
}

absl::Status BackingSetxattr(std::string_view path, std::string_view name,
                             std::span<const uint8_t> value, int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::setxattr(path, name, value, flags);
}

absl::Status BackingRemovexattr(std::string_view path, std::string_view name) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::removexattr(path, name);
}

absl::Status BackingFchmodat(DirFd dirfd, std::string_view path, mode_t mode,
                             int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fchmodat(dirfd, path, mode, flags);
}

absl::Status BackingUtimensat(DirFd dirfd, std::string_view path,
                              const struct timespec times[2], int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::utimensat(dirfd, path, times, flags);
}

absl::Status BackingLinkat(DirFd olddirfd, std::string_view oldpath,
                           DirFd newdirfd, std::string_view newpath,
                           int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::linkat(olddirfd, oldpath, newdirfd, newpath, flags);
}

absl::Status BackingUnlinkat(DirFd dirfd, std::string_view path, int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::unlinkat(dirfd, path, flags);
}

absl::Status BackingRenameat2(DirFd olddirfd, std::string_view oldpath,
                              DirFd newdirfd, std::string_view newpath,
                              unsigned int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::renameat2(olddirfd, oldpath, newdirfd, newpath, flags);
}

absl::Status BackingMkdirat(DirFd dirfd, std::string_view path, mode_t mode) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::mkdirat(dirfd, path, mode);
}

absl::Status BackingMknodat(DirFd dirfd, std::string_view path, mode_t mode,
                            dev_t dev) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::mknodat(dirfd, path, mode, dev);
}

absl::Status BackingSymlinkat(std::string_view target, DirFd newdirfd,
                              std::string_view linkpath) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::symlinkat(target, newdirfd, linkpath);
}

absl::Status BackingFchmod(const FileDescriptor &fd, mode_t mode) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fchmod(fd, mode);
}

absl::Status BackingFchownat(DirFd dirfd, std::string_view path, uid_t owner,
                             gid_t group, int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fchownat(dirfd, path, owner, group, flags);
}

absl::Status BackingFutimens(const FileDescriptor &fd,
                             const struct timespec times[2]) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::futimens(fd, times);
}

absl::Status BackingFtruncate(const FileDescriptor &fd, off_t length) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::ftruncate(fd, length);
}

absl::Status BackingTruncate(std::string_view path, off_t length) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::truncate(path, length);
}

absl::Status BackingFsync(const FileDescriptor &fd) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fsync(fd);
}

absl::Status BackingFdatasync(const FileDescriptor &fd) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fdatasync(fd);
}

absl::Status BackingSyncfs(const FileDescriptor &fd) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::syncfs(fd);
}

absl::Status BackingFallocate(const FileDescriptor &fd, int mode, off_t offset,
                              off_t len) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::fallocate(fd, mode, offset, len);
}

absl::StatusOr<size_t> BackingPread(const FileDescriptor &fd, void *buf,
                                    size_t count, off_t offset) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::pread(fd, buf, count, offset);
}

absl::StatusOr<size_t> BackingPreadv(const FileDescriptor &fd,
                                     const struct iovec *iov, int iovcnt,
                                     off_t offset) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::preadv(fd, iov, iovcnt, offset);
}

absl::StatusOr<size_t> BackingCopyFileRange(const FileDescriptor &fd_in,
                                            off_t off_in,
                                            const FileDescriptor &fd_out,
                                            off_t off_out, size_t len,
                                            unsigned int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::copy_file_range(fd_in, off_in, fd_out, off_out, len, flags);
}

absl::StatusOr<size_t> BackingPwrite(const FileDescriptor &fd, const void *buf,
                                     size_t count, off_t offset) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::pwrite(fd, buf, count, offset);
}

absl::StatusOr<size_t> BackingPwritev(const FileDescriptor &fd,
                                      const struct iovec *iov, int iovcnt,
                                      off_t offset) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::pwritev(fd, iov, iovcnt, offset);
}

absl::StatusOr<size_t> BackingWrite(const FileDescriptor &fd, const void *buf,
                                    size_t count) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::write(fd, buf, count);
}

absl::StatusOr<size_t> BackingWritev(const FileDescriptor &fd,
                                     const struct iovec *iov, int iovcnt) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::writev(fd, iov, iovcnt);
}

absl::Status BackingMount(const char *source, std::string_view target,
                          const char *fstype, uint64_t flags,
                          const void *data) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::mount(source, target, fstype, flags, data);
}

absl::Status BackingUmount2(std::string_view target, int flags) {
  RETURN_IF_ERROR(BackingDoor());
  return syscalls::umount2(target, flags);
}

}  // namespace dcfs::backing
