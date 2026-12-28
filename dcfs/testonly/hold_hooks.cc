// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Test-only holds for the daemon's crash tests (test/qemu/guest/
// rename_crash_test.cc), by link-time --wrap
// (docs/rules/design/link-time-fault-injection.md) of `pwrite64`,
// BackingRenameat2 and `fsync`, in //dcfs:main_static_hold only.
//
// While `$DCFS_HOLD_DIR/armed` exists, every pwrite to a file under
// `$DCFS_HOLD_CACHE_PREFIX` and every backing rename writes 'W' or 'R' to the
// FIFO `event`, then blocks reading one byte of the FIFO `gate`; while
// `$DCFS_HOLD_DIR/after_rename` exists too, every backing rename also writes
// 'r' and blocks once it is done (the daemon with its lock file at its
// device's name, before it serves: startup_window_test). The test sees where
// the daemon is without polling and cuts the power or releases it.
//
// While `$DCFS_HOLD_DIR/fail_wal_fsync` exists, every fsync of a -wal file
// under `$DCFS_HOLD_CACHE_PREFIX` fails with EIO, as a cache disk's I/O
// error makes it (poison_cache_test). SQLite's unix VFS syncs
// with fsync (os_unix.c defines fdatasync to fsync unless HAVE_FDATASYNC).
//
// The backing calls of kernel_cache_test's error cases fail with EIO, as a
// backing disk's I/O error makes them, by --wrap of BackingOpenat and
// BackingFchmodat2: while `$DCFS_HOLD_DIR/fail_probe_<name>` exists, every
// O_PATH open of the name `name` (a create's probe of the object it made,
// RecordNewChild's); while `$DCFS_HOLD_DIR/fail_chmod` exists, every chmod
// (a SETATTR's mode step, after its size step: SetAttrFd).
//
// While `$DCFS_HOLD_DIR/fail_fsopen` exists, syscalls::fsopen fails with
// EPERM, as it does for a daemon without CAP_SYS_ADMIN, so that the start's
// own fusectl mount (bedrock/fusectl.h) fails (startup_window_test).
//
// While `$DCFS_HOLD_DIR/fail_ready_send` exists, a sendmsg (the startup
// channel's alone) fails with EBADF, so that the daemon cannot tell its waiting
// wrapper that it serves (startup_window_test).
//
// While `$DCFS_HOLD_DIR/before_attach` exists, the mount wrapper writes 'A' to
// `event` and blocks as above before it attaches the daemon's mount; while
// `$DCFS_HOLD_DIR/after_attach` exists, it writes 'a' and blocks once it has.
// While `$DCFS_HOLD_DIR/fail_init` exists, the daemon refuses the kernel's
// FUSE_INIT (startup_window_test).
//
// While `$DCFS_HOLD_DIR/fail_mount_id` exists, SourceMountId fails with EIO,
// so that main.cc's start cannot say which instance of the backing it serves
// (startup_window_test).

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/fuse_init_policy.h"
#include "dcfs/mounts_below.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"

extern "C" {
// The wrapped libc functions: the linker resolves these names.
ssize_t __real_pwrite64(int fd, const void *absl_nullable buf, size_t count,
                        off64_t offset);
int __real_fsync(int fd);
ssize_t __real_sendmsg(int fd, const struct msghdr *absl_nonnull message,
                       int flags);
// The prototype of each function the linker's --wrap calls instead.
decltype(__real_pwrite64) __wrap_pwrite64;
decltype(__real_fsync) __wrap_fsync;
decltype(__real_sendmsg) __wrap_sendmsg;
}

namespace dcfs {

// The wrapped function (external linkage: the linker resolves this name).
absl::Status
RealRenameat2(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd, std::string_view newpath, unsigned int flags) asm(
    "__real__ZN7bedrock16BackingRenameat2ENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEES0_S5_j");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::Status
WrapRenameat2(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd, std::string_view newpath, unsigned int flags) asm(
    "__wrap__ZN7bedrock16BackingRenameat2ENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEES0_S5_j");
// NOLINTEND(misc-use-internal-linkage)

// The wrapped functions (external linkage: the linker resolves these names).
absl::StatusOr<FileDescriptor>
RealOpenat(DirFd dirfd, std::string_view pathname, int flags, mode_t mode) asm(
    "__real__ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEij");
absl::Status
RealFchmodat2(DirFd dirfd, std::string_view path, mode_t mode, int flags) asm(
    "__real__ZN7bedrock16BackingFchmodat2ENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEji");

absl::StatusOr<FileDescriptor>
RealFsopen(std::string_view fsname, unsigned int flags) asm(
    "__real__ZN7bedrock8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEj");
absl::StatusOr<uint64_t> RealSourceMountId(const HeldSourceMount &source) asm(
    "__real__ZN4dcfs13SourceMountIdERKNS_15HeldSourceMountE");

absl::Status
RealMoveMount(DirFd from_dirfd, std::string_view from_path, DirFd to_dirfd, std::string_view to_path, unsigned int flags) asm(
    "__real__ZN7bedrock8syscalls10move_mountENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEES1_S6_j");
absl::StatusOr<InitChoice>
RealChooseInit(const InitOffer &offer, uint32_t max_stack_depth, uint32_t page_size, SymlinkRereads symlink_rereads, PosixAcls posix_acls, CloseOrder close_order) asm(
    "__real__ZN4dcfs10ChooseInitERKNS_9InitOfferEjjNS_14SymlinkRereadsENS_"
    "9PosixAclsENS_10CloseOrderE");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
absl::Status
WrapMoveMount(DirFd from_dirfd, std::string_view from_path, DirFd to_dirfd, std::string_view to_path, unsigned int flags) asm(
    "__wrap__ZN7bedrock8syscalls10move_mountENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEES1_S6_j");
absl::StatusOr<InitChoice>
WrapChooseInit(const InitOffer &offer, uint32_t max_stack_depth, uint32_t page_size, SymlinkRereads symlink_rereads, PosixAcls posix_acls, CloseOrder close_order) asm(
    "__wrap__ZN4dcfs10ChooseInitERKNS_9InitOfferEjjNS_14SymlinkRereadsENS_"
    "9PosixAclsENS_10CloseOrderE");
absl::StatusOr<uint64_t> WrapSourceMountId(const HeldSourceMount &source) asm(
    "__wrap__ZN4dcfs13SourceMountIdERKNS_15HeldSourceMountE");
absl::StatusOr<FileDescriptor>
WrapFsopen(std::string_view fsname, unsigned int flags) asm(
    "__wrap__ZN7bedrock8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEj");
absl::StatusOr<FileDescriptor>
WrapOpenat(DirFd dirfd, std::string_view pathname, int flags, mode_t mode) asm(
    "__wrap__ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEij");
absl::Status
WrapFchmodat2(DirFd dirfd, std::string_view path, mode_t mode, int flags) asm(
    "__wrap__ZN7bedrock16BackingFchmodat2ENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEji");
// NOLINTEND(misc-use-internal-linkage)

namespace {

// The fds of the two FIFOs, opened on the first armed call.
struct Channel {
  absl::StatusOr<FileDescriptor> event;
  absl::StatusOr<FileDescriptor> gate;
};

std::string Env(std::string_view name) {
  std::string key(name);
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing calls setenv in the daemon
  return std::string(absl::NullSafeStringView(std::getenv(key.c_str())));
}

std::string HoldPath(std::string_view leaf) {
  std::string dir = Env("DCFS_HOLD_DIR");
  if (dir.empty()) return "";
  return absl::StrCat(dir, "/", leaf);
}

bool Armed() {
  std::string armed = HoldPath("armed");
  return !armed.empty() && syscalls::stat(armed).ok();
}

// Reports `what` and waits for the test's release. The reader of `event`
// and the writer of `gate` exist (the test opened them before arming), so the
// opens do not block.
void Hold(char what) {
  static const absl::NoDestructor<Channel> kChannel(Channel{
      .event = syscalls::open(HoldPath("event"), O_WRONLY),
      .gate = syscalls::open(HoldPath("gate"), O_RDONLY),
  });
  if (!kChannel->event.ok() || !kChannel->gate.ok()) {
    LOG(ERROR) << "hold_hooks: cannot open the FIFOs: "
               << kChannel->event.status() << " " << kChannel->gate.status();
    return;
  }
  if (!BackingWrite(*kChannel->event, &what, 1).ok()) return;
  // EOF (the test is gone) also releases: nothing is left to hold for.
  char released = 0;
  BackingRead(*kChannel->gate, &released, 1).status().IgnoreError();
}

// The path `fd` names if it is a file under $DCFS_HOLD_CACHE_PREFIX, else
// nullopt.
std::optional<std::string> CacheFile(int fd) {
  std::string directory = Env("DCFS_HOLD_CACHE_PREFIX");
  if (directory.empty()) return std::nullopt;
  // The directory's files: /cache must not match /cache2.
  std::string prefix = absl::StrCat(directory, "/");
  absl::StatusOr<std::string> target =
      syscalls::readlink(absl::StrCat("/proc/self/fd/", fd));
  if (!target.ok() || !target->starts_with(prefix)) return std::nullopt;
  return *std::move(target);
}

bool UnderCachePrefix(int fd) { return CacheFile(fd).has_value(); }

// Whether an fsync of `fd` fails: a -wal file under the cache prefix while
// `fail_wal_fsync` exists.
bool FailsWalFsync(int fd) {
  std::string armed = HoldPath("fail_wal_fsync");
  if (armed.empty() || !syscalls::stat(armed).ok()) return false;
  std::optional<std::string> file = CacheFile(fd);
  return file.has_value() && file->ends_with("-wal");
}

// Whether `dir` is $DCFS_COUNTERS_DIR: the testonly daemon's counters files
// (dcfs/testonly/cost_counter.cc) are made there by renames of their own, at
// every request, which are not the daemon's protocol: a hold stops at the
// renames of the daemon's own files, not at its bookkeeping.
bool IsCountersDir(DirFd dir) {
  const FileDescriptor *fd = dir.descriptor();
  std::string counters = Env("DCFS_COUNTERS_DIR");
  if (fd == nullptr || counters.empty()) return false;
  absl::StatusOr<struct stat> held = BackingFstat(*fd);
  absl::StatusOr<struct stat> named = BackingFstatat(DirFd::kCwd, counters);
  return held.ok() && named.ok() && held->st_dev == named->st_dev &&
         held->st_ino == named->st_ino;
}

// Whether `leaf` exists in $DCFS_HOLD_DIR: one of the failures armed.
bool ArmedFailure(std::string_view leaf) {
  std::string armed = HoldPath(leaf);
  return !armed.empty() && syscalls::stat(armed).ok();
}

}  // namespace

absl::StatusOr<FileDescriptor> WrapOpenat(DirFd dirfd,
                                          std::string_view pathname, int flags,
                                          mode_t mode) {
  // A name, not a path: the probe opens it in its parent.
  if ((flags & O_PATH) != 0 && !pathname.empty() &&
      !absl::StrContains(pathname, '/') &&
      ArmedFailure(absl::StrCat("fail_probe_", pathname))) {
    return ErrnoToStatus(EIO, "hold_hooks: fail_probe");
  }
  return RealOpenat(dirfd, pathname, flags, mode);
}

absl::StatusOr<FileDescriptor> WrapFsopen(std::string_view fsname,
                                          unsigned int flags) {
  if (ArmedFailure("fail_fsopen")) {
    return ErrnoToStatus(
        EPERM, absl::StrCat("fsopen(", fsname, ") (hold_hooks: fail_fsopen)"));
  }
  return RealFsopen(fsname, flags);
}

absl::StatusOr<uint64_t> WrapSourceMountId(const HeldSourceMount &source) {
  if (ArmedFailure("fail_mount_id")) {
    return ErrnoToStatus(EIO, "hold_hooks: fail_mount_id");
  }
  return RealSourceMountId(source);
}

absl::Status WrapMoveMount(DirFd from_dirfd, std::string_view from_path,
                           DirFd to_dirfd, std::string_view to_path,
                           unsigned int flags) {
  if (ArmedFailure("before_attach")) Hold('A');
  absl::Status moved =
      RealMoveMount(from_dirfd, from_path, to_dirfd, to_path, flags);
  if (ArmedFailure("after_attach")) Hold('a');
  return moved;
}

absl::StatusOr<InitChoice> WrapChooseInit(const InitOffer &offer,
                                          uint32_t max_stack_depth,
                                          uint32_t page_size,
                                          SymlinkRereads symlink_rereads,
                                          PosixAcls posix_acls,
                                          CloseOrder close_order) {
  if (ArmedFailure("fail_init")) {
    return FailedPreconditionErrorBuilder() << "hold_hooks: fail_init";
  }
  return RealChooseInit(offer, max_stack_depth, page_size, symlink_rereads,
                        posix_acls, close_order);
}

absl::Status WrapFchmodat2(DirFd dirfd, std::string_view path, mode_t mode,
                           int flags) {
  if (ArmedFailure("fail_chmod")) {
    return ErrnoToStatus(EIO, "hold_hooks: fail_chmod");
  }
  return RealFchmodat2(dirfd, path, mode, flags);
}

absl::Status WrapRenameat2(DirFd olddirfd, std::string_view oldpath,
                           DirFd newdirfd, std::string_view newpath,
                           unsigned int flags) {
  bool bookkeeping = IsCountersDir(newdirfd);
  if (!bookkeeping && Armed()) Hold('R');
  absl::Status renamed =
      RealRenameat2(olddirfd, oldpath, newdirfd, newpath, flags);
  std::string after = HoldPath("after_rename");
  if (!bookkeeping && Armed() && syscalls::stat(after).ok()) Hold('r');
  return renamed;
}

}  // namespace dcfs

extern "C" {

// _FILE_OFFSET_BITS=64 (the build's flag) makes the headers' `pwrite` the
// symbol `pwrite64`, which is what SQLite's table and dcfs's own calls
// reference. The linker resolves this name.
// NOLINTNEXTLINE(readability-identifier-naming): the linker's name
ssize_t __wrap_pwrite64(int fd, const void *absl_nullable buf, size_t count,
                        off64_t offset) {
  if (dcfs::Armed() && dcfs::UnderCachePrefix(fd)) {
    dcfs::Hold('W');
  }
  return __real_pwrite64(fd, buf, count, offset);
}

// The linker resolves this name.
int __wrap_fsync(int fd) {
  if (dcfs::FailsWalFsync(fd)) {
    errno = EIO;
    return -1;
  }
  return __real_fsync(fd);
}

// The linker resolves this name.
ssize_t __wrap_sendmsg(int fd, const struct msghdr *absl_nonnull message,
                       int flags) {
  // A send on no descriptor: EBADF, an error that is not "gone".
  bool fails = dcfs::ArmedFailure("fail_ready_send");
  return __real_sendmsg(fails ? -1 : fd, message, flags);
}

}  // extern "C"
