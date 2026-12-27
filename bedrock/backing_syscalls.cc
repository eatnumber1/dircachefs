// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/backing_syscalls.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/stat.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_fd.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/syscalls.h"

namespace bedrock {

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

absl::Status BackingFaccessat(DirFd dirfd, std::string_view pathname, int mode,
                              int flags) {
  return syscalls::faccessat(dirfd, pathname, mode, flags);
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

absl::Status BackingFchmodat2(DirFd dirfd, std::string_view path, mode_t mode,
                              int flags) {
  return syscalls::fchmodat2(dirfd, path, mode, flags);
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

absl::Status BackingSyncFileRange(const FileDescriptor &fd, int64_t offset,
                                  int64_t nbytes, unsigned int flags) {
  return syscalls::sync_file_range(fd, offset, nbytes, flags);
}

absl::Status BackingUnheardError(const FileDescriptor &fd) {
  // A wait for the last byte there can be, whose page nobody has written, and
  // then the descriptor's own look at the file's errors (fs/sync.c:
  // sync_file_range, mm/filemap.c:file_fdatawait_range,
  // file_check_and_advance_wb_err; Linux v6.12, v6.18, v7.3-rc7).
  // Pinned: DataErrorFactsTest.ADescriptorHearsOnceOfAnErrorByWaitingForNoPage
  return syscalls::sync_file_range(fd, std::numeric_limits<int64_t>::max() - 1,
                                   /*nbytes=*/1, SYNC_FILE_RANGE_WAIT_BEFORE);
}

absl::Status BackingWriteOut(const FileDescriptor &fd) {
  return BackingSyncFileRange(fd, 0, 0,
                              SYNC_FILE_RANGE_WAIT_BEFORE |
                                  SYNC_FILE_RANGE_WRITE |
                                  SYNC_FILE_RANGE_WAIT_AFTER);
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

absl::StatusOr<size_t> BackingPwritev2(const FileDescriptor &fd,
                                       std::span<const struct iovec> iov,
                                       off_t offset, int flags) {
  return syscalls::pwritev2(fd, iov, offset, flags);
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

// The overloads of the thin names on the backing types
// (docs/rules/style/syscall-wrappers.md): each passes its descriptors,
// unwrapped, to the thin call of its name and nothing else. They call the thin
// functions, not the Backing* twins above: a link-time wrap (-Wl,--wrap)
// rewrites only a reference from another object file, so a hook wraps the
// overload's own symbol, and a call of a twin from here would be within this
// file and never reach it. Defined as syscalls::name at dcfs scope, the form
// that every call here names the thin function by its qualified name.
namespace {

// The thin `*at` argument of `dirfd`, which borrows the same descriptor.
DirFd ThinDirFd(BackingDirFd dirfd) {
  const BackingFd *const fd = dirfd.descriptor();
  return fd == nullptr ? DirFd::kCwd : DirFd(BackingAccess::Get(*fd));
}

// The descriptor `opened` made, as a backing one.
absl::StatusOr<BackingFd> Wrapped(absl::StatusOr<FileDescriptor> opened) {
  ASSIGN_OR_RETURN(FileDescriptor fd, std::move(opened));
  return BackingAccess::Wrap(std::move(fd));
}

}  // namespace

absl::StatusOr<size_t> syscalls::read(const BackingFd &fd, void *buf,
                                      size_t count) {
  return syscalls::read(BackingAccess::Get(fd), buf, count);
}

absl::StatusOr<size_t> syscalls::readv(const BackingFd &fd,
                                       const struct iovec *iov, int iovcnt) {
  return syscalls::readv(BackingAccess::Get(fd), iov, iovcnt);
}

absl::StatusOr<BackingFd> syscalls::openat(BackingDirFd dirfd,
                                           std::string_view pathname, int flags,
                                           mode_t mode) {
  return Wrapped(syscalls::openat(ThinDirFd(dirfd), pathname, flags, mode));
}

absl::StatusOr<struct statvfs> syscalls::fstatvfs(const BackingFd &fd) {
  return syscalls::fstatvfs(BackingAccess::Get(fd));
}

absl::StatusOr<struct stat> syscalls::fstat(const BackingFd &fd) {
  return syscalls::fstat(BackingAccess::Get(fd));
}

absl::StatusOr<struct stat> syscalls::fstatat(BackingDirFd dirfd,
                                              std::string_view pathname,
                                              int flags) {
  return syscalls::fstatat(ThinDirFd(dirfd), pathname, flags);
}

absl::Status syscalls::name_to_handle_at(BackingDirFd dirfd,
                                         std::string_view pathname,
                                         file_handle &handle, int &mount_id,
                                         int flags) {
  return syscalls::name_to_handle_at(ThinDirFd(dirfd), pathname, handle,
                                     mount_id, flags);
}

absl::StatusOr<BackingFd> syscalls::open_by_handle_at(const BackingFd &mount_fd,
                                                      const file_handle &handle,
                                                      int flags) {
  return Wrapped(
      syscalls::open_by_handle_at(BackingAccess::Get(mount_fd), handle, flags));
}

absl::StatusOr<ssize_t> syscalls::getdents64(const BackingFd &fd, void *dirp,
                                             size_t count) {
  return syscalls::getdents64(BackingAccess::Get(fd), dirp, count);
}

absl::StatusOr<off_t> syscalls::lseek(const BackingFd &fd, off_t offset,
                                      int whence) {
  return syscalls::lseek(BackingAccess::Get(fd), offset, whence);
}

absl::StatusOr<struct statx> syscalls::statx(BackingDirFd dirfd,
                                             std::string_view path, int flags,
                                             unsigned int mask) {
  return syscalls::statx(ThinDirFd(dirfd), path, flags, mask);
}

absl::StatusOr<struct statfs> syscalls::fstatfs(const BackingFd &fd) {
  return syscalls::fstatfs(BackingAccess::Get(fd));
}

absl::StatusOr<size_t> syscalls::readlinkat(BackingDirFd dirfd,
                                            std::string_view path, void *buf,
                                            size_t size) {
  return syscalls::readlinkat(ThinDirFd(dirfd), path, static_cast<char *>(buf),
                              size);
}

absl::StatusOr<size_t> syscalls::fgetxattr(const BackingFd &fd,
                                           std::string_view name, void *value,
                                           size_t size) {
  return syscalls::fgetxattr(BackingAccess::Get(fd), name, value, size);
}

absl::StatusOr<size_t> syscalls::flistxattr(const BackingFd &fd, void *list,
                                            size_t size) {
  return syscalls::flistxattr(BackingAccess::Get(fd), static_cast<char *>(list),
                              size);
}

absl::Status syscalls::fsetxattr(const BackingFd &fd, std::string_view name,
                                 std::span<const uint8_t> value, int flags) {
  return syscalls::fsetxattr(BackingAccess::Get(fd), name, value, flags);
}

absl::Status syscalls::fremovexattr(const BackingFd &fd,
                                    std::string_view name) {
  return syscalls::fremovexattr(BackingAccess::Get(fd), name);
}

absl::Status syscalls::fchmodat(BackingDirFd dirfd, std::string_view path,
                                mode_t mode, int flags) {
  return syscalls::fchmodat(ThinDirFd(dirfd), path, mode, flags);
}

absl::Status syscalls::utimensat(BackingDirFd dirfd, std::string_view path,
                                 const struct timespec times[2], int flags) {
  return syscalls::utimensat(ThinDirFd(dirfd), path, times, flags);
}

absl::Status syscalls::linkat(BackingDirFd olddirfd, std::string_view oldpath,
                              BackingDirFd newdirfd, std::string_view newpath,
                              int flags) {
  return syscalls::linkat(ThinDirFd(olddirfd), oldpath, ThinDirFd(newdirfd),
                          newpath, flags);
}

absl::Status syscalls::unlinkat(BackingDirFd dirfd, std::string_view path,
                                int flags) {
  return syscalls::unlinkat(ThinDirFd(dirfd), path, flags);
}

absl::Status syscalls::renameat2(BackingDirFd olddirfd,
                                 std::string_view oldpath,
                                 BackingDirFd newdirfd,
                                 std::string_view newpath, unsigned int flags) {
  return syscalls::renameat2(ThinDirFd(olddirfd), oldpath, ThinDirFd(newdirfd),
                             newpath, flags);
}

absl::Status syscalls::mkdirat(BackingDirFd dirfd, std::string_view path,
                               mode_t mode) {
  return syscalls::mkdirat(ThinDirFd(dirfd), path, mode);
}

absl::Status syscalls::mknodat(BackingDirFd dirfd, std::string_view path,
                               mode_t mode, dev_t dev) {
  return syscalls::mknodat(ThinDirFd(dirfd), path, mode, dev);
}

absl::Status syscalls::symlinkat(std::string_view target, BackingDirFd newdirfd,
                                 std::string_view linkpath) {
  return syscalls::symlinkat(target, ThinDirFd(newdirfd), linkpath);
}

absl::Status syscalls::fchmod(const BackingFd &fd, mode_t mode) {
  return syscalls::fchmod(BackingAccess::Get(fd), mode);
}

absl::Status syscalls::fchownat(BackingDirFd dirfd, std::string_view path,
                                uid_t owner, gid_t group, int flags) {
  return syscalls::fchownat(ThinDirFd(dirfd), path, owner, group, flags);
}

absl::Status syscalls::futimens(const BackingFd &fd,
                                const struct timespec times[2]) {
  return syscalls::futimens(BackingAccess::Get(fd), times);
}

absl::Status syscalls::ftruncate(const BackingFd &fd, off_t length) {
  return syscalls::ftruncate(BackingAccess::Get(fd), length);
}

absl::Status syscalls::fsync(const BackingFd &fd) {
  return syscalls::fsync(BackingAccess::Get(fd));
}

absl::Status syscalls::fdatasync(const BackingFd &fd) {
  return syscalls::fdatasync(BackingAccess::Get(fd));
}

absl::Status syscalls::syncfs(const BackingFd &fd) {
  return syscalls::syncfs(BackingAccess::Get(fd));
}

absl::Status syscalls::fallocate(const BackingFd &fd, int mode, off_t offset,
                                 off_t len) {
  return syscalls::fallocate(BackingAccess::Get(fd), mode, offset, len);
}

absl::StatusOr<size_t> syscalls::pread(const BackingFd &fd, void *buf,
                                       size_t count, off_t offset) {
  return syscalls::pread(BackingAccess::Get(fd), buf, count, offset);
}

absl::StatusOr<size_t> syscalls::preadv(const BackingFd &fd,
                                        const struct iovec *iov, int iovcnt,
                                        off_t offset) {
  return syscalls::preadv(BackingAccess::Get(fd), iov, iovcnt, offset);
}

absl::StatusOr<size_t> syscalls::copy_file_range(const BackingFd &fd_in,
                                                 off_t off_in,
                                                 const BackingFd &fd_out,
                                                 off_t off_out, size_t len,
                                                 unsigned int flags) {
  return syscalls::copy_file_range(BackingAccess::Get(fd_in), off_in,
                                   BackingAccess::Get(fd_out), off_out, len,
                                   flags);
}

absl::StatusOr<size_t> syscalls::pwrite(const BackingFd &fd, const void *buf,
                                        size_t count, off_t offset) {
  return syscalls::pwrite(BackingAccess::Get(fd), buf, count, offset);
}

absl::StatusOr<size_t> syscalls::pwritev(const BackingFd &fd,
                                         const struct iovec *iov, int iovcnt,
                                         off_t offset) {
  return syscalls::pwritev(BackingAccess::Get(fd), iov, iovcnt, offset);
}

absl::StatusOr<size_t> syscalls::write(const BackingFd &fd, const void *buf,
                                       size_t count) {
  return syscalls::write(BackingAccess::Get(fd), buf, count);
}

absl::StatusOr<size_t> syscalls::writev(const BackingFd &fd,
                                        const struct iovec *iov, int iovcnt) {
  return syscalls::writev(BackingAccess::Get(fd), iov, iovcnt);
}

absl::StatusOr<BackingFd> syscalls::open_tree(const BackingFd &dirfd,
                                              std::string_view path,
                                              unsigned int flags) {
  return Wrapped(
      syscalls::open_tree(DirFd(BackingAccess::Get(dirfd)), path, flags));
}

absl::StatusOr<int> syscalls::inotify_add_watch(const FileDescriptor &inotify,
                                                const BackingFd &target,
                                                uint32_t mask) {
  if ((mask & IN_DONT_FOLLOW) != 0) {
    return absl::InvalidArgumentError(
        "inotify_add_watch of a backing descriptor with IN_DONT_FOLLOW would "
        "watch its /proc link, not the object");
  }
  return syscalls::inotify_add_watch(
      inotify, ProcFdPath(BackingAccess::Get(target)), mask);
}

absl::StatusOr<size_t> syscalls::getxattr(const BackingFd &fd,
                                          std::string_view name, void *value,
                                          size_t size) {
  return syscalls::getxattr(ProcFdPath(BackingAccess::Get(fd)), name, value,
                            size);
}

absl::StatusOr<size_t> syscalls::listxattr(const BackingFd &fd, void *list,
                                           size_t size) {
  return syscalls::listxattr(ProcFdPath(BackingAccess::Get(fd)),
                             static_cast<char *>(list), size);
}

absl::Status syscalls::setxattr(const BackingFd &fd, std::string_view name,
                                std::span<const uint8_t> value, int flags) {
  return syscalls::setxattr(ProcFdPath(BackingAccess::Get(fd)), name, value,
                            flags);
}

absl::Status syscalls::removexattr(const BackingFd &fd, std::string_view name) {
  return syscalls::removexattr(ProcFdPath(BackingAccess::Get(fd)), name);
}

absl::Status syscalls::truncate(const BackingFd &fd, off_t length) {
  return syscalls::truncate(ProcFdPath(BackingAccess::Get(fd)), length);
}

absl::StatusOr<BackingFd> syscalls::open(const BackingFd &fd, int flags,
                                         mode_t mode) {
  if ((flags & O_NOFOLLOW) != 0 ||
      (flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) {
    return absl::InvalidArgumentError(
        "open of a backing descriptor with O_NOFOLLOW, or O_CREAT with "
        "O_EXCL, would stop at its /proc link, not the object");
  }
  return Wrapped(
      syscalls::open(ProcFdPath(BackingAccess::Get(fd)), flags, mode));
}

absl::Status syscalls::fchmodat(const BackingFd &fd, mode_t mode) {
  return syscalls::fchmodat(DirFd::kCwd, ProcFdPath(BackingAccess::Get(fd)),
                            mode, 0);
}

absl::Status syscalls::utimensat(const BackingFd &fd,
                                 const struct timespec times[2]) {
  return syscalls::utimensat(DirFd::kCwd, ProcFdPath(BackingAccess::Get(fd)),
                             times, 0);
}

absl::StatusOr<std::string> syscalls::readlink(const FileDescriptor &fd_dir,
                                               const BackingFd &fd) {
  // The descriptor's number, the last name of its /proc/self/fd path.
  std::string link = ProcFdPath(BackingAccess::Get(fd));
  std::array<char, PATH_MAX> target = {};
  ASSIGN_OR_RETURN(
      size_t length,
      syscalls::readlinkat(DirFd(fd_dir),
                           std::string_view(link).substr(link.rfind('/') + 1),
                           target.data(), target.size()));
  return std::string(target.data(), length);
}

template <uint64_t kRequest>
  requires(IoctlWithArgument<kRequest> &&
           std::is_same_v<typename IoctlRequest<kRequest>::Argument,
                          const FileDescriptor &>)
absl::StatusOr<IoctlResult<kRequest>> syscalls::ioctl(
    const FileDescriptor &device, const BackingFd &backing) {
  return syscalls::ioctl<kRequest>(device, BackingAccess::Get(backing));
}
template absl::StatusOr<int> syscalls::ioctl<FUSE_DEV_IOC_BACKING_OPEN>(
    const FileDescriptor &device, const BackingFd &backing);

}  // namespace bedrock
