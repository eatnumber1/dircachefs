// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/fs_faults.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/capability.h>
#include <linux/fuse.h>
#include <linux/magic.h>
#include <linux/stat.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/mman.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/xattr.h>  // IWYU pragma: keep (XATTR_* macros)

#include <array>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/debugging/stacktrace.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/hash/hash.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/source_location.h"
#include "absl/types/span.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/subvolume.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {

namespace {

extern "C" int __real_ioctl(int fd, uint64_t request, ...);

// BTRFS_IOC_GET_SUBVOL_INFO's answer for `fd` into `arg`, if `request` is
// it and `fd` is a fake subvolume's root: whether it answered.
bool AnswerFakeSubvolumeInfo(int fd, uint64_t request, void *arg) {
  if (static_cast<uint32_t>(request) !=
      static_cast<uint32_t>(BTRFS_IOC_GET_SUBVOL_INFO)) {
    return false;
  }
  BorrowedFd borrowed(fd);
  absl::StatusOr<struct stat> st = BackingFstat(borrowed.get());
  if (!st.ok()) {
    ADD_FAILURE() << "fstat of an ioctl's descriptor: " << st.status();
    return false;
  }
  auto it = FakeSubvolumes().find({st->st_dev, st->st_ino});
  if (it == FakeSubvolumes().end()) return false;
  auto *info = static_cast<btrfs_ioctl_get_subvol_info_args *>(arg);
  *info = {};
  info->treeid = it->second;
  absl::c_copy(FakeUuid(it->second), info->uuid);
  return true;
}

// ioctl(2) of `request` on `fd`, but a fake subvolume's root (FakeSubvolumes)
// answers BTRFS_IOC_GET_SUBVOL_INFO as btrfs would.
int FakeSubvolumeOrRealIoctl(int fd, uint64_t request, void *arg) {
  if (AnswerFakeSubvolumeInfo(fd, request, arg)) return 0;
  return __real_ioctl(fd, request, arg);
}

// The kernel's side of FUSE_DEV_IOC_BACKING_OPEN or _CLOSE (`request`), as
// `fake` has it: an open granted the next id or refused with
// `refuse_errno`; a close of the backing id at `arg` (a uint32_t) recorded,
// failing with EBADF if `close_fails`. ioctl(2)'s return.
int FakeBackingIoctl(FakePassthrough &fake, uint64_t request, const void *arg) {
  if (request == FUSE_DEV_IOC_BACKING_CLOSE) {
    auto backing_id = Load<uint32_t>(
        SpanOf(static_cast<const char *>(arg), sizeof(uint32_t)));
    fake.closed.push_back(static_cast<int>(backing_id));
    if (fake.close_fails) {
      errno = EBADF;
      return -1;
    }
    return 0;
  }
  ++fake.asked;
  if (fake.refuse_errno != 0) {
    errno = fake.refuse_errno;
    return -1;
  }
  return fake.next_id++;
}

// Records in `probe` the argument `arg` of a call it answers: its first
// `in_size` bytes, or that it is null, whose bytes are not read.
void RecordArgument(FsIoctlProbe &probe, const void *arg) {
  probe.arg_null = arg == nullptr;
  probe.in.clear();
  if (arg != nullptr) {
    probe.in.assign(static_cast<const char *>(arg), probe.in_size);
  }
}

// What `probe`, if it asks for `request`, has recorded of the call and answers:
// 0 or its errno, or nothing, and the kernel answers.
std::optional<int> ProbeAnswer(FsIoctlProbe &probe, int fd, uint64_t request,
                               void *absl_nullable arg) {
  // Its low 32 bits: the kernel takes the command as an unsigned int.
  if (!probe.enabled || static_cast<uint32_t>(request) != probe.cmd) {
    return std::nullopt;
  }
  ++probe.calls;
  probe.fsuid = syscalls::fsuid();
  absl::StatusOr<syscalls::CapabilitySets> sets = syscalls::capget();
  probe.cap_sys_admin = sets.ok() && sets->effective.Has(CAP_SYS_ADMIN);
  probe.cap_sys_resource = sets.ok() && sets->effective.Has(CAP_SYS_RESOURCE);
  BorrowedFd borrowed(fd);
  absl::StatusOr<struct stat> st = BackingFstat(borrowed.get());
  probe.object = {};
  if (st.ok()) probe.object = *st;
  RecordArgument(probe, arg);
  if (probe.answer.has_value()) {
    absl::c_copy(*probe.answer, static_cast<char *>(arg));
  }
  if (probe.err != 0 || probe.answer.has_value()) return probe.err;
  return std::nullopt;
}

// Makes what a statx said, `stx`, what the fakes above say.
void FakeWhatStatxSaid(struct statx &stx) {
  // chosen: a bit of the 20-bit minor number, so the device differs.
  constexpr uint32_t kOtherMinor = 1U << 19;
  if (FakeSubvolumes().contains(std::pair<dev_t, ino_t>(
          makedev(stx.stx_dev_major, stx.stx_dev_minor), stx.stx_ino))) {
    stx.stx_dev_minor ^= kOtherMinor;
  }
  if (FakeAutomounts().contains(stx.stx_ino)) {
    stx.stx_attributes |= STATX_ATTR_AUTOMOUNT;
  }
  auto it = FakeInodeNumbers().find(stx.stx_ino);
  if (it != FakeInodeNumbers().end()) stx.stx_ino = it->second;
  const FakeNotATime &times = NotATime();
  if (times.atime) stx.stx_atime.tv_nsec = kNanosPerSecond;
  if (times.mtime) stx.stx_mtime.tv_nsec = kNanosPerSecond;
  if (times.ctime) stx.stx_ctime.tv_nsec = kNanosPerSecond;
  if (times.ctime_in_second_0) stx.stx_ctime.tv_sec = 0;
}

// Whether a call is to fail with `err`, 0 for none: then sets errno to it.
bool FailsWith(int err) {
  if (err != 0) errno = err;
  return err != 0;
}

// getxattr(2) of `list`, FakeNfs4Acl's, into `value`.
ssize_t GetFakeNfs4Acl(const std::string &list, std::span<char> value) {
  if (!Nfs4AclFailures().empty()) {
    int err = Nfs4AclFailures().front();
    Nfs4AclFailures().pop_front();
    if (FailsWith(err)) return -1;
  }
  if (value.empty()) return static_cast<ssize_t>(list.size());
  if (list.size() > value.size() && FailsWith(ERANGE)) return -1;
  absl::c_copy(list, value.begin());
  return static_cast<ssize_t>(list.size());
}

// Whether a setxattr(2) or fsetxattr(2) is one of FakeNfs4Acl, which is then
// `value`.
bool SetFakeNfs4Acl(const auto & /*file*/, std::string_view name,
                    const void *absl_nonnull value, size_t size,
                    int /*flags*/) {
  if (!FakeNfs4Acl().has_value() || name != "system.nfs4_acl") return false;
  FakeNfs4Acl().emplace(static_cast<const char *>(value), size);
  return true;
}
// Whether a wrapped call with `args` is one, and so is done.
bool IsFaked(const auto &...args) {
  if constexpr (requires { SetFakeNfs4Acl(args...); }) {
    return SetFakeNfs4Acl(args...);
  }
  return false;
}

// The failure asked for an openat(2) of `path` with `flags`, taken: 0 if none.
int TakeReopenFailure(std::string_view path, int flags) {
  if (path == ".") return std::exchange(RootOpenFailure(), 0);
  if (!OpenatFailsOf().empty() && path == OpenatFailsOf()) return EIO;
  if (!absl::StartsWith(path, "/proc/self/fd/")) return 0;
  if ((flags & O_PATH) != 0) return std::exchange(PathReopenFailure(), 0);
  if ((flags & O_ACCMODE) != O_RDONLY) {
    if (auto hook = std::exchange(WriteReopenHook(), {}); hook) hook(flags);
  }
  return std::exchange((flags & O_ACCMODE) == O_RDONLY ? ReadReopenFailure()
                                                       : WriteReopenFailure(),
                       0);
}

// The backstop under the invariant checks' hooks
// (ProtocolEvents::BackingCall). Every libc call through which backing.cc,
// file_handle.cc and device_id.cc reach the backing filesystem is wrapped
// below and calls this first: one made while a transaction or a statement
// cursor is open aborts, whether or not its call site called the hook, so
// a backing syscall added without a hook fails here. Not wrapped (SQLite
// makes them itself, inside its transactions): open, close, pread,
// pwrite, fsync, fdatasync, ftruncate, fstat, fcntl; nor the variadic
// ioctl and syscall (getdents64).
void NoTransactionAt(const char *call) {
  ::sqlite3 *db = HarnessDb();
  if (db == nullptr) return;
  if (sqlite3_get_autocommit(db) == 0) {
    LOG(FATAL) << "invariant violated: no-transaction-at-backing-call (the "
                  "harness's backstop): "
               << call << " while a transaction is open";
  }
  for (sqlite3_stmt *stmt = sqlite3_next_stmt(db, nullptr); stmt != nullptr;
       stmt = sqlite3_next_stmt(db, stmt)) {
    if (sqlite3_stmt_busy(stmt) != 0) {
      LOG(FATAL) << "invariant violated: no-transaction-at-backing-call (the "
                    "harness's backstop): "
                 << call << " while a statement is part way through its rows: "
                 << sqlite3_sql(stmt);
    }
  }
}

// The functions that are being run from the workload on, as a number.
size_t PathHere() {
  std::array<void *, kMaxFrames> frames = {};
  int depth = absl::GetStackTrace(frames.data(), kMaxFrames, /*skip_count=*/1);
  CHECK_GT(depth, Sweep().frames_below);
  CHECK_LT(depth, kMaxFrames);
  return absl::HashOf(absl::MakeConstSpan(frames).first(
      static_cast<size_t>(depth - Sweep().frames_below)));
}

bool FailInjected(const char *call) { return FailWith(InjectedFault(call)); }

// What `call`, the libc call `name`, answers: as NameChanges or OtherChanges
// says, if that is about it.
template <typename Result>
Result Answer(std::string_view name, absl::FunctionRef<Result()> call) {
  bool is_other = name == "unlinkat" || name == "mkdirat";
  if (!is_other && name != "renameat2" && name != "linkat") return call();
  std::deque<NameChange> &changes = is_other ? OtherChanges() : NameChanges();
  if (changes.empty()) return call();
  NameChange change = changes.front();
  changes.pop_front();
  if (change == NameChange::kExists && FailWith(EEXIST)) return -1;
  Result result = change == NameChange::kRefused ? -1 : call();
  if (change != NameChange::kDone && FailWith(EIO)) return -1;
  return result;
}

}  // namespace
}  // namespace dcfs

extern "C" int __real_fstatfs64(int d, struct statfs64 *b);

namespace dcfs {
namespace {

// Whether `dirfd` is a descriptor on procfs: ProcDir's, whose calls
// reach a caller's /proc entries, not the backing filesystem. They are none
// of the backstop's, the fault sweep's or the slope tests' backing calls.
// AT_FDCWD is not a descriptor: fstatfs fails, and the call counts.
bool OnProcfs(int dirfd) {
  struct statfs64 fs{};
  return __real_fstatfs64(dirfd, &fs) == 0 && fs.f_type == PROC_SUPER_MAGIC;
}

// Whether a wrapped call's arguments start with a descriptor on procfs
// (OnProcfs); a call whose first argument is no descriptor is not.
bool BeneathProcfs(int dirfd, const auto &...) { return OnProcfs(dirfd); }
bool BeneathProcfs(const auto &...) { return false; }

}  // namespace
}  // namespace dcfs

extern "C" {
// The kernel's side of FUSE_DEV_IOC_BACKING_OPEN and _CLOSE, whoever issues
// them; every other request goes to the real ioctl, its one argument passed
// on.
// The request is ioctl(2)'s unsigned long, which is uint64_t on the 64-bit
// targets dcfs builds for.
// (Before it, as before each wrapper below, its prototype.)
decltype(dcfs::__real_ioctl) __wrap_ioctl;
int __wrap_ioctl(int fd, uint64_t request, ...) {
  va_list args;
  va_start(args, request);
  void *arg = va_arg(args, void *);
  va_end(args);
  // Each way the wrapper answers instead of the kernel's ioctl.
  auto fired = [] {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "ioctl"){dcfs::WrapperScope::kSuite, ""};
    calls.Fired();
  };
  // What a fake answers, if one does: 0 or an errno.
  std::optional<int> answer =
      dcfs::BtrfsSync().Answers(request)
          ? std::optional<int>(dcfs::BtrfsSync().Call())
          : dcfs::ProbeAnswer(dcfs::FsIoctl(), fd, request, arg);
  if (answer.has_value()) {
    fired();
    if (*answer == 0) return 0;
    errno = *answer;
    return -1;
  }
  dcfs::FakePassthrough &fake = dcfs::Passthrough();
  if (!fake.enabled || (request != FUSE_DEV_IOC_BACKING_OPEN &&
                        request != FUSE_DEV_IOC_BACKING_CLOSE)) {
    return dcfs::FakeSubvolumeOrRealIoctl(fd, request, arg);
  }
  fired();
  return dcfs::FakeBackingIoctl(fake, request, arg);
}
int __real_close(int fd);
decltype(__real_close) __wrap_close;
int __wrap_close(int fd) {
  // Not counted: Fired() sets up the counters' shared page, which closes a
  // descriptor, so counting here recurses into the first call's setup.
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm("__dcfs_wrapper_calls_close"){
          dcfs::WrapperScope::kOptional,
          "every test closes descriptors; the counter is not read"};
  if (std::vector<ino_t> *recorded = dcfs::ClosedInodes();
      recorded != nullptr) {
    // A borrowed descriptor: the number this hook is called with.
    dcfs::BorrowedFd borrowed(fd);
    if (absl::StatusOr<struct stat> st = dcfs::BackingFstat(borrowed.get());
        st.ok()) {
      recorded->push_back(st->st_ino);
    }
  }
  if (dcfs::CloseFailure() != 0) {
    dcfs::BorrowedFd borrowed(fd);
    dcfs::FailedClosesFlags() =
        dcfs::syscalls::fcntl<F_GETFL>(borrowed.get()).value_or(-1);
  }
  int closed = __real_close(fd);
  if (dcfs::FailsWith(std::exchange(dcfs::CloseFailure(), 0))) return -1;
  return closed;
}
int __real_open_by_handle_at(int mount_fd, struct file_handle *handle,
                             int flags);
decltype(__real_open_by_handle_at) __wrap_open_by_handle_at;
int __wrap_open_by_handle_at(int mount_fd, struct file_handle *handle,
                             int flags) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "open_by_handle_at"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("open_by_handle_at");
  if (dcfs::FailInjected("open_by_handle_at")) return -1;
  absl::AnyInvocable<void()> hook = std::exchange(dcfs::OpenByHandleHook(), {});
  if (hook) hook();
  if (!dcfs::OpenByHandleFailures().empty()) {
    const int err = dcfs::OpenByHandleFailures().front();
    dcfs::OpenByHandleFailures().pop_front();
    if (err != 0) {
      errno = err;
      return -1;
    }
  }
  if ((flags & O_ACCMODE) != O_RDONLY &&
      dcfs::FailsWith(dcfs::OpenByHandleToWriteFailure())) {
    return -1;
  }
  return __real_open_by_handle_at(mount_fd, handle, flags);
}
int __real_name_to_handle_at(int dirfd, const char *pathname,
                             struct file_handle *handle, int *mount_id,
                             int flags);
decltype(__real_name_to_handle_at) __wrap_name_to_handle_at;
int __wrap_name_to_handle_at(int dirfd, const char *pathname,
                             struct file_handle *handle, int *mount_id,
                             int flags) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "name_to_handle_at"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("name_to_handle_at");
  if (dcfs::FailInjected("name_to_handle_at")) return -1;
  absl::AnyInvocable<void()> hook = std::exchange(dcfs::NameToHandleHook(), {});
  if (hook) hook();
  if (int err = std::exchange(dcfs::NameToHandleFailure(), 0); err != 0) {
    errno = err;
    return -1;
  }
  return __real_name_to_handle_at(dirfd, pathname, handle, mount_id, flags);
}

int __real_statx(int dirfd, const char *path, int flags, unsigned int mask,
                 struct statx *buf);
decltype(__real_statx) __wrap_statx;
int __wrap_statx(int dirfd, const char *path, int flags, unsigned int mask,
                 struct statx *buf) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "statx"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("statx");
  if (absl::AnyInvocable<void()> hook = std::exchange(dcfs::StatxHook(), {});
      hook) {
    hook();
  }
  if (dcfs::FailInjected("statx")) return -1;
  if (int err = std::exchange(dcfs::StatxFailure(), 0); err != 0) {
    errno = err;
    return -1;
  }
  int ret = __real_statx(dirfd, path, flags, mask, buf);
  if (ret == 0) dcfs::FakeWhatStatxSaid(*buf);
  return ret;
}
int __real_syncfs(int fd);
decltype(__real_syncfs) __wrap_syncfs;
int __wrap_syncfs(int fd) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "syncfs"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("syncfs");
  if (dcfs::FailInjected("syncfs")) return -1;
  if (dcfs::FailWith(std::exchange(dcfs::SyncfsFailure(), 0))) return -1;
  absl::AnyInvocable<void()> hook = std::exchange(dcfs::SyncfsHook(), {});
  if (hook) hook();
  return __real_syncfs(fd);
}
// Not a backstop: SQLite fsyncs its WAL inside a transaction.
int __real_fsync(int fd);
decltype(__real_fsync) __wrap_fsync;
int __wrap_fsync(int fd) {
  if (dcfs::Syncs().recording) {
    absl::StatusOr<struct stat> st =
        dcfs::BackingFstat(dcfs::BorrowedFd(fd).get());
    CHECK_OK(st.status());
    dcfs::Syncs().fsync.push_back(st->st_ino);
  }
  if (dcfs::FsyncFailsFor() != 0) {
    absl::StatusOr<struct stat> st =
        dcfs::BackingFstat(dcfs::BorrowedFd(fd).get());
    CHECK_OK(st.status());
    if (st->st_ino == dcfs::FsyncFailsFor()) {
      [[gnu::section("dcfs_wrappers"),
        gnu::used]] static constinit dcfs::WrapperCalls
          calls asm(
              "__dcfs_wrapper_calls_"
              "fsync"){dcfs::WrapperScope::kSuite, ""};
      calls.Fired();
      if (dcfs::FsyncFailsOnce()) dcfs::FsyncFailsFor() = 0;
      errno = dcfs::FsyncErrno();
      return -1;
    }
  }
  return __real_fsync(fd);
}
// Which of fsync and fdatasync an FSYNC's flag reached (dcfs::Syncs).
int __real_fdatasync(int fd);
decltype(__real_fdatasync) __wrap_fdatasync;
int __wrap_fdatasync(int fd) {
  if (dcfs::Syncs().recording) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fdatasync"){dcfs::WrapperScope::kSuite, ""};
    calls.Fired();
    absl::StatusOr<struct stat> st =
        dcfs::BackingFstat(dcfs::BorrowedFd(fd).get());
    CHECK_OK(st.status());
    dcfs::Syncs().fdatasync.push_back(st->st_ino);
  }
  return __real_fdatasync(fd);
}

ssize_t __real_process_vm_readv(pid_t pid, const struct iovec *local,
                                uint64_t liovcnt, const struct iovec *remote,
                                uint64_t riovcnt, uint64_t flags);
decltype(__real_process_vm_readv) __wrap_process_vm_readv;
ssize_t __wrap_process_vm_readv(pid_t pid, const struct iovec *local,
                                uint64_t liovcnt, const struct iovec *remote,
                                uint64_t riovcnt, uint64_t flags) {
  if (dcfs::ProcessVmReadvErrno() != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "process_vm_readv"){dcfs::WrapperScope::kSuite, ""};
    calls.Fired();
    errno = dcfs::ProcessVmReadvErrno();
    return -1;
  }
  return __real_process_vm_readv(pid, local, liovcnt, remote, riovcnt, flags);
}

int __real_inotify_init1(int flags);
decltype(__real_inotify_init1) __wrap_inotify_init1;
int __wrap_inotify_init1(int flags) {
  if (dcfs::InotifyInitErrno() != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "inotify_init1"){dcfs::WrapperScope::kSuite, ""};
    calls.Fired();
    errno = dcfs::InotifyInitErrno();
    return -1;
  }
  return __real_inotify_init1(flags);
}

// Not a backstop: SQLite reads its files inside transactions. pread64:
// pread under _FILE_OFFSET_BITS=64.
ssize_t __real_pread64(int fd, void *buf, size_t count, off_t offset);
decltype(__real_pread64) __wrap_pread64;
ssize_t __wrap_pread64(int fd, void *buf, size_t count, off_t offset) {
  if (!dcfs::PreadFailsFor().empty()) {
    absl::StatusOr<struct stat> st =
        dcfs::BackingFstat(dcfs::BorrowedFd(fd).get());
    CHECK_OK(st.status());
    if (dcfs::PreadFailsFor().contains(st->st_ino)) {
      [[gnu::section("dcfs_wrappers"),
        gnu::used]] static constinit dcfs::WrapperCalls
          calls asm(
              "__dcfs_wrapper_calls_"
              "pread64"){dcfs::WrapperScope::kSuite, ""};
      calls.Fired();
      errno = EIO;
      return -1;
    }
  }
  return __real_pread64(fd, buf, count, offset);
}

// The rest of the backstop's wraps (see dcfs::NoTransactionAt): each checks,
// then makes the real call; one beneath a procfs descriptor goes straight
// through (dcfs::BeneathProcfs).
#define DCFS_BACKSTOP(scope, reason, ret, name, params, args)               \
  ret __real_##name params;                                                 \
  decltype(__real_##name) __wrap_##name;                                    \
  ret __wrap_##name params {                                                \
    if (dcfs::BeneathProcfs args) return __real_##name args;                \
    [[gnu::section("dcfs_wrappers"),                                        \
      gnu::used]] static constinit dcfs::WrapperCalls                       \
        calls asm("__dcfs_wrapper_calls_" #name){dcfs::WrapperScope::scope, \
                                                 reason};                   \
    calls.Fired();                                                          \
    dcfs::NoTransactionAt(#name);                                           \
    if (dcfs::FailInjected(#name)) return -1;                               \
    if (dcfs::IsFaked args) return 0;                                       \
    return dcfs::Answer<ret>(#name, [&] { return __real_##name args; });    \
  }
DCFS_BACKSTOP(kSuite, "", int, unlinkat, (int d, const char *p, int f),
              (d, p, f))
DCFS_BACKSTOP(kSuite, "", int, renameat2,
              (int od, const char *op, int nd, const char *np, unsigned f),
              (od, op, nd, np, f))
DCFS_BACKSTOP(kSuite, "", int, mkdirat, (int d, const char *p, mode_t m),
              (d, p, m))
DCFS_BACKSTOP(kSuite, "", int, mknodat,
              (int d, const char *p, mode_t m, dev_t r), (d, p, m, r))
DCFS_BACKSTOP(kSuite, "", int, symlinkat, (const char *t, int d, const char *p),
              (t, d, p))
DCFS_BACKSTOP(kSuite, "", int, linkat,
              (int od, const char *op, int nd, const char *np, int f),
              (od, op, nd, np, f))
DCFS_BACKSTOP(kSuite, "", int, fchownat,
              (int d, const char *p, uid_t u, gid_t g, int f), (d, p, u, g, f))
DCFS_BACKSTOP(kSuite, "", int, utimensat,
              (int d, const char *p, const struct timespec t[2], int f),
              (d, p, t, f))
DCFS_BACKSTOP(kSuite, "", ssize_t, readlinkat,
              (int d, const char *p, char *b, size_t n), (d, p, b, n))
// No wrapper of fgetxattr or flistxattr: dcfs makes neither call (it reads
// xattrs by path, through /proc/self/fd for an O_PATH descriptor), and a
// wrapper nothing reaches fails the build (F1546).
DCFS_BACKSTOP(kSuite, "", int, fsetxattr,
              (int d, const char *n, const void *v, size_t s, int f),
              (d, n, v, s, f))
DCFS_BACKSTOP(kSuite, "", int, fremovexattr, (int d, const char *n), (d, n))
// getxattr and listxattr also record their sizes and run the sizing hooks
// (see dcfs::GetxattrSizedHook).
ssize_t __real_getxattr(const char *p, const char *n, void *v, size_t s);
decltype(__real_getxattr) __wrap_getxattr;
ssize_t __wrap_getxattr(const char *p, const char *n, void *v, size_t s) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "getxattr"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("getxattr");
  if (dcfs::FailInjected("getxattr")) return -1;
  dcfs::Calls().getxattr.push_back(s);
  if (auto it = dcfs::GetxattrFailures().find(n);
      it != dcfs::GetxattrFailures().end() && dcfs::FailWith(it->second)) {
    return -1;
  }
  if (const std::optional<std::string> &fake = dcfs::FakeNfs4Acl();
      fake.has_value() && std::string_view(n) == "system.nfs4_acl") {
    return dcfs::GetFakeNfs4Acl(*fake, dcfs::SpanOf(static_cast<char *>(v), s));
  }
  ssize_t ret = __real_getxattr(p, n, v, s);
  if (v == nullptr && s == 0) {
    absl::AnyInvocable<void()> hook =
        std::exchange(dcfs::GetxattrSizedHook(), {});
    if (hook) hook();
  }
  return ret;
}
ssize_t __real_listxattr(const char *p, char *l, size_t s);
decltype(__real_listxattr) __wrap_listxattr;
ssize_t __wrap_listxattr(const char *p, char *l, size_t s) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "listxattr"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("listxattr");
  if (dcfs::FailInjected("listxattr")) return -1;
  if (dcfs::FailsWith(std::exchange(dcfs::ListxattrFailure(), 0))) return -1;
  dcfs::Calls().listxattr.push_back(s);
  ssize_t ret = __real_listxattr(p, l, s);
  if (l == nullptr && s == 0) {
    absl::AnyInvocable<void()> hook =
        std::exchange(dcfs::ListxattrSizedHook(), {});
    if (hook) hook();
  }
  return ret;
}
DCFS_BACKSTOP(kSuite, "", int, setxattr,
              (const char *p, const char *n, const void *v, size_t s, int f),
              (p, n, v, s, f))
DCFS_BACKSTOP(kSuite, "", int, removexattr, (const char *p, const char *n),
              (p, n))
decltype(__real_fstatfs64) __wrap_fstatfs64;
int __wrap_fstatfs64(int d, struct statfs64 *b) {
  if (dcfs::BeneathProcfs(d, b)) return __real_fstatfs64(d, b);
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "fstatfs64"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("fstatfs64");
  if (dcfs::FailInjected("fstatfs64")) return -1;
  int ret = __real_fstatfs64(d, b);
  if (std::optional<int64_t> type = dcfs::FakeFilesystemType();
      ret == 0 && type.has_value()) {
    b->f_type = *type;
  }
  return ret;
}
DCFS_BACKSTOP(kSuite, "", int, fstatat64,
              (int d, const char *p, struct stat64 *b, int f), (d, p, b, f))
int __real_fstatvfs64(int d, struct statvfs64 *b);
decltype(__real_fstatvfs64) __wrap_fstatvfs64;
int __wrap_fstatvfs64(int d, struct statvfs64 *b) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "fstatvfs64"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("fstatvfs64");
  if (dcfs::FailInjected("fstatvfs64")) return -1;
  if (dcfs::FailWith(dcfs::StatvfsFailure())) return -1;
  int ret = __real_fstatvfs64(d, b);
  if (ret == 0 && dcfs::StatvfsReadOnly()) b->f_flag |= ST_RDONLY;
  return ret;
}
DCFS_BACKSTOP(kSuite, "", int, fallocate64,
              (int d, int m, off64_t o, off64_t l), (d, m, o, l))
DCFS_BACKSTOP(kSuite, "", ssize_t, copy_file_range,
              (int i, loff_t *oi, int o, loff_t *oo, size_t l, unsigned f),
              (i, oi, o, oo, l, f))
#undef DCFS_BACKSTOP

// openat is variadic (the mode, with O_CREAT or O_TMPFILE).
int __real_openat64(int dirfd, const char *path, int flags, ...);
decltype(__real_openat64) __wrap_openat64;
int __wrap_openat64(int dirfd, const char *path, int flags, ...) {
  mode_t mode = 0;
  if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE) {
    va_list ap;
    va_start(ap, flags);
    mode = va_arg(ap, mode_t);
    va_end(ap);
  }
  if (dcfs::FailsWith(dcfs::TakeReopenFailure(path, flags))) return -1;
  if (dcfs::OnProcfs(dirfd)) {
    return __real_openat64(dirfd, path, flags, mode);
  }
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "openat64"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("openat");
  if (dcfs::FailInjected("openat")) return -1;
  return __real_openat64(dirfd, path, flags, mode);
}
}  // extern "C"

// The credential switch's setgroups, bedrock::syscalls::setgroups wrapped at
// link time (DIR_CACHE_FS_TEST_WRAPS; the mangled name is libc++'s
// std::span), and its setfsuid and setfsgid.
namespace dcfs {

// bedrock::syscalls::setgroups(std::span<const gid_t>), mangled (as
// BUILD.bazel's SETGROUPS): an asm label takes a string literal, so the name is
// spelled out.
absl::Status RealSetgroups(std::span<const gid_t> groups) asm(
    "__real__ZN7bedrock8syscalls9setgroupsENSt"
    "3__14spanIKjLm18446744073709551615EEE");
// External linkage is the point: the linker resolves the wrapped calls to it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
absl::Status WrapSetgroups(std::span<const gid_t> groups) asm(
    "__wrap__ZN7bedrock8syscalls9setgroupsENSt"
    "3__14spanIKjLm18446744073709551615EEE");
absl::Status WrapSetgroups(std::span<const gid_t> groups) {
  CredentialFault &fault = Setgroups();
  if (++fault.calls != fault.fail_at) return RealSetgroups(groups);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls9setgroupsENSt"
          "3__14spanIKjLm18446744073709551615EEE"){WrapperScope::kSuite, ""};
  calls.Fired();
  return ErrnoToStatus(fault.err, "setgroups");
}

// bedrock::BackingWriteOut, mangled (as BUILD.bazel's WRITE_OUT).
absl::Status RealWriteOut(const FileDescriptor &) asm(
    "__real__ZN7bedrock15BackingWriteOutERKNS_14FileDescriptorE");
// External linkage is the point, as WrapSetgroups's.
// NOLINTBEGIN(misc-use-internal-linkage)
absl::Status WrapWriteOut(const FileDescriptor &) asm(
    "__wrap__ZN7bedrock15BackingWriteOutERKNS_14FileDescriptorE");
// NOLINTEND(misc-use-internal-linkage)
absl::Status WrapWriteOut(const FileDescriptor &fd) {
  if (!WriteOutFails()) return RealWriteOut(fd);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock15BackingWriteOutERKNS_14FileDescriptorE"){
          WrapperScope::kSuite, ""};
  calls.Fired();
  return ErrnoToStatus(EIO, "sync_file_range");
}

// bedrock::BackingUnheardError, mangled (as BUILD.bazel's UNHEARD_ERROR).
absl::Status RealUnheardError(const FileDescriptor &) asm(
    "__real__ZN7bedrock19BackingUnheardErrorERKNS_14FileDescriptorE");
// External linkage is the point, as WrapSetgroups's.
// NOLINTBEGIN(misc-use-internal-linkage)
absl::Status WrapUnheardError(const FileDescriptor &) asm(
    "__wrap__ZN7bedrock19BackingUnheardErrorERKNS_14FileDescriptorE");
// NOLINTEND(misc-use-internal-linkage)
absl::Status WrapUnheardError(const FileDescriptor &fd) {
  int &call = UnheardErrorAtCall();
  if (call == 0) return RealUnheardError(fd);
  --call;
  if (call > 0) return RealUnheardError(fd);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock19BackingUnheardErrorERKNS_14FileDescriptorE"){
          WrapperScope::kSuite, ""};
  calls.Fired();
  return ErrnoToStatus(EIO, "sync_file_range");
}

// bedrock::BackingFchmodat2, mangled (as BUILD.bazel's FCHMODAT2): of the
// backstop (NoTransactionAt), and here because it reaches the kernel by
// syscall(2).
// clang-format off: it moves asm() to where the compiler refuses it
absl::Status RealFchmodat2(DirFd dirfd, std::string_view path, mode_t mode, int flags) asm(
    "__real__ZN7bedrock16BackingFchmodat2ENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEji");
// NOLINTBEGIN(misc-use-internal-linkage): external linkage is the point, as
// WrapSetgroups's.
absl::Status WrapFchmodat2(DirFd dirfd, std::string_view path, mode_t mode, int flags) asm(
    "__wrap__ZN7bedrock16BackingFchmodat2ENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEji");
// NOLINTEND(misc-use-internal-linkage)
// clang-format on
absl::Status WrapFchmodat2(DirFd dirfd, std::string_view path, mode_t mode,
                           int flags) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock16BackingFchmodat2ENS_5DirFdENSt3__117basic_stri"
          "ng_viewIcNS1_11char_traitsIcEEEEji"){WrapperScope::kSuite, ""};
  calls.Fired();
  NoTransactionAt("fchmodat2");
  if (int err = InjectedFault("fchmodat2"); err != 0) {
    return ErrnoToStatus(err, "fchmodat2");
  }
  return RealFchmodat2(dirfd, path, mode, flags);
}

// bedrock::BackingGetdents64(const FileDescriptor &, void *, size_t), mangled
// (as BUILD.bazel's GETDENTS64).
absl::StatusOr<ssize_t>
RealGetdents64(const FileDescriptor &fd, void *dirp, size_t count) asm(
    "__real__ZN7bedrock17BackingGetdents64ERKNS_14FileDescriptorEPvm");
// NOLINTBEGIN(misc-use-internal-linkage): external linkage is the point, as
// WrapSetgroups's.
absl::StatusOr<ssize_t>
WrapGetdents64(const FileDescriptor &fd, void *dirp, size_t count) asm(
    "__wrap__ZN7bedrock17BackingGetdents64ERKNS_14FileDescriptorEPvm");
// NOLINTEND(misc-use-internal-linkage)
absl::StatusOr<ssize_t> WrapGetdents64(const FileDescriptor &fd, void *dirp,
                                       size_t count) {
  static absl::NoDestructor<std::string> first;
  if (NamesUnreadable() == UnreadableNames::kInterrupted) {
    return ErrnoToStatus(EINTR, "getdents64");
  }
  if (NamesUnreadable() != UnreadableNames::kNone) {
    ASSIGN_OR_RETURN(off_t at, BackingLseek(fd, 0, SEEK_CUR));
    if (at != 0 || NamesUnreadable() == UnreadableNames::kAll) {
      return ErrnoToStatus(EIO, "getdents64");
    }
  }
  bool repeats = GetdentsRepeats() > 0;
  if (repeats && !first->empty()) {
    --GetdentsRepeats();
    absl::c_copy(*first, static_cast<char *>(dirp));
    return static_cast<ssize_t>(first->size());
  }
  absl::StatusOr<ssize_t> read = RealGetdents64(fd, dirp, count);
  if (repeats && read.ok()) {
    first->assign(static_cast<const char *>(dirp), static_cast<size_t>(*read));
  }
  if (ShortGetdents() == 0 || !read.ok() || *read == 0) return read;
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock17BackingGetdents64ERKNS_14FileDescriptorEPvm"){
          WrapperScope::kSuite, ""};
  calls.Fired();
  return *read - static_cast<ssize_t>(ShortGetdents());
}

std::vector<ino_t> *&ClosedInodes() {
  static std::vector<ino_t> *recorded = nullptr;
  return recorded;
}

std::deque<int> &OpenByHandleFailures() {
  static auto *errs = new std::deque<int>();
  return *errs;
}

int &OpenByHandleToWriteFailure() {
  static int err = 0;
  return err;
}

absl::AnyInvocable<void()> &OpenByHandleHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

absl::AnyInvocable<void()> &NameToHandleHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

int &ProcessVmReadvErrno() {
  static int err = 0;
  return err;
}

int &InotifyInitErrno() {
  static int err = 0;
  return err;
}

absl::AnyInvocable<void()> &SyncfsHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

size_t &ShortGetdents() {
  static size_t bytes = 0;
  return bytes;
}

UnreadableNames &NamesUnreadable() {
  static UnreadableNames which = UnreadableNames::kNone;
  return which;
}

int &GetdentsRepeats() {
  static int left = 0;
  return left;
}

ino_t &FsyncFailsFor() {
  static ino_t ino = 0;
  return ino;
}

int &FsyncErrno() {
  static int error = EIO;
  return error;
}

bool &FsyncFailsOnce() {
  static bool once = false;
  return once;
}

absl::flat_hash_set<ino_t> &PreadFailsFor() {
  static auto *inodes = new absl::flat_hash_set<ino_t>();
  return *inodes;
}

absl::flat_hash_map<std::string, int> &GetxattrFailures() {
  static absl::NoDestructor<absl::flat_hash_map<std::string, int>> failures;
  return *failures;
}

int &NameToHandleFailure() {
  static int err = 0;
  return err;
}

std::optional<int64_t> &FakeFilesystemType() {
  static std::optional<int64_t> type;
  return type;
}

std::deque<NameChange> &NameChanges() {
  static absl::NoDestructor<std::deque<NameChange>> changes;
  return *changes;
}

std::deque<NameChange> &OtherChanges() {
  static absl::NoDestructor<std::deque<NameChange>> changes;
  return *changes;
}

bool &StatvfsReadOnly() {
  static bool read_only = false;
  return read_only;
}

int &StatvfsFailure() {
  static int err = 0;
  return err;
}

absl::AnyInvocable<void()> &StatxHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

absl::flat_hash_set<ino_t> &FakeAutomounts() {
  static absl::NoDestructor<absl::flat_hash_set<ino_t>> fakes;
  return *fakes;
}

absl::flat_hash_map<std::pair<dev_t, ino_t>, uint64_t> &FakeSubvolumes() {
  static auto *roots =
      new absl::flat_hash_map<std::pair<dev_t, ino_t>, uint64_t>();
  return *roots;
}

SubvolumeUuid FakeUuid(uint64_t tree) {
  SubvolumeUuid uuid = {};
  for (size_t i = 0; i < uuid.size(); ++i) {
    uuid[i] = static_cast<uint8_t>(tree >> (CHAR_BIT * (i % sizeof(tree))));
  }
  return uuid;
}

absl::AnyInvocable<void()> &GetxattrSizedHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

absl::AnyInvocable<void()> &ListxattrSizedHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

XattrCalls &Calls() {
  static auto *calls = new XattrCalls();
  return *calls;
}

SyncCalls &Syncs() {
  static auto *syncs = new SyncCalls();
  return *syncs;
}

FakePassthrough &Passthrough() {
  static auto *fake = new FakePassthrough();
  return *fake;
}

FsIoctlProbe &FsIoctl() {
  static absl::NoDestructor<FsIoctlProbe> probe;
  return *probe;
}

FakeBtrfsSync &BtrfsSync() {
  static FakeBtrfsSync fake;
  return fake;
}

absl::btree_map<uint64_t, uint64_t> &FakeInodeNumbers() {
  static auto *fake = new absl::btree_map<uint64_t, uint64_t>();
  return *fake;
}

FakeNotATime &NotATime() {
  static auto *fake = new FakeNotATime();
  return *fake;
}

int &ListxattrFailure() {
  static int err = 0;
  return err;
}

int &CloseFailure() {
  static int err = 0;
  return err;
}

int &FailedClosesFlags() {
  static int flags = 0;
  return flags;
}

int &StatxFailure() {
  static int err = 0;
  return err;
}

int &SyncfsFailure() {
  static int err = 0;
  return err;
}

std::string_view &OpenatFailsOf() {
  static std::string_view name;
  return name;
}

int &PathReopenFailure() {
  static int err = 0;
  return err;
}

int &RootOpenFailure() {
  static int err = 0;
  return err;
}

int &ReadReopenFailure() {
  static int err = 0;
  return err;
}

int &WriteReopenFailure() {
  static int err = 0;
  return err;
}

absl::AnyInvocable<void(int flags)> &WriteReopenHook() {
  static absl::NoDestructor<absl::AnyInvocable<void(int flags)>> hook;
  return *hook;
}

std::optional<std::string> &FakeNfs4Acl() {
  static absl::NoDestructor<std::optional<std::string>> list;
  return *list;
}

std::deque<int> &Nfs4AclFailures() {
  static absl::NoDestructor<std::deque<int>> failures;
  return *failures;
}

::sqlite3 *&HarnessDb() {
  static ::sqlite3 *db = nullptr;
  return db;
}

FaultSweep &Sweep() {
  static auto *sweep = new FaultSweep();
  return *sweep;
}

void SweepAtHook(absl::SourceLocation where) {
  FaultSweep &f = Sweep();
  f.at = absl::StrCat(where.file_name(), ":", where.line());
  f.seen.clear();
  if (f.recording && !absl::c_contains(f.hooks, f.at)) {
    f.hooks.push_back(f.at);
  }
}

int64_t &WrappedCalls() {
  static int64_t calls = 0;
  return calls;
}

int InjectedFault(std::string_view call) {
  if (!absl::StartsWith(call, kStepOf)) ++WrappedCalls();
  FaultSweep &f = Sweep();
  if (f.at.empty()) return 0;  // Not after a hook (the test's own calls).
  FaultSweep::Site site = {.hook = f.at, .call = std::string(call)};
  if (f.by_path) {
    site.path = PathHere();
  } else {
    site.j = f.seen[call]++;
  }
  if (f.recording && !absl::c_contains(f.sites, site)) f.sites.push_back(site);
  if (f.target != site || !f.fired.empty()) return 0;
  f.fired = call;
  return f.err;
}

bool FailWith(int error) {
  if (error == 0) return false;
  errno = error;
  return true;
}

CredentialFault &Setgroups() {
  static absl::NoDestructor<CredentialFault> fault;
  return *fault;
}

CredentialFault &Setfsuid() {
  static absl::NoDestructor<CredentialFault> fault;
  return *fault;
}

CredentialFault &Setfsgid() {
  static absl::NoDestructor<CredentialFault> fault;
  return *fault;
}

bool &WriteOutFails() {
  static bool fails = false;
  return fails;
}

int &UnheardErrorAtCall() {
  static int call = 0;
  return call;
}

}  // namespace dcfs
