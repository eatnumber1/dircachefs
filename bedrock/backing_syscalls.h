// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The backing filesystem's syscalls: each, BackingX, is the thin call of X's
// name in bedrock::syscalls (BackingFsync calls syscalls::fsync). The Backing
// prefix keeps a call that reaches the backing filesystem recognisable, and
// stops it binding to a same-named member or helper
// (docs/rules/style/flat-namespaces.md). A library of its own, not
// backing.h: file_handle and device_id, which backing depends on, call them.
// Which targets may depend on it is the golden dcfs/backing_syscalls_users.txt.
#ifndef BEDROCK_BACKING_SYSCALLS_H_
#define BEDROCK_BACKING_SYSCALLS_H_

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
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_fd.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"

namespace bedrock {

absl::StatusOr<size_t> BackingRead(const FileDescriptor &fd, void *buf,
                                   size_t count);

// readv(2): the bytes read into `iovcnt` iovecs; 0 at the end.
absl::StatusOr<size_t> BackingReadv(const FileDescriptor &fd,
                                    const struct iovec *iov, int iovcnt);

// O_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd,
                                             std::string_view pathname,
                                             int flags = 0, mode_t mode = 0);

absl::StatusOr<struct statvfs> BackingFstatvfs(const FileDescriptor &fd);
absl::StatusOr<struct stat> BackingFstat(const FileDescriptor &fd);
absl::StatusOr<struct stat> BackingFstatat(DirFd dirfd,
                                           std::string_view pathname,
                                           int flags = 0);
absl::Status BackingFaccessat(DirFd dirfd, std::string_view pathname, int mode,
                              int flags);

absl::Status BackingNameToHandleAt(DirFd dirfd, std::string_view pathname,
                                   file_handle &handle, int &mount_id,
                                   int flags = 0);

// O_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> BackingOpenByHandleAt(
    const FileDescriptor &mount_fd, const file_handle &handle, int flags = 0);

// ioctl(2) of a request known only when the program runs, its arguments
// passed on as they are: the one untyped call (syscalls::ioctl).
absl::StatusOr<int> BackingIoctl(const FileDescriptor &fd, uint64_t request,
                                 auto &&...args) {
  return syscalls::ioctl(fd, request, std::forward<decltype(args)>(args)...);
}

// ioctl(2) of `kRequest` on `fd`, with the argument its IoctlRequest names, or
// none (syscalls::ioctl<kRequest>).
template <uint64_t kRequest>
  requires IoctlWithArgument<kRequest>
absl::StatusOr<IoctlResult<kRequest>> BackingIoctl(
    const FileDescriptor &fd,
    typename IoctlRequest<kRequest>::Argument argument) {
  return syscalls::ioctl<kRequest>(fd, argument);
}
template <uint64_t kRequest>
  requires IoctlWithoutArgument<kRequest>
absl::StatusOr<IoctlResult<kRequest>> BackingIoctl(const FileDescriptor &fd) {
  return syscalls::ioctl<kRequest>(fd);
}

absl::StatusOr<ssize_t> BackingGetdents64(const FileDescriptor &fd, void *dirp,
                                          size_t count);

// lseek(2)'s whence values for the next data and the next hole: what
// callers of BackingLseek ask for, named here so that they need not each
// include the header that defines them (include-cleaner finds that one by the
// first header of the translation unit that happens to).
inline constexpr int kSeekData = SEEK_DATA;
inline constexpr int kSeekHole = SEEK_HOLE;

absl::StatusOr<off_t> BackingLseek(const FileDescriptor &fd, off_t offset,
                                   int whence);

absl::StatusOr<struct statx> BackingStatx(DirFd dirfd, std::string_view path,
                                          int flags, unsigned int mask);
absl::StatusOr<struct statfs> BackingFstatfs(const FileDescriptor &fd);
// readlinkat(2): one call; returns how many bytes it wrote to `buf`. A
// result equal to `size` may be truncated (backing.cc reports it).
absl::StatusOr<size_t> BackingReadlinkat(DirFd dirfd, std::string_view path,
                                         char *buf, size_t size);
// fgetxattr(2)/flistxattr(2): one call each, returning the size. A null
// `value`/`list` with size 0 asks for the size needed. The size-then-read
// loop (the value can grow in between) is backing.cc's.
absl::StatusOr<size_t> BackingFgetxattr(const FileDescriptor &fd,
                                        std::string_view name, void *value,
                                        size_t size);
absl::StatusOr<size_t> BackingFlistxattr(const FileDescriptor &fd, char *list,
                                         size_t size);
absl::Status BackingFsetxattr(const FileDescriptor &fd, std::string_view name,
                              std::span<const uint8_t> value, int flags);
absl::Status BackingFremovexattr(const FileDescriptor &fd,
                                 std::string_view name);
// The path-following xattr, chmod and utimes calls. backing.cc uses them on
// "/proc/self/fd/<fd>" to reach an O_PATH descriptor's object.
absl::StatusOr<size_t> BackingGetxattr(std::string_view path,
                                       std::string_view name, void *value,
                                       size_t size);
absl::StatusOr<size_t> BackingListxattr(std::string_view path, char *list,
                                        size_t size);
absl::Status BackingSetxattr(std::string_view path, std::string_view name,
                             std::span<const uint8_t> value, int flags);
absl::Status BackingRemovexattr(std::string_view path, std::string_view name);
absl::Status BackingFchmodat(DirFd dirfd, std::string_view path, mode_t mode,
                             int flags);
absl::Status BackingFchmodat2(DirFd dirfd, std::string_view path, mode_t mode,
                              int flags);
absl::Status BackingUtimensat(DirFd dirfd, std::string_view path,
                              const struct timespec times[2], int flags);

absl::Status BackingLinkat(DirFd olddirfd, std::string_view oldpath,
                           DirFd newdirfd, std::string_view newpath, int flags);
absl::Status BackingUnlinkat(DirFd dirfd, std::string_view path, int flags);
absl::Status BackingRenameat2(DirFd olddirfd, std::string_view oldpath,
                              DirFd newdirfd, std::string_view newpath,
                              unsigned int flags);
absl::Status BackingMkdirat(DirFd dirfd, std::string_view path, mode_t mode);
absl::Status BackingMknodat(DirFd dirfd, std::string_view path, mode_t mode,
                            dev_t dev);
absl::Status BackingSymlinkat(std::string_view target, DirFd newdirfd,
                              std::string_view linkpath);
absl::Status BackingFchmod(const FileDescriptor &fd, mode_t mode);
absl::Status BackingFchownat(DirFd dirfd, std::string_view path, uid_t owner,
                             gid_t group, int flags);
absl::Status BackingFutimens(const FileDescriptor &fd,
                             const struct timespec times[2]);
absl::Status BackingFtruncate(const FileDescriptor &fd, off_t length);
// truncate(2): by path, which follows symlinks (an O_PATH descriptor's
// /proc/self/fd/<n> magic link included).
absl::Status BackingTruncate(std::string_view path, off_t length);
absl::Status BackingFsync(const FileDescriptor &fd);
absl::Status BackingFdatasync(const FileDescriptor &fd);
// syncfs(2): writes back and flushes the whole filesystem `fd` is on.
absl::Status BackingSyncfs(const FileDescriptor &fd);
absl::Status BackingSyncFileRange(const FileDescriptor &fd, int64_t offset,
                                  int64_t nbytes, unsigned int flags);
// The same of the whole file, waiting before and after: its data is written, or
// fails to be.
absl::Status BackingWriteOut(const FileDescriptor &fd);
// Whether an earlier write of the file's data has failed that `fd` was not told
// of yet: that error, once. No I/O, and no wait for any.
absl::Status BackingUnheardError(const FileDescriptor &fd);
absl::Status BackingFallocate(const FileDescriptor &fd, int mode, off_t offset,
                              off_t len);
absl::StatusOr<size_t> BackingPread(const FileDescriptor &fd, void *buf,
                                    size_t count, off_t offset);

// preadv(2): the bytes read into `iovcnt` iovecs at `offset`; 0 at the end.
absl::StatusOr<size_t> BackingPreadv(const FileDescriptor &fd,
                                     const struct iovec *iov, int iovcnt,
                                     off_t offset);

// copy_file_range(2) of up to `len` bytes from `fd_in` at `off_in` to
// `fd_out` at `off_out` (neither file's offset moves); returns how many
// bytes it copied (0 at the end of `fd_in`).
absl::StatusOr<size_t> BackingCopyFileRange(const FileDescriptor &fd_in,
                                            off_t off_in,
                                            const FileDescriptor &fd_out,
                                            off_t off_out, size_t len,
                                            unsigned int flags);
absl::StatusOr<size_t> BackingPwrite(const FileDescriptor &fd, const void *buf,
                                     size_t count, off_t offset);

// pwritev(2): the bytes written from `iovcnt` iovecs at `offset`.
absl::StatusOr<size_t> BackingPwritev(const FileDescriptor &fd,
                                      const struct iovec *iov, int iovcnt,
                                      off_t offset);

// pwritev2(2): as BackingPwritev, with the per-write `flags` (RWF_*).
absl::StatusOr<size_t> BackingPwritev2(const FileDescriptor &fd,
                                       std::span<const struct iovec> iov,
                                       off_t offset, int flags);

absl::StatusOr<size_t> BackingWrite(const FileDescriptor &fd, const void *buf,
                                    size_t count);

// writev(2): the bytes written from `iovcnt` iovecs.
absl::StatusOr<size_t> BackingWritev(const FileDescriptor &fd,
                                     const struct iovec *iov, int iovcnt);

// mount(2) and umount2(2). Null `source`, `fstype` and `data` are allowed.
absl::Status BackingMount(const char *source, std::string_view target,
                          const char *fstype, uint64_t flags, const void *data);
absl::Status BackingUmount2(std::string_view target, int flags);

// The same calls as overloads of the thin functions of bedrock/syscalls.h, on
// the descriptor types of bedrock/backing_fd.h: syscalls::read(backing_fd, ...)
// is the thin read of the descriptor inside. The thin functions do not take a
// BackingFd, so a raw call on one does not compile, and a fault or a trace
// hooks the overload's own symbol (not the Backing* twin's: a link-time wrap
// only rewrites a reference from another object file, which the twin's call
// from these overloads is not). Only the calls that name a backing
// descriptor have an overload: the by-path ones (getxattr, truncate, mount,
// ...) have no argument whose type could tell them apart.
namespace syscalls {

absl::StatusOr<size_t> read(const BackingFd &fd, void *buf, size_t count);
absl::StatusOr<size_t> readv(const BackingFd &fd, const struct iovec *iov,
                             int iovcnt);
// O_CLOEXEC is unconditionally added.
absl::StatusOr<BackingFd> openat(BackingDirFd dirfd, std::string_view pathname,
                                 int flags = 0, mode_t mode = 0);
absl::StatusOr<struct statvfs> fstatvfs(const BackingFd &fd);
absl::StatusOr<struct stat> fstat(const BackingFd &fd);
absl::StatusOr<struct stat> fstatat(BackingDirFd dirfd,
                                    std::string_view pathname, int flags = 0);
absl::Status name_to_handle_at(BackingDirFd dirfd, std::string_view pathname,
                               file_handle &handle, int &mount_id,
                               int flags = 0);
// O_CLOEXEC is unconditionally added.
absl::StatusOr<BackingFd> open_by_handle_at(const BackingFd &mount_fd,
                                            const file_handle &handle,
                                            int flags = 0);
absl::StatusOr<ssize_t> getdents64(const BackingFd &fd, void *dirp,
                                   size_t count);
absl::StatusOr<off_t> lseek(const BackingFd &fd, off_t offset, int whence);
absl::StatusOr<struct statx> statx(BackingDirFd dirfd, std::string_view path,
                                   int flags, unsigned int mask);
absl::StatusOr<struct statfs> fstatfs(const BackingFd &fd);
absl::StatusOr<size_t> readlinkat(BackingDirFd dirfd, std::string_view path,
                                  void *buf, size_t size);
absl::StatusOr<size_t> fgetxattr(const BackingFd &fd, std::string_view name,
                                 void *value, size_t size);
absl::StatusOr<size_t> flistxattr(const BackingFd &fd, void *list, size_t size);
absl::Status fsetxattr(const BackingFd &fd, std::string_view name,
                       std::span<const uint8_t> value, int flags);
absl::Status fremovexattr(const BackingFd &fd, std::string_view name);
absl::Status fchmodat(BackingDirFd dirfd, std::string_view path, mode_t mode,
                      int flags);
absl::Status utimensat(BackingDirFd dirfd, std::string_view path,
                       const struct timespec times[2], int flags);
absl::Status linkat(BackingDirFd olddirfd, std::string_view oldpath,
                    BackingDirFd newdirfd, std::string_view newpath, int flags);
absl::Status unlinkat(BackingDirFd dirfd, std::string_view path, int flags);
absl::Status renameat2(BackingDirFd olddirfd, std::string_view oldpath,
                       BackingDirFd newdirfd, std::string_view newpath,
                       unsigned int flags);
absl::Status mkdirat(BackingDirFd dirfd, std::string_view path, mode_t mode);
absl::Status mknodat(BackingDirFd dirfd, std::string_view path, mode_t mode,
                     dev_t dev);
absl::Status symlinkat(std::string_view target, BackingDirFd newdirfd,
                       std::string_view linkpath);
absl::Status fchmod(const BackingFd &fd, mode_t mode);
absl::Status fchownat(BackingDirFd dirfd, std::string_view path, uid_t owner,
                      gid_t group, int flags);
absl::Status futimens(const BackingFd &fd, const struct timespec times[2]);
absl::Status ftruncate(const BackingFd &fd, off_t length);
absl::Status fsync(const BackingFd &fd);
absl::Status fdatasync(const BackingFd &fd);
absl::Status syncfs(const BackingFd &fd);
absl::Status fallocate(const BackingFd &fd, int mode, off_t offset, off_t len);
absl::StatusOr<size_t> pread(const BackingFd &fd, void *buf, size_t count,
                             off_t offset);
absl::StatusOr<size_t> preadv(const BackingFd &fd, const struct iovec *iov,
                              int iovcnt, off_t offset);
absl::StatusOr<size_t> copy_file_range(const BackingFd &fd_in, off_t off_in,
                                       const BackingFd &fd_out, off_t off_out,
                                       size_t len, unsigned int flags);
absl::StatusOr<size_t> pwrite(const BackingFd &fd, const void *buf,
                              size_t count, off_t offset);
absl::StatusOr<size_t> pwritev(const BackingFd &fd, const struct iovec *iov,
                               int iovcnt, off_t offset);
absl::StatusOr<size_t> write(const BackingFd &fd, const void *buf,
                             size_t count);
absl::StatusOr<size_t> writev(const BackingFd &fd, const struct iovec *iov,
                              int iovcnt);

// The calls that have no Backing* twin: each acts on the object a backing
// descriptor refers to. The by-link ones (getxattr, listxattr, setxattr,
// removexattr, truncate, open, fchmodat, utimensat, readlink) act through the
// descriptor's magic link, /proc/self/fd/<n>, which the overload builds, so
// that they work on an O_PATH descriptor, which the f* calls refuse, and the
// path never leaves this layer. Each overload's name is the path call's.

// open_tree(2) of the mount at `path` relative to `dirfd` (AT_EMPTY_PATH with
// an empty `path`: `dirfd`'s own), or with OPEN_TREE_CLONE a detached copy of
// it. OPEN_TREE_CLOEXEC is unconditionally added.
absl::StatusOr<BackingFd> open_tree(const BackingFd &dirfd,
                                    std::string_view path, unsigned int flags);
// inotify_add_watch(2) of `mask` on the object `target` refers to, on the
// inotify instance `inotify`: the watch descriptor. The magic link must be
// followed to reach the object (fs/notify/inotify/inotify_user.c:
// inotify_add_watch follows it only without IN_DONT_FOLLOW, and a watch
// with it is on the link's own inode, which reports nothing of the object), so
// a mask with IN_DONT_FOLLOW is InvalidArgument.
// Pinned: BackingCallsFactsTest.InotifyDontFollowWatchesTheLinkNotTheObject
absl::StatusOr<int> inotify_add_watch(const FileDescriptor &inotify,
                                      const BackingFd &target, uint32_t mask);
absl::StatusOr<size_t> getxattr(const BackingFd &fd, std::string_view name,
                                void *value, size_t size);
absl::StatusOr<size_t> listxattr(const BackingFd &fd, void *list, size_t size);
absl::Status setxattr(const BackingFd &fd, std::string_view name,
                      std::span<const uint8_t> value, int flags);
absl::Status removexattr(const BackingFd &fd, std::string_view name);
absl::Status truncate(const BackingFd &fd, off_t length);
// open(2) of the object `fd` refers to, with `flags` and `mode` (O_CLOEXEC is
// unconditionally added): a new descriptor, which may be a read-write one of
// an O_PATH `fd`, or with O_TMPFILE an unnamed file in the directory `fd`
// refers to. InvalidArgument for what stops at the magic link and so would
// not open the object: O_NOFOLLOW (fs/open.c:build_open_flags leaves out
// LOOKUP_FOLLOW; with O_PATH it would be a descriptor of the procfs link's
// own inode, which no backing descriptor may be), and O_CREAT with O_EXCL
// together (build_open_flags adds O_NOFOLLOW to them, and the open of the link
// that exists is EEXIST).
// Pinned: BackingCallsFactsTest.NoFollowOpensTheLinkItself
absl::StatusOr<BackingFd> open(const BackingFd &fd, int flags, mode_t mode = 0);
absl::Status fchmodat(const BackingFd &fd, mode_t mode);
absl::Status utimensat(const BackingFd &fd, const struct timespec times[2]);
// readlinkat(2) of the magic link of `fd` in `fd_dir`, a descriptor of the
// calling thread's /proc/thread-self/fd (opened before a change of root, as
// CloneSource does: "/proc/self/fd/<n>" is resolved from the root at the call,
// which may have no /proc): the object's path from the reader's root, or on a
// detached open_tree clone from the clone's (fs/d_path.c), with " (deleted)"
// after it if it was unlinked. At most PATH_MAX - 1 bytes: a longer path is
// ENAMETOOLONG (fs/proc/base.c:do_proc_readlink).
// Pinned: BackingCallsFactsTest.ReadlinkOfTheLinkIsDPathAtMostPathMaxMinusOne
// Pinned: CloneFactsTest.ReadlinkOnACloneIsFromItsRootAndSaysDeleted
// Pinned: CloneFactsTest.SetnsIntoItsOwnNamespaceLeavesAChroot
absl::StatusOr<std::string> readlink(const FileDescriptor &fd_dir,
                                     const BackingFd &fd);

// ioctl(2) of the request that registers `backing` on `device`, the FUSE
// device (FUSE_DEV_IOC_BACKING_OPEN, bedrock/ioctl_fuse_backing_open.h): its
// backing id. The one request whose argument is a descriptor. Defined in
// backing_syscalls.cc for that request alone, so that it has a symbol to hook.
template <uint64_t kRequest>
  requires(IoctlWithArgument<kRequest> &&
           std::is_same_v<typename IoctlRequest<kRequest>::Argument,
                          const FileDescriptor &>)
absl::StatusOr<IoctlResult<kRequest>> ioctl(const FileDescriptor &device,
                                            const BackingFd &backing);

// ioctl(2) of a request known only when the program runs, its arguments
// passed on as they are (syscalls::ioctl).
absl::StatusOr<int> ioctl(const BackingFd &fd, uint64_t request,
                          auto &&...args) {
  return syscalls::ioctl(BackingAccess::Get(fd), request,
                         std::forward<decltype(args)>(args)...);
}

// ioctl(2) of `kRequest`, with the argument its IoctlRequest names, or none.
template <uint64_t kRequest>
  requires IoctlWithArgument<kRequest>
absl::StatusOr<IoctlResult<kRequest>> ioctl(
    const BackingFd &fd, typename IoctlRequest<kRequest>::Argument argument) {
  return syscalls::ioctl<kRequest>(BackingAccess::Get(fd), argument);
}
// Not of a request that opens a descriptor (NS_GET_PARENT): its result would
// be a raw FileDescriptor, and no caller makes one on a backing descriptor.
template <uint64_t kRequest>
  requires(IoctlWithoutArgument<kRequest> &&
           !std::is_same_v<IoctlResult<kRequest>, FileDescriptor>)
absl::StatusOr<IoctlResult<kRequest>> ioctl(const BackingFd &fd) {
  return syscalls::ioctl<kRequest>(BackingAccess::Get(fd));
}

// fcntl(2), the commands of syscalls::fcntl.
template <int kCommand>
  requires(kCommand == F_GETFD || kCommand == F_GETFL)
absl::StatusOr<int> fcntl(const BackingFd &fd) {
  return syscalls::fcntl<kCommand>(BackingAccess::Get(fd));
}
template <int kCommand>
  requires(kCommand == F_SETFL)
absl::Status fcntl(const BackingFd &fd, int flags) {
  return syscalls::fcntl<kCommand>(BackingAccess::Get(fd), flags);
}

}  // namespace syscalls

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
namespace syscalls {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock::syscalls;
}  // namespace syscalls
}  // namespace dcfs

#endif  // BEDROCK_BACKING_SYSCALLS_H_
