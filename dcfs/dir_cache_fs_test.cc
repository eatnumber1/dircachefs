// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DirCacheFS driven through forged FUSE requests, for interleavings that
// only coroutines can produce in the daemon itself.
//
// The requests, hand-built messages (no kernel and no mount), go through
// the daemon's own SessionLoop and FuseDispatch, so each op runs exactly
// as it does in the daemon, against a real backing directory.
//
// Interleaving: today dcfs serves one request at a time, but under the
// planned coroutines every backing syscall is a suspension point at which
// other requests run (docs/design.md, "Concurrency, today and with
// coroutines"). This binary links with -Wl,--wrap=open_by_handle_at (see
// BUILD.bazel), the syscall behind every OpenNode: a test arms a
// hook, and the next open_by_handle_at call runs it first, before the real
// syscall. It wraps syncfs the same way, so that a test can run requests
// while a sync point (SyncBacking) waits on its syncfs, and
// name_to_handle_at, which a probe (ProbeObject) calls after it has opened
// the name it probes: a hook there runs after a resolve read its answer
// and before it is recorded (or acted on). A hook
// can process a whole second request, or begin a mutation and leave it in
// flight, while the request under test is "suspended" there. The rule that
// transactions never span a syscall is what makes this safe: the hook never
// runs inside one. No production code knows about any of this.
//
// Trace validation (formal/README.md): a test that calls StartTrace() has
// its protocol events recorded (dcfs/testonly/trace_recorder.h) to stdout,
// which is the guest's serial log; //dcfs:dir_cache_fs_trace_test runs this
// binary and checks every trace against the models (formal/Trace.tla, and
// RevalTrace.tla and LifetimeTrace.tla for files and nodeids). The
// interleavings the hooks make are the reason to: they are the ones the
// model checks and today's single thread never produces.

#include "dcfs/dir_cache_fs.h"

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>
#include <linux/capability.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <linux/fscrypt.h>
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/magic.h>
#include <linux/posix_acl.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/xattr.h>  // IWYU pragma: keep (XATTR_* macros)
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/globals.h"
#include "absl/log/initialize.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/synchronization/notification.h"
#include "absl/time/simulated_clock.h"
#include "absl/time/time.h"
#include "absl/types/source_location.h"
#include "absl/types/span.h"
#include "dcfs/backing.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/device_id.h"
#include "dcfs/exit_status.h"
#include "dcfs/fd.h"
#include "dcfs/fuse_dispatch.h"
#include "dcfs/fuse_init_policy.h"
#include "dcfs/fuse_request.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/fusectl.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mount_options.h"
#include "dcfs/mounts_below.h"
#include "dcfs/protocol_events.h"
#include "dcfs/session_loop.h"
#include "dcfs/sqlite.h"
#include "dcfs/status.h"
#include "dcfs/subvolume.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/termination_signals.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/cache_vs_backing.h"
#include "dcfs/testonly/capabilities.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/fake_bookkeeping.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/phase1_order_log.h"
#include "dcfs/testonly/thread_at_fsuid.h"
#include "dcfs/testonly/trace_recorder.h"
#include "dcfs/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

#ifdef DCFS_INSTRUCTION_COUNTS
// The instruction-counts test (the end of this file), built into its own
// target alone: it is x86-64 only, as its valgrind and cpuid are.
#include <sys/personality.h>

#include "callgrind.h"
#include "dcfs/subprocess.h"
#include "dcfs/testonly/instruction_pins.h"
#include "dcfs/testonly/synthetic_cpu.h"
#include "dcfs/testonly/syscalls_extra.h"
#endif  // DCFS_INSTRUCTION_COUNTS

namespace dcfs {
namespace {

// The unique mount id the tests' starts pass as SOURCE's (SourceMountId),
// one instance of the backing filesystem, unless a test says otherwise.
constexpr uint64_t kMountId = 1;

// Where __wrap_close appends the backing inode of each descriptor it closes,
// while a CloseRecorder lives (null: nothing is recorded).
std::vector<ino_t> *&ClosedInodes() {
  static std::vector<ino_t> *recorded = nullptr;
  return recorded;
}

// Records, while it lives, the backing inodes of the descriptors the process
// closes, in order: how a test sees the order in which dcfs lets go of the
// descriptors a table holds.
class CloseRecorder {
 public:
  CloseRecorder() { ClosedInodes() = &inodes; }
  CloseRecorder(const CloseRecorder &) = delete;
  CloseRecorder &operator=(const CloseRecorder &) = delete;
  CloseRecorder(CloseRecorder &&) = delete;
  CloseRecorder &operator=(CloseRecorder &&) = delete;
  ~CloseRecorder() { ClosedInodes() = nullptr; }

  // The closed inodes that are among `of`, in the order they were closed.
  std::vector<ino_t> Among(const std::vector<ino_t> &of) const {
    std::vector<ino_t> among;
    for (ino_t closed : inodes) {
      if (absl::c_linear_search(of, closed)) among.push_back(closed);
    }
    return among;
  }

  std::vector<ino_t> inodes;
};

// The errnos the next open_by_handle_at calls fail with, one per call, in
// order (0: that call is not failed).
std::deque<int> &OpenByHandleFailures() {
  static auto *errs = new std::deque<int>();
  return *errs;
}

// The hook the next open_by_handle_at runs (once).
absl::AnyInvocable<void()> &OpenByHandleHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

// The hook the next name_to_handle_at runs (once).
absl::AnyInvocable<void()> &NameToHandleHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

// F1442: while nonzero, every process_vm_readv(2) fails with this errno
// (ENOSYS: a kernel without CONFIG_CROSS_MEMORY_ATTACH; EPERM: a security
// module refusing dcfs's ptrace access).
int &ProcessVmReadvErrno() {
  static int err = 0;
  return err;
}

// While nonzero, every inotify_init1(2) fails with this errno (EMFILE: the
// per-user instance limit, fs.inotify.max_user_instances, reached).
int &InotifyInitErrno() {
  static int err = 0;
  return err;
}

// The hook the next syncfs runs (once).
absl::AnyInvocable<void()> &SyncfsHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

// The inode whose every fsync fails with EIO (0: none): the cache
// database's WAL (WalInode), for a durable point that fails, or its main
// file (DbInode), for a checkpoint that fails (SQLite's unix VFS syncs with
// fsync).
ino_t &FsyncFailsFor() {
  static ino_t ino = 0;
  return ino;
}

// The inodes every pread of fails with EIO (empty: none): the cache
// database and its WAL, for a cache filesystem that refuses reads (SQLite's
// unix VFS reads with pread).
absl::flat_hash_set<ino_t> &PreadFailsFor() {
  static auto *inodes = new absl::flat_hash_set<ino_t>();
  return *inodes;
}

// The errno the next name_to_handle_at fails with, once (0: none).
int &NameToHandleFailure() {
  static int err = 0;
  return err;
}

// While set, every fstatvfs reports the filesystem read-only (ST_RDONLY):
// a backing filesystem that went read-only by itself after an error.
bool &StatvfsReadOnly() {
  static bool read_only = false;
  return read_only;
}

// The hook the next statx runs (once).
absl::AnyInvocable<void()> &StatxHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

// The directories, by device and inode number, whose every statx reports a
// device of their own, as a btrfs subvolume root's does: a boundary on any
// backing filesystem. Each has its tree id, which BTRFS_IOC_GET_SUBVOL_INFO
// on it answers, with FakeUuid of it. A mount below the source is none: the
// tests read the source through a clone of its mount, which has no mounts
// below it (CloneSource).
absl::flat_hash_map<std::pair<dev_t, ino_t>, uint64_t> &FakeSubvolumes() {
  static auto *roots =
      new absl::flat_hash_map<std::pair<dev_t, ino_t>, uint64_t>();
  return *roots;
}

// The uuid of fake subvolume `tree`: its tree id, little-endian, twice.
SubvolumeUuid FakeUuid(uint64_t tree) {
  SubvolumeUuid uuid = {};
  for (size_t i = 0; i < uuid.size(); ++i) {
    uuid[i] = static_cast<uint8_t>(tree >> (CHAR_BIT * (i % sizeof(tree))));
  }
  return uuid;
}

// The (device, inode) pairs of the fake subvolume roots fstatfs reports on
// btrfs: with FakeInodeNumbers giving one inode 2, it is a snapshot's
// placeholder (IdentifyBoundary; FakePlaceholder).
absl::flat_hash_set<std::pair<dev_t, ino_t>> &FakePlaceholders() {
  static auto *placeholders =
      new absl::flat_hash_set<std::pair<dev_t, ino_t>>();
  return *placeholders;
}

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

// The hooks the next getxattr and listxattr that ask only for the size
// (value or list null, size 0) run after the real call, once: a writer that
// changes the xattr between a sizing and the read that follows it.
absl::AnyInvocable<void()> &GetxattrSizedHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}
absl::AnyInvocable<void()> &ListxattrSizedHook() {
  static auto *hook = new absl::AnyInvocable<void()>();
  return *hook;
}

// The `size` argument of every getxattr and listxattr call made, in order:
// 0 is a sizing, anything else a read into a buffer of that many bytes.
struct XattrCalls {
  std::vector<size_t> getxattr;
  std::vector<size_t> listxattr;
};
XattrCalls &Calls() {
  static auto *calls = new XattrCalls();
  return *calls;
}

// While `recording`, the backing inode of every descriptor fsync and
// fdatasync are called on, in order (the cache database's WAL included:
// a test picks its own file's inode out).
struct SyncCalls {
  bool recording = false;
  std::vector<ino_t> fsync;
  std::vector<ino_t> fdatasync;
};
SyncCalls &Syncs() {
  static auto *syncs = new SyncCalls();
  return *syncs;
}

// A fake kernel passthrough (the harness's session has no FUSE device, so
// FUSE_DEV_IOC_BACKING_OPEN on it fails with ENOTTY and every open is a
// fallback open): while `enabled`, a registration is counted in `asked` and
// granted the next backing id, or refused with `refuse_errno` when that is
// set, and a close is recorded, failing with EBADF if `close_fails`.
struct FakePassthrough {
  bool enabled = false;
  bool close_fails = false;
  int refuse_errno = 0;
  int asked = 0;
  int next_id = 100;
  std::vector<int> closed;
};
FakePassthrough &Passthrough() {
  static auto *fake = new FakePassthrough();
  return *fake;
}

// The kernel's side of FUSE_DEV_IOC_BACKING_OPEN or _CLOSE (`request`), as
// `fake` has it: an open granted the next id or refused with
// `refuse_errno`; a close of the backing id at `arg` (a uint32_t) recorded,
// failing with EBADF if `close_fails`. ioctl(2)'s return.
int FakeBackingIoctl(FakePassthrough &fake, uint64_t request, const void *arg) {
  if (request == FUSE_DEV_IOC_BACKING_CLOSE) {
    uint32_t backing_id = 0;
    std::memcpy(&backing_id, arg, sizeof(backing_id));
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

// The backing filesystem's side of one ioctl command (`cmd`) while
// `enabled`: what dcfs sends it on and as whom, recorded at the call, for
// the claims no filesystem's answer shows by itself (the object of the
// descriptor, the thread's fsuid, CAP_SYS_ADMIN and CAP_SYS_RESOURCE). The
// real ioctl runs after, unless `err` is set: then it fails with that, as a
// filesystem that refused it would.
// With `answer`, the real ioctl does not run either: the answer's bytes are
// written to the argument and the call returns 0, as a filesystem that
// wrote them would, or with `err` too fails after writing them. `in` records
// the argument's first `in_size` bytes as the call found them.
struct FsIoctlProbe {
  bool enabled = false;
  uint32_t cmd = 0;
  int err = 0;
  size_t in_size = 0;
  std::optional<std::string> answer;
  int calls = 0;
  uid_t fsuid = 0;
  bool cap_sys_admin = false;
  bool cap_sys_resource = false;
  struct stat object = {};
  std::string in;
  // Whether the argument was a null pointer (F1442: a shutdown whose flag
  // the caller's memory did not give), whose bytes are then not read.
  bool arg_null = false;
};
FsIoctlProbe &FsIoctl() {
  static absl::NoDestructor<FsIoctlProbe> probe;
  return *probe;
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

// Inode numbers every statx reports differently while set: a backing inode
// number (the key) is reported as another (the value). For backing inode
// numbers no supported filesystem hands out (>= 2^63).
absl::btree_map<uint64_t, uint64_t> &FakeInodeNumbers() {
  static auto *fake = new absl::btree_map<uint64_t, uint64_t>();
  return *fake;
}

// While a member is set, every statx result reports that time as no time (a
// nanosecond field of a second or more), as a file system can hold one (the
// kernel copies it into statx unchecked). A FUSE backing never hands one
// on: the kernel's FUSE client clamps it (design.md, runtime invariant
// checks), so only this fake makes one here.
struct FakeNotATime {
  bool atime = false;
  bool mtime = false;
  bool ctime = false;
};
FakeNotATime &NotATime() {
  static auto *fake = new FakeNotATime();
  return *fake;
}

// If nonzero, the next statx fails with this errno (once).
int &StatxFailure() {
  static int err = 0;
  return err;
}

// If nonzero, the next O_PATH reopen of a descriptor (ReopenFd's openat of
// /proc/self/fd/N) fails with this errno (once).
int &PathReopenFailure() {
  static int err = 0;
  return err;
}

// If nonzero, the next reopen of a descriptor that may write (ReopenFd's
// openat of /proc/self/fd/N with O_WRONLY or O_RDWR) fails with this errno
// (once).
int &WriteReopenFailure() {
  static int err = 0;
  return err;
}

// The harness's cache database while a test runs (Start to TearDown), for
// NoTransactionAt.
::sqlite3 *&HarnessDb() {
  static ::sqlite3 *db = nullptr;
  return db;
}

// Step 26.2: the backstop under the invariant checks' hooks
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

// Step 26.6: the fault sweep's state (FaultSitesTest). A backing call site
// is a hook's source location (ProtocolEvents::BackingCall) and one
// wrapped libc call after it, before the next hook: the j-th call of that
// name there (a probe's openat, then its reopen's). Recording, it lists the
// sites a workload reaches, over every time it reaches each hook (so the
// list does not depend on which name a listing probes first); injecting,
// it fails one site the first time it is reached.
struct FaultSweep {
  struct Site {
    std::string hook;
    std::string call;
    int j = 0;
  };
  bool recording = false;
  std::vector<Site> sites;
  std::vector<std::string> hooks;  // every hook location reached
  // Since the last hook: where it is, and how many calls of each name.
  std::string at;
  absl::btree_map<std::string, int> seen;
  // Injecting: fail `target` with `err`, once.
  std::optional<Site> target;
  int err = 0;
  std::string fired;  // The call that failed ("" until one has).
};

FaultSweep &Sweep() {
  static auto *sweep = new FaultSweep();
  return *sweep;
}

// The checker's observer of every backing call's hook.
void SweepAtHook(absl::SourceLocation where) {
  FaultSweep &f = Sweep();
  f.at = absl::StrCat(where.file_name(), ":", where.line());
  f.seen.clear();
  if (f.recording && !absl::c_contains(f.hooks, f.at)) {
    f.hooks.push_back(f.at);
  }
}

// How many wrapped libc calls (the backing filesystem's, see
// NoTransactionAt) were made: the slope tests' backing syscalls.
int64_t &WrappedCalls() {
  static int64_t calls = 0;
  return calls;
}

// In every wrapped libc call: the errno to fail it with, or 0.
int InjectedFault(const char *call) {
  ++WrappedCalls();
  FaultSweep &f = Sweep();
  if (f.at.empty()) return 0;  // Not after a hook (the test's own calls).
  const int j = f.seen[call]++;
  if (f.recording) {
    bool known = false;
    for (const FaultSweep::Site &s : f.sites) {
      known = known || (s.hook == f.at && s.call == call && s.j == j);
    }
    if (!known) f.sites.push_back({.hook = f.at, .call = call, .j = j});
  }
  if (!f.target.has_value() || !f.fired.empty()) return 0;
  if (f.target->hook != f.at || f.target->call != call || f.target->j != j) {
    return 0;
  }
  f.fired = call;
  return f.err;
}

// A wrap fails with the sweep's errno when it says so (step 26.6): sets errno
// and returns true, and the wrap returns -1.
bool FailInjected(const char *call) {
  int injected = InjectedFault(call);
  if (injected == 0) return false;
  errno = injected;
  return true;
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
  // Its low 32 bits: the kernel takes the command as an unsigned int, and
  // dcfs passes it through an int (IoctlFd), which a command with
  // its top bit set (_IOC_READ) sign-extends.
  if (dcfs::FsIoctlProbe &probe = dcfs::FsIoctl();
      probe.enabled && static_cast<uint32_t>(request) == probe.cmd) {
    fired();
    ++probe.calls;
    probe.fsuid = dcfs::syscalls::fsuid();
    absl::StatusOr<dcfs::syscalls::CapabilitySets> sets =
        dcfs::syscalls::capget();
    probe.cap_sys_admin = sets.ok() && sets->effective.Has(CAP_SYS_ADMIN);
    probe.cap_sys_resource = sets.ok() && sets->effective.Has(CAP_SYS_RESOURCE);
    dcfs::BorrowedFd borrowed(fd);
    absl::StatusOr<struct stat> st = dcfs::BackingFstat(borrowed.get());
    probe.object = {};
    if (st.ok()) probe.object = *st;
    dcfs::RecordArgument(probe, arg);
    if (probe.answer.has_value()) {
      std::memcpy(arg, probe.answer->data(), probe.answer->size());
    }
    if (probe.err != 0) {
      errno = probe.err;
      return -1;
    }
    if (probe.answer.has_value()) return 0;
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
  return __real_close(fd);
}
int __real_open_by_handle_at(int mount_fd, struct file_handle *handle,
                             int flags);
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
  return __real_open_by_handle_at(mount_fd, handle, flags);
}
int __real_name_to_handle_at(int dirfd, const char *pathname,
                             struct file_handle *handle, int *mount_id,
                             int flags);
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

// One second in nanoseconds: the first nanosecond field that is no time.
constexpr int64_t kNanosPerSecond = 1'000'000'000;

int __real_statx(int dirfd, const char *path, int flags, unsigned int mask,
                 struct statx *buf);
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
  if (ret == 0) {
    // chosen: a bit of the 20-bit minor number, so the device differs.
    constexpr uint32_t kOtherMinor = 1U << 19;
    if (dcfs::FakeSubvolumes().contains(std::pair<dev_t, ino_t>(
            makedev(buf->stx_dev_major, buf->stx_dev_minor), buf->stx_ino))) {
      buf->stx_dev_minor ^= kOtherMinor;
    }
    auto it = dcfs::FakeInodeNumbers().find(buf->stx_ino);
    if (it != dcfs::FakeInodeNumbers().end()) buf->stx_ino = it->second;
    if (dcfs::NotATime().atime) buf->stx_atime.tv_nsec = kNanosPerSecond;
    if (dcfs::NotATime().mtime) buf->stx_mtime.tv_nsec = kNanosPerSecond;
    if (dcfs::NotATime().ctime) buf->stx_ctime.tv_nsec = kNanosPerSecond;
  }
  return ret;
}
int __real_syncfs(int fd);
int __wrap_syncfs(int fd) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "syncfs"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("syncfs");
  if (dcfs::FailInjected("syncfs")) return -1;
  absl::AnyInvocable<void()> hook = std::exchange(dcfs::SyncfsHook(), {});
  if (hook) hook();
  return __real_syncfs(fd);
}
// Not a backstop: SQLite fsyncs its WAL inside a transaction.
int __real_fsync(int fd);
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
      errno = EIO;
      return -1;
    }
  }
  return __real_fsync(fd);
}
// Which of fsync and fdatasync an FSYNC's flag reached (dcfs::Syncs).
int __real_fdatasync(int fd);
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
  ret __wrap_##name params {                                                \
    if (dcfs::BeneathProcfs args) return __real_##name args;                \
    [[gnu::section("dcfs_wrappers"),                                        \
      gnu::used]] static constinit dcfs::WrapperCalls                       \
        calls asm("__dcfs_wrapper_calls_" #name){dcfs::WrapperScope::scope, \
                                                 reason};                   \
    calls.Fired();                                                          \
    dcfs::NoTransactionAt(#name);                                           \
    if (dcfs::FailInjected(#name)) return -1;                               \
    return __real_##name args;                                              \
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
DCFS_BACKSTOP(kSuite, "", int, fchmodat,
              (int d, const char *p, mode_t m, int f), (d, p, m, f))
DCFS_BACKSTOP(kSuite, "", int, utimensat,
              (int d, const char *p, const struct timespec t[2], int f),
              (d, p, t, f))
DCFS_BACKSTOP(kSuite, "", int, futimens, (int d, const struct timespec t[2]),
              (d, t))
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
  ssize_t ret = __real_getxattr(p, n, v, s);
  if (v == nullptr && s == 0) {
    absl::AnyInvocable<void()> hook =
        std::exchange(dcfs::GetxattrSizedHook(), {});
    if (hook) hook();
  }
  return ret;
}
ssize_t __real_listxattr(const char *p, char *l, size_t s);
ssize_t __wrap_listxattr(const char *p, char *l, size_t s) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "listxattr"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("listxattr");
  if (dcfs::FailInjected("listxattr")) return -1;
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
  if (ret == 0 && !dcfs::FakePlaceholders().empty()) {
    dcfs::BorrowedFd borrowed(d);
    absl::StatusOr<struct stat> st = dcfs::BackingFstat(borrowed.get());
    if (st.ok() &&
        dcfs::FakePlaceholders().contains({st->st_dev, st->st_ino})) {
      b->f_type = BTRFS_SUPER_MAGIC;
    }
  }
  return ret;
}
DCFS_BACKSTOP(kSuite, "", int, fstatat64,
              (int d, const char *p, struct stat64 *b, int f), (d, p, b, f))
int __real_fstatvfs64(int d, struct statvfs64 *b);
int __wrap_fstatvfs64(int d, struct statvfs64 *b) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "fstatvfs64"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  dcfs::NoTransactionAt("fstatvfs64");
  if (dcfs::FailInjected("fstatvfs64")) return -1;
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
int __wrap_openat64(int dirfd, const char *path, int flags, ...) {
  mode_t mode = 0;
  if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE) {
    va_list ap;
    va_start(ap, flags);
    mode = va_arg(ap, mode_t);
    va_end(ap);
  }
  if ((flags & O_PATH) != 0 && absl::StartsWith(path, "/proc/self/fd/")) {
    if (int err = std::exchange(dcfs::PathReopenFailure(), 0); err != 0) {
      errno = err;
      return -1;
    }
  }
  if ((flags & O_ACCMODE) != O_RDONLY &&
      absl::StartsWith(path, "/proc/self/fd/")) {
    if (int err = std::exchange(dcfs::WriteReopenFailure(), 0); err != 0) {
      errno = err;
      return -1;
    }
  }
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

// The credential switch's setgroups, dcfs::syscalls::setgroups wrapped at
// link time (DIR_CACHE_FS_TEST_WRAPS; the mangled name is libc++'s
// std::span), and its setfsuid and setfsgid.
namespace dcfs {
namespace {

// The `fail_at`-th call from when it was set, counted from 1, fails with
// `err`; 0 fails none. A failed call does not reach the kernel: the thread
// keeps the credentials it had, as after a setgroups that failed or a
// setfsuid or setfsgid that did not take (syscalls.cc reads the id back and
// fails with EPERM).
struct CredentialFault {
  int fail_at = 0;
  int err = 0;
  int calls = 0;
};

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

}  // namespace

// dcfs::syscalls::setgroups(std::span<const gid_t>), mangled (as BUILD.bazel's
// SETGROUPS): an asm label takes a string literal, so the name is spelled out.
absl::Status RealSetgroups(std::span<const gid_t> groups) asm(
    "__real__ZN4dcfs8syscalls9setgroupsENSt3__"
    "14spanIKjLm18446744073709551615EEE");
// External linkage is the point: the linker resolves the wrapped calls to it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
absl::Status WrapSetgroups(std::span<const gid_t> groups) asm(
    "__wrap__ZN4dcfs8syscalls9setgroupsENSt3__"
    "14spanIKjLm18446744073709551615EEE");
absl::Status WrapSetgroups(std::span<const gid_t> groups) {
  CredentialFault &fault = Setgroups();
  if (++fault.calls != fault.fail_at) return RealSetgroups(groups);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls9setgroupsENSt3__"
          "14spanIKjLm18446744073709551615EEE"){WrapperScope::kSuite, ""};
  calls.Fired();
  return ErrnoToStatus(fault.err, "setgroups");
}

// Only FailedRestoreTest makes the setfsuid and setfsgid wrappers inject.
// //dcfs:dir_cache_fs_failed_restore_test, built with DCFS_FAILED_RESTORE,
// runs it and requires them (the daemon is a forked child there, which
// ends with _Exit: its firings reach the parent in the counters' shared
// page); the targets whose filter leaves it out cannot.
#ifdef DCFS_FAILED_RESTORE
constexpr WrapperScope kRestoreWrapperScope = WrapperScope::kScenario;
constexpr std::string_view kRestoreWrapperReason = "";
#else
constexpr WrapperScope kRestoreWrapperScope = WrapperScope::kOptional;
constexpr std::string_view kRestoreWrapperReason =
    "fires only in FailedRestoreTest, which another target runs";
#endif

// dcfs::syscalls::setfsuid(uid_t) and setfsgid(gid_t), mangled (as
// BUILD.bazel's SETFSUID and SETFSGID).
absl::Status RealSetfsuid(uid_t uid) asm("__real__ZN4dcfs8syscalls8setfsuidEj");
// External linkage is the point, as WrapSetgroups's.
// NOLINTNEXTLINE(misc-use-internal-linkage)
absl::Status WrapSetfsuid(uid_t uid) asm("__wrap__ZN4dcfs8syscalls8setfsuidEj");
absl::Status WrapSetfsuid(uid_t uid) {
  CredentialFault &fault = Setfsuid();
  if (++fault.calls != fault.fail_at) return RealSetfsuid(uid);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls8setfsuidEj"){kRestoreWrapperScope,
                                          kRestoreWrapperReason};
  calls.Fired();
  return ProducedErrnoToStatus(
      fault.err, absl::StrCat("setfsuid(", uid, ") did not take"));
}

absl::Status RealSetfsgid(gid_t gid) asm("__real__ZN4dcfs8syscalls8setfsgidEj");
// External linkage is the point, as WrapSetgroups's.
// NOLINTNEXTLINE(misc-use-internal-linkage)
absl::Status WrapSetfsgid(gid_t gid) asm("__wrap__ZN4dcfs8syscalls8setfsgidEj");
absl::Status WrapSetfsgid(gid_t gid) {
  CredentialFault &fault = Setfsgid();
  if (++fault.calls != fault.fail_at) return RealSetfsgid(gid);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8syscalls8setfsgidEj"){kRestoreWrapperScope,
                                          kRestoreWrapperReason};
  calls.Fired();
  return ProducedErrnoToStatus(
      fault.err, absl::StrCat("setfsgid(", gid, ") did not take"));
}

}  // namespace dcfs

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::Ne;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

MATCHER_P(IsLookup, kind, "") { return arg.kind == kind; }

int ErrnoOf(const absl::Status &status) {
  return GetErrnoFromStatus(status).value_or(0);
}

template <typename T>
void AppendBytes(std::string &out, const T &value) {
  out.append(reinterpret_cast<const char *>(&value), sizeof(value));
}

void WriteFile(const std::string &path, std::string_view contents = "") {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  if (!contents.empty()) {
    EXPECT_THAT(BackingWrite(fd, contents.data(), contents.size()),
                IsOkAndHolds(contents.size()));
  }
}

// A write the kernel would make through a passthrough fd, which dcfs never
// sees.
std::string ReadWholeFile(const std::string &path) {
  absl::StatusOr<std::string> contents = ReadFileToString(path);
  EXPECT_THAT(contents, IsOk()) << path;
  return contents.value_or("");
}

void AppendToFile(const std::string &path, std::string_view data) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_APPEND));
  EXPECT_THAT(BackingWrite(fd, data.data(), data.size()),
              IsOkAndHolds(data.size()));
}

uint64_t InoOf(const std::string &path) {
  absl::StatusOr<struct stat> st =
      BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
  EXPECT_THAT(st, IsOk()) << path;
  return st.ok() ? st->st_ino : 0;
}

// A reply as the kernel would receive it.
struct Reply {
  int error = 0;  // fuse_out_header.error: 0 or a negative errno.
  std::string payload;
};

// A period no test lasts (DirCacheFSTest).
constexpr int64_t kNoPeriodHours = 24;
constexpr absl::Duration kNoPeriodInATest = absl::Hours(kNoPeriodHours);

// Runs `run` at the end of the next lookup (ProtocolEvents::LookupEnd), in
// its request, before the request's end, once.
class AtLookupEnd final : public ProtocolEvents {
 public:
  explicit AtLookupEnd(absl::AnyInvocable<void()> run) : run_(std::move(run)) {}
  void LookupEnd(Context & /*ctx*/, const absl::Status & /*status*/) override {
    if (absl::AnyInvocable<void()> run = std::exchange(run_, {}); run) run();
  }

 private:
  absl::AnyInvocable<void()> run_;
};

class DirCacheFSTest : public ::testing::Test {
 protected:
  // A session of the harness: SessionLoop over a stand-in for /dev/fuse,
  // as the daemon's (AddSession).
  struct TestSession;

  void SetUp() override {
    // No periodic sync point in the middle of a test (a test may set
    // ctx_.writeback after this, as the kernel's settings would).
    ctx_.writeback.period = kNoPeriodInATest;
    const char *tmpdir = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmpdir, nullptr);
    std::string templ = absl::StrCat(tmpdir, "/dcfs_XXXXXX");
    ASSERT_OK_AND_ASSIGN(source_, syscalls::mkdtemp(templ));
  }

  // Opens the cache database at DbPath() as db_, with the invariant checks
  // on: through its observers, and through NoTransactionAt's backstop.
  void OpenCache() {
    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = DbPath()}.Open());
    // Every request (and backing syscall) checks the invariants
    // (dcfs/testonly/invariant_checker.h); a violation aborts the test.
    checker_ = std::make_unique<InvariantChecker>();
    observers_ = std::make_unique<Observers>(
        std::vector<ProtocolEvents *>{checker_.get(), &counter_});
    Observe(ctx_, observers_.get());
    HarnessDb() = db_.Get();
  }

  // Starts the filesystem over the source tree built so far: a fresh
  // cache (a database file beside the source tree, in WAL mode as main.cc
  // has it), a DirCacheFS, and a session (NewSession) that has seen
  // FUSE_INIT.
  // With `after_startup`, the cache is open and started already (a start
  // after a stop: Startup ran), and only the DirCacheFS and its session are
  // made.
  void Start(bool after_startup = false) {
    if (!after_startup) {
      ASSERT_NO_FATAL_FAILURE(OpenCache());
      ASSERT_OK_AND_ASSIGN(FileDescriptor owned, OpenSource());
      ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, owned));
      ASSERT_THAT(Migrate(db_, root), IsOk());
      ASSERT_THAT(InitRoot(ctx_, std::move(owned)), IsOk());
    }

    fs_ = std::make_unique<DirCacheFS>(ctx_, options_);
    current_ = this;
    // Requests come in through Send(), and SessionLoop reads what a test
    // queued itself (QueueSource).
    se_ = NewSession(fs_.get());
    ASSERT_NE(se_, nullptr);

    struct fuse_init_in init_in = {};
    init_in.major = FUSE_KERNEL_VERSION;
    init_in.minor = FUSE_KERNEL_MINOR_VERSION;
    // What DirCacheFS::Init requires (it refuses the INIT without POSIX
    // ACLs, DONT_MASK and HANDLE_KILLPRIV_V2) and what it uses.
    init_in.flags = FUSE_POSIX_ACL | FUSE_DONT_MASK | FUSE_HANDLE_KILLPRIV_V2 |
                    FUSE_DO_READDIRPLUS | FUSE_EXPORT_SUPPORT |
                    FUSE_HAS_IOCTL_DIR;
    init_body_.clear();
    AppendBytes(init_body_, init_in);
    Reply reply = Send(FUSE_INIT, 0, init_body_);
    ASSERT_EQ(reply.error, 0);
  }

  // The body of the FUSE_INIT Start sent, for a test's INIT after it.
  std::string init_body_;

  void TearDown() override {
    // The trace ends here (TearDown's DESTROY is not the test's); the
    // checks go on through it.
    if (observers_ != nullptr && recorder_ != nullptr) {
      observers_->Remove(recorder_.get());
    }
    OpenByHandleHook() = {};
    OpenByHandleFailures().clear();
    NameToHandleHook() = {};
    SyncfsHook() = {};
    FsyncFailsFor() = 0;
    PreadFailsFor().clear();
    StatvfsReadOnly() = false;
    ProcessVmReadvErrno() = 0;
    NameToHandleFailure() = 0;
    FakeInodeNumbers().clear();
    NotATime() = FakeNotATime();
    StatxFailure() = 0;
    PathReopenFailure() = 0;
    WriteReopenFailure() = 0;
    StatxHook() = {};
    GetxattrSizedHook() = {};
    ListxattrSizedHook() = {};
    Calls() = XattrCalls();
    Syncs() = SyncCalls();
    Passthrough() = FakePassthrough();
    FsIoctl() = {};
    FakeSubvolumes().clear();
    FakePlaceholders().clear();
    // TearDown's own requests (the DESTROY) are not watched.
    ctx_.kernel_cache = &NoKernelCache();
    if (se_ != nullptr) EndSession(se_);
    current_ = nullptr;
    sessions_.clear();
    dispatches_.clear();
    fs_.reset();
    if (db_.Get() != nullptr) Observe(ctx_, &NoProtocolEvents());
    ctx_.events = &NoProtocolEvents();
    observers_.reset();
    checker_.reset();
    HarnessDb() = nullptr;
    // The cache database Start() made (its last close removed its WAL and
    // shared-memory files), so that the tests' databases do not fill the
    // guest's TEST_TMPDIR; best effort, as the source tree's.
    if (db_.Get() != nullptr) {
      EXPECT_THAT(db_.Close(), IsOk());
      RemoveAll(DbPath());
    }
    if (!source_.empty()) RemoveAll(source_);
  }

  // The daemon starting again after its process died, as main.cc starts
  // it: a new Context over the same database, with no mount fd yet
  // (InitRoot registers the source's), through Startup. The
  // test's own ctx_ (the dead process's memory) is left as it was; the
  // recorder, if one is on, records the new one too.
  // `then`, if given, runs in the new process after its Startup, with its
  // Context (its first requests' cache calls).
  // With `dead_connection_lives`, the start finds a FUSE connection of an
  // earlier run alive (main.cc's LiveDeadConnections). SOURCE's mount is
  // `mount_id_`'s (kMountId unless the test remounted it).
  absl::Status Restart(
      std::string_view boot_id,
      absl::FunctionRef<void(Context &)> then = [](Context &) {},
      bool dead_connection_lives = false) {
    MountFds mounts;
    Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
    // The new process is checked too (step 26.2), and recorded.
    ctx.events = ctx_.events;
    ASSIGN_OR_RETURN(FileDescriptor source, OpenSource());
    absl::Status started = Startup(ctx, std::move(source), boot_id, mount_id_,
                                   dead_connection_lives);
    if (started.ok()) then(ctx);
    // From here on ctx_ is the dead process's memory, which no longer
    // describes the database the new process recovered (its durable set,
    // its opens): it is not checked any more (the new process was, through
    // Startup). Its DESTROY at TearDown is the harness's cleanup, not a
    // daemon's. The recorder, if one is on, goes on recording it.
    if (observers_ != nullptr) {
      observers_->Remove(checker_.get());
      observers_->Remove(&counter_);
    }
    return started;
  }

  std::string Path(std::string_view rel) const {
    return absl::StrCat(source_, "/", rel);
  }

  // The source as main.cc reads it: the root of the clone of its mount
  // (CloneSource), which shows no mount below it.
  absl::StatusOr<FileDescriptor> OpenSource() const {
    ASSIGN_OR_RETURN(
        FileDescriptor opened,
        BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
    return CloneSource(opened);
  }

  // Records this test's protocol events from here on (see the top of this
  // file), as the trace "<suite>.<test>". Call it once the test's setup is
  // done: its writes to the cache are the state each directory's trace
  // begins in.
  //
  // With `identities_only`, only the nodeids' identity traces are written:
  // for a scenario of the identity model (formal/ident.tla) whose
  // invalidation of a row behind the other models' backs (a step neither
  // dcfs.tla nor lifetime.tla nor reval.tla has) would end theirs.
  void StartTrace(bool identities_only = false) {
    const ::testing::TestInfo *info =
        ::testing::UnitTest::GetInstance()->current_test_info();
    std::fflush(stdout);
    recorder_ = std::make_unique<TraceRecorder>(
        stdout_fd_.get(),
        absl::StrCat(info->test_suite_name(), ".", info->name()),
        /*files=*/!identities_only, /*lifetimes=*/!identities_only,
        /*identities=*/true, /*directories=*/!identities_only);
    observers_->Add(recorder_.get());
    recorder_->BeginAll(ctx_);
  }

  // Tells the trace, if one is recording, that this test changed the
  // backing file of `id` behind dcfs's back (formal/reval.tla's
  // out-of-band change).
  void OutOfBand(InodeId id) {
    if (recorder_ != nullptr) recorder_->NoteOutOfBand(id);
  }

  // Runs `fn(i)` (i counting down from `times`) inside each of the next
  // `times` fills that open a node and then probe a name (a resolve or a
  // population: OpenNode, the fill snapshot, then each probe): at the first
  // probe after each open, so after the fill's snapshot. Not inside `fn`
  // itself, and not again until the next open.
  void MutateDuringFills(int times, absl::AnyInvocable<void(int)> fn) {
    struct State {
      int remaining;
      bool opened = false;
      bool busy = false;
      absl::AnyInvocable<void(int)> fn;
    };
    auto state =
        std::make_shared<State>(State{.remaining = times, .fn = std::move(fn)});
    auto arm_open = std::make_shared<absl::AnyInvocable<void()>>();
    auto arm_probe = std::make_shared<absl::AnyInvocable<void()>>();
    *arm_open = [state, arm_open] {
      if (state->remaining == 0) return;
      OpenByHandleHook() = [state, arm_open] {
        if (!state->busy) state->opened = true;
        (*arm_open)();
      };
    };
    *arm_probe = [state, arm_probe] {
      if (state->remaining == 0) return;
      NameToHandleHook() = [state, arm_probe] {
        if (state->opened && !state->busy) {
          state->opened = false;
          state->busy = true;
          state->fn(state->remaining--);
          state->busy = false;
        }
        (*arm_probe)();
      };
    };
    (*arm_open)();
    (*arm_probe)();
  }

  // A request message as the kernel would send it, from `uid` and `gid`.
  std::string RequestMessage(uint64_t unique, uint32_t opcode, uint64_t nodeid,
                             std::string_view body, uid_t uid, gid_t gid) {
    std::string msg;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + body.size());
    hdr.opcode = opcode;
    hdr.unique = unique;
    hdr.nodeid = nodeid;
    hdr.uid = uid;
    hdr.gid = gid;
    // Root, from this process (or request_pid_): the pid whose
    // /proc/<pid>/task/<pid>/status FuseRequest::Caller reads the
    // supplementary groups and capabilities from. pid 0 (what the kernel
    // sends for a caller outside the daemon's pid namespace) has none to
    // read, and Caller logs a WARNING for it, rate limited to one per 60 s
    // for the whole process, so whichever test first mutated after the
    // window lapsed saw an unrelated WARNING (step 26.14d).
    hdr.pid = static_cast<uint32_t>(request_pid_.value_or(syscalls::getpid()));
    AppendBytes(msg, hdr);
    msg.append(body);
    return msg;
  }

  // Processes one request and returns its reply (requests processed by a
  // hook meanwhile get their own).
  Reply Send(uint32_t opcode, uint64_t nodeid, std::string_view body,
             uid_t uid = 0, gid_t gid = 0) {
    return SendOn(se_, opcode, nodeid, body, uid, gid);
  }
  // Send, to another session (NewSession's).
  Reply SendOn(TestSession *se, uint32_t opcode, uint64_t nodeid,
               std::string_view body, uid_t uid = 0, gid_t gid = 0) {
    const uint64_t unique = next_unique_++;
    std::string buf = RequestMessage(unique, opcode, nodeid, body, uid, gid);
    ProcessInMemory(se, buf);
    auto it = replies_.find(unique);
    EXPECT_NE(it, replies_.end()) << "no reply to request " << unique;
    if (it == replies_.end()) return Reply{.error = -EIO};
    Reply reply = std::move(it->second);
    replies_.erase(it);
    return reply;
  }

  Reply Rename(InodeId parent, std::string_view name, InodeId newparent,
               std::string_view newname) {
    struct fuse_rename_in in = {};
    in.newdir = static_cast<uint64_t>(newparent);
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    body.append(newname);
    body.push_back('\0');
    return Send(FUSE_RENAME, static_cast<uint64_t>(parent), body);
  }

  // Rename with renameat2's `flags` (FUSE_RENAME2), from `uid` and `gid`.
  Reply Rename2(InodeId parent, std::string_view name, InodeId newparent,
                std::string_view newname, unsigned int flags, uid_t uid = 0,
                gid_t gid = 0) {
    struct fuse_rename2_in in = {};
    in.newdir = static_cast<uint64_t>(newparent);
    in.flags = flags;
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    body.append(newname);
    body.push_back('\0');
    return Send(FUSE_RENAME2, static_cast<uint64_t>(parent), body, uid, gid);
  }

  // Opens `id` (the file at `rel`) read-only while its backing file is
  // immutable (set and cleared behind dcfs's back), so that the shared
  // backing descriptor is read-only. Returns the handle (0 on failure).
  uint64_t OpenReadOnlySharedFd(const std::string &rel, InodeId id) {
    absl::StatusOr<FileDescriptor> raw_fd =
        BackingOpenat(DirFd::Cwd(), Path(rel), O_RDONLY);
    if (!raw_fd.ok()) return 0;
    const FileDescriptor &raw = *raw_fd;
    int flags = 0;
    uint64_t fh = 0;
    if (BackingIoctl<FS_IOC_GETFLAGS>(raw, &flags).ok()) {
      const int immutable = flags | FS_IMMUTABLE_FL;
      if (BackingIoctl<FS_IOC_SETFLAGS>(raw, &immutable).ok()) {
        OutOfBand(id);
        fh = Open(id, O_RDONLY).second;
        if (!BackingIoctl<FS_IOC_SETFLAGS>(raw, &flags).ok()) fh = 0;
        OutOfBand(id);
      }
    }
    return fh;
  }

  // An open of `id` with `flags`, and the file handle it returned (0 on
  // error).
  std::pair<Reply, uint64_t> Open(InodeId id, int flags) {
    struct fuse_open_in in = {};
    in.flags = static_cast<uint32_t>(flags);
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_OPEN, static_cast<uint64_t>(id), body);
    struct fuse_open_out out{};
    if (reply.error != 0 || reply.payload.size() < sizeof(out)) {
      return {reply, 0};
    }
    std::memcpy(&out, reply.payload.data(), sizeof(out));
    return {reply, out.fh};
  }

  // A create of `name` in `parent` with `flags` and `mode`, and the new
  // inode, file handle and passthrough backing id it returned (0 on error).
  struct Created {
    Reply reply;
    InodeId id = 0;
    uint64_t fh = 0;
    int32_t backing_id = 0;
  };
  Created Create(InodeId parent, std::string_view name, int flags,
                 mode_t mode = 0644, mode_t umask = 0) {
    struct fuse_create_in in = {};
    in.flags = static_cast<uint32_t>(flags);
    in.mode = S_IFREG | mode;
    in.umask = umask;
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    Created created{.reply =
                        Send(FUSE_CREATE, static_cast<uint64_t>(parent), body)};
    struct fuse_entry_out entry{};
    struct fuse_open_out open{};
    if (created.reply.error != 0 ||
        created.reply.payload.size() < sizeof(entry) + sizeof(open)) {
      return created;
    }
    std::memcpy(&entry, created.reply.payload.data(), sizeof(entry));
    std::memcpy(&open, created.reply.payload.data() + sizeof(entry),
                sizeof(open));
    created.id = static_cast<InodeId>(entry.nodeid);
    created.fh = open.fh;
    created.backing_id = open.backing_id;
    return created;
  }

  // A mkdir of `name` in `parent`, and the new inode (0 on error).
  // A request body's name: its bytes and a NUL.
  static std::string NameBody(std::string_view name) {
    std::string body(name);
    body.push_back('\0');
    return body;
  }

  // A FUSE_MKNOD body for a fifo `name`.
  static std::string MknodBody(std::string_view name) {
    struct fuse_mknod_in in = {};
    in.mode = S_IFIFO | 0644;
    std::string body;
    AppendBytes(body, in);
    return body + NameBody(name);
  }

  std::pair<Reply, InodeId> Mkdir(InodeId parent, std::string_view name) {
    struct fuse_mkdir_in in = {};
    in.mode = 0755;
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    Reply reply = Send(FUSE_MKDIR, static_cast<uint64_t>(parent), body);
    struct fuse_entry_out entry{};
    if (reply.error != 0 || reply.payload.size() < sizeof(entry)) {
      return {reply, 0};
    }
    std::memcpy(&entry, reply.payload.data(), sizeof(entry));
    return {reply, static_cast<InodeId>(entry.nodeid)};
  }

  Reply Release(InodeId id, uint64_t fh) {
    struct fuse_release_in in = {};
    in.fh = fh;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_RELEASE, static_cast<uint64_t>(id), body);
  }

  // A FLUSH of the open `fh` of `id` (a close(2) of one of its descriptors).
  Reply Flush(InodeId id, uint64_t fh) {
    struct fuse_flush_in in = {};
    in.fh = fh;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_FLUSH, static_cast<uint64_t>(id), body);
  }

  // A SETATTR of `id`'s access time to `atime` (as utimensat(2) sends it).
  Reply SetAtime(InodeId id, absl::Time atime) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_ATIME;
    const struct timespec ts = absl::ToTimespec(atime);
    in.atime = static_cast<uint64_t>(ts.tv_sec);
    in.atimensec = static_cast<uint32_t>(ts.tv_nsec);
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body);
  }

  // A LOOKUP of `name` in `parent`, and the entry it returned (zeroed on
  // error).
  std::pair<Reply, struct fuse_entry_out> Lookup(InodeId parent,
                                                 std::string_view name) {
    std::string body(name);
    body.push_back('\0');
    Reply reply = Send(FUSE_LOOKUP, static_cast<uint64_t>(parent), body);
    struct fuse_entry_out entry{};
    if (reply.error == 0 && reply.payload.size() >= sizeof(entry)) {
      std::memcpy(&entry, reply.payload.data(), sizeof(entry));
    }
    return {reply, entry};
  }

  // A GETATTR of `id`, and the attributes it returned (zeroed on error).
  std::pair<Reply, struct fuse_attr> Getattr(InodeId id) {
    struct fuse_getattr_in in = {};
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(id), body);
    struct fuse_attr_out out{};
    if (reply.error == 0 && reply.payload.size() >= sizeof(out)) {
      std::memcpy(&out, reply.payload.data(), sizeof(out));
    }
    return {reply, out.attr};
  }

  // A FORGET of `n` of the kernel's lookups of `id` (no reply).
  void Forget(InodeId id, uint64_t n) { ForgetOn(se_, id, n); }
  void ForgetOn(TestSession *se, InodeId id, uint64_t n) {
    struct fuse_forget_in in = {};
    in.nlookup = n;
    std::string body;
    AppendBytes(body, in);
    const uint64_t unique = next_unique_++;
    std::string buf;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + body.size());
    hdr.opcode = FUSE_FORGET;
    hdr.unique = unique;
    hdr.nodeid = static_cast<uint64_t>(id);
    AppendBytes(buf, hdr);
    buf.append(body);
    ProcessInMemory(se, buf);
  }

  // Hands `buf` to `se`'s loop as one message read from the device, as the
  // daemon's loop serves each (SessionLoop::ServeMessage).
  static void ProcessInMemory(TestSession *se, std::string &buf) {
    LoopFor(se).ServeMessage(std::span<const char>(buf.data(), buf.size()));
  }

  // The end of `se`, as the daemon's (main.cc): its loop's Finish (the
  // handler's Destroy, if an INIT was answered and no DESTROY ran it).
  static void EndSession(TestSession *se) { LoopFor(se).Finish(); }

  // The loop serving `se` (Start's, NewSession's).
  static SessionLoop &LoopFor(TestSession *se) { return *se->loop; }

  // The handler of `fs`'s requests, as main.cc's (FuseDispatch).
  RequestHandler &Dispatch(DirCacheFS *fs) {
    dispatches_.push_back(std::make_unique<FuseDispatch>(*fs));
    return *dispatches_.back();
  }

  // A BATCH_FORGET of (id, n) pairs (no reply).
  void BatchForget(const std::vector<std::pair<InodeId, uint64_t>> &forgets) {
    BatchForgetOn(se_, forgets);
  }
  void BatchForgetOn(TestSession *se,
                     const std::vector<std::pair<InodeId, uint64_t>> &forgets) {
    struct fuse_batch_forget_in in = {};
    in.count = static_cast<uint32_t>(forgets.size());
    std::string body;
    AppendBytes(body, in);
    for (auto [id, n] : forgets) {
      struct fuse_forget_one one = {};
      one.nodeid = static_cast<uint64_t>(id);
      one.nlookup = n;
      AppendBytes(body, one);
    }
    const uint64_t unique = next_unique_++;
    std::string buf;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + body.size());
    hdr.opcode = FUSE_BATCH_FORGET;
    hdr.unique = unique;
    AppendBytes(buf, hdr);
    buf.append(body);
    ProcessInMemory(se, buf);
  }

  // A TMPFILE in `parent` with `flags` and `mode`: the new inode, file
  // handle and passthrough backing id (0 on error).
  Created Tmpfile(InodeId parent, int flags, mode_t mode = 0640,
                  mode_t umask = 0) {
    struct fuse_create_in in = {};
    in.flags = static_cast<uint32_t>(flags);
    in.mode = S_IFREG | mode;
    in.umask = umask;
    std::string body;
    AppendBytes(body, in);
    body.append("/");
    body.push_back('\0');
    Created created{
        .reply = Send(FUSE_TMPFILE, static_cast<uint64_t>(parent), body)};
    struct fuse_entry_out entry{};
    struct fuse_open_out open{};
    if (created.reply.error != 0 ||
        created.reply.payload.size() < sizeof(entry) + sizeof(open)) {
      return created;
    }
    std::memcpy(&entry, created.reply.payload.data(), sizeof(entry));
    std::memcpy(&open, created.reply.payload.data() + sizeof(entry),
                sizeof(open));
    created.id = static_cast<InodeId>(entry.nodeid);
    created.fh = open.fh;
    created.backing_id = open.backing_id;
    return created;
  }

  // A COPY_FILE_RANGE of `len` bytes from the start of open file (in,
  // fh_in) to the start of (out, fh_out); the reply's count, or its errno
  // negated.
  int64_t CopyFileRange(InodeId in, uint64_t fh_in, InodeId out,
                        uint64_t fh_out, uint64_t len, uid_t uid = 0,
                        gid_t gid = 0, uint64_t off_in = 0,
                        uint64_t off_out = 0, uint64_t flags = 0) {
    struct fuse_copy_file_range_in arg = {};
    arg.fh_in = fh_in;
    arg.off_in = off_in;
    arg.nodeid_out = static_cast<uint64_t>(out);
    arg.fh_out = fh_out;
    arg.off_out = off_out;
    arg.len = len;
    arg.flags = flags;
    std::string body;
    AppendBytes(body, arg);
    Reply reply =
        Send(FUSE_COPY_FILE_RANGE, static_cast<uint64_t>(in), body, uid, gid);
    if (reply.error != 0) return reply.error;
    struct fuse_write_out written{};
    if (reply.payload.size() < sizeof(written)) return -EIO;
    std::memcpy(&written, reply.payload.data(), sizeof(written));
    return written.size;
  }

  // An LSEEK of the open `fh` of `id` to `offset` with `whence`: the offset
  // the reply holds, or its errno negated.
  int64_t Lseek(InodeId id, uint64_t fh, off_t offset, int whence) {
    struct fuse_lseek_in in = {};
    in.fh = fh;
    in.offset = static_cast<uint64_t>(offset);
    in.whence = static_cast<uint32_t>(whence);
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_LSEEK, static_cast<uint64_t>(id), body);
    if (reply.error != 0) return reply.error;
    struct fuse_lseek_out out{};
    if (reply.payload.size() < sizeof(out)) return -EIO;
    std::memcpy(&out, reply.payload.data(), sizeof(out));
    return static_cast<int64_t>(out.offset);
  }

  Reply Fallocate(InodeId id, uint64_t fh, int mode, off_t offset, off_t length,
                  uid_t uid = 0, gid_t gid = 0) {
    struct fuse_fallocate_in in = {};
    in.fh = fh;
    in.offset = offset;
    in.length = length;
    in.mode = mode;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_FALLOCATE, static_cast<uint64_t>(id), body, uid, gid);
  }

  Reply Write(InodeId id, uint64_t fh, std::string_view data, uint64_t off,
              uid_t uid = 0, gid_t gid = 0, uint32_t write_flags = 0) {
    struct fuse_write_in in = {};
    in.fh = fh;
    in.offset = off;
    in.size = static_cast<uint32_t>(data.size());
    in.write_flags = write_flags;
    std::string body;
    AppendBytes(body, in);
    body.append(data);
    return Send(FUSE_WRITE, static_cast<uint64_t>(id), body, uid, gid);
  }

  // An IOCTL of `id` with `cmd`, input `in` and `out_size` bytes of output,
  // by `uid`:`gid`: the reply (its payload a fuse_ioctl_out and the output).
  Reply Ioctl(InodeId id, unsigned int cmd, std::string_view in,
              uint32_t out_size, uint32_t flags = 0, uid_t uid = 0,
              gid_t gid = 0) {
    return Send(FUSE_IOCTL, static_cast<uint64_t>(id),
                IoctlBody(cmd, in, out_size, flags), uid, gid);
  }

  // A FUSE_IOCTL body for `cmd`.
  static std::string IoctlBody(unsigned int cmd, std::string_view in,
                               uint32_t out_size, uint32_t flags = 0) {
    struct fuse_ioctl_in arg = {};
    arg.cmd = cmd;
    arg.flags = flags;
    arg.in_size = static_cast<uint32_t>(in.size());
    arg.out_size = out_size;
    std::string body;
    AppendBytes(body, arg);
    body.append(in);
    return body;
  }

  // F1442: an IOCTL of FS_IOC_SHUTDOWN on `id` as the kernel frames it for
  // a caller whose argument is at `arg` (in this process, the request's
  // caller: RequestMessage's pid): no input and four bytes of output, the
  // pointer alone (fs/fuse/ioctl.c:fuse_do_ioctl sizes a restricted ioctl
  // by its _IOR number; kernel_facts_test.cc:FuseShutdownFactsTest).
  Reply ShutdownIoctl(InodeId id, const void *arg, uint32_t flags = 0,
                      uid_t uid = 0) {
    return ShutdownIoctlAt(id, reinterpret_cast<uint64_t>(arg), flags, uid);
  }
  // ShutdownIoctl with the argument's address as a number.
  Reply ShutdownIoctlAt(InodeId id, uint64_t address, uint32_t flags = 0,
                        uid_t uid = 0) {
    struct fuse_ioctl_in in = {};
    in.cmd = static_cast<uint32_t>(kFsIocShutdown);
    in.flags = flags;
    in.arg = address;
    in.in_size = 0;
    in.out_size = sizeof(uint32_t);
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_IOCTL, static_cast<uint64_t>(id), body, uid, uid);
  }

  Reply Opendir(InodeId id) {
    struct fuse_open_in in = {};
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_OPENDIR, static_cast<uint64_t>(id), body);
  }

  // A LINK, and the entry it returned (zeroed on error).
  std::pair<Reply, struct fuse_entry_out> LinkEntry(InodeId id,
                                                    InodeId newparent,
                                                    std::string_view newname) {
    Reply reply = Link(id, newparent, newname);
    struct fuse_entry_out entry{};
    if (reply.error == 0 && reply.payload.size() >= sizeof(entry)) {
      std::memcpy(&entry, reply.payload.data(), sizeof(entry));
    }
    return {reply, entry};
  }

  Reply Link(InodeId id, InodeId newparent, std::string_view newname) {
    struct fuse_link_in in = {};
    in.oldnodeid = static_cast<uint64_t>(id);
    std::string body;
    AppendBytes(body, in);
    body.append(newname);
    body.push_back('\0');
    return Send(FUSE_LINK, static_cast<uint64_t>(newparent), body);
  }

  Reply Setxattr(InodeId id, std::string_view name, std::string_view value) {
    struct fuse_setxattr_in in = {};
    in.size = static_cast<uint32_t>(value.size());
    // The INIT did not ask for FUSE_SETXATTR_EXT: the old, short header.
    std::string body(reinterpret_cast<const char *>(&in),
                     FUSE_COMPAT_SETXATTR_IN_SIZE);
    body.append(name);
    body.push_back('\0');
    body.append(value);
    return Send(FUSE_SETXATTR, static_cast<uint64_t>(id), body);
  }

  // A GETXATTR of `name` offering a buffer of `size` bytes (0: asking for
  // the value's size).
  Reply Getxattr(InodeId id, std::string_view name, uint32_t size = 0) {
    struct fuse_getxattr_in in = {};
    in.size = size;
    std::string body;
    AppendBytes(body, in);
    body.append(name);
    body.push_back('\0');
    return Send(FUSE_GETXATTR, static_cast<uint64_t>(id), body);
  }

  // A LISTXATTR offering a buffer of `size` bytes (0: asking for the list's
  // size), from `uid` (its group the same number).
  Reply Listxattr(InodeId id, uint32_t size = 0, uid_t uid = 0) {
    struct fuse_getxattr_in in = {};
    in.size = size;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_LISTXATTR, static_cast<uint64_t>(id), body, uid, uid);
  }

  // The size a GETXATTR or LISTXATTR of size 0 answered.
  static size_t XattrSizeIn(const Reply &reply) {
    struct fuse_getxattr_out out{};
    EXPECT_EQ(reply.error, 0);
    EXPECT_EQ(reply.payload.size(), sizeof(out));
    if (reply.payload.size() == sizeof(out)) {
      std::memcpy(&out, reply.payload.data(), sizeof(out));
    }
    return out.size;
  }

  // A SETATTR of `id`'s mode (as chmod(2) sends it).
  Reply Chmod(InodeId id, mode_t mode) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_MODE;
    in.mode = mode;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body);
  }

  // A SETATTR that sets nothing, from `uid`:`gid`: what chown(path, -1, -1)
  // sends, and what the kernel sends to remove privileges before a write
  // (fuse_setattr drops ATTR_KILL_SUID and ATTR_KILL_SGID under
  // FUSE_CAP_HANDLE_KILLPRIV_V2, fs/fuse/dir.c:2340-2342 (Linux v7.3-rc7)).
  Reply SetNothing(InodeId id, uid_t uid, gid_t gid) {
    struct fuse_setattr_in in = {};
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body, uid, gid);
  }

  // A REMOVEXATTR of `name`, from `uid`:`gid`.
  Reply Removexattr(InodeId id, std::string_view name, uid_t uid = 0,
                    gid_t gid = 0) {
    std::string body(name);
    body.push_back('\0');
    return Send(FUSE_REMOVEXATTR, static_cast<uint64_t>(id), body, uid, gid);
  }

  // Makes the directory `rel` of the source a boundary below it, as a btrfs
  // subvolume root is one (FakeSubvolumes), with mode 0751 and the next tree
  // id from 300. Undone at TearDown. The identity dcfs derives for it.
  SubvolumeIdentity FakeSubvolume(std::string_view rel) {
    std::string path = Path(rel);
    EXPECT_THAT(BackingFchmodat(DirFd::Cwd(), path, 0751, 0), IsOk());
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), path);
    EXPECT_THAT(st, IsOk());
    // chosen: a tree id of the range btrfs hands subvolumes, from 256.
    constexpr uint64_t kFirstTree = 300;
    uint64_t tree = kFirstTree + FakeSubvolumes().size();
    if (st.ok()) FakeSubvolumes()[{st->st_dev, st->st_ino}] = tree;
    return {.nodeid = kSubvolumeNodeidBase + tree,
            .generation = SubvolumeGeneration(FakeUuid(tree))};
  }

  // Makes the directory `rel` a snapshot's placeholder to dcfs's probe: a
  // boundary (FakeSubvolume's device), inode 2, on btrfs.
  void FakePlaceholder(std::string_view rel) {
    FakeSubvolume(rel);
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), Path(rel));
    ASSERT_THAT(st, IsOk());
    FakeInodeNumbers()[st->st_ino] = BTRFS_EMPTY_SUBVOL_DIR_OBJECTID;
    FakePlaceholders().insert({st->st_dev, st->st_ino});
  }

  Reply Unlink(InodeId parent, std::string_view name) {
    std::string body(name);
    body.push_back('\0');
    return Send(FUSE_UNLINK, static_cast<uint64_t>(parent), body);
  }

  // An fsync of directory `id`: the fsync itself, then the cache's durable
  // point.
  Reply Fsyncdir(InodeId id, uint32_t fsync_flags = 0) {
    struct fuse_fsync_in in = {};
    in.fsync_flags = fsync_flags;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_FSYNCDIR, static_cast<uint64_t>(id), body);
  }

  // An fsync of open file `fh` of `id` (`fsync_flags` 1: an fdatasync).
  Reply Fsync(InodeId id, uint64_t fh, uint32_t fsync_flags = 0) {
    struct fuse_fsync_in in = {};
    in.fh = fh;
    in.fsync_flags = fsync_flags;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_FSYNC, static_cast<uint64_t>(id), body);
  }

  // The cache database Start() opens.
  std::string DbPath() const { return absl::StrCat(source_, ".sqlite"); }

  // The inode of the cache database's WAL.
  ino_t WalInode() const {
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::Cwd(), absl::StrCat(DbPath(), "-wal"));
    EXPECT_THAT(st, IsOk());
    return st.ok() ? st->st_ino : 0;
  }

  // The inode of the cache database's main file.
  ino_t DbInode() const {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), DbPath());
    EXPECT_THAT(st, IsOk());
    return st.ok() ? st->st_ino : 0;
  }

  std::vector<InodeId> Dirty() {
    absl::StatusOr<std::vector<InodeId>> dirty = ListDirty(ctx_);
    EXPECT_THAT(dirty, IsOk());
    return dirty.ok() ? *std::move(dirty) : std::vector<InodeId>{};
  }

  // What `id`'s held_inodes row says, read with SQL of the test's own: no
  // row (nullopt), or whether it keeps a copy of the attributes and the
  // copy's access time, in seconds (formal/dcfs_atime.tla's fHeldMark and
  // fKnown).
  struct HeldRowSeen {
    bool copied = false;
    std::optional<int64_t> atime_s;
  };
  // Gives `id`'s row an access time's nanoseconds out of range, which no
  // read of the row can decode, at the end of the next lookup, before its
  // request's settle (SettleReinstated) reads the row. Returns the observer
  // to remove.
  std::unique_ptr<AtLookupEnd> CorruptRowAtLookupEnd(InodeId id) {
    auto corrupt = std::make_unique<AtLookupEnd>([this, id] {
      EXPECT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET atime_ns = "
                                        "2000000000 WHERE id = ",
                                        id)),
                  IsOk());
    });
    observers_->Add(corrupt.get());
    return corrupt;
  }

  // Undoes the corruption of rows (CorruptRowAtLookupEnd's, a trigger's):
  // an access time's nanoseconds out of range.
  void RepairRows() {
    ASSERT_THAT(db_.Exec("UPDATE inodes SET atime_ns = 0 WHERE atime_ns >= "
                         "1000000000"),
                IsOk());
  }

  absl::StatusOr<std::optional<HeldRowSeen>> HeldRow(InodeId id) {
    absl::StatusOr<sqlite3::Statement *> stmt =
        db_.Prepared("SELECT copied, atime_s FROM held_inodes WHERE inode = ?");
    if (!stmt.ok()) return stmt.status();
    absl::Cleanup reset = [&stmt] { (*stmt)->Reset().IgnoreError(); };
    if (absl::Status bound = (*stmt)->Bind(1, id); !bound.ok()) return bound;
    absl::StatusOr<bool> found = (*stmt)->Step();
    if (!found.ok()) return found.status();
    if (!*found) return std::nullopt;
    absl::StatusOr<bool> copied = (*stmt)->ColumnInRange<bool>(0);
    if (!copied.ok()) return copied.status();
    return HeldRowSeen{.copied = *copied,
                       .atime_s = (*stmt)->Column<std::optional<int64_t>>(1)};
  }
  // Matches HeldRow's result: a held_inodes row whose copy is there
  // (`copied`) or not.
  static auto IsHeldRow(bool copied) {
    return IsOkAndHolds(Optional(Field(&HeldRowSeen::copied, copied)));
  }

  // The names a READDIRPLUS (plus = true) or READDIR of `dir` from offset 0
  // returns, in order; an error reply as its errno.
  absl::StatusOr<std::vector<std::string>> List(InodeId dir, bool plus,
                                                off_t offset = 0) {
    struct fuse_read_in in = {};
    in.size = 64 * 1024;
    in.offset = static_cast<uint64_t>(offset);
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(plus ? FUSE_READDIRPLUS : FUSE_READDIR,
                       static_cast<uint64_t>(dir), body);
    if (reply.error != 0) {
      return ErrnoToStatus(-reply.error, "readdir reply");
    }
    std::vector<std::string> names;
    const std::string &p = reply.payload;
    size_t pos = 0;
    while (pos < p.size()) {
      const size_t dirent_at =
          plus ? pos + offsetof(struct fuse_direntplus, dirent) : pos;
      struct fuse_dirent d{};
      if (dirent_at + FUSE_NAME_OFFSET > p.size()) break;
      std::memcpy(&d, p.data() + dirent_at, FUSE_NAME_OFFSET);
      names.emplace_back(p.substr(dirent_at + FUSE_NAME_OFFSET, d.namelen));
      pos += plus ? FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + d.namelen)
                  : FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + d.namelen);
    }
    return names;
  }

  // A READDIRPLUS of `dir`: each name with its fuse_entry_out.
  absl::StatusOr<absl::btree_map<std::string, struct fuse_entry_out>>
  PlusEntries(InodeId dir) {
    // chosen: room for every entry these tests list, as List's.
    constexpr uint32_t kReplyBytes = 64 * 1024;
    struct fuse_read_in in = {};
    in.size = kReplyBytes;
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_READDIRPLUS, static_cast<uint64_t>(dir), body);
    if (reply.error != 0) return ErrnoToStatus(-reply.error, "readdirplus");
    absl::btree_map<std::string, struct fuse_entry_out> entries;
    const std::string &p = reply.payload;
    for (size_t pos = 0; pos + FUSE_NAME_OFFSET_DIRENTPLUS <= p.size();) {
      struct fuse_direntplus d{};
      std::memcpy(&d, p.data() + pos, FUSE_NAME_OFFSET_DIRENTPLUS);
      entries[p.substr(pos + FUSE_NAME_OFFSET_DIRENTPLUS, d.dirent.namelen)] =
          d.entry_out;
      pos += FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + d.dirent.namelen);
    }
    return entries;
  }

  // The cached answer for (dir, name), and the backing inode number of the
  // row it points at (0 if not kFound).
  std::pair<LookupResult::Kind, uint64_t> Cached(InodeId dir,
                                                 std::string_view name) {
    absl::StatusOr<LookupResult> result = CachedLookup(ctx_, dir, name);
    EXPECT_THAT(result, IsOk());
    if (!result.ok()) return {LookupResult::Kind::kUnknown, 0};
    if (result->kind != LookupResult::Kind::kFound) return {result->kind, 0};
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, result->id);
    EXPECT_THAT(attr, IsOk());
    return {result->kind, attr.ok() ? attr->backing_ino : 0};
  }

  absl::StatusOr<InodeId> Id(std::string_view name, InodeId dir = kRootInode) {
    absl::StatusOr<LookupResult> result = LookupOrPopulate(ctx_, dir, name);
    if (!result.ok()) return result.status();
    if (result->kind != LookupResult::Kind::kFound) {
      return absl::NotFoundError(absl::StrCat(name, " not found"));
    }
    return result->id;
  }

  std::string source_;
  // The unique mount id of SOURCE's mount the next Restart passes: a test
  // that changes it stands for an unmount and a mount of the backing.
  uint64_t mount_id_ = kMountId;
  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_{std::seed_seq{4, 10}};
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  // What Start() makes the DirCacheFS with (a test may change it first).
  // Held descriptors (written_) up to a fixed cap, not the default derived
  // from the test process's descriptor limit (0 at the usual 1024).
  // The mount options are main.cc's for a plain command line, which
  // Start() gives libfuse too, and /proc is opened as main.cc opens it.
  DirCacheFS::Options options_{
      .max_held_fds = 64,
      .mount_options = {std::string(kDefaultPermissions),
                        std::string(kAllowOther)},
      .proc_dir = ProcDir::Open().value()};
  std::unique_ptr<DirCacheFS> fs_;
  // The bookkeeping the checker checks (null before Start).
  const Bookkeeping *Book() const {
    return fs_ == nullptr ? nullptr : &fs_->bookkeeping();
  }
  // The test process's stdout, which the recorder writes the trace to.
  const BorrowedFd stdout_fd_{STDOUT_FILENO};
  std::unique_ptr<TraceRecorder> recorder_;
  std::unique_ptr<InvariantChecker> checker_;
  // The cost counters (step 26.4b), and the one observer Context::events
  // is: the checker, the counter and, after StartTrace, the recorder.
  CostCounter counter_;
  std::unique_ptr<Observers> observers_;
  TestSession *se_ = nullptr;

 private:
  // Where dcfs's replies and notifications go (Capture).
  class CaptureSink final : public ReplySink {
   public:
    absl::Status Write(std::span<const struct iovec> parts) override {
      // Capture reads the parts only; it takes them as writev(2)'s
      // callback does.
      std::vector<struct iovec> copy(parts.begin(), parts.end());
      if (current_->Capture(copy.data(), static_cast<int>(copy.size())) < 0) {
        return ErrnoToStatus(errno, "the device's write");
      }
      return absl::OkStatus();
    }
  };
  CaptureSink capture_sink_;
  // A loop's device: its session's descriptor, /dev/null, which the loop
  // polls, read from the messages "the kernel" queued (ReadQueued).
  class QueueSource final : public MessageSource {
   public:
    // `fd` is not owned and must outlive this.
    explicit QueueSource(const FileDescriptor &fd) : fd_(fd) {}
    const FileDescriptor &fd() const override { return fd_; }
    absl::StatusOr<size_t> Read(std::span<char> buffer) override {
      ssize_t n = current_->ReadQueued(buffer.data(), buffer.size());
      if (n < 0) return ErrnoToStatus(errno, "the device's read");
      return static_cast<size_t>(n);
    }

   private:
    const FileDescriptor &fd_;
  };

 protected:
  struct TestSession {
    // The stand-in for /dev/fuse: /dev/null, which DirCacheFS's passthrough
    // registrations reach (set_device; the harness fakes them).
    FileDescriptor device;
    std::unique_ptr<QueueSource> source;
    std::unique_ptr<SessionLoop> loop;
  };

  // A session served by `handler`, reading the queued messages
  // (QueueSource) and writing its replies to Capture; null if /dev/null
  // cannot be opened.
  TestSession *AddSession(RequestHandler &handler) {
    absl::StatusOr<FileDescriptor> device =
        BackingOpenat(DirFd::Cwd(), "/dev/null", O_RDWR);
    if (!device.ok()) {
      ADD_FAILURE() << "opening /dev/null: " << device.status();
      return nullptr;
    }
    auto session = std::make_unique<TestSession>();
    session->device = *std::move(device);
    session->source = std::make_unique<QueueSource>(session->device);
    session->loop =
        std::make_unique<SessionLoop>(*session->source, ctx_.request_unique,
                                      capture_sink_, handler, termination_);
    sessions_.push_back(std::move(session));
    return sessions_.back().get();
  }

 private:
  // The loops' termination flag, which no handler sets here: the harness
  // installs none (session_loop_test's TerminationSignalsTest has them).
  TerminationFlag termination_;
  // The handlers and sessions (Start's, NewSession's).
  std::vector<std::unique_ptr<FuseDispatch>> dispatches_;
  std::vector<std::unique_ptr<TestSession>> sessions_;

  ssize_t Capture(struct iovec *iov, int count) {
    std::string out;
    for (int i = 0; i < count; ++i) {
      out.append(static_cast<const char *>(iov[i].iov_base), iov[i].iov_len);
    }
    struct fuse_out_header hdr{};
    if (out.size() < sizeof(hdr)) {
      ADD_FAILURE() << "short reply";
      errno = EINVAL;
      return -1;
    }
    std::memcpy(&hdr, out.data(), sizeof(hdr));
    // The reply goes out from inside the handler: what is in flight then is
    // what the request left in flight when it replied (a Mutation's
    // destructor would End it only after).
    in_flight_at_reply_ = ctx_.fills.inflight.size();
    replies_[hdr.unique] =
        Reply{.error = hdr.error, .payload = out.substr(sizeof(hdr))};
    if (after_reply_) std::exchange(after_reply_, {})();
    if (int err = std::exchange(fail_next_reply_, 0); err != 0) {
      errno = err;
      return -1;
    }
    return static_cast<ssize_t>(out.size());
  }

  static inline DirCacheFSTest *current_ = nullptr;
  absl::btree_map<uint64_t, Reply> replies_;
  uint64_t next_unique_ = 1;

 protected:
  // The mutations in flight when the last reply was written (Capture).
  size_t in_flight_at_reply_ = 0;
  // The errno the next reply's write fails with (0: none), as the kernel's
  // for a request it no longer waits for (ENOENT: interrupted or aborted;
  // fs/fuse/dev.c:fuse_dev_do_write, Linux v6.18). Capture still records
  // the reply.
  int fail_next_reply_ = 0;
  // Run once a reply is written, inside the handler (Capture), for a fault
  // that must strike after the request replied.
  absl::AnyInvocable<void()> after_reply_;

 private:
  // Messages "the kernel" queued for the next read of the device
  // (QueueInterrupt), which only SessionLoop's draining does. An empty one
  // is the device's end (QueueDeviceGone).
  std::deque<std::string> kernel_reads_;

  // The device stand-in, /dev/null, always polls readable, where /dev/fuse
  // polls readable only while a message is queued (fs/fuse/dev.c:
  // fuse_dev_poll, Linux v7.3-rc7). So a read of the empty queue is the
  // drain's EAGAIN, and a test whose SessionLoop::Run must end queues the
  // device's end: Run takes an EAGAIN of its own read as a message taken
  // back, and polls again (F1583).
  ssize_t ReadQueued(void *buf, size_t size) {
    if (kernel_reads_.empty()) {
      errno = EAGAIN;
      return -1;
    }
    std::string msg = std::move(kernel_reads_.front());
    kernel_reads_.pop_front();
    if (msg.empty()) {
      errno = ENODEV;
      return -1;
    }
    const size_t n = std::min(size, msg.size());
    std::memcpy(buf, msg.data(), n);
    return static_cast<ssize_t>(n);
  }

 protected:
  // A drop of the kernel's cached attributes (dcfs/kernel_cache.h) as the
  // test saw it when dcfs made it: of which inode, whether the request being
  // served had been replied to already, and how a GETATTR of the inode sent
  // right then was answered. dcfs serves one request at a time, so that
  // GETATTR stands for one the kernel sends once the drop has moved the
  // inode's attr_version: if the drop came before the change it covers, it
  // is answered with what the change has not changed yet, and the kernel
  // installs that (formal/kcache.tla's getattr_race; formal/README.md,
  // "Where the drop goes").
  struct SeenDrop {
    InodeId id = 0;
    bool after_reply = false;
    Reply getattr;
  };
  // Records each drop as a SeenDrop (WatchDrops).
  class DropWatch final : public KernelCache {
   public:
    explicit DropWatch(absl::AnyInvocable<SeenDrop(InodeId)> see)
        : see_(std::move(see)) {}
    absl::Status DropAttributes(uint64_t ino) override {
      drops.push_back(see_(static_cast<InodeId>(ino)));
      return absl::OkStatus();
    }
    std::vector<SeenDrop> drops;

   private:
    absl::AnyInvocable<SeenDrop(InodeId)> see_;
  };

  // From here to the end of the test, dcfs's drops go to a DropWatch.
  void WatchDrops() {
    drop_watch_ = std::make_unique<DropWatch>([this](InodeId id) {
      // Send takes each reply out as it returns, so a reply here is the
      // one of the request being served.
      SeenDrop seen{.id = id, .after_reply = !replies_.empty()};
      seen.getattr = Getattr(id).first;
      return seen;
    });
    ctx_.kernel_cache = drop_watch_.get();
  }

  // A GETATTR's answer with the access time left out (a GETATTR may itself
  // be what changes it: the held fills), as text.
  static std::string AnswerButAtime(const Reply &reply) {
    struct fuse_attr_out out{};
    if (reply.error != 0 || reply.payload.size() < sizeof(out)) {
      return absl::StrCat("error ", reply.error);
    }
    std::memcpy(&out, reply.payload.data(), sizeof(out));
    const struct fuse_attr &a = out.attr;
    return absl::StrCat("timeout ", out.attr_valid, ".", out.attr_valid_nsec,
                        " ino ", a.ino, " size ", a.size, " blocks ", a.blocks,
                        " mtime ", a.mtime, ".", a.mtimensec, " ctime ",
                        a.ctime, ".", a.ctimensec, " mode ", a.mode, " nlink ",
                        a.nlink, " uid ", a.uid, " gid ", a.gid);
  }

  // Expects the drops since the last call to be of `ids`, each once in any
  // order, each made before its request's reply and after the change it
  // covers: a GETATTR at the drop was answered as one is now, after the
  // request (the access time aside).
  void ExpectDrops(const std::vector<InodeId> &ids) {
    std::vector<SeenDrop> drops = std::exchange(drop_watch_->drops, {});
    std::vector<InodeId> dropped;
    for (const SeenDrop &drop : drops) {
      SCOPED_TRACE(absl::StrCat("the drop of inode ", drop.id));
      dropped.push_back(drop.id);
      EXPECT_FALSE(drop.after_reply);
      EXPECT_EQ(AnswerButAtime(drop.getattr),
                AnswerButAtime(Getattr(drop.id).first));
    }
    EXPECT_THAT(dropped, ::testing::UnorderedElementsAreArray(ids));
  }

  // The inodes dropped since the last call, each drop expected before its
  // request's reply, for a request whose reply is an error made after its
  // change: what a GETATTR answers then is the error's cause, not checked.
  std::vector<InodeId> TakeDropsBeforeReply() {
    std::vector<InodeId> dropped;
    for (const SeenDrop &drop : std::exchange(drop_watch_->drops, {})) {
      EXPECT_FALSE(drop.after_reply) << "the drop of inode " << drop.id;
      dropped.push_back(drop.id);
    }
    return dropped;
  }

  // Sets the access and modification times of the source's `rel` to one
  // long past, on the backing, so that a change moves them whatever the
  // clock's granularity: ExpectDrops then tells a GETATTR before the change
  // from one after it by more than the ctime, which a coarse clock may
  // leave in the setup's tick.
  void MakeOld(std::string_view rel) {
    // chosen: a time well before any test runs.
    constexpr struct timespec kOld = {.tv_sec = 1000000, .tv_nsec = 0};
    struct timespec times[2] = {kOld, kOld};
    EXPECT_THAT(
        BackingUtimensat(DirFd::Cwd(), Path(rel), times, AT_SYMLINK_NOFOLLOW),
        IsOk());
  }

  // The pid requests come from, when not this process's (Send).
  std::optional<pid_t> request_pid_;
  // WatchDrops's, if called.
  std::unique_ptr<DropWatch> drop_watch_;
  // The unique of the next request Send() sends.
  uint64_t NextUnique() const { return next_unique_; }
  size_t KernelReadsLeft() const { return kernel_reads_.size(); }
  // The reply to request `unique`, served by something other than Send()
  // (SessionLoop::Run); error -EIO if none came.
  Reply TakeReply(uint64_t unique) {
    auto it = replies_.find(unique);
    if (it == replies_.end()) return Reply{.error = -EIO};
    Reply reply = std::move(it->second);
    replies_.erase(it);
    return reply;
  }
  // Queues a request message for "the kernel" to hand out, from `uid` and
  // `gid`; its unique.
  uint64_t QueueRequest(uint32_t opcode, uint64_t nodeid, std::string_view body,
                        uid_t uid = 0, gid_t gid = 0) {
    uint64_t unique = next_unique_++;
    kernel_reads_.push_back(
        RequestMessage(unique, opcode, nodeid, body, uid, gid));
    return unique;
  }
  bool KernelReadsEmpty() const { return kernel_reads_.empty(); }
  // Queues the device's end, as an unmount makes it: the read's ENODEV,
  // on which SessionLoop::Run returns OK.
  void QueueDeviceGone() { kernel_reads_.emplace_back(); }
  // Queues the FUSE_INTERRUPT the kernel sends for request `unique` (its
  // caller got a signal).
  // A session over `fs` (Start's, or a second one), its requests served by
  // `handler` (else by a FuseDispatch of `fs`'s, as the daemon's); null on
  // failure. `fs` registers passthrough files on its device, as main.cc
  // sets it.
  TestSession *NewSession(DirCacheFS *fs, RequestHandler *handler = nullptr) {
    TestSession *se = AddSession(handler != nullptr ? *handler : Dispatch(fs));
    if (se == nullptr) return nullptr;
    fs->set_device(se->device);
    return se;
  }

  // Queues the FUSE_INIT the kernel sends when it mounts, offering `flags`
  // and `flags2` (read only with FUSE_INIT_EXT in `flags`).
  void QueueInit(uint32_t flags = FUSE_POSIX_ACL | FUSE_DONT_MASK |
                                  FUSE_HANDLE_KILLPRIV_V2,
                 uint32_t flags2 = 0) {
    struct fuse_init_in in = {};
    in.major = FUSE_KERNEL_VERSION;
    in.minor = FUSE_KERNEL_MINOR_VERSION;
    in.flags = flags;
    in.flags2 = flags2;
    std::string msg;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + sizeof(in));
    hdr.opcode = FUSE_INIT;
    hdr.unique = next_unique_++;
    AppendBytes(msg, hdr);
    AppendBytes(msg, in);
    kernel_reads_.push_back(std::move(msg));
  }

  void QueueInterrupt(uint64_t unique) {
    struct fuse_interrupt_in in = {};
    in.unique = unique;
    std::string msg;
    struct fuse_in_header hdr = {};
    hdr.len = static_cast<uint32_t>(sizeof(hdr) + sizeof(in));
    hdr.opcode = FUSE_INTERRUPT;
    hdr.unique = next_unique_++;
    AppendBytes(msg, hdr);
    AppendBytes(msg, in);
    kernel_reads_.push_back(std::move(msg));
  }
};

// --- formal/ finding readdirplus_unlocked --------------------------------
//
// A listing is served from the cache only while the directory is complete
// (IsDirComplete: complete, and no row unknown); ListDir itself
// skips every row that is not present. So the completeness check and the
// listing it vouches for must not have a suspension point between them: a
// name made unknown in between (a mutation's phase 1) would be left out
// although it may still exist.

// Readdirplus answers "." with EntryFor, which refreshes the directory's
// attributes from the backing filesystem when they are unknown: a
// suspension point (OpenNode; the root would be reached through its mount
// fd instead, so this uses a subdirectory). An unlink of "x" begins there
// and is still in flight (its unlinkat has not run) when the old code built
// the listing.
TEST_F(DirCacheFSTest, ReaddirplusListsWhatWasCompleteWhenChecked) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  WriteFile(Path("d/y"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
  ASSERT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());

  std::optional<Mutation> unlink;
  OpenByHandleHook() = [&] {
    absl::StatusOr<Mutation> m = BeginRemove(ctx_, d, "x", x);
    ASSERT_THAT(m, IsOk());
    unlink.emplace(*std::move(m));
  };
  absl::StatusOr<std::vector<std::string>> names = List(d, true);
  ASSERT_TRUE(unlink.has_value()) << "the hook did not run";
  // "x" still exists on the backing filesystem.
  EXPECT_THAT(names, IsOkAndHolds(UnorderedElementsAre(".", "..", "x", "y")));
  unlink.reset();
}

// Readdir of a directory whose own dentry is unknown resolves ".." from the
// backing filesystem (ParentOf): a suspension point too.
TEST_F(DirCacheFSTest, ReaddirListsWhatWasCompleteWhenChecked) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  WriteFile(Path("d/y"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
  ASSERT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));
  ASSERT_THAT(UnlinkDentry(ctx_, kRootInode, "d"), IsOk());

  std::optional<Mutation> unlink;
  OpenByHandleHook() = [&] {
    absl::StatusOr<Mutation> m = BeginRemove(ctx_, d, "x", x);
    ASSERT_THAT(m, IsOk());
    unlink.emplace(*std::move(m));
  };
  absl::StatusOr<std::vector<std::string>> names = List(d, false);
  ASSERT_TRUE(unlink.has_value()) << "the hook did not run";
  EXPECT_THAT(names, IsOkAndHolds(UnorderedElementsAre(".", "..", "x", "y")));
  unlink.reset();
}

// Step 23.11: a row ParentOf inserts is born dirty (ParentOf; it
// cannot see the grandparent's mark). Here a's row goes (b's dentry with
// it; b's row stays, unnamed), so b's listing resolves ".." from the
// backing filesystem and inserts a's row again. Traced (after the
// invalidation): the recorder's begin line of a's new row is a "parent"
// one, which Trace.tla's OriginOK requires dirty.
TEST_F(DirCacheFSTest, ARowParentOfInsertsIsBornDirty) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("a"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("a/b"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a"));
  ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", a));
  ASSERT_THAT(InvalidateInode(ctx_, a), IsOk());
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  // Traced from here: the invalidation is no model step (the root's trace
  // would end at an "invalidated" cut), and the traces begin in the state
  // it left.
  StartTrace();

  ASSERT_THAT(List(b, /*plus=*/false), IsOkAndHolds(Contains("..")));
  ASSERT_OK_AND_ASSIGN(InodeId new_a, Id("a"));
  EXPECT_NE(new_a, a);
  EXPECT_THAT(HasMutationMark(ctx_, new_a), IsOkAndHolds(true));
}

// The other side: while a mutation of the directory is in flight, its
// listing cannot be recorded, so it is never served; after one population
// the request fails with EAGAIN (TODO(coroutines): wait instead).
TEST_F(DirCacheFSTest, ReaddirplusIsNotServedWhileAMutationIsInFlight) {
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a"));
  ASSERT_OK_AND_ASSIGN(Mutation unlink, BeginRemove(ctx_, kRootInode, "a", a));
  EXPECT_EQ(ErrnoOf(List(kRootInode, true).status()), EAGAIN);
  EXPECT_EQ(ErrnoOf(List(kRootInode, false).status()), EAGAIN);
  unlink.End();
  EXPECT_THAT(List(kRootInode, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b")));
}

// Counts what a request does again: the resolves of each name an unlink or
// a rename resolves (one more after each refused phase 1, in the code that
// had one), the populations of a directory, and the requests.
class RetryCounter final : public ProtocolEvents {
 public:
  void RequestBegin(Context &, const ProtocolRequest &) override { ++requests; }
  void NameResolved(Context &, Ino, std::string_view name, bool) override {
    resolved.emplace_back(name);
  }
  void PopulateStarted(Context &, Ino) override { ++populations; }
  int requests = 0;
  std::vector<std::string> resolved;
  int populations = 0;
};

// Records the `unique` each request began with.
class UniqueRecorder final : public ProtocolEvents {
 public:
  void RequestBegin(Context &, const ProtocolRequest &request) override {
    begun.push_back(request.unique);
  }
  void CheckRequestBegin(Context &, const Bookkeeping &,
                         const ProtocolRequest &request) override {
    checked.push_back(request.unique);
  }
  std::vector<uint64_t> begun;
  std::vector<uint64_t> checked;
};

// The unique of a request's header, which SessionLoop publishes in
// ctx_.request_unique while it serves it, reaches the request a served
// operation begins with (the join key of the kernel's trace): the
// request-begin observers see it, and the slot holds 0 again after.
TEST_F(DirCacheFSTest, ARequestCarriesThePublishedUnique) {
  Start();
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  uint64_t getattr = NextUnique();
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.begun, ::testing::ElementsAre(getattr));
  EXPECT_THAT(recorder.checked, ::testing::ElementsAre(getattr));
  EXPECT_EQ(ctx_.request_unique, 0);
}

// Likewise for FORGET and BATCH_FORGET, which begin no protocol-event frame.
TEST_F(DirCacheFSTest, AForgetCarriesThePublishedUnique) {
  WriteFile(Path("a"));
  Start();
  auto [first, entry] = Lookup(kRootInode, "a");
  ASSERT_EQ(first.error, 0);
  // A second lookup: each forget below spends one.
  ASSERT_EQ(Lookup(kRootInode, "a").first.error, 0);
  InodeId id = static_cast<InodeId>(entry.nodeid);
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  uint64_t forget = NextUnique();
  Forget(id, 1);
  uint64_t batch_forget = NextUnique();
  BatchForget({{id, 1}});
  observers_->Remove(&recorder);
  // Neither is a protocol-event frame: only the invariant checks see them.
  EXPECT_THAT(recorder.checked, ::testing::ElementsAre(forget, batch_forget));
}

// A BATCH_FORGET naming no inode (libfuse hands the op a count of 0) still
// carries the published unique.
TEST_F(DirCacheFSTest, AnEmptyBatchForgetCarriesThePublishedUnique) {
  Start();
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  uint64_t batch_forget = NextUnique();
  BatchForget({});
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.checked, ::testing::ElementsAre(batch_forget));
}

// --- DirCacheFS::Destroy, once per answered INIT ----------------------------
//
// libfuse 3.18.2's rule, which SessionLoop keeps
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 2.6): a DESTROY
// runs Destroy (lib/fuse_lowlevel.c:_do_destroy), and the session's end
// (SessionLoop::Finish) runs it only if an INIT was answered and no DESTROY
// came (fuse_session_destroy). Only fuseblk and virtiofs mounts get a
// DESTROY; a dcfs mount's Destroy is its session's end (main.cc).

// Counts the Destroys begun (ProtocolEvents::CheckDestroying).
class DestroyCounter final : public ProtocolEvents {
 public:
  void CheckDestroying(Context &, const Bookkeeping &) override {
    ++destroying;
  }
  int destroying = 0;
};

TEST_F(DirCacheFSTest, ADestroyRunsDestroyAndTheSessionsEndNoMore) {
  Start();
  DestroyCounter counter;
  observers_->Add(&counter);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(counter.destroying, 1);
  LoopFor(se_).Finish();
  observers_->Remove(&counter);
  EXPECT_EQ(counter.destroying, 1);
}

// After a DESTROY the session awaits an INIT (libfuse's _do_destroy clears
// got_init): everything else is answered EIO, a second DESTROY included,
// and runs no second Destroy.
TEST_F(DirCacheFSTest, ASecondDestroyIsAnsweredEioAndRunsNoDestroy) {
  Start();
  DestroyCounter counter;
  observers_->Add(&counter);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, -EIO);
  EXPECT_EQ(counter.destroying, 1);
  LoopFor(se_).Finish();
  observers_->Remove(&counter);
  EXPECT_EQ(counter.destroying, 1);
}

// Nor does a request after a DESTROY reach DirCacheFS: it is answered EIO
// before any operation begins.
TEST_F(DirCacheFSTest, ARequestAfterADestroyIsAnsweredEioAndReachesNothing) {
  Start();
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  EXPECT_EQ(Getattr(kRootInode).first.error, -EIO);
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.checked, ::testing::IsEmpty());
  EXPECT_THAT(recorder.begun, ::testing::IsEmpty());
}

// An INIT after a DESTROY is answered (libfuse sets got_init again), but
// the DESTROY has spent the session's Destroy: its end runs none
// (fuse_session_destroy looks at got_destroy too).
TEST_F(DirCacheFSTest, AnInitAfterADestroyIsAnsweredAndTheEndRunsNoDestroy) {
  Start();
  DestroyCounter counter;
  observers_->Add(&counter);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(Send(FUSE_INIT, 0, init_body_).error, 0);
  LoopFor(se_).Finish();
  observers_->Remove(&counter);
  EXPECT_EQ(counter.destroying, 1);
}

TEST_F(DirCacheFSTest, TheEndOfASessionWithAnAnsweredInitRunsDestroy) {
  Start();
  DestroyCounter counter;
  observers_->Add(&counter);
  LoopFor(se_).Finish();
  observers_->Remove(&counter);
  EXPECT_EQ(counter.destroying, 1);
}

TEST_F(DirCacheFSTest, TheEndOfASessionWithNoAnsweredInitRunsNoDestroy) {
  Start();
  DestroyCounter counter;
  observers_->Add(&counter);
  // A second session over the same DirCacheFS, which no INIT reached.
  TestSession *se = NewSession(fs_.get());
  ASSERT_NE(se, nullptr);
  EndSession(se);
  fs_->set_device(se_->device);  // NewSession gave it the other one.
  observers_->Remove(&counter);
  EXPECT_EQ(counter.destroying, 0);
}

// --- Phase 1 refuses nothing ----------------------------------------------
//
// An unlink or a rename acts on what its name holds, and only a change of
// the name's directory's entries can change that. The kernel holds that
// directory's lock from before it sends the request until dcfs replies, and
// every change of its entries takes the lock, so what the request's resolve
// found is what the name holds at its phase 1 (the invariant checker's
// no-phase-1-refusal, which every test checks). The backing filesystem
// refuses neither for what the lock lets through, and dcfs does not either:
// an open of the file, a writable open and its release, a chmod of it, a
// mutation elsewhere, a rename of the directory in its own parent. Each
// comes before or during (MutateDuringFills) the resolve of "a" in d, which
// probes (its dentry is gone; d's listing is complete), and the request (an
// unlink, or a rename to "b") succeeds, resolving "a" once.
class NoRefusalTest : public DirCacheFSTest {
 protected:
  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/a"));
    ino_ = InoOf(Path("d/a"));
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_OK_AND_ASSIGN(a_, Id("a", d_));  // Populates d.
    ASSERT_THAT(UnlinkDentry(ctx_, d_, "a"), IsOk());
  }

  // The request, where d's path is `dir` by then; `nested`: how many
  // requests run inside its resolve.
  void ExpectDone(bool rename, int nested, std::string_view dir = "d") {
    RetryCounter counter;
    observers_->Add(&counter);
    Reply reply = rename ? Rename(d_, "a", d_, "b") : Unlink(d_, "a");
    observers_->Remove(&counter);
    EXPECT_EQ(reply.error, 0);
    EXPECT_EQ(absl::c_count(counter.resolved, "a"), 1)
        << "phase 1 refused what it resolved";
    EXPECT_EQ(counter.requests, 1 + nested) << "the hook did not run";
    EXPECT_FALSE(
        BackingFstatat(DirFd::Cwd(), Path(absl::StrCat(dir, "/a"))).ok());
    if (rename) EXPECT_EQ(InoOf(Path(absl::StrCat(dir, "/b"))), ino_);
    EXPECT_NE(Cached(d_, "a").first, LookupResult::Kind::kFound);
  }

  // The resolve records the open file's row, which touches its fill guard:
  // the code that verified refused its own resolve.
  void OfAnOpenFile(bool rename) {
    Build();
    auto [opened, fh] = Open(a_, O_RDONLY);
    ASSERT_EQ(opened.error, 0);
    ExpectDone(rename, /*nested=*/0);
    EXPECT_EQ(Release(a_, fh).error, 0);
  }

  // A writable open begins a mutation of the file, in flight until its
  // release.
  void DuringAWritableOpen(bool rename) {
    Build();
    MutateDuringFills(1, [this](int) { OpenForWriting(); });
    ExpectDone(rename, /*nested=*/1);
    EXPECT_EQ(Release(a_, fh_).error, 0);
  }

  void DuringAWritableRelease(bool rename) {
    Build();
    auto [opened, fh] = Open(a_, O_RDWR);
    ASSERT_EQ(opened.error, 0);
    MutateDuringFills(1,
                      [this, fh](int) { EXPECT_EQ(Release(a_, fh).error, 0); });
    ExpectDone(rename, /*nested=*/1);
  }

  void DuringAChmodOfTheFile(bool rename) {
    Build();
    MutateDuringFills(
        1, [this](int) { EXPECT_EQ(Chmod(a_, S_IRUSR | S_IWUSR).error, 0); });
    ExpectDone(rename, /*nested=*/1);
  }

  // The fill guards' table is full (FillGuards::max_touched), so the
  // second mkdir's directory, a new one, clears it: that raises the floor
  // past every fill snapshot taken before.
  void DuringAMutationElsewhere(bool rename) {
    Build();
    ctx_.fills.max_touched = 1;
    MutateDuringFills(1, [this](int) {
      auto [made, e] = Mkdir(kRootInode, "e");
      ASSERT_EQ(made.error, 0);
      EXPECT_EQ(Mkdir(e, "f").first.error, 0);
    });
    ExpectDone(rename, /*nested=*/2);
    EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("e/f")), IsOk());
  }

  // vfs_rename locks a directory it moves only between two parents.
  void DuringARenameOfTheDirectoryInItsParent(bool rename) {
    Build();
    MutateDuringFills(1, [this](int) {
      EXPECT_EQ(Rename(kRootInode, "d", kRootInode, "d2").error, 0);
    });
    ExpectDone(rename, /*nested=*/1, "d2");
    EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d2")), IsOk());
  }

  void OpenForWriting() {
    auto [opened, fh] = Open(a_, O_RDWR);
    EXPECT_EQ(opened.error, 0);
    fh_ = fh;
  }

  InodeId d_ = 0;
  InodeId a_ = 0;
  uint64_t ino_ = 0;
  uint64_t fh_ = 0;
};

TEST_F(NoRefusalTest, UnlinkOfAnOpenFile) { OfAnOpenFile(false); }
TEST_F(NoRefusalTest, RenameOfAnOpenFile) { OfAnOpenFile(true); }
TEST_F(NoRefusalTest, UnlinkDuringAWritableOpen) { DuringAWritableOpen(false); }
TEST_F(NoRefusalTest, RenameDuringAWritableOpen) { DuringAWritableOpen(true); }
TEST_F(NoRefusalTest, UnlinkDuringAWritableRelease) {
  DuringAWritableRelease(false);
}
TEST_F(NoRefusalTest, RenameDuringAWritableRelease) {
  DuringAWritableRelease(true);
}
TEST_F(NoRefusalTest, UnlinkDuringAChmodOfTheFile) {
  DuringAChmodOfTheFile(false);
}
TEST_F(NoRefusalTest, RenameDuringAChmodOfTheFile) {
  DuringAChmodOfTheFile(true);
}
TEST_F(NoRefusalTest, UnlinkDuringAMutationElsewhere) {
  DuringAMutationElsewhere(false);
}
TEST_F(NoRefusalTest, RenameDuringAMutationElsewhere) {
  DuringAMutationElsewhere(true);
}
TEST_F(NoRefusalTest, UnlinkDuringARenameOfTheDirectoryInItsParent) {
  DuringARenameOfTheDirectoryInItsParent(false);
}
TEST_F(NoRefusalTest, RenameDuringARenameOfTheDirectoryInItsParent) {
  DuringARenameOfTheDirectoryInItsParent(true);
}

// --- Writable opens vs. sync points (review of R4, finding 1) -----------
//
// The kernel writes a file open for writing through passthrough, which
// dcfs never sees, from the writable open (DirCacheFS::BeginWriting, a
// durable phase 1) until the last writable RELEASE. A sync point may clear
// the file's dirty row only if its syncfs began after the last of those
// writes, i.e. after that RELEASE: before, the writes may not be durable,
// and a power loss could keep the attributes the RELEASE recorded and lose
// the writes, with nothing left for recovery to forget.

// The last RELEASE arrives (after one more write) while the sync point
// waits on its syncfs. The old code built the set of inodes to keep from
// the writable opens outstanding at the clear, when the file had none any
// more, and nothing told the fill guards the writes had ended.
TEST_F(DirCacheFSTest, ReleaseDuringASyncPointKeepsTheDirtyRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(Dirty(), Contains(f));

  StartTrace();
  std::optional<Reply> release;
  SyncfsHook() = [&] {
    AppendToFile(Path("f"), "late");
    release = Release(f, fh);
  };
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_TRUE(release.has_value()) << "the hook did not run";
  EXPECT_EQ(release->error, 0);
  EXPECT_THAT(Dirty(), Contains(f));

  // The next sync point began after the last write: now it may go.
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// The same event as seen by a fill: attributes read while the file was
// open for writing (the kernel may write at any moment) must not be
// recorded as current once the last RELEASE is past, since the RELEASE
// read fresher ones (recorded current at the last FORGET).
TEST_F(DirCacheFSTest, ReleaseEndsTheWritesForAFillThatBeganBefore) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);

  // A fill begins and reads f's attributes; then a write, the RELEASE and
  // the last FORGET.
  const FillSnapshot snapshot = BeginFill(ctx_);
  ASSERT_OK_AND_ASSIGN(
      struct statx stale,
      BackingStatx(DirFd::Cwd(), Path("f"), AT_SYMLINK_NOFOLLOW,
                   STATX_BASIC_STATS | STATX_BTIME));
  AppendToFile(Path("f"), "late");
  ASSERT_EQ(Release(f, fh).error, 0);
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr fresh, GetAttr(ctx_, f));
  ASSERT_TRUE(fresh.valid);
  ASSERT_EQ(fresh.st.st_size, 4);

  EXPECT_THAT(FillAttr(ctx_, snapshot, f, stale), IsOkAndHolds(false));
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, f));
  EXPECT_EQ(after.st.st_size, 4);
}

// A writable CREATE: its new row is dirty only through phase 3's MarkDirty,
// which no fill guard sees, and the old code added the inode to the
// writable opens only after more suspension points (here MakeBackingFile's
// open_by_handle_at), at which a whole sync point could clear that row.
// The writes after the reply then had no dirty row.
TEST_F(DirCacheFSTest, WritableCreateIsDirtyWhenReplied) {
  Start();
  StartTrace();
  std::optional<absl::Status> sync;
  OpenByHandleHook() = [&] { sync = SyncBacking(ctx_); };
  Created created = Create(kRootInode, "new", O_RDWR | O_CREAT | O_EXCL);
  ASSERT_TRUE(sync.has_value()) << "the hook did not run";
  EXPECT_THAT(*sync, IsOk());
  ASSERT_EQ(created.reply.error, 0);
  EXPECT_THAT(Dirty(), Contains(created.id));

  // Written, released, synced: the row goes.
  AppendToFile(Path("new"), "data");
  ASSERT_EQ(Release(created.id, created.fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(created.id));
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(created.id)));
}

// The failure paths: a writable OPEN or CREATE whose phase 1
// (BeginWriting) fails -- here the database refuses writes from the
// moment MakeBackingFile opens the file -- replies the error and undoes
// its registration: no BackingFile, not open for writing.
TEST_F(DirCacheFSTest, WritableOpenWhosePhase1FailsIsUndone) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenByHandleHook() = [&] {
    ASSERT_THAT(db_.Exec("PRAGMA query_only = 1"), IsOk());
  };
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 0"), IsOk());
  EXPECT_NE(open.error, 0);
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_FALSE(ctx_.open_for_write->contains(f));
  EXPECT_FALSE(ctx_.open_files->contains(f)) << "the hold it took is gone";
}

TEST_F(DirCacheFSTest, WritableCreateWhosePhase1FailsIsUndone) {
  Start();
  OpenByHandleHook() = [&] {
    ASSERT_THAT(db_.Exec("PRAGMA query_only = 1"), IsOk());
  };
  Created created = Create(kRootInode, "new", O_RDWR | O_CREAT | O_EXCL);
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 0"), IsOk());
  EXPECT_NE(created.reply.error, 0);
  // The file was created (phase 2 succeeded before the open failed).
  ASSERT_OK_AND_ASSIGN(InodeId id, Id("new"));
  EXPECT_FALSE(fs_->HasOpenFiles(id));
  EXPECT_FALSE(ctx_.open_for_write->contains(id));
}

// --- formal/ finding sync_during_mutation --------------------------------
//
// The model's counterexample, through the real request path: the root is
// dirty; a sync point takes its snapshot and waits on syncfs;
// meanwhile a whole MKDIR in the root runs (phase 1, mkdirat, phase 3, its
// end). The syncfs may have begun before the mkdirat, so the clear must
// keep the root's row (in the snapshot, but mutated since) and the new
// directory's (added after the snapshot); only what was dirty and
// untouched (the first directory) may go.
TEST_F(DirCacheFSTest, MkdirDuringASyncPointKeepsItsDirtyRows) {
  Start();
  StartTrace();
  auto [first, first_id] = Mkdir(kRootInode, "first");
  ASSERT_EQ(first.error, 0);
  ASSERT_THAT(Dirty(), UnorderedElementsAre(kRootInode, first_id));

  std::optional<std::pair<Reply, InodeId>> mkdir;
  SyncfsHook() = [&] { mkdir = Mkdir(kRootInode, "new"); };
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_TRUE(mkdir.has_value()) << "the hook did not run";
  ASSERT_EQ(mkdir->first.error, 0);
  EXPECT_THAT(Dirty(), UnorderedElementsAre(kRootInode, mkdir->second));

  // The next sync point began after the mkdirat: now both may go.
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// --- Trace validation's own scenarios ------------------------------------
//
// Requests whose traces (StartTrace) reach model actions the scenarios above
// do not: the EAGAIN of a readdir whose listing cannot be recorded, through
// real requests (a mutation of the directory inside its population); and
// the common requests one after another.

// A readdir of an incomplete directory populates it once, and a mkdir in it
// runs during that population (after its fill snapshot), so the listing
// cannot be recorded: EAGAIN, without populating it again.
TEST_F(DirCacheFSTest, ReaddirGivesUpWhenItsListingCannotBeRecorded) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(Id("a", d), IsOk());  // Populates d.
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());

  StartTrace();
  int mkdirs = 0;
  MutateDuringFills(1, [&](int i) {
    EXPECT_EQ(Mkdir(d, absl::StrCat("m", i)).first.error, 0);
    ++mkdirs;
  });
  RetryCounter counter;
  observers_->Add(&counter);
  EXPECT_EQ(ErrnoOf(List(d, false).status()), EAGAIN);
  observers_->Remove(&counter);
  EXPECT_EQ(mkdirs, 1);
  EXPECT_EQ(counter.populations, 1);
  // Nothing in flight any more: now it is listed.
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "m1")));
}

// With nothing else running, one population of an incomplete directory is
// recorded and serves the readdir: between the population's snapshot and
// its commit only another request could move the directory's guard or its
// epoch. A child's guard event in it does not count: recording the row of
// a file that is open touches the file's guard, not the directory's.
TEST_F(DirCacheFSTest, ReaddirOfAnIncompleteDirectoryPopulatesItOnce) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", d));
  auto [opened, fh] = Open(a, O_RDONLY);
  ASSERT_EQ(opened.error, 0);

  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
    RetryCounter counter;
    observers_->Add(&counter);
    EXPECT_THAT(List(d, plus),
                IsOkAndHolds(UnorderedElementsAre(".", "..", "a")));
    observers_->Remove(&counter);
    EXPECT_EQ(counter.populations, 1);
  }
  EXPECT_EQ(Release(a, fh).error, 0);
}

// The common requests in a directory, one at a time: lookups (served, and
// resolved), readdir and readdirplus, getattr, a mkdir that fails (EEXIST)
// and one that succeeds, a rename and an unlink (and both again, ENOENT),
// and a sync point.
TEST_F(DirCacheFSTest, CommonRequestsMatchTheModel) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));

  StartTrace();
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b")));
  EXPECT_THAT(List(d, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a", "b")));
  struct fuse_getattr_in getattr = {};
  std::string body;
  AppendBytes(body, getattr);
  EXPECT_EQ(Send(FUSE_GETATTR, static_cast<uint64_t>(d), body).error, 0);
  EXPECT_EQ(Mkdir(d, "a").first.error, -EEXIST);
  EXPECT_EQ(Mkdir(d, "c").first.error, 0);
  EXPECT_EQ(Rename(d, "a", d, "e").error, 0);
  EXPECT_EQ(Unlink(d, "b").error, 0);
  EXPECT_EQ(Unlink(d, "b").error, -ENOENT);
  EXPECT_EQ(Rename(d, "b", d, "f").error, -ENOENT);
  // Changes of d's own attributes (the model's attrchange, step 12.11).
  EXPECT_EQ(Chmod(d, 0750).error, 0);
  EXPECT_EQ(Setxattr(d, "user.k", "v").error, 0);
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "c", "e")));
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(d)));
}

// Renames with the flags the model has (RenameFlags) and a refusal by
// renameat2 (RenameCanRefuse, P6-S1): a RENAME_NOREPLACE onto a name
// (EEXIST) and onto none, a RENAME_EXCHANGE of two names and one with a
// name that is not there (ENOENT, before phase 1), and a rename from a
// caller who may not write the directory (EACCES).
TEST_F(DirCacheFSTest, RenameFlagsAndRefusalsMatchTheModel) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/b"));
  WriteFile(Path("d/c"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(Id("a", d), IsOk());  // Populates d.

  StartTrace();
  EXPECT_EQ(Rename2(d, "a", d, "b", RENAME_NOREPLACE).error, -EEXIST);
  EXPECT_EQ(Rename2(d, "a", d, "e", RENAME_NOREPLACE).error, 0);
  EXPECT_EQ(Rename2(d, "e", d, "b", RENAME_EXCHANGE).error, 0);
  EXPECT_EQ(Rename2(d, "b", d, "x", RENAME_EXCHANGE).error, -ENOENT);
  EXPECT_EQ(Rename2(d, "c", d, "b", 0, 1000, 1000).error, -EACCES);
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "b", "c", "e")));
}

// Every errno dcfs itself returns from a rename (the model's
// RenameErrorAtomic: a refusal before the backing syscall) leaves the
// cache's entries for both names equal to the backing's, and the check
// reads nothing from the backing through the cache (backing_calls stays
// 0). A flag combination the kernel refuses (RENAME_EXCHANGE with another,
// an unknown bit) is refused before any resolve (DirCacheFS::Rename's flags
// check).
TEST_F(DirCacheFSTest,
       ARefusedRenameBeforeResolveLeavesBothNamesAsTheBackingHoldsThem) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(Id("a", d), IsOk());  // Populates d.
  ASSERT_THAT(Id("b", d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename2(d, "a", d, "b", RENAME_WHITEOUT | RENAME_EXCHANGE).error,
            -EINVAL);
  EXPECT_EQ(Rename2(d, "a", d, "b", RENAME_NOREPLACE | RENAME_EXCHANGE).error,
            -EINVAL);
  EXPECT_EQ(Rename2(d, "a", d, "b", 1U << 8).error, -EINVAL);  // Unknown bit.
  counter_.Reset();
  EXPECT_THAT(Id("a", d), IsOk());
  EXPECT_THAT(Id("b", d), IsOk());
  EXPECT_EQ(Cached(d, "a"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/a"))));
  EXPECT_EQ(Cached(d, "b"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/b"))));
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// RENAME_WHITEOUT (followups row F321; the model's `whiteout` flag): the
// source name holds the backing's whiteout, not "missing", and the
// destination holds the source object.
TEST_F(DirCacheFSTest, AWhiteoutRenameLeavesTheWhiteoutAtTheOldName) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", d));

  EXPECT_EQ(Rename2(d, "a", d, "b", RENAME_WHITEOUT).error, 0);

  // The old name is unknown, as the model's WhiteoutEntry leaves it (phase 3
  // cannot know the object the backing put there), and the backing holds the
  // whiteout, a character device 0/0, not `a`.
  EXPECT_EQ(Cached(d, "a").first, LookupResult::Kind::kUnknown);
  ASSERT_OK_AND_ASSIGN(
      struct stat whiteout_stat,
      BackingFstatat(DirFd::Cwd(), Path("d/a"), AT_SYMLINK_NOFOLLOW));
  EXPECT_EQ(whiteout_stat.st_mode & S_IFMT, static_cast<mode_t>(S_IFCHR));
  EXPECT_EQ(whiteout_stat.st_rdev, 0U);

  EXPECT_EQ(Cached(d, "b"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/b"))));
  ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", d));
  EXPECT_EQ(b, a);
  ASSERT_OK_AND_ASSIGN(InodeId whiteout, Id("a", d));
  EXPECT_NE(whiteout, a);
}

// A rename out of or into a stub, or across one, is EXDEV
// (DirCacheFS::Rename's RefuseStub calls; the model has no rename that meets
// a stub): the parent or the new parent is a stub, or the source or the
// destination is one. Each leaves the directory's cacheable names equal to
// the backing's (the stub-side names are not cacheable), and the check reads
// nothing from the backing through the cache. Not traced: the recorder cuts
// a trace whose resolve meets a stub (the `boundary` cut), and this test
// allows no cut.
TEST_F(DirCacheFSTest, ARenameAcrossAStubIsRefused) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  WriteFile(Path("d/a"));
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeSubvolume("d/mp");  // After d's row, before its listing.
  auto [lookup, entry] = Lookup(d, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(Id("a", d), IsOk());  // Populates d.
  ASSERT_THAT(Id("f", d), IsOk());

  EXPECT_EQ(Rename(stub, "inside", d, "f").error, -EXDEV);
  EXPECT_EQ(Rename(d, "a", stub, "a").error, -EXDEV);
  EXPECT_EQ(Rename(d, "mp", d, "mp2").error, -EXDEV);
  EXPECT_EQ(Rename(d, "f", d, "mp").error, -EXDEV);
  counter_.Reset();
  EXPECT_THAT(Id("a", d), IsOk());
  EXPECT_THAT(Id("f", d), IsOk());
  EXPECT_EQ(Cached(d, "a"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/a"))));
  EXPECT_EQ(Cached(d, "f"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/f"))));
  EXPECT_EQ(Cached(d, "mp").first, LookupResult::Kind::kRefused);
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// A rename of a source that is not there is ENOENT (the model's
// RenameErrorAtomic, the missing-source check of
// DirCacheFS::Rename), before phase 1: the source's
// negative dentry is recorded, the destination's is untouched, and the
// check reads nothing from the backing through the cache.
TEST_F(DirCacheFSTest, ARenameOfAMissingSourceIsNoent) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/b"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(Id("b", d), IsOk());  // Populates d.

  StartTrace();
  EXPECT_EQ(Rename(d, "missing", d, "b").error, -ENOENT);
  counter_.Reset();
  EXPECT_THAT(LookupOrPopulate(ctx_, d, "missing"), IsOk());
  EXPECT_THAT(Id("b", d), IsOk());
  EXPECT_EQ(Cached(d, "missing").first, LookupResult::Kind::kNegative);
  EXPECT_EQ(Cached(d, "b"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/b"))));
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// A RENAME_EXCHANGE with no destination is ENOENT (the model's
// RenameErrorAtomic, the exchange check of
// DirCacheFS::Rename), before phase 1: the source's
// dentry is untouched, the destination's negative dentry is recorded, and
// the check reads nothing from the backing through the cache.
TEST_F(DirCacheFSTest, AnExchangeWithAMissingDestinationIsNoent) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(Id("a", d), IsOk());  // Populates d.

  StartTrace();
  EXPECT_EQ(Rename2(d, "a", d, "missing", RENAME_EXCHANGE).error, -ENOENT);
  counter_.Reset();
  EXPECT_THAT(Id("a", d), IsOk());
  EXPECT_THAT(LookupOrPopulate(ctx_, d, "missing"), IsOk());
  EXPECT_EQ(Cached(d, "a"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/a"))));
  EXPECT_EQ(Cached(d, "missing").first, LookupResult::Kind::kNegative);
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// A rename the backing refuses (EACCES, a caller who may not write the
// directory) is returned unchanged (the model's RenameErrorAtomic with
// RenameCanRefuse on), after a best-effort re-resolve
// (DirCacheFS::ReresolveAfterFailure) that restores both names: the cache's
// entries for both equal the backing's, and the check reads nothing from the
// backing through the cache.
TEST_F(DirCacheFSTest, ARefusedRenameReresolvesBothNames) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/b"));
  WriteFile(Path("d/c"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(Id("b", d), IsOk());  // Populates d.
  ASSERT_THAT(Id("c", d), IsOk());

  StartTrace();
  EXPECT_EQ(Rename2(d, "c", d, "b", 0, 1000, 1000).error, -EACCES);
  counter_.Reset();
  EXPECT_THAT(Id("c", d), IsOk());
  EXPECT_THAT(Id("b", d), IsOk());
  EXPECT_EQ(Cached(d, "c"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/c"))));
  EXPECT_EQ(Cached(d, "b"),
            std::make_pair(LookupResult::Kind::kFound, InoOf(Path("d/b"))));
  EXPECT_EQ(counter_.counts().backing_calls, 0);
}

// A getattr and a readdirplus of directories whose attributes are unknown
// (left so by the setup): each refreshes them (its statx, then a fill).
TEST_F(DirCacheFSTest, UnknownAttributesAreRefreshed) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d1"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d2"), 0755), IsOk());
  WriteFile(Path("d2/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d1, Id("d1"));
  ASSERT_OK_AND_ASSIGN(InodeId d2, Id("d2"));
  ASSERT_THAT(Id("a", d2), IsOk());  // Populates d2.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d1), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d2), IsOk());

  StartTrace();
  struct fuse_getattr_in getattr = {};
  std::string body;
  AppendBytes(body, getattr);
  EXPECT_EQ(Send(FUSE_GETATTR, static_cast<uint64_t>(d1), body).error, 0);
  EXPECT_THAT(List(d2, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "a")));
  for (InodeId id : {d1, d2}) {
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
    EXPECT_TRUE(attr.valid);
  }
}

// --- Scenarios for trace validation's fault builds ------------------------
//
// Requests with no expectations of their own: a fault build
// (dcfs/BUILD.bazel's DIR_CACHE_FS_FAULTS) breaks what they do, and only
// trace validation is to notice. The normal build validates their traces
// with the others.

// An unlink of a cached name in the root.
TEST_F(DirCacheFSTest, TraceScenarioUnlink) {
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  Start();
  ASSERT_THAT(Id("a"), IsOk());  // Populates the root.

  StartTrace();
  Unlink(kRootInode, "a");
}

// A rename of a cached name over another in the root.
TEST_F(DirCacheFSTest, TraceScenarioRename) {
  WriteFile(Path("a"));
  WriteFile(Path("b"));
  Start();
  ASSERT_THAT(Id("a"), IsOk());  // Populates the root.

  StartTrace();
  Rename(kRootInode, "a", kRootInode, "b");
}

// A mkdir in the root during a sync point's syncfs (as
// MkdirDuringASyncPointKeepsItsDirtyRows, without its expectations).
TEST_F(DirCacheFSTest, TraceScenarioMkdirDuringSync) {
  Start();
  StartTrace();
  Mkdir(kRootInode, "first");
  SyncfsHook() = [&] { Mkdir(kRootInode, "new"); };
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
}

// A mkdir in d during a readdir's population of d (at its first probe,
// after its fill snapshot): the recorder holds d's lines meanwhile.
TEST_F(DirCacheFSTest, TraceScenarioMkdirDuringListing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_EQ(d, 2);  // The fault test names its trace by d's inode.
  ASSERT_THAT(Id("a", d), IsOk());  // Populates d.
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());

  StartTrace();
  NameToHandleHook() = [&] { Mkdir(d, "m"); };
  List(d, false).IgnoreError();
}

// A mkdir in a directory whose listing is complete. Phase 1 marks the new
// name unknown, and the trace shows it. Trace validation's fault-injection
// test (//dcfs:trace_fault_skip_mark_unknown_test) runs this test alone in a
// build whose phase 1 skips that write (testonly/skip_mark_unknown.cc), and
// requires validation to reject its trace at that phase 1.
TEST_F(DirCacheFSTest, CreateMarksItsNameUnknown) {
  WriteFile(Path("a"));
  Start();
  ASSERT_THAT(Id("a"), IsOk());  // Populates the root.
  ASSERT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));

  StartTrace();
  EXPECT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  EXPECT_EQ(Cached(kRootInode, "new").first, LookupResult::Kind::kFound);
}

// --- copy_file_range, ioctls, O_TMPFILE (step 23.4) -----------------------

// A writable open that shares a backing fd opened before the file became
// immutable is refused, as a fresh open by the backing filesystem is. The
// flag is set through dcfs (FUSE_IOCTL, as chattr does): flags change only
// that way under exclusive access, and only after such a change does a
// writable open sharing a read-write fd ask the backing filesystem again.
TEST_F(DirCacheFSTest, WritableOpenOfAnImmutableFileIsRefused) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();  // and the file's (formal/reval.tla)
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  OutOfBand(f);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  EXPECT_EQ(ro.error, 0);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
  auto [rw, rw_fh] = Open(f, O_WRONLY);
  EXPECT_EQ(rw.error, 0);
  for (uint64_t h : {fh, ro_fh, rw_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// The same with the flag set through dcfs (FUSE_IOCTL, as chattr on the
// mount does).
TEST_F(DirCacheFSTest, WritableOpenAfterChattrThroughDcfsIsRefused) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();  // and the file's (formal/reval.tla)
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  ASSERT_EQ(get.error, 0);
  int flags = 0;
  std::memcpy(&flags, get.payload.data() + sizeof(struct fuse_ioctl_out),
              sizeof(flags));
  const int immutable = flags | FS_IMMUTABLE_FL;
  auto as_bytes = [](const int &v) {
    return std::string(reinterpret_cast<const char *>(&v), sizeof(v));
  };
  ASSERT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(immutable), 0).error, 0);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  EXPECT_EQ(ro.error, 0);
  ASSERT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags), 0).error, 0);
  auto [rw, rw_fh] = Open(f, O_WRONLY);
  EXPECT_EQ(rw.error, 0);
  for (uint64_t h : {fh, ro_fh, rw_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// Append-only behind dcfs's back, with a read-write shared fd: a writable
// open without O_APPEND is refused, one with it allowed, as the backing
// filesystem decides (review L-b).
TEST_F(DirCacheFSTest, WritableOpenOfAnAppendOnlyFileNeedsOAppend) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();  // and the file's (formal/reval.tla)
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int append_only = flags | FS_APPEND_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &append_only), IsOk());
  OutOfBand(f);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [app, app_fh] = Open(f, O_WRONLY | O_APPEND);
  EXPECT_EQ(app.error, 0);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
  for (uint64_t h : {fh, app_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// For trace validation against the revalidation model (formal/reval.tla):
// a chmod through dcfs of a file open for writing, chattr +a through dcfs,
// a chmod the backing filesystem refuses (the file is append-only), the
// writable opens the flag decides, chattr -a and a chmod again.
TEST_F(DirCacheFSTest, ChmodAndChattrOfAnOpenFileMatchTheRevalModel) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  EXPECT_EQ(Chmod(f, 0600).error, 0);
  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  ASSERT_EQ(get.error, 0);
  int flags = 0;
  std::memcpy(&flags, get.payload.data() + sizeof(struct fuse_ioctl_out),
              sizeof(flags));
  auto as_bytes = [](const int &v) {
    return std::string(reinterpret_cast<const char *>(&v), sizeof(v));
  };
  const int append_only = flags | FS_APPEND_FL;
  ASSERT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(append_only), 0).error, 0);
  EXPECT_EQ(Chmod(f, 0644).error, -EPERM);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [app, app_fh] = Open(f, O_WRONLY | O_APPEND);
  EXPECT_EQ(app.error, 0);
  ASSERT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags), 0).error, 0);
  EXPECT_EQ(Chmod(f, 0644).error, 0);
  for (uint64_t h : {fh, app_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// For trace validation against the revalidation model (formal/reval.tla):
// a flag change the backing filesystem refuses (FS_IOC_FSSETXATTR of a
// project id, which an ext4 without the project feature answers with
// EOPNOTSUPP, changing nothing), and the append-only flag set and cleared
// through FS_IOC_FSSETXATTR, with the writable opens it decides in between.
TEST_F(DirCacheFSTest, RefusedAndFsxattrFlagChangesMatchTheRevalModel) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  Reply getx = Ioctl(f, FS_IOC_FSGETXATTR, "", sizeof(struct fsxattr));
  ASSERT_EQ(getx.error, 0);
  struct fsxattr fsx{};
  std::memcpy(&fsx, getx.payload.data() + sizeof(struct fuse_ioctl_out),
              sizeof(fsx));
  auto as_bytes = [](const struct fsxattr &v) {
    return std::string(reinterpret_cast<const char *>(&v), sizeof(v));
  };
  struct fsxattr project = fsx;
  project.fsx_projid = 7;
  EXPECT_EQ(Ioctl(f, FS_IOC_FSSETXATTR, as_bytes(project), 0).error,
            -EOPNOTSUPP);
  struct fsxattr append_only = fsx;
  append_only.fsx_xflags |= FS_XFLAG_APPEND;
  ASSERT_EQ(Ioctl(f, FS_IOC_FSSETXATTR, as_bytes(append_only), 0).error, 0);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [app, app_fh] = Open(f, O_WRONLY | O_APPEND);
  EXPECT_EQ(app.error, 0);
  ASSERT_EQ(Ioctl(f, FS_IOC_FSSETXATTR, as_bytes(fsx), 0).error, 0);
  auto [rw, rw_fh] = Open(f, O_WRONLY);
  EXPECT_EQ(rw.error, 0);
  for (uint64_t h : {fh, app_fh, rw_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// An unnamed file (O_TMPFILE) has a row but no name; linking it into a
// name is, to the directory, a create (the model's "linkcreate", which
// trace validation checks here: the second link is EEXIST).
TEST_F(DirCacheFSTest, TmpfileLinkedIntoANameIsACreate) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/taken"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(Id("taken", d), IsOk());  // Populates d.
  StartTrace();
  Created tmp = Tmpfile(d, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_TRUE(fs_->IsUnnamedTmpfile(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);  // Open for writing, and nlink 0.
  EXPECT_THAT(Dirty(), Contains(tmp.id));
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "taken")));

  EXPECT_EQ(Link(tmp.id, d, "taken").error, -EEXIST);
  EXPECT_TRUE(fs_->IsUnnamedTmpfile(tmp.id));
  EXPECT_EQ(Link(tmp.id, d, "named").error, 0);
  EXPECT_FALSE(fs_->IsUnnamedTmpfile(tmp.id));
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(Cached(d, "named"),
            std::make_pair(LookupResult::Kind::kFound, attr.backing_ino));
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, tmp.id));
  // Kept unknown until the last FORGET, and read from the backing.
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(Getattr(tmp.id).second.nlink, 1u);
  EXPECT_EQ(InoOf(Path("d/named")), attr.backing_ino);
}

// One never linked: its last release retires its row (nlink 0), and the
// kernel's reference keeps it readable until the last FORGET.
TEST_F(DirCacheFSTest, TmpfileNeverLinkedLeavesNoRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_WRONLY | O_EXCL);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_FALSE(fs_->IsUnnamedTmpfile(tmp.id));
  auto [getattr, attr] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.nlink, 0u);
  Forget(tmp.id, 1);
  EXPECT_EQ(Getattr(tmp.id).first.error, -ESTALE);
  EXPECT_THAT(List(kRootInode, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
}

// An unnamed file left by a crash (no release ever came) is forgotten at
// the next start after an unclean shutdown, as the row-lifetime rule would
// have at its last release; so is any non-directory row with no link and
// no name (review L5). Rows with a name, or with links, stay.
TEST_F(DirCacheFSTest, StartupAfterACrashForgetsUnnamedRows) {
  WriteFile(Path("named"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId named, Id("named"));
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_THAT(GetAttr(ctx_, tmp.id), IsOk());
  // The daemon "crashes": no release; the next start finds an unclean
  // shutdown.
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, named), IsOk());
  EXPECT_THAT(GetAttr(ctx_, kRootInode), IsOk());
}

// A create whose backing syscall succeeded but whose new row cannot be
// recorded (here a trigger; in the field a full or failing cache disk:
// enospc_cache_test) cannot name the object in its reply. It replies EEXIST,
// which is true now and makes the kernel drop the negative entry its
// LOOKUP before the create left (fuse_invalidate_entry, Linux 6.6): any
// other error left that entry answering ENOENT for a file that exists, for
// as long as the kernel kept it, which is forever (step 11.4). The name
// stays unknown, and once the cache can record again a lookup finds the
// file.
TEST_F(DirCacheFSTest, CreateThatCannotBeRecordedRepliesEexist) {
  Start();
  // A negative entry (nodeid 0), which the kernel would cache.
  ASSERT_EQ(Lookup(kRootInode, "new").second.nodeid, 0u);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_insert BEFORE INSERT ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  EXPECT_EQ(Create(kRootInode, "new", O_RDWR).reply.error, -EEXIST);
  EXPECT_EQ(Mkdir(kRootInode, "newdir").first.error, -EEXIST);
  EXPECT_EQ(Send(FUSE_MKNOD, kRootInode, MknodBody("fifo")).error, -EEXIST);
  EXPECT_EQ(
      Send(FUSE_SYMLINK, kRootInode, NameBody("link") + NameBody("t")).error,
      -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_insert"), IsOk());
  for (const char *name : {"new", "newdir", "fifo", "link"}) {
    EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path(name), AT_SYMLINK_NOFOLLOW),
                IsOk())
        << name;
    EXPECT_THAT(CachedLookup(ctx_, kRootInode, name),
                IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)))
        << name;
    EXPECT_NE(Lookup(kRootInode, name).second.nodeid, 0u) << name;
  }
}

// The trace of a create that cannot be recorded (its EEXIST after a
// syscall that succeeded, above) ends with a "failed" cut, a step the model
// does not have, not with a reply line T_Reply would reject (the model's
// create replies success there; step 12.7b). The recorder writes to a file
// of the test's own, not the harness's traces: the trace shards allow no
// cut.
TEST_F(DirCacheFSTest, CreateThatCannotBeRecordedEndsItsTraceFailed) {
  Start();
  const std::string path =
      absl::StrCat(std::getenv("TEST_TMPDIR"), "/create_not_recorded.trace");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, 0600));
  recorder_ = std::make_unique<TraceRecorder>(
      fd, "selfcheck", /*files=*/false, /*lifetimes=*/false,
      /*identities=*/false, /*directories=*/true);
  // The recorder refers to `fd`, which dies with this body: a failed
  // assertion below must not leave the fixture's recorder behind it.
  absl::Cleanup drop_recorder = [this] {
    if (recorder_ == nullptr) return;
    observers_->Remove(recorder_.get());
    recorder_.reset();
  };
  observers_->Add(recorder_.get());
  recorder_->BeginAll(ctx_);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_insert BEFORE INSERT ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  EXPECT_EQ(Mkdir(kRootInode, "newdir").first.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_insert"), IsOk());
  observers_->Remove(recorder_.get());
  recorder_.reset();
  std::vector<std::string> root;
  for (std::string_view line :
       absl::StrSplit(ReadWholeFile(path), '\n', absl::SkipEmpty())) {
    if (absl::StartsWith(
            line, absl::StrCat("DCFS-TRACE selfcheck ", kRootInode, " "))) {
      root.emplace_back(line);
    }
  }
  ASSERT_FALSE(root.empty());
  EXPECT_THAT(root.back(),
              AllOf(HasSubstr("\"ev\":\"cut\""),
                    HasSubstr("failed: a create whose object could not be "
                              "recorded")));
  EXPECT_THAT(root, Not(Contains(HasSubstr("\"ev\":\"reply\""))));
  EXPECT_THAT(root, Not(Contains(HasSubstr("\"ev\":\"unexplained\""))));
}

// A create whose probe saw the object (its statx succeeded) but could not
// finish probing it (here the handle) cannot record it: the object exists,
// so EEXIST, which makes the kernel drop its negative entry.
TEST_F(DirCacheFSTest, CreateWhoseObjectWasSeenRepliesEexist) {
  Start();
  NameToHandleFailure() = EIO;
  EXPECT_EQ(Send(FUSE_MKNOD, kRootInode, MknodBody("fifo")).error, -EEXIST);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("fifo"), AT_SYMLINK_NOFOLLOW),
              IsOk());
  EXPECT_NE(Lookup(kRootInode, "fifo").second.nodeid, 0u);
}

// Unlinks `path` when the request's phase-2 syscall returns: the created
// object is gone again before the probe looks at it.
class UnlinkAfterSyscall : public ProtocolEvents {
 public:
  explicit UnlinkAfterSyscall(std::string path) : path_(std::move(path)) {}
  void MutationSyscall(Context &, const absl::Status &status) override {
    if (status.ok()) {
      unlinked = BackingUnlinkat(DirFd::Cwd(), path_, 0).ok();
    }
  }
  void NewChildProbed(Context &, Ino, std::string_view,
                      const NameProbe &probe) override {
    probes.push_back(probe.kind);
  }
  bool unlinked = false;
  std::vector<NameProbe::Kind> probes;

 private:
  std::string path_;
};

// A create whose probe finds the name gone (ENOENT before any statx saw the
// object) replies the probe's own error: EEXIST would not be true.
TEST_F(DirCacheFSTest, CreateWhoseObjectIsGoneRepliesEnoent) {
  Start();
  UnlinkAfterSyscall remover(Path("fifo"));
  observers_->Add(&remover);
  const int error = Send(FUSE_MKNOD, kRootInode, MknodBody("fifo")).error;
  observers_->Remove(&remover);
  ASSERT_TRUE(remover.unlinked);
  EXPECT_EQ(error, -ENOENT);
  EXPECT_THAT(remover.probes, ElementsAre(NameProbe::Kind::kAbsent))
      << "the model's CreateProbe found nothing";
}

// Takes away the row of the object at `path` once a create's phase 3 has
// recorded it, so that the reply's read of the row (EntryAfterPhase2)
// fails: ESTALE, as a row that is gone reads (RequireAttr).
class DropNewRowAfterPhase3 : public ProtocolEvents {
 public:
  DropNewRowAfterPhase3(sqlite3::Connection &db, std::string path)
      : db_(db), path_(std::move(path)) {}
  // After phase 3 committed (Mutation::End).
  void MutationEnded(Context &, IdsFn) override {
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::Cwd(), path_, AT_SYMLINK_NOFOLLOW);
    if (!st.ok()) {
      dropped = st.status();
      return;
    }
    std::string row =
        absl::StrCat("SELECT id FROM inodes WHERE backing_ino = ", st->st_ino);
    dropped = db_.ExecScript(
        absl::StrCat("DELETE FROM dentries WHERE inode IN (", row,
                     "); DELETE FROM inodes WHERE id IN (", row, ");"));
  }
  absl::Status dropped = absl::UnknownError("no mutation ended");

 private:
  sqlite3::Connection &db_;
  std::string path_;
};

// A mknod, mkdir or symlink whose object the backing made and phase 3
// recorded, but whose reply cannot read the row, replies EEXIST
// (CreatedButNotCompleted), as a create does: any other error leaves the
// kernel's negative entry of the name, which never expires, so the name
// the backing has would be served absent.
TEST_F(DirCacheFSTest, AMknodMkdirOrSymlinkWhoseRowCannotBeReadRepliesEexist) {
  Start();
  struct fuse_mkdir_in mkdir_in = {};
  mkdir_in.mode = S_IRWXU;
  std::string mkdir_body;
  AppendBytes(mkdir_body, mkdir_in);
  mkdir_body += NameBody("dir");
  std::tuple<std::string, std::string, uint32_t> requests[] = {
      {"fifo", MknodBody("fifo"), FUSE_MKNOD},
      {"dir", mkdir_body, FUSE_MKDIR},
      {"link", NameBody("link") + NameBody("t"), FUSE_SYMLINK}};
  for (const auto &[name, body, opcode] : requests) {
    SCOPED_TRACE(name);
    DropNewRowAfterPhase3 dropper(db_, Path(name));
    observers_->Add(&dropper);
    int error = Send(opcode, kRootInode, body).error;
    observers_->Remove(&dropper);
    ASSERT_THAT(dropper.dropped, IsOk());
    EXPECT_EQ(error, -EEXIST);
  }
}

// A writable create whose phase 1 for the writes (BeginWriting) cannot be
// recorded: the file exists and is recorded, so EEXIST.
TEST_F(DirCacheFSTest, CreateWhoseWritesCannotBeginRepliesEexist) {
  Start();
  // BeginWriting is the only writer of an unknown xattr row here.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_unknown BEFORE INSERT ON "
                       "xattrs WHEN NEW.state = 'unknown' "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  EXPECT_EQ(Create(kRootInode, "w", O_RDWR).reply.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_unknown"), IsOk());
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("w")), IsOk());
  EXPECT_NE(Lookup(kRootInode, "w").second.nodeid, 0u);
}

// Changes of a file open for writing whose phase 1 cannot forget
// security.capability (the cache refuses the write; the writable open
// left it unknown, so each forgets it): a fallocate, a copy_file_range
// into it, dcfs's own write (the declined path) and a SETATTR of its size
// and access time (BeginAtimeSet) each fail before the backing syscall
// with the cache's error (a constraint's ABORT is FAILED_PRECONDITION,
// EBUSY), which leaves the backing file as it was.
TEST_F(DirCacheFSTest, AChangeWhosePhase1CannotForgetTheCapabilityFails) {
  WriteFile(Path("f"), "data");
  WriteFile(Path("g"), "more");
  Start();
  // chosen: two pages to allocate; an access time of 1,000,000 s.
  constexpr off_t kAllocated = 8192;
  constexpr uint64_t kAtimeSeconds = 1000000;
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  auto [in, in_fh] = Open(g, O_RDONLY);
  ASSERT_EQ(in.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_unknown BEFORE INSERT ON "
                       "xattrs WHEN NEW.state = 'unknown' "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  EXPECT_EQ(Fallocate(f, fh, 0, 0, kAllocated).error, -EBUSY);
  EXPECT_EQ(CopyFileRange(g, in_fh, f, fh, 4), -EBUSY);
  EXPECT_EQ(Write(f, fh, "x", 8).error, -EBUSY);
  struct fuse_setattr_in set = {};
  set.valid = FATTR_SIZE | FATTR_ATIME;
  set.size = 1;
  set.atime = kAtimeSeconds;
  std::string body;
  AppendBytes(body, set);
  EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(f), body).error, -EBUSY);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_unknown"), IsOk());
  EXPECT_EQ(ReadWholeFile(Path("f")), "data");
  EXPECT_EQ(Release(g, in_fh).error, 0);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A create whose reply cannot refresh the new file's attributes (its last
// statx fails) is replied as done, from the row's last attributes
// (EntryAfterPhase2), not failed.
TEST_F(DirCacheFSTest, CreateWhoseRefreshFailsIsRepliedFromTheRow) {
  Start();
  int calls = 0;
  auto count = std::make_shared<absl::AnyInvocable<void()>>();
  *count = [&, count] {
    ++calls;
    StatxHook() = [count] { (*count)(); };
  };
  StatxHook() = [count] { (*count)(); };
  ASSERT_EQ(Create(kRootInode, "w1", O_RDWR).reply.error, 0);
  StatxHook() = {};
  ASSERT_GT(calls, 0);
  int seen = 0;
  auto fail_last = std::make_shared<absl::AnyInvocable<void()>>();
  *fail_last = [&, fail_last] {
    if (++seen == calls) {
      StatxFailure() = EIO;
    } else {
      StatxHook() = [fail_last] { (*fail_last)(); };
    }
  };
  StatxHook() = [fail_last] { (*fail_last)(); };
  EXPECT_EQ(Create(kRootInode, "w2", O_RDWR).reply.error, 0);
  EXPECT_EQ(seen, calls);
  StatxHook() = {};
}

// --- ESTALE from open_by_handle_at (step 11.3b) ------------------------------
//
// xfs and btrfs answer ESTALE also for an inode the device cannot read. dcfs
// asks the parent by name: the same inode still there (or a failed check)
// is EIO with the row kept and unknown; only a positive absence forgets it.

// A getattr of `id` whose cached attributes are unknown: the request that
// reopens it by handle (FreshAttr) and, failing, refreshes nothing.
void ExpectKeptUnknown(Context &ctx, InodeId id, InodeId dir,
                       std::string_view name) {
  absl::StatusOr<CachedAttr> kept = GetAttr(ctx, id);
  EXPECT_THAT(kept, IsOkAndHolds(testing::Field(&CachedAttr::valid, false)));
  EXPECT_THAT(CachedLookup(ctx, dir, name),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
}

TEST_F(DirCacheFSTest, EstaleWithTheNameStillThereRepliesEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  ExpectKeptUnknown(ctx_, f, kRootInode, "f");
  EXPECT_EQ(Getattr(f).first.error, 0);  // The device reads again.
}

TEST_F(DirCacheFSTest, EstaleWithTheNameCheckFailingRepliesEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  OpenByHandleFailures() = {ESTALE};
  NameToHandleFailure() = EIO;  // The name check's handle read.
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  ExpectKeptUnknown(ctx_, f, kRootInode, "f");
}

TEST_F(DirCacheFSTest, EstaleWithTheNameGoneForgetsTheRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Chmod(f, 0600).error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(DirCacheFSTest, EstaleWithTheNameReplacedForgetsTheRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(
      BackingRenameat2(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  WriteFile(Path("f"));  // Another object under the name.
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Chmod(f, 0600).error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
}

// The parent branches, with d/f: the child's handle fails, then the
// parent's (the check opens it by handle too).
class EstaleParentTest : public DirCacheFSTest {
 protected:
  void SetUpTree() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/f"));
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_OK_AND_ASSIGN(f_, Id("f", d_));
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f_), IsOk());
  }
  InodeId d_ = 0;
  InodeId f_ = 0;
};

// The parent's handle fails too and its own name is gone: the child is gone
// with it.
TEST_F(EstaleParentTest, ParentGoneForgetsTheChild) {
  SetUpTree();
  ASSERT_THAT(
      BackingRenameat2(DirFd::Cwd(), Path("d"), DirFd::Cwd(), Path("e"), 0),
      IsOk());
  OpenByHandleFailures() = {ESTALE, ESTALE};
  EXPECT_EQ(Getattr(f_).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f_).status(),
              StatusIs(absl::StatusCode::kNotFound));
}

// The parent's handle fails but its name still holds it: the parent is
// unreadable, so the child cannot be checked: EIO, both kept.
TEST_F(EstaleParentTest, ParentStillThereRepliesEio) {
  SetUpTree();
  OpenByHandleFailures() = {ESTALE, ESTALE};
  EXPECT_EQ(Getattr(f_).first.error, -EIO);
  ExpectKeptUnknown(ctx_, f_, d_, "f");
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "d"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
}

// The parent's open fails with EIO: the child cannot be checked: EIO.
TEST_F(EstaleParentTest, ParentUnreadableRepliesEio) {
  SetUpTree();
  OpenByHandleFailures() = {ESTALE, EIO};
  EXPECT_EQ(Getattr(f_).first.error, -EIO);
  ExpectKeptUnknown(ctx_, f_, d_, "f");
}

// An object whose only name a failed mutation left unknown (an unknown
// dentry does not say which object it named): the unknown names are asked,
// and the one that still names it keeps it: EIO, not ESTALE.
TEST_F(DirCacheFSTest, EstaleWithTheNameUnknownRepliesEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown', inode = NULL "
                       "WHERE name = CAST('f' AS BLOB)"),
              IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  EXPECT_THAT(GetAttr(ctx_, f),
              IsOkAndHolds(testing::Field(&CachedAttr::valid, false)));
}

// No name at all: the ESTALE is believed, as before.
TEST_F(DirCacheFSTest, EstaleWithNoNameForgetsTheRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = CAST('f' AS BLOB)"),
              IsOk());
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
}

// More unknown names than are asked, none of them checked to be another
// object's: not proof of absence: EIO.
TEST_F(DirCacheFSTest, EstaleWithTooManyUnknownNamesRepliesEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = CAST('f' AS BLOB)"),
              IsOk());
  for (int i = 0; i < 17; ++i) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "INSERT INTO dentries (parent, name, state) VALUES (1, "
                    "CAST('u",
                    i, "' AS BLOB), 'unknown')")),
                IsOk());
  }
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(f).first.error, -EIO);
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
}

// The sweep of unnamed rows is best effort: if it fails, startup goes on
// (the rows cost only a re-probe), logged, not a failed mount.
TEST_F(DirCacheFSTest, StartupGoesOnIfTheUnnamedRowSweepFails) {
  WriteFile(Path("named"));
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, tmp.id), IsOk());  // Left for next time.
}

// A tmpfile whose create fails after its row was recorded (here its first
// attribute read) takes the row back with it (review L5).
TEST_F(DirCacheFSTest, TmpfileUndoForgetsItsRow) {
  Start();
  // RecordTmpfile's probe calls name_to_handle_at after its own statx; the
  // next statx is the reply's attribute refresh, which fails.
  NameToHandleHook() = [] { StatxFailure() = EIO; };
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  EXPECT_EQ(tmp.reply.error, -EIO);
  ASSERT_OK_AND_ASSIGN(int64_t rows, [&]() -> absl::StatusOr<int64_t> {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db_.Prepared("SELECT COUNT(*) FROM inodes"));
    ASSIGN_OR_RETURN(bool row, stmt->Step());
    if (!row) return absl::InternalError("no row");
    int64_t n = stmt->Column<int64_t>(0);
    RETURN_IF_ERROR(stmt->Reset());
    return n;
  }());
  EXPECT_EQ(rows, 1);  // The root only.
}

// The same undo gives back the passthrough id the tmpfile was granted: no
// open is left to use it.
TEST_F(DirCacheFSTest, TmpfileUndoGivesBackItsPassthroughId) {
  Start();
  Passthrough().enabled = true;
  NameToHandleHook() = [] { StatxFailure() = EIO; };
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  EXPECT_EQ(tmp.reply.error, -EIO);
  EXPECT_EQ(Passthrough().asked, 1);
  EXPECT_THAT(Passthrough().closed, ElementsAre(Passthrough().next_id - 1));
}

// A tmpfile in a directory whose backing open fails, and in a stub.
TEST_F(DirCacheFSTest, TmpfileFailuresAreReplied) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(Tmpfile(static_cast<InodeId>(entry.nodeid), O_RDWR).reply.error,
            -ENOTSUP);
  EXPECT_EQ(Tmpfile(12345, O_RDWR).reply.error, -ESTALE);
}

TEST_F(DirCacheFSTest, CopyFileRangeCopiesOnTheBackingFiles) {
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "0123456789");
  WriteFile(Path("dst"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  ASSERT_OK_AND_ASSIGN(InodeId dst, Id("dst"));
  auto [in, in_fh] = Open(src, O_RDONLY);
  auto [out, out_fh] = Open(dst, O_WRONLY);
  ASSERT_EQ(in.error, 0);
  ASSERT_EQ(out.error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, 100), 10);
  EXPECT_EQ(FileSize(Path("dst")).value_or(-1), 10);
  EXPECT_THAT(Dirty(), Contains(dst));  // The copy's phase 1.
  EXPECT_EQ(Release(dst, out_fh).error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, dst));
  // Kept unknown until the last FORGET, and read from the backing.
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(Getattr(dst).second.size, 10u);

  // A failure the backing filesystem reports is replied, and leaves the
  // attributes right: here a destination whose shared backing fd is
  // read-only (the file was immutable when it was opened).
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("dst"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  auto [ro, ro_fh] = Open(dst, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, ro_fh, 100), -EBADF);
  EXPECT_EQ(FileSize(Path("dst")).value_or(-1), 10);
  EXPECT_EQ(Release(dst, ro_fh).error, 0);
  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// An FSYNC's and an FSYNCDIR's fsync_flags bit 0 (FUSE_FSYNC_FDATASYNC)
// picks the backing's fdatasync over its fsync, on the descriptor of the
// file or the directory itself.
TEST_F(DirCacheFSTest, FsyncAndFsyncdirFlagsPickFdatasyncOrFsync) {
  constexpr uint32_t kDatasync = FUSE_FSYNC_FDATASYNC;
  WriteFile(Path("f"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(struct stat file_st,
                       BackingFstatat(DirFd::Cwd(), Path("f")));
  ASSERT_OK_AND_ASSIGN(struct stat dir_st,
                       BackingFstatat(DirFd::Cwd(), Path("d")));
  auto [opened, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  auto count = [](const std::vector<ino_t> &calls, ino_t ino) {
    return absl::c_count(calls, ino);
  };
  Syncs().recording = true;
  EXPECT_EQ(Fsync(f, fh, kDatasync).error, 0);
  EXPECT_EQ(count(Syncs().fdatasync, file_st.st_ino), 1);
  EXPECT_EQ(count(Syncs().fsync, file_st.st_ino), 0);
  EXPECT_EQ(Fsync(f, fh, 0).error, 0);
  EXPECT_EQ(count(Syncs().fdatasync, file_st.st_ino), 1);
  EXPECT_EQ(count(Syncs().fsync, file_st.st_ino), 1);
  EXPECT_EQ(Fsyncdir(d, kDatasync).error, 0);
  EXPECT_EQ(count(Syncs().fdatasync, dir_st.st_ino), 1);
  EXPECT_EQ(count(Syncs().fsync, dir_st.st_ino), 0);
  EXPECT_EQ(Fsyncdir(d, 0).error, 0);
  EXPECT_EQ(count(Syncs().fdatasync, dir_st.st_ino), 1);
  EXPECT_EQ(count(Syncs().fsync, dir_st.st_ino), 1);
  Syncs().recording = false;
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A FALLOCATE's mode and offset reach the backing: KEEP_SIZE past the end
// allocates blocks and leaves the size, and a punched hole in the middle of
// written data reads back as zeros with the rest intact.
TEST_F(DirCacheFSTest, FallocateCarriesItsModeOffsetAndLength) {
  constexpr off_t kBlock = 4096;
  constexpr off_t kBeyond = 4 * kBlock;
  constexpr off_t kAllocated = 2 * kBlock;
  constexpr size_t kPieces = 3;
  WriteFile(Path("grow"));
  AppendToFile(Path("grow"), "0123456789");
  WriteFile(Path("punch"));
  AppendToFile(Path("punch"), std::string(kPieces * kBlock, 'x'));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId grow, Id("grow"));
  ASSERT_OK_AND_ASSIGN(InodeId punch, Id("punch"));
  auto [grow_open, grow_fh] = Open(grow, O_RDWR);
  auto [punch_open, punch_fh] = Open(punch, O_RDWR);
  ASSERT_EQ(grow_open.error, 0);
  ASSERT_EQ(punch_open.error, 0);

  ASSERT_OK_AND_ASSIGN(struct stat before,
                       BackingFstatat(DirFd::Cwd(), Path("grow")));
  EXPECT_EQ(
      Fallocate(grow, grow_fh, FALLOC_FL_KEEP_SIZE, kBeyond, kAllocated).error,
      0);
  ASSERT_OK_AND_ASSIGN(struct stat after,
                       BackingFstatat(DirFd::Cwd(), Path("grow")));
  EXPECT_EQ(after.st_size, before.st_size);
  EXPECT_GT(after.st_blocks, before.st_blocks);

  EXPECT_EQ(
      Fallocate(punch, punch_fh, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                kBlock, kBlock)
          .error,
      0);
  std::string want(kPieces * kBlock, 'x');
  want.replace(kBlock, kBlock, std::string(kBlock, '\0'));
  EXPECT_EQ(ReadWholeFile(Path("punch")), want);
  EXPECT_EQ(Release(grow, grow_fh).error, 0);
  EXPECT_EQ(Release(punch, punch_fh).error, 0);
}

// The offsets, the length and the flags of a COPY_FILE_RANGE reach the
// backing's copy as sent: the bytes from one offset land at another, and a
// flags word the backing refuses (copy_file_range(2) takes none) is its
// EINVAL.
TEST_F(DirCacheFSTest, CopyFileRangeCarriesItsOffsetsLengthAndFlags) {
  constexpr uint64_t kFrom = 2;
  constexpr uint64_t kTo = 5;
  constexpr uint64_t kLength = 3;
  constexpr uint64_t kSomeFlag = 1;
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "0123456789");
  WriteFile(Path("dst"));
  AppendToFile(Path("dst"), "abcdefghij");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  ASSERT_OK_AND_ASSIGN(InodeId dst, Id("dst"));
  auto [in, in_fh] = Open(src, O_RDONLY);
  auto [out, out_fh] = Open(dst, O_WRONLY);
  ASSERT_EQ(in.error, 0);
  ASSERT_EQ(out.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, kLength, 0, 0, kFrom, kTo),
            static_cast<int64_t>(kLength));
  EXPECT_EQ(Release(dst, out_fh).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("dst")), "abcde234ij");
  auto [again, again_fh] = Open(dst, O_WRONLY);
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, again_fh, kLength, 0, 0, kFrom, kTo,
                          kSomeFlag),
            -EINVAL);
  EXPECT_EQ(Release(dst, again_fh).error, 0);
  EXPECT_EQ(Release(src, in_fh).error, 0);
}

TEST_F(DirCacheFSTest, IoctlForwardsItsAllowlist) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  int flags = 0;
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                         BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
    ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  }
  auto output = [](const Reply &reply) {
    return reply.payload.substr(sizeof(struct fuse_ioctl_out));
  };
  // A get: the backing flags (no open needed: by handle).
  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  ASSERT_EQ(get.error, 0);
  int got = 0;
  ASSERT_EQ(output(get).size(), sizeof(got));
  std::memcpy(&got, output(get).data(), sizeof(got));
  EXPECT_EQ(got, flags);
  // A set: the flags, and the attributes (ctime) refreshed after.
  const int nodump = flags | FS_NODUMP_FL;
  std::string in(reinterpret_cast<const char *>(&nodump), sizeof(nodump));
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, in, 0).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), Path("f")));
  EXPECT_THAT(attr.times,
              Optional(Field(&StatxTimeSet::ctime,
                             absl::FromUnixSeconds(st.st_ctim.tv_sec) +
                                 absl::Nanoseconds(st.st_ctim.tv_nsec))));
  // A directory's (FUSE_IOCTL_DIR), and the generation.
  EXPECT_EQ(Ioctl(d, FS_IOC_GETFLAGS, "", sizeof(int), FUSE_IOCTL_DIR).error,
            0);
  Reply version = Ioctl(f, FS_IOC_GETVERSION, "", sizeof(long));
  ASSERT_EQ(version.error, 0);
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, f));
  uint32_t gen = 0;
  std::memcpy(&gen, output(version).data(), sizeof(gen));
  EXPECT_EQ(gen, attr.backing_gen);
  // Not forwarded: ENOTTY; a set the backing filesystem refuses: its errno.
  EXPECT_EQ(Ioctl(f, FS_IOC_GET_ENCRYPTION_POLICY,
                  std::string(sizeof(struct fscrypt_policy_v1), '\0'), 0)
                .error,
            -ENOTTY);
  EXPECT_EQ(Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int), FUSE_IOCTL_COMPAT).error,
            -ENOTTY);
  const int bogus = -1;
  std::string bad(reinterpret_cast<const char *>(&bogus), sizeof(bogus));
  EXPECT_NE(Ioctl(f, FS_IOC_SETFLAGS, bad, 0).error, 0);
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(Ioctl(12345, FS_IOC_GETFLAGS, "", sizeof(int)).error, -ESTALE);
  // A change of the casefold flag is refused before the backing
  // filesystem sees it (review M1), whatever it would say.
  const int casefold = got | FS_CASEFOLD_FL;
  std::string cf(reinterpret_cast<const char *>(&casefold), sizeof(casefold));
  EXPECT_EQ(Ioctl(d, FS_IOC_SETFLAGS, cf, 0, FUSE_IOCTL_DIR).error,
            -EOPNOTSUPP);
}

// The four ioctls the kernel makes itself, for its fileattr calls, each want a
// reply of the struct fuse_ioctl_out and exactly the bytes the request says,
// the whole argument of a get and none of a set: a longer or a shorter one
// fails the caller's call (fs/fuse/ioctl.c:fuse_priv_ioctl, which does not set
// out_argvar, and fs/fuse/dev.c:fuse_copy_out_args (Linux v6.18)).
TEST_F(DirCacheFSTest, TheKernelsOwnIoctlsAreAnsweredWithExactlyTheirBytes) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  constexpr size_t kHeader = sizeof(struct fuse_ioctl_out);
  struct Pair {
    unsigned int get;
    unsigned int set;
    uint32_t size;
  };
  for (const Pair &pair : {Pair{.get = FS_IOC_GETFLAGS,
                                .set = FS_IOC_SETFLAGS,
                                .size = sizeof(int)},
                           Pair{.get = FS_IOC_FSGETXATTR,
                                .set = FS_IOC_FSSETXATTR,
                                .size = sizeof(struct fsxattr)}}) {
    SCOPED_TRACE(pair.size);
    Reply get = Ioctl(f, pair.get, "", pair.size);
    ASSERT_EQ(get.error, 0);
    ASSERT_EQ(get.payload.size(), kHeader + pair.size);
    Reply set = Ioctl(f, pair.set, get.payload.substr(kHeader), 0);
    ASSERT_EQ(set.error, 0);
    EXPECT_EQ(set.payload.size(), kHeader);
  }
}

// chosen: a caller without capabilities (FuseRequest::Caller vouches for
// none of a forged request whose uid is not the harness's).
constexpr uid_t kNoCapsUid = 1000;
// chosen: a range none of the filesystems would write back, so that only a
// copy can show it.
constexpr struct fstrim_range kSentRange = {.start = 1, .len = 2, .minlen = 3};
constexpr struct fstrim_range kWroteRange = {
    .start = 7, .len = 11, .minlen = 13};
// chosen: a length below ext4's 4 KiB block, which FITRIM refuses.
constexpr uint64_t kBelowABlock = 512;
// One byte more than ext4 keeps of a label (EXT4_LABEL_MAX, fs/ext4/ext4.h).
constexpr size_t kExt4LabelTooLong = 17;

// The bytes of `value`, as an ioctl's argument.
template <typename T>
std::string ArgBytes(const T &value) {
  return {reinterpret_cast<const char *>(&value), sizeof(value)};
}

// A label in the char[FSLABEL_MAX] the label ioctls take, NUL-padded.
std::string LabelArg(std::string_view label) {
  std::string arg(label);
  arg.resize(FSLABEL_MAX, '\0');
  return arg;
}

// An ioctl reply's output, after its fuse_ioctl_out.
std::string IoctlOutput(const Reply &reply) {
  if (reply.payload.size() < sizeof(struct fuse_ioctl_out)) return "";
  return reply.payload.substr(sizeof(struct fuse_ioctl_out));
}

// What an ioctl answered the caller: the reply's error if the request
// failed, else its fuse_ioctl_out's result (0, or a backing's -errno that
// came with its buffer: fs/fuse/ioctl.c:fuse_do_ioctl returns it).
int IoctlResult(const Reply &reply) {
  if (reply.error != 0) return reply.error;
  struct fuse_ioctl_out out = {};
  if (reply.payload.size() < sizeof(out)) return -EPROTO;
  std::memcpy(&out, reply.payload.data(), sizeof(out));
  return out.result;
}

// Arms FsIoctl() for `cmd` until the returned cleanup runs.
[[nodiscard]] auto ProbeIoctl(uint32_t cmd, int err = 0) {
  FsIoctl() = {.enabled = true, .cmd = cmd, .err = err};
  return absl::Cleanup([] { FsIoctl() = {}; });
}

// `request`, by a root that dropped `cap`, served by a daemon that holds it.
// A forged request carries the harness's pid, whose /proc status is this (the
// main) thread's (FuseRequest::CallerWithItsCapabilities), so this thread
// takes `cap` out of its effective set around the request, which a thread
// made before that drop serves with the set it was made with (clone(2)
// copies the creator's credentials): what the backing call carries is then
// the caller's, not the daemon's.
// What `request` returns, the Reply or more, run on that thread.
template <typename Request>
std::invoke_result_t<Request &> AsRootWithout(int cap, Request request) {
  std::invoke_result_t<Request &> reply;
  absl::Notification dropped;
  std::thread daemon(
      [&dropped, &request](std::invoke_result_t<Request &> *out) {
        dropped.WaitForNotification();
        *out = request();
      },
      &reply);
  absl::StatusOr<syscalls::CapabilitySets> sets = syscalls::capget();
  CHECK_OK(sets);
  syscalls::CapabilitySets without = *sets;
  without.effective = Without(without.effective, cap);
  CHECK_OK(syscalls::capset(without));
  dropped.Notify();
  daemon.join();
  EXPECT_THAT(syscalls::capset(*sets), IsOk());
  return reply;
}

// AsRootWithout of CAP_SYS_ADMIN.
Reply AsRootWithoutCapSysAdmin(absl::FunctionRef<Reply()> request) {
  return AsRootWithout(CAP_SYS_ADMIN, request);
}

// russ, 2026-12-11: "Behave like the backing". FITRIM, FS_IOC_GETFSLABEL
// and FS_IOC_SETFSLABEL go to a descriptor on the object they are sent on
// (the root directory as fstrim(8) sends them, FUSE_IOCTL_DIR; a file, open
// or not), as the caller: its filesystem uid, and CAP_SYS_ADMIN exactly when
// /proc shows the caller holding it, root included (a root that dropped it
// does not trim with the daemon's). The argument goes down as it came, and
// the backing filesystem's refusal comes back as it is. The backing's
// answer is made up here (FsIoctl()'s err, ENOSPC, which none of them
// gives), so that nothing is trimmed or relabelled.
TEST_F(DirCacheFSTest, TrimAndLabelIoctlsGoToTheObjectAsTheCaller) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [opened, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat root_st,
                       BackingFstatat(DirFd::Cwd(), source_));
  ASSERT_OK_AND_ASSIGN(struct stat f_st,
                       BackingFstatat(DirFd::Cwd(), Path("f")));
  struct fstrim_range range = kSentRange;
  struct Command {
    unsigned int cmd;
    std::string in;
    uint32_t out_size;
  };
  Command commands[] = {
      {.cmd = FITRIM,
       .in = ArgBytes(range),
       .out_size = sizeof(struct fstrim_range)},
      {.cmd = FS_IOC_GETFSLABEL, .in = "", .out_size = FSLABEL_MAX},
      {.cmd = FS_IOC_SETFSLABEL, .in = LabelArg("dcfs"), .out_size = 0},
  };
  struct Target {
    std::string name;
    InodeId id;
    uint32_t flags;
    ino_t ino;
  };
  Target targets[] = {
      {.name = "root",
       .id = kRootInode,
       .flags = FUSE_IOCTL_DIR,
       .ino = root_st.st_ino},
      {.name = "file", .id = f, .flags = 0, .ino = f_st.st_ino},
  };
  for (const Command &c : commands) {
    for (const Target &t : targets) {
      struct Caller {
        std::string name;
        uid_t uid;
        bool holds_cap_sys_admin;
      };
      for (const Caller &caller :
           {Caller{.name = "root", .uid = 0, .holds_cap_sys_admin = true},
            Caller{.name = "root without CAP_SYS_ADMIN",
                   .uid = 0,
                   .holds_cap_sys_admin = false},
            Caller{.name = "user",
                   .uid = kNoCapsUid,
                   .holds_cap_sys_admin = false}}) {
        SCOPED_TRACE(absl::StrCat(c.cmd, " ", t.name, " ", caller.name));
        uid_t uid = caller.uid;
        auto unprobe = ProbeIoctl(c.cmd, ENOSPC);
        FsIoctl().in_size = c.in.size();
        auto request = [&] {
          return Ioctl(t.id, c.cmd, c.in, c.out_size, t.flags, uid, uid);
        };
        Reply reply = uid == 0 && !caller.holds_cap_sys_admin
                          ? AsRootWithoutCapSysAdmin(request)
                          : request();
        EXPECT_EQ(IoctlResult(reply), -ENOSPC);
        EXPECT_EQ(FsIoctl().calls, 1);
        EXPECT_EQ(FsIoctl().in, c.in);
        EXPECT_EQ(FsIoctl().fsuid, uid);
        EXPECT_EQ(FsIoctl().cap_sys_admin, caller.holds_cap_sys_admin);
        EXPECT_EQ(FsIoctl().object.st_ino, t.ino);
        EXPECT_EQ(FsIoctl().object.st_dev, root_st.st_dev);
      }
    }
  }
  // The thread is root again after each.
  EXPECT_EQ(syscalls::fsuid(), 0u);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// What the backing filesystem answers through dcfs is what it answers
// natively (on this test's ext4): the label it holds, NUL-padded to
// FSLABEL_MAX (ext4 copies out 17 bytes; the rest of the reply is zeros,
// not whatever dcfs's buffer held), the label set through dcfs, a label too
// long (EINVAL), a set by a caller without CAP_SYS_ADMIN (EPERM) where a
// get is answered; and FITRIM's range back, its EINVAL for a length below a
// block and its EPERM without CAP_SYS_ADMIN. A 32-bit caller's are
// forwarded too: their arguments have one layout.
TEST_F(DirCacheFSTest, TrimAndLabelIoctlsAnswerAsTheBacking) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor native,
      BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
  auto native_label = [&]() -> std::string {
    std::string buf(FSLABEL_MAX, '\0');
    CHECK_OK(BackingIoctl<FS_IOC_GETFSLABEL>(native, buf.data()));
    return buf.substr(0, buf.find('\0'));
  };
  std::string set = LabelArg("native");
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFSLABEL>(native, set.data()), IsOk());

  Reply get =
      Ioctl(kRootInode, FS_IOC_GETFSLABEL, "", FSLABEL_MAX, FUSE_IOCTL_DIR);
  ASSERT_EQ(get.error, 0);
  EXPECT_EQ(IoctlOutput(get), LabelArg("native"));
  EXPECT_EQ(Ioctl(kRootInode, FS_IOC_SETFSLABEL, LabelArg("viadcfs"), 0,
                  FUSE_IOCTL_DIR)
                .error,
            0);
  EXPECT_EQ(native_label(), "viadcfs");
  // ext4 keeps 16 bytes (EXT4_LABEL_MAX).
  std::string too_long = LabelArg(std::string(kExt4LabelTooLong, 'L'));
  absl::Status natively =
      BackingIoctl<FS_IOC_SETFSLABEL>(native, too_long.data()).status();
  EXPECT_EQ(StatusToErrno(natively), EINVAL);
  EXPECT_EQ(IoctlResult(Ioctl(f, FS_IOC_SETFSLABEL, too_long, 0)), -EINVAL);
  EXPECT_EQ(IoctlResult(Ioctl(f, FS_IOC_SETFSLABEL, LabelArg("bob"), 0, 0,
                              kNoCapsUid, kNoCapsUid)),
            -EPERM);
  // A root that dropped CAP_SYS_ADMIN is refused as natively.
  EXPECT_EQ(IoctlResult(AsRootWithoutCapSysAdmin([&] {
              return Ioctl(f, FS_IOC_SETFSLABEL, LabelArg("root"), 0);
            })),
            -EPERM);
  Reply got =
      Ioctl(f, FS_IOC_GETFSLABEL, "", FSLABEL_MAX, 0, kNoCapsUid, kNoCapsUid);
  EXPECT_EQ(got.error, 0);
  EXPECT_EQ(IoctlOutput(got), LabelArg("viadcfs"));
  Reply compat =
      Ioctl(f, FS_IOC_GETFSLABEL, "", FSLABEL_MAX, FUSE_IOCTL_COMPAT);
  EXPECT_EQ(compat.error, 0);
  EXPECT_EQ(IoctlOutput(compat), LabelArg("viadcfs"));

  struct fstrim_range whole = {
      .start = 0, .len = std::numeric_limits<uint64_t>::max(), .minlen = 0};
  Reply trimmed = Ioctl(kRootInode, FITRIM, ArgBytes(whole),
                        sizeof(struct fstrim_range), FUSE_IOCTL_DIR);
  ASSERT_EQ(trimmed.error, 0);
  ASSERT_EQ(IoctlOutput(trimmed).size(), sizeof(struct fstrim_range));
  struct fstrim_range back = {};
  std::memcpy(&back, IoctlOutput(trimmed).data(), sizeof(back));
  EXPECT_EQ(back.start, 0u);
  ASSERT_OK_AND_ASSIGN(struct statvfs vfs, BackingFstatvfs(native));
  EXPECT_LE(back.len, uint64_t{vfs.f_blocks} * vfs.f_frsize);
  struct fstrim_range short_range = {
      .start = 0, .len = kBelowABlock, .minlen = 0};
  struct fstrim_range native_short = short_range;
  EXPECT_EQ(StatusToErrno(BackingIoctl<FITRIM>(native, &native_short).status()),
            EINVAL);
  EXPECT_EQ(IoctlResult(Ioctl(f, FITRIM, ArgBytes(short_range),
                              sizeof(struct fstrim_range))),
            -EINVAL);
  EXPECT_EQ(
      IoctlResult(Ioctl(f, FITRIM, ArgBytes(whole), sizeof(struct fstrim_range),
                        0, kNoCapsUid, kNoCapsUid)),
      -EPERM);
  EXPECT_EQ(IoctlResult(AsRootWithoutCapSysAdmin([&] {
              return Ioctl(f, FITRIM, ArgBytes(whole),
                           sizeof(struct fstrim_range));
            })),
            -EPERM);
  EXPECT_EQ(Ioctl(f, FITRIM, ArgBytes(whole), sizeof(struct fstrim_range),
                  FUSE_IOCTL_COMPAT)
                .error,
            0);
  // None of them is a mutation: nothing is dirty, f's attributes are valid.
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_THAT(Dirty(), Not(Contains(kRootInode)));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
}

// F1442 (russ, 2026-12-11: "For filesystem shutdown on a dcfs mount, yes I
// want it. Behave like the backing."; 2026-12-19: "Read the caller's
// memory"). FS_IOC_SHUTDOWN reaches dcfs as the pointer alone, so dcfs reads
// the flag at it in the caller's memory and sends the backing filesystem
// that flag, unchanged, on the object the ioctl was sent on, as the caller
// with its own CAP_SYS_ADMIN (FilesystemIoctlFd's rule); from a 32-bit
// caller too, whose argument is the same u32. The reply carries no bytes,
// so the caller's u32 stays as it was, as natively. The backing's answer is
// made up here (FsIoctl()'s answer: nothing written, 0), so that nothing is
// stopped.
TEST_F(DirCacheFSTest, AShutdownGoesToTheBackingWithTheCallersOwnFlag) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(struct stat root_st,
                       BackingFstatat(DirFd::Cwd(), source_));
  ASSERT_OK_AND_ASSIGN(struct stat f_st,
                       BackingFstatat(DirFd::Cwd(), Path("f")));
  struct Target {
    std::string name;
    InodeId id;
    uint32_t flags;
    ino_t ino;
  };
  Target targets[] = {
      {.name = "root",
       .id = kRootInode,
       .flags = FUSE_IOCTL_DIR,
       .ino = root_st.st_ino},
      {.name = "file", .id = f, .flags = 0, .ino = f_st.st_ino},
  };
  for (uint32_t flag :
       {kShutdownDefault, kShutdownLogflush, kShutdownNologflush}) {
    for (const Target &t : targets) {
      for (uint32_t compat : {0u, static_cast<uint32_t>(FUSE_IOCTL_COMPAT)}) {
        SCOPED_TRACE(
            absl::StrCat("flag ", flag, " ", t.name, " compat ", compat));
        auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown));
        FsIoctl().in_size = sizeof(uint32_t);
        FsIoctl().answer = "";
        uint32_t value = flag;
        Reply reply = ShutdownIoctl(t.id, &value, t.flags | compat);
        EXPECT_EQ(IoctlResult(reply), 0);
        EXPECT_EQ(reply.payload.size(), sizeof(struct fuse_ioctl_out));
        EXPECT_EQ(FsIoctl().calls, 1);
        EXPECT_FALSE(FsIoctl().arg_null);
        EXPECT_EQ(FsIoctl().in, ArgBytes(value));
        EXPECT_EQ(FsIoctl().fsuid, 0u);
        EXPECT_TRUE(FsIoctl().cap_sys_admin);
        EXPECT_EQ(FsIoctl().object.st_ino, t.ino);
        EXPECT_EQ(FsIoctl().object.st_dev, root_st.st_dev);
      }
    }
  }
}

// F1442: the shutdown goes as the caller, and the backing's refusal comes
// back as it is, with no bytes: its EPERM, or the ENOTTY of one without the
// ioctl (btrfs before Linux 7.1; kernel_facts_shutdown_test.cc). dcfs reads
// the caller's memory only for a caller holding CAP_SYS_ADMIN, which the
// backing checks first: any other's flag goes down unread, as a null
// pointer (a read may fault in a page of a filesystem that never answers;
// dcfs serves on one thread). /proc vouches for no capability of a caller
// outside dcfs's pid namespace (pid 0). The probe makes up the refusals.
TEST_F(DirCacheFSTest, AShutdownGoesAsTheCallerAndItsRefusalComesBack) {
  Start();
  struct Caller {
    std::string name;
    uid_t uid;
    bool holds_cap_sys_admin;
    bool outside_pid_namespace;
    int refusal;
  };
  for (const Caller &caller :
       {Caller{.name = "root without CAP_SYS_ADMIN",
               .uid = 0,
               .holds_cap_sys_admin = false,
               .outside_pid_namespace = false,
               .refusal = EPERM},
        Caller{.name = "user",
               .uid = kNoCapsUid,
               .holds_cap_sys_admin = false,
               .outside_pid_namespace = false,
               .refusal = EPERM},
        Caller{.name = "root outside dcfs's pid namespace",
               .uid = 0,
               .holds_cap_sys_admin = false,
               .outside_pid_namespace = true,
               .refusal = EPERM},
        Caller{.name = "root on a filesystem without it",
               .uid = 0,
               .holds_cap_sys_admin = true,
               .outside_pid_namespace = false,
               .refusal = ENOTTY}}) {
    SCOPED_TRACE(caller.name);
    auto unprobe =
        ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown), caller.refusal);
    FsIoctl().in_size = sizeof(uint32_t);
    uint32_t value = kShutdownNologflush;
    auto request = [&] {
      return ShutdownIoctl(kRootInode, &value, FUSE_IOCTL_DIR, caller.uid);
    };
    if (caller.outside_pid_namespace) request_pid_ = 0;
    Reply reply = caller.uid == 0 && !caller.holds_cap_sys_admin &&
                          !caller.outside_pid_namespace
                      ? AsRootWithoutCapSysAdmin(request)
                      : request();
    request_pid_.reset();
    EXPECT_EQ(IoctlResult(reply), -caller.refusal);
    EXPECT_EQ(reply.payload.size(), sizeof(struct fuse_ioctl_out));
    EXPECT_EQ(FsIoctl().calls, 1);
    EXPECT_EQ(FsIoctl().fsuid, caller.uid);
    EXPECT_EQ(FsIoctl().cap_sys_admin, caller.holds_cap_sys_admin);
    EXPECT_EQ(FsIoctl().arg_null, !caller.holds_cap_sys_admin);
  }
}

// F1442: a flag the caller could not read itself goes down as a null
// pointer (process_vm_readv's EFAULT or a short count:
// kernel_facts_test.cc:ProcessVmReadvFactsTest), so the backing answers as
// natively for a bad pointer and stops nothing (it checks the capability,
// then faults: kernel_facts_shutdown_test.cc). The pointers: a PROT_NONE
// page of zeros (a forced read, /proc/<pid>/mem's, would stop the
// filesystem), half-readable bytes, 2^62 (above x86-64's TASK_SIZE_MAX:
// arch/x86/include/asm/page_64_types.h, Linux v7.3-rc7), and the last
// address (a negative off_t). The probe stands in for the backing (EFAULT).
TEST_F(DirCacheFSTest, AShutdownWhoseFlagIsNotThereGoesDownAsANullPointer) {
  Start();
  // x86-64's PAGE_SIZE (arch/x86/include/asm/page_types.h, Linux v7.3-rc7).
  constexpr size_t kPageBytes = 4096;
  // Two pages: the first readable, the second not (mapped over PROT_NONE).
  ASSERT_OK_AND_ASSIGN(
      void *pages,
      syscalls::mmap(nullptr, 2 * kPageBytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, FileDescriptor(), 0));
  auto *first = static_cast<std::byte *>(pages);
  ASSERT_THAT(syscalls::mmap(first + kPageBytes, kPageBytes, PROT_NONE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                             FileDescriptor(), 0)
                  .status(),
              IsOk());
  struct Pointer {
    std::string name;
    uint64_t address;
  };
  for (const Pointer &p :
       {Pointer{.name = "PROT_NONE",
                .address = reinterpret_cast<uint64_t>(first + kPageBytes)},
        Pointer{.name = "half readable",
                .address = reinterpret_cast<uint64_t>(first + kPageBytes - 2)},
        Pointer{.name = "above user space", .address = uint64_t{1} << 62},
        Pointer{.name = "the last address", .address = ~uint64_t{0}}}) {
    SCOPED_TRACE(p.name);
    auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown), EFAULT);
    Reply reply = ShutdownIoctlAt(kRootInode, p.address, FUSE_IOCTL_DIR);
    EXPECT_EQ(IoctlResult(reply), -EFAULT);
    EXPECT_EQ(reply.payload.size(), sizeof(struct fuse_ioctl_out));
    EXPECT_EQ(FsIoctl().calls, 1);
    EXPECT_TRUE(FsIoctl().arg_null);
  }
  EXPECT_THAT(syscalls::munmap(pages, 2 * kPageBytes), IsOk());
}

// F1442 (russ, 2026-12-19: an unreadable flag replies the error): a
// privileged caller whose memory dcfs may not read at all (a security module
// refuses its ptrace access, as Yama's ptrace_scope 3 does: EPERM, which the
// process_vm_readv wrap stands in for) gets that read's error, and nothing
// reaches the backing filesystem (the probe stands in for it all the same).
TEST_F(DirCacheFSTest, AShutdownWhoseCallerCannotBeReadRepliesTheReadsError) {
  Start();
  auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown));
  FsIoctl().answer = "";
  ProcessVmReadvErrno() = EPERM;
  uint32_t value = kShutdownNologflush;
  Reply reply = ShutdownIoctl(kRootInode, &value, FUSE_IOCTL_DIR);
  ProcessVmReadvErrno() = 0;
  EXPECT_EQ(IoctlResult(reply), -EPERM);
  EXPECT_EQ(FsIoctl().calls, 0);
}

// F1442: a stop of the backing filesystem through dcfs (its FS_IOC_SHUTDOWN,
// which the probe answers: nothing is stopped), after a mkdir whose row is
// dirty; then the clean shutdown (the source reads as read-only, as a
// stopped one makes SyncfsMadeDurable fail, and the stop does not look), and
// the next start. Trace validation follows it through formal/Trace.tla's
// T_BackingStop, T_StopFlag and T_Restart.
TEST_F(DirCacheFSTest, TraceScenarioBackingStop) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  StartTrace();
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  {
    auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown));
    FsIoctl().answer = "";
    uint32_t flag = kShutdownNologflush;
    ASSERT_EQ(IoctlResult(ShutdownIoctl(kRootInode, &flag, FUSE_IOCTL_DIR)), 0);
  }
  // The stop looks at nothing of the backing: clean (Trace.tla's StopFlag).
  // The start after the administrator's remount is over another instance
  // (a new unique mount id: RemountRestart), so it recovers.
  StatvfsReadOnly() = true;
  EXPECT_THAT(FinishRun(ctx_), IsOk());
  StatvfsReadOnly() = false;
  mount_id_ = kMountId + 1;
  ASSERT_THAT(Restart("boot"), IsOk());
}

// FITRIM's range goes down as the caller sent it and comes back as the
// backing filesystem wrote it, all of it: here a range no filesystem would
// write (FsIoctl() answers, the real ioctl does not run), so that only a
// copy can show it.
TEST_F(DirCacheFSTest, ATrimsRangeComesBackAsTheBackingWroteIt) {
  Start();
  struct fstrim_range sent = kSentRange;
  struct fstrim_range wrote = kWroteRange;
  auto unprobe = ProbeIoctl(FITRIM);
  FsIoctl().in_size = sizeof(sent);
  FsIoctl().answer = ArgBytes(wrote);
  Reply reply = Ioctl(kRootInode, FITRIM, ArgBytes(sent),
                      sizeof(struct fstrim_range), FUSE_IOCTL_DIR);
  ASSERT_EQ(reply.error, 0);
  EXPECT_EQ(FsIoctl().in, ArgBytes(sent));
  EXPECT_EQ(IoctlOutput(reply), ArgBytes(wrote));
}

// A backing's failure comes back with what it wrote into the buffer, as
// natively: btrfs copies FITRIM's range back before it returns
// btrfs_trim_fs's error (fs/btrfs/ioctl.c:btrfs_ioctl_fitrim), and FUSE
// copies the reply's bytes out before it returns the result
// (fs/fuse/ioctl.c:fuse_do_ioctl). A failure that left the range as it came
// (an early refusal: EPERM, EOPNOTSUPP, EINVAL) brings no bytes, as natively
// it copies none; nor does a get's, whose buffer was never the caller's.
// Made up here (FsIoctl() writes, then fails).
TEST_F(DirCacheFSTest, ABackingFailureComesBackWithItsBuffer) {
  Start();
  struct fstrim_range sent = kSentRange;
  struct fstrim_range wrote = kWroteRange;
  {
    auto unprobe = ProbeIoctl(FITRIM, EINVAL);
    Reply reply = Ioctl(kRootInode, FITRIM, ArgBytes(sent),
                        sizeof(struct fstrim_range), FUSE_IOCTL_DIR);
    EXPECT_EQ(IoctlResult(reply), -EINVAL);
    EXPECT_EQ(IoctlOutput(reply), "");
  }
  {
    auto unprobe = ProbeIoctl(FITRIM, EIO);
    FsIoctl().answer = ArgBytes(wrote);
    Reply reply = Ioctl(kRootInode, FITRIM, ArgBytes(sent),
                        sizeof(struct fstrim_range), FUSE_IOCTL_DIR);
    EXPECT_EQ(IoctlResult(reply), -EIO);
    EXPECT_EQ(IoctlOutput(reply), ArgBytes(wrote));
  }
  {
    auto unprobe = ProbeIoctl(FS_IOC_GETFSLABEL, EIO);
    FsIoctl().answer = "dcfs";
    Reply reply =
        Ioctl(kRootInode, FS_IOC_GETFSLABEL, "", FSLABEL_MAX, FUSE_IOCTL_DIR);
    EXPECT_EQ(IoctlResult(reply), -EIO);
    EXPECT_EQ(IoctlOutput(reply), "");
  }
}

// Records each request's end status and its reply's errno, in order.
class RequestOutcomes : public ProtocolEvents {
 public:
  void RequestEnd(Context &, const absl::Status &status) override {
    ends.push_back(StatusToErrno(status));
  }
  void Replied(Context &, int errnum) override { replies.push_back(errnum); }
  std::vector<int> ends;
  std::vector<int> replies;
};

// A forwarded ioctl that the backing failed is a failed request to the
// protocol events and the request's log, though its reply is ReplyIoctl's
// result with a buffer, not ReplyErrno: the end status and the reply's errno
// (fuse_dispatch.cc's Serve; TraceRecorder's `errno`) are the backing's; a
// success is 0 in both.
TEST_F(DirCacheFSTest, AFailedForwardedIoctlIsAFailedRequest) {
  Start();
  RequestOutcomes outcomes;
  observers_->Add(&outcomes);
  {
    auto unprobe = ProbeIoctl(FITRIM, EOPNOTSUPP);
    EXPECT_EQ(IoctlResult(Ioctl(kRootInode, FITRIM, ArgBytes(kSentRange),
                                sizeof(struct fstrim_range), FUSE_IOCTL_DIR)),
              -EOPNOTSUPP);
  }
  {
    auto unprobe = ProbeIoctl(FITRIM);
    FsIoctl().answer = ArgBytes(kWroteRange);
    EXPECT_EQ(IoctlResult(Ioctl(kRootInode, FITRIM, ArgBytes(kSentRange),
                                sizeof(struct fstrim_range), FUSE_IOCTL_DIR)),
              0);
  }
  observers_->Remove(&outcomes);
  EXPECT_THAT(outcomes.ends, ElementsAre(EOPNOTSUPP, 0));
  EXPECT_THAT(outcomes.replies, ElementsAre(EOPNOTSUPP, 0));
}

// Known limit (docs/design.md, "Discard and the label"): a caller outside
// dcfs's pid namespace comes with pid 0, for which /proc has nothing to vouch
// for (FuseRequest::CallerWithItsCapabilities), so a root there makes FITRIM
// and a label set with no capability, and gets the backing's EPERM where
// natively a root holding CAP_SYS_ADMIN in the init user namespace succeeds.
TEST_F(DirCacheFSTest, ARootOutsideDcfsPidNamespaceTrimsWithoutCapSysAdmin) {
  Start();
  request_pid_ = 0;
  auto unprobe = ProbeIoctl(FITRIM, ENOSPC);
  Reply reply = Ioctl(kRootInode, FITRIM, ArgBytes(kSentRange),
                      sizeof(struct fstrim_range), FUSE_IOCTL_DIR);
  request_pid_.reset();
  EXPECT_EQ(IoctlResult(reply), -ENOSPC);
  EXPECT_EQ(FsIoctl().calls, 1);
  EXPECT_EQ(FsIoctl().fsuid, 0u);
  EXPECT_FALSE(FsIoctl().cap_sys_admin);
}

// Whether the calling thread's effective set holds CAP_SYS_RESOURCE.
bool HoldsCapSysResource() {
  absl::StatusOr<syscalls::CapabilitySets> sets = syscalls::capget();
  return sets.ok() && sets->effective.Has(CAP_SYS_RESOURCE);
}

// An FS_IOC_SETFLAGS carries CAP_SYS_RESOURCE exactly when /proc shows the
// caller holding it, root included (FlagsSetFd): ext4's journal-data
// flag asks for it, and only the backing checks it (docs/design.md, "Caller
// credentials", rule 2). The thread that served it holds it again after.
// The backing's answer is made up (ENOSPC), so no flag changes.
TEST_F(DirCacheFSTest, AFlagsSetCarriesTheCallersOwnCapSysResource) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  std::string in = ArgBytes(FS_NODUMP_FL);
  struct Caller {
    std::string name;
    uid_t uid;
    bool holds_cap_sys_resource;
  };
  for (const Caller &caller :
       {Caller{.name = "root", .uid = 0, .holds_cap_sys_resource = true},
        Caller{.name = "root without CAP_SYS_RESOURCE",
               .uid = 0,
               .holds_cap_sys_resource = false},
        Caller{.name = "user",
               .uid = kNoCapsUid,
               .holds_cap_sys_resource = false}}) {
    SCOPED_TRACE(caller.name);
    uid_t uid = caller.uid;
    auto unprobe = ProbeIoctl(FS_IOC_SETFLAGS, ENOSPC);
    FsIoctl().in_size = in.size();
    // The reply, and whether the serving thread holds CAP_SYS_RESOURCE
    // again after it.
    auto request = [&] {
      Reply reply = Ioctl(f, FS_IOC_SETFLAGS, in, 0, 0, uid, uid);
      return std::pair(reply, HoldsCapSysResource());
    };
    auto [reply, held_after] = uid == 0 && !caller.holds_cap_sys_resource
                                   ? AsRootWithout(CAP_SYS_RESOURCE, request)
                                   : request();
    EXPECT_EQ(IoctlResult(reply), -ENOSPC);
    EXPECT_EQ(FsIoctl().calls, 1);
    EXPECT_EQ(FsIoctl().fsuid, uid);
    EXPECT_EQ(FsIoctl().cap_sys_resource, caller.holds_cap_sys_resource);
    EXPECT_TRUE(held_after);
  }
}

// Known limit (docs/design.md, "Caller credentials", rule 2): as for FITRIM
// (ARootOutsideDcfsPidNamespaceTrimsWithoutCapSysAdmin), a root outside
// dcfs's pid namespace comes with pid 0, for which /proc vouches for
// nothing, so its FS_IOC_SETFLAGS goes without CAP_SYS_RESOURCE.
TEST_F(DirCacheFSTest,
       ARootOutsideDcfsPidNamespaceSetsFlagsWithoutCapSysResource) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  request_pid_ = 0;
  auto unprobe = ProbeIoctl(FS_IOC_SETFLAGS, ENOSPC);
  Reply reply = Ioctl(f, FS_IOC_SETFLAGS, ArgBytes(FS_NODUMP_FL), 0);
  request_pid_.reset();
  EXPECT_EQ(IoctlResult(reply), -ENOSPC);
  EXPECT_EQ(FsIoctl().calls, 1);
  EXPECT_EQ(FsIoctl().fsuid, 0u);
  EXPECT_FALSE(FsIoctl().cap_sys_resource);
  EXPECT_TRUE(HoldsCapSysResource());
}

// Collects the log lines at WARNING and above while it lives, and those at
// ERROR and above in `errors` too.
class WarningCapture : public absl::LogSink {
 public:
  WarningCapture() { absl::AddLogSink(this); }
  WarningCapture(const WarningCapture &) = delete;
  WarningCapture &operator=(const WarningCapture &) = delete;
  WarningCapture(WarningCapture &&) = delete;
  WarningCapture &operator=(WarningCapture &&) = delete;
  ~WarningCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kWarning) {
      lines.emplace_back(entry.text_message());
    }
    if (entry.log_severity() >= absl::LogSeverity::kError) {
      errors.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
  std::vector<std::string> errors;
};

// F1442: on a kernel without CONFIG_CROSS_MEMORY_ATTACH process_vm_readv(2)
// is ENOSYS, so dcfs cannot read a privileged caller's flag: it answers
// ENOTTY, as before it forwarded the ioctl ("not supported here"), stops
// nothing, and says why at WARNING once in the run. A caller without
// CAP_SYS_ADMIN is not read at all, and gets the backing's EPERM through a
// null pointer, as on any kernel. dcfs needs the option for this ioctl alone.
TEST_F(DirCacheFSTest, AShutdownWithoutProcessVmReadvIsEnotty) {
  Start();
  ProcessVmReadvErrno() = ENOSYS;
  WarningCapture warnings;
  uint32_t flag = kShutdownNologflush;
  {
    auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown));
    FsIoctl().answer = "";
    EXPECT_EQ(IoctlResult(ShutdownIoctl(kRootInode, &flag, FUSE_IOCTL_DIR)),
              -ENOTTY);
    EXPECT_EQ(IoctlResult(ShutdownIoctl(kRootInode, &flag, FUSE_IOCTL_DIR)),
              -ENOTTY);
    EXPECT_EQ(FsIoctl().calls, 0);
  }
  {
    auto unprobe = ProbeIoctl(static_cast<uint32_t>(kFsIocShutdown), EPERM);
    EXPECT_EQ(IoctlResult(
                  ShutdownIoctl(kRootInode, &flag, FUSE_IOCTL_DIR, kNoCapsUid)),
              -EPERM);
    EXPECT_EQ(FsIoctl().calls, 1);
    EXPECT_TRUE(FsIoctl().arg_null);
  }
  ProcessVmReadvErrno() = 0;
  EXPECT_THAT(warnings.lines,
              ElementsAre(HasSubstr("CONFIG_CROSS_MEMORY_ATTACH")));
}

// Records the inodes whose kernel attributes dcfs drops (dcfs/kernel_cache.h),
// answering each drop with `result`.
class FakeKernelCache final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override {
    dropped.push_back(ino);
    return result;
  }

  std::vector<uint64_t> dropped;
  absl::Status result = absl::OkStatus();
};

// A file attribute set that succeeds drops the kernel's cached attributes of
// its inode before the reply, since the kernel keeps them after a fileattr
// set (fs/fuse/ioctl.c:fuse_fileattr_set (Linux v7.3-rc7)); a get, a refused
// set and one the backing filesystem fails drop nothing. A drop that fails
// leaves the set's success alone: the backing change happened.
TEST_F(DirCacheFSTest, AFileAttributeSetDropsTheKernelsCachedAttributes) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  FakeKernelCache kernel;
  ctx_.kernel_cache = &kernel;
  absl::Cleanup restore = [this] { ctx_.kernel_cache = &NoKernelCache(); };
  auto as_bytes = [](const int &v) {
    return std::string(reinterpret_cast<const char *>(&v), sizeof(v));
  };
  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  ASSERT_EQ(get.error, 0);
  int flags = 0;
  std::memcpy(&flags, get.payload.data() + sizeof(struct fuse_ioctl_out),
              sizeof(flags));
  EXPECT_THAT(kernel.dropped, IsEmpty());

  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags | FS_NODUMP_FL), 0).error,
            0);
  EXPECT_THAT(kernel.dropped, ElementsAre(f));

  Reply getx = Ioctl(f, FS_IOC_FSGETXATTR, "", sizeof(struct fsxattr));
  ASSERT_EQ(getx.error, 0);
  EXPECT_EQ(Ioctl(f, FS_IOC_FSSETXATTR,
                  getx.payload.substr(sizeof(struct fuse_ioctl_out)), 0)
                .error,
            0);
  EXPECT_THAT(kernel.dropped, ElementsAre(f, f));

  EXPECT_EQ(
      Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags | FS_CASEFOLD_FL), 0).error,
      -EOPNOTSUPP);
  EXPECT_NE(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(-1), 0).error, 0);
  EXPECT_THAT(kernel.dropped, ElementsAre(f, f));

  // A failed drop (EINVAL: the connection was aborted, the one cause a set's
  // handler can meet) is one ERROR saying what is known, and the reply is
  // the backing's.
  kernel.dropped.clear();
  kernel.result = ErrnoToStatus(EINVAL, "fuse_lowlevel_notify_inval_inode");
  WarningCapture capture;
  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags), 0).error, 0);
  EXPECT_THAT(kernel.dropped, ElementsAre(f));
  EXPECT_THAT(capture.errors,
              ElementsAre(AllOf(
                  HasSubstr(absl::StrCat("the drop of inode ", f,
                                         "'s cached attributes failed")),
                  HasSubstr("EINVAL"),
                  HasSubstr("the kernel may keep the old attributes unless "
                            "the connection was aborted"))));
}

// --- the kernel's attributes after a change (formal/kcache.tla) ------------
//
// dcfs drops the kernel's cached attributes of every inode a change through
// it touched, after the change (the backing call, its record, its writer
// state) and before the reply: formal/README.md, "The gaps, and the proposed
// fixes" (drop_at_open, drop_after_change, error_paths). ExpectDrops checks
// both ends of that order for each drop. The kernel's own side (what a stat
// through the mount shows after each) is test/qemu/guest/
// kernel_cache_test.cc's.

// A writable open drops the file's: a writable MAP_SHARED mapping's stores
// change its modify fields with no request, and the kernel marks only the
// access time (formal/kcache.tla's map_store). A read-only open and a
// release drop nothing.
TEST_F(DirCacheFSTest, AWritableOpenDropsTheFilesCachedAttributes) {
  WriteFile(Path("f"));
  MakeOld("f");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  WatchDrops();
  auto [read_only, read_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(read_only.error, 0);
  ExpectDrops({});
  auto [writable, write_fh] = Open(f, O_RDWR);
  ASSERT_EQ(writable.error, 0);
  // While it is open: a GETATTR at the drop saw the writer's zero timeout.
  ExpectDrops({f});
  EXPECT_EQ(Release(f, write_fh).error, 0);
  EXPECT_EQ(Release(f, read_fh).error, 0);
  ExpectDrops({});
}

// A create drops its parent's (formal/kcache.tla's getattr_race: the
// kernel marks the parent's modify fields without moving its attr_version,
// so a GETATTR answered before the create would be installed after it). A
// create whose backing syscall failed changed nothing and drops nothing.
TEST_F(DirCacheFSTest, ACreateDropsItsParentsCachedAttributes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  MakeOld("d");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  WatchDrops();
  ASSERT_EQ(Send(FUSE_MKNOD, d, MknodBody("fifo")).error, 0);
  ExpectDrops({d});
  ASSERT_EQ(Mkdir(d, "sub").first.error, 0);
  ExpectDrops({d});
  ASSERT_EQ(Send(FUSE_SYMLINK, d, NameBody("link") + NameBody("t")).error, 0);
  ExpectDrops({d});
  Created created = Create(d, "new", O_RDWR | O_CREAT);
  ASSERT_EQ(created.reply.error, 0);
  ExpectDrops({d});
  EXPECT_EQ(Release(created.id, created.fh).error, 0);
  EXPECT_EQ(Mkdir(d, "sub").first.error, -EEXIST);
  ExpectDrops({});
}

// An unlink or an rmdir drops the parent's and the removed object's; one
// that finds nothing drops nothing.
TEST_F(DirCacheFSTest, ARemovalDropsTheParentsAndTheObjectsCachedAttributes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/e"), 0755), IsOk());
  WriteFile(Path("d/f"));
  for (std::string_view rel : {"d", "d/e", "d/f"}) MakeOld(rel);
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e", d));
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d));
  WatchDrops();
  ASSERT_EQ(Unlink(d, "f").error, 0);
  ExpectDrops({d, f});
  ASSERT_EQ(Send(FUSE_RMDIR, d, NameBody("e")).error, 0);
  ExpectDrops({d, e});
  EXPECT_EQ(Unlink(d, "f").error, -ENOENT);
  ExpectDrops({});
}

// A rename drops both parents' and the moved, replaced or exchanged
// objects'; one that fails drops nothing.
TEST_F(DirCacheFSTest, ARenameDropsEveryInodeItChanged) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  for (std::string_view name : {"a", "b", "x", "y"}) {
    WriteFile(Path(absl::StrCat("d/", name)));
    MakeOld(absl::StrCat("d/", name));
  }
  MakeOld("d");
  MakeOld("e");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  ASSERT_OK_AND_ASSIGN(InodeId a, Id("a", d));
  ASSERT_OK_AND_ASSIGN(InodeId b, Id("b", d));
  ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
  ASSERT_OK_AND_ASSIGN(InodeId y, Id("y", d));
  WatchDrops();
  ASSERT_EQ(Rename(d, "a", d, "c").error, 0);
  ExpectDrops({d, a});
  ASSERT_EQ(Rename(d, "c", d, "b").error, 0);
  ExpectDrops({d, a, b});
  ASSERT_EQ(Rename(d, "b", e, "a").error, 0);
  ExpectDrops({d, e, a});
  ASSERT_EQ(Rename2(d, "x", d, "y", RENAME_EXCHANGE).error, 0);
  ExpectDrops({d, x, y});
  EXPECT_EQ(Rename(d, "gone", d, "z").error, -ENOENT);
  ExpectDrops({});
}

// A link drops the new parent's, a link of a closed O_TMPFILE file
// (LinkRemoved) too. (The linked object's attributes come in the reply,
// whose install moves its attr_version.)
TEST_F(DirCacheFSTest, ALinkDropsTheNewParentsCachedAttributes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  WriteFile(Path("f"));
  MakeOld("e");
  MakeOld("");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e"));
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  WatchDrops();
  ASSERT_EQ(Link(f, e, "g").error, 0);
  ExpectDrops({e});
  EXPECT_EQ(Link(f, e, "g").error, -EEXIST);
  ExpectDrops({});
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  ExpectDrops({});
  ASSERT_EQ(Link(tmp.id, kRootInode, "t").error, 0);
  ExpectDrops({kRootInode});
}

// A set or a removal of an extended attribute drops its object's (the
// kernel marks its ctime without moving its attr_version), a removed
// object's too; one that fails drops nothing.
TEST_F(DirCacheFSTest, AnXattrChangeDropsItsObjectsCachedAttributes) {
  WriteFile(Path("f"));
  MakeOld("f");
  MakeOld("");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  WatchDrops();
  ASSERT_EQ(Setxattr(f, "user.k", "v").error, 0);
  ExpectDrops({f});
  ASSERT_EQ(Removexattr(f, "user.k").error, 0);
  ExpectDrops({f});
  EXPECT_EQ(Removexattr(f, "user.k").error, -ENODATA);
  ExpectDrops({});
  // Removed while the kernel holds it: answered through its descriptor.
  // The kernel's lookup: what it holds is a removed object after the
  // unlink (HoldForRemoval).
  ASSERT_NE(Lookup(kRootInode, "f").second.nodeid, 0u);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ExpectDrops({kRootInode, f});
  ASSERT_EQ(Setxattr(f, "user.k", "v").error, 0);
  ExpectDrops({f});
  ASSERT_EQ(Removexattr(f, "user.k").error, 0);
  ExpectDrops({f});
}

// A SETATTR whose size change succeeded and whose next step failed drops
// the file's (formal/kcache.tla's setattr_error: the kernel keeps what it
// had on an error reply), a removed file's too (SetattrRemoved); one that
// changed nothing drops nothing. The failure is a real one: a caller
// without CAP_CHOWN giving the file away.
TEST_F(DirCacheFSTest, ASetattrThatFailsAfterAChangeDropsTheFile) {
  WriteFile(Path("f"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), 0666, 0), IsOk());
  MakeOld("f");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  WatchDrops();
  // chosen: a uid other than the caller's.
  constexpr uid_t kOther = kThreadFsuid + 1;
  auto give_away = [&](uint32_t valid) {
    struct fuse_setattr_in in = {};
    in.valid = valid;
    in.size = 1;
    in.uid = kOther;
    std::string body;
    AppendBytes(body, in);
    ThreadAtFsuid thread(kThreadFsuid, CapFsetid::kDropped);
    request_pid_ = thread.tid();
    Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body,
                       kThreadFsuid, kThreadFsuid);
    request_pid_.reset();
    return reply;
  };
  EXPECT_EQ(give_away(FATTR_UID).error, -EPERM);
  ExpectDrops({});
  EXPECT_EQ(give_away(FATTR_SIZE | FATTR_UID).error, -EPERM);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), Path("f")));
  ASSERT_EQ(st.st_size, 1) << "the size changed before the chown failed";
  ExpectDrops({f});

  // Removed while the kernel holds it: answered through its descriptor.
  // `held` is the test's own, to give the size back behind dcfs's back.
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDWR));
  // The kernel's lookup: what it holds is a removed object after the
  // unlink (HoldForRemoval).
  ASSERT_NE(Lookup(kRootInode, "f").second.nodeid, 0u);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ExpectDrops({kRootInode, f});
  ASSERT_THAT(BackingFtruncate(held, 4), IsOk());
  OutOfBand(f);
  EXPECT_EQ(give_away(FATTR_UID).error, -EPERM);
  ExpectDrops({});
  EXPECT_EQ(give_away(FATTR_SIZE | FATTR_UID).error, -EPERM);
  ASSERT_OK_AND_ASSIGN(st, BackingFstat(held));
  ASSERT_EQ(st.st_size, 1) << "the size changed before the chown failed";
  ExpectDrops({f});
}

// A create whose backing syscall made the object and whose probe of it
// then failed replies EEXIST, as one that could not record it does
// (CreatedButNotCompleted): any other error leaves the kernel's negative
// entry, so the name the backing has would be served absent
// (formal/kcache.tla's create_error). It drops the parent's, the create
// having changed it.
TEST_F(DirCacheFSTest, ACreateWhoseProbeFailsRepliesEexistAndDropsItsParent) {
  Start();
  WatchDrops();
  // The first statx of the request is RecordNewChild's probe of the new
  // directory.
  StatxFailure() = EIO;
  EXPECT_EQ(Mkdir(kRootInode, "d").first.error, -EEXIST);
  ExpectDrops({kRootInode});
  EXPECT_NE(Lookup(kRootInode, "d").second.nodeid, 0u);
}

// --- access times (step 23.8) -----------------------------------------------
//
// Reads go through passthrough: dcfs never sees them, and the backing
// filesystem stamps the access time itself. While dcfs holds a backing
// descriptor for a file (its passthrough opens), the attributes it serves
// come from a statx of that descriptor: at FLUSH, at RELEASE, and for an
// attribute request while it is held. Nothing is predicted. The harness has
// no kernel passthrough: a test reads the backing file through a descriptor
// of its own, which moves the same inode's access time as a passthrough read
// would.

// Sets path's atime and mtime (seconds before now), a symlink's own.
void SetTimes(const std::string &path, int64_t atime_ago, int64_t mtime_ago) {
  ASSERT_OK_AND_ASSIGN(struct timespec now,
                       syscalls::clock_gettime(CLOCK_REALTIME));
  const struct timespec times[2] = {
      {.tv_sec = now.tv_sec - atime_ago, .tv_nsec = 0},
      {.tv_sec = now.tv_sec - mtime_ago, .tv_nsec = 0},
  };
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), path, times, AT_SYMLINK_NOFOLLOW),
              IsOk())
      << path;
}

// How old MakeOldFileAt makes a file's access and modification times: more
// than a day, so that any read moves the access time under relatime
// (fs/inode.c:relatime_need_update, Linux v7.3-rc7).
constexpr int64_t kOldAtimeAgo = int64_t{2} * 24 * 60 * 60;
constexpr int64_t kOldMtimeAgo = int64_t{3} * 24 * 60 * 60;

// A file at `path` with contents, its atime two days old and its mtime
// three.
void MakeOldFileAt(const std::string &path) {
  WriteFile(path);
  AppendToFile(path, "contents");
  SetTimes(path, kOldAtimeAgo, kOldMtimeAgo);
}

// The access time of `path` on the backing filesystem (a symlink's own).
absl::Time BackingAtime(const std::string &path) {
  absl::StatusOr<struct statx> stx =
      BackingStatx(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW, STATX_ATIME);
  EXPECT_THAT(stx, IsOk()) << path;
  if (!stx.ok()) return absl::InfinitePast();
  return absl::FromUnixSeconds(stx->stx_atime.tv_sec) +
         absl::Nanoseconds(stx->stx_atime.tv_nsec);
}

// Reads a byte of `path` through a descriptor of its own opened with
// `flags`: what a passthrough read does to the backing inode.
void ReadBacking(const std::string &path, int flags = O_RDONLY) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), path, flags));
  char c = 0;
  ASSERT_THAT(BackingRead(fd, &c, 1), IsOkAndHolds(1)) << path;
}

// Matches SharedFileOf's result: a shared backing file that counts `refs`
// opens, `writable_refs` of them writable.
auto SharedFileCounting(int refs, int writable_refs) {
  return Optional(
      AllOf(Field(&Bookkeeping::SharedFile::refs, refs),
            Field(&Bookkeeping::SharedFile::writable_refs, writable_refs)));
}

// Counts every backing call announced (ProtocolEvents::BackingCall): each is
// a call that can reach the backing device.
class BackingCalls final : public ProtocolEvents {
 public:
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    calls.emplace_back(what);
  }
  std::vector<std::string> calls;
};

// Whether inode `id`'s attributes are known in the cache at the end of a
// start's probe (RecoveryDone), before anything the start reads after it.
class AttrsAtTheProbesEnd final : public ProtocolEvents {
 public:
  explicit AttrsAtTheProbesEnd(InodeId id) : id_(id) {}
  void RecoveryDone(Context &ctx) override {
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx, id_);
    valid = attr.ok() && attr->valid;
  }
  std::optional<bool> valid;

 private:
  InodeId id_;
};

// Whether directory `dir`'s listing is complete in the cache at the end of
// a start's probe (RecoveryDone), before the start's re-read.
class ListedAtTheProbesEnd final : public ProtocolEvents {
 public:
  explicit ListedAtTheProbesEnd(InodeId dir) : dir_(dir) {}
  void RecoveryDone(Context &ctx) override {
    listed = ChildrenComplete(ctx, dir_).value_or(true);
  }
  std::optional<bool> listed;

 private:
  InodeId dir_;
};

class AtimeTest : public DirCacheFSTest {
 protected:
  // A file "f" with contents, its atime two days old and its mtime three:
  // any read moves the atime under relatime.
  void MakeOldFile() { MakeOldFileAt(Path("f")); }

  // The access time a GETATTR of `id` replies.
  absl::Time ServedAtime(InodeId id) {
    auto [reply, attr] = Getattr(id);
    EXPECT_EQ(reply.error, 0);
    return absl::FromUnixSeconds(static_cast<int64_t>(attr.atime)) +
           absl::Nanoseconds(attr.atimensec);
  }

  // The access time in `id`'s row, which must be current.
  absl::Time CachedAtime(InodeId id) {
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
    EXPECT_THAT(attr, IsOk());
    if (!attr.ok()) return absl::InfinitePast();
    EXPECT_TRUE(attr->valid);
    EXPECT_THAT(attr->times, Ne(std::nullopt));
    if (!attr->times.has_value()) return absl::InfinitePast();
    return attr->times->atime;
  }

  // Opens `id` with `flags` and releases it.
  void OpenAndRelease(InodeId id, int flags) {
    auto [open, fh] = Open(id, flags);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  }

  // Remounts the disk the source is on with `flag` (MS_RELATIME,
  // MS_STRICTATIME, MS_NOATIME), and back to relatime at TearDown.
  void RemountSource(unsigned long flag) {
    const char *tmpdir = std::getenv("TEST_TMPDIR");
    ASSERT_THAT(
        BackingMount(nullptr, tmpdir, nullptr, MS_REMOUNT | flag, nullptr),
        IsOk());
    remounted_ = true;
  }

  void TearDown() override {
    if (remounted_) {
      BackingMount(nullptr, std::getenv("TEST_TMPDIR"), nullptr,
                   MS_REMOUNT | MS_RELATIME, nullptr)
          .IgnoreError();
    }
    DirCacheFSTest::TearDown();
  }

  bool remounted_ = false;
};

// An open that reads nothing (a shell's `: <file`, lsattr's private open)
// leaves the access time where the backing filesystem has it.
TEST_F(AtimeTest, OpenThatReadsNothingLeavesTheAtime) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  OpenAndRelease(f, O_RDONLY);
  EXPECT_EQ(BackingAtime(Path("f")), before);
  EXPECT_EQ(ServedAtime(f), before);
}

// After a read, a stat shows exactly what the backing filesystem stamped,
// recorded at the release from the held descriptor, and the row is dirty:
// the backing filesystem writes the atime back lazily, and only the next
// sync point's syncfs makes it durable.
TEST_F(AtimeTest, ReadThenStatServesTheBackingsAtimeExactly) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  const absl::Time read = BackingAtime(Path("f"));
  ASSERT_GT(read, before);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(CachedAtime(f), read);
  EXPECT_EQ(ServedAtime(f), read);
  EXPECT_THAT(Dirty(), Contains(f));
}

// A GETATTR while the file is open is answered from the held descriptor:
// it shows a read made since the open.
TEST_F(AtimeTest, GetattrWhileHeldServesTheRead) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_EQ(ServedAtime(f), before);
  ReadBacking(Path("f"));
  EXPECT_EQ(ServedAtime(f), BackingAtime(Path("f")));
  EXPECT_EQ(Release(f, fh).error, 0);
}

// Unknown on read (russ, 2026-12-19; formal/dcfs_atime.tla, OpenMarkCode):
// a cold read-only open makes the attributes unknown before the kernel can
// read, and writes the file's held_inodes row with a copy of what they were
// (they were current), in one transaction that marks nothing dirty
// (known_bugs/atime_open_keeps_attrs keeps them current).
TEST_F(AtimeTest, AColdReadOnlyOpenMakesTheAttributesUnknownAndCopiesThem) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time cached = CachedAtime(f);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(Optional(AllOf(
                              Field(&HeldRowSeen::copied, true),
                              Field(&HeldRowSeen::atime_s,
                                    Optional(absl::ToUnixSeconds(cached)))))));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A cold open of a file whose attributes are unknown writes its held_inodes
// row with no copy: nothing current to compare the last release's statx
// with (OpenMarkCode's fKnown; known_bugs/held_mark_cold_unknown_unmarked
// writes no row). Here they are unknown because the file was written and
// the kernel has not forgotten it (a mapping may still store to it), so
// the open's own read of them records nothing; an unknown row the open
// can refresh is refreshed first, which the model allows (a getattr's
// fill, then the open).
TEST_F(AtimeTest, AColdOpenOfUnknownAttributesKeepsNoCopy) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenAndRelease(f, O_RDWR);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A writable open that joins a read-only hold clears the copy: the writes
// move the attributes, so the last release cannot be clean
// (formal/dcfs_atime.tla, FOpenW). The cleared copy is what is asserted:
// the reader's last release never reaches the compare here (the file is
// in written_ until its last FORGET, which no FORGET can bring while an
// open pins the inode), and a later cold open writes a copy of its own.
TEST_F(AtimeTest, AWritableOpenJoiningAHoldClearsTheCopy) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_EQ(Release(f, rw_fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// A writable open writes no held_inodes row (its mutation's dirty row
// covers it); the last writer leaving while a read-only open keeps the
// file held writes one, with no copy (WriterLeavesMarkCode;
// known_bugs/held_mark_writer_leaves_unmarked).
TEST_F(AtimeTest, AWriterLeavingWhileAReaderHoldsWritesTheHeldRow) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// An open that joins a hold no writer keeps, and finds no held_inodes row
// (the writer's leaving could not write it: here its insert is refused),
// writes it (formal/dcfs_atime.tla, FOpen). The missing row in between is
// the checker's held-row violation, recorded here.
TEST_F(AtimeTest, AnOpenJoiningAHoldWithNoRowWritesIt) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr(absl::StrCat(
                  "held-row: inode ", f,
                  " is held for reading but has no held_inodes row"))));
  auto [joined, joined_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(joined.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_EQ(Release(f, joined_fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// A read-only CREATE of a name a hard link made behind dcfs's back (an
// out-of-band change, unsupported; row F3013) joins the hold of the file's
// open as an OPEN joining it does: its held_inodes row written, or, while
// that write is refused, the create fails after its record (EEXIST, as
// CreatedButNotCompleted) and gives back its reference, leaving the
// reader's open as it was.
TEST_F(AtimeTest, AnOutOfBandLinksReadOnlyCreateJoinsTheHold) {
  MakeOldFile();
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  EXPECT_EQ(Create(kRootInode, "g", O_RDONLY | O_CREAT).reply.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(1, 0));
  EXPECT_TRUE(ctx_.open_files->contains(f)) << "the reader's hold";

  Created joined = Create(kRootInode, "g", O_RDONLY | O_CREAT);
  ASSERT_EQ(joined.reply.error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(2, 0));
  EXPECT_EQ(Release(f, joined.fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
  EXPECT_FALSE(fs_->HasOpenFiles(f));
}

// A forged CREATE's access mode decides whether the open it counts writes
// (the shared file's writable references), its O_EXCL reaches the backing
// (EEXIST on a name that is there), O_TRUNC truncates the file there, and its
// mode and umask make the new file's mode: the umask is applied by the
// backing create under the caller's umask, which the request carries (the
// mode's setgid and sticky bits stay).
TEST_F(DirCacheFSTest, CreateCarriesItsFlagsModeAndUmask) {
  constexpr mode_t kUmask = S_IWGRP | S_IRWXO;
  constexpr mode_t kAllBits = S_IRWXU | S_IRWXG | S_IRWXO;
  constexpr mode_t kExtra = S_ISVTX | S_ISGID;
  WriteFile(Path("excl"));
  WriteFile(Path("trunc"));
  AppendToFile(Path("trunc"), "hello");
  WriteFile(Path("keep"));
  AppendToFile(Path("keep"), "hello");
  Start();

  struct Case {
    std::string name;
    int flags;
    int writable_refs;
  };
  Case modes[] = {{.name = "ro", .flags = O_RDONLY, .writable_refs = 0},
                  {.name = "wo", .flags = O_WRONLY, .writable_refs = 1},
                  {.name = "rw", .flags = O_RDWR, .writable_refs = 1}};
  for (const Case &c : modes) {
    SCOPED_TRACE(c.name);
    Created made = Create(kRootInode, c.name, c.flags | O_CREAT,
                          kAllBits | kExtra, kUmask);
    ASSERT_EQ(made.reply.error, 0);
    EXPECT_THAT(Book()->SharedFileOf(made.id),
                SharedFileCounting(1, c.writable_refs));
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & (kAllBits | kExtra), (kAllBits & ~kUmask) | kExtra);
    EXPECT_EQ(Release(made.id, made.fh).error, 0);
  }

  EXPECT_EQ(Create(kRootInode, "excl", O_RDWR | O_CREAT | O_EXCL).reply.error,
            -EEXIST);
  Created truncated = Create(kRootInode, "trunc", O_RDWR | O_CREAT | O_TRUNC);
  ASSERT_EQ(truncated.reply.error, 0);
  EXPECT_EQ(FileSize(Path("trunc")).value_or(-1), 0);
  EXPECT_EQ(Release(truncated.id, truncated.fh).error, 0);
  Created kept = Create(kRootInode, "keep", O_RDWR | O_CREAT);
  ASSERT_EQ(kept.reply.error, 0);
  EXPECT_EQ(FileSize(Path("keep")).value_or(-1), 5);
  EXPECT_EQ(Release(kept.id, kept.fh).error, 0);
}

// Likewise a forged MKDIR's and MKNOD's umask: each request carries its
// caller's, under which the backing makes the new object.
TEST_F(DirCacheFSTest, MkdirAndMknodCarryTheirUmask) {
  constexpr mode_t kUmask = S_IWGRP | S_IRWXO;
  constexpr mode_t kAllBits = S_IRWXU | S_IRWXG | S_IRWXO;
  Start();
  struct fuse_mkdir_in mkdir_in = {};
  mkdir_in.mode = kAllBits;
  mkdir_in.umask = kUmask;
  std::string mkdir_body;
  AppendBytes(mkdir_body, mkdir_in);
  EXPECT_EQ(Send(FUSE_MKDIR, static_cast<uint64_t>(kRootInode),
                 mkdir_body + NameBody("d"))
                .error,
            0);
  struct fuse_mknod_in mknod_in = {};
  mknod_in.mode = S_IFIFO | kAllBits;
  mknod_in.umask = kUmask;
  std::string mknod_body;
  AppendBytes(mknod_body, mknod_in);
  EXPECT_EQ(Send(FUSE_MKNOD, static_cast<uint64_t>(kRootInode),
                 mknod_body + NameBody("p"))
                .error,
            0);
  for (std::string_view name : {"d", "p"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(name)));
    EXPECT_EQ(st.st_mode & kAllBits, kAllBits & ~kUmask);
  }
}

// O_APPEND of a forged CREATE reaches the backing: on an append-only file
// (whose shared descriptor is read-only, the backing refusing it O_RDWR), a
// name a hard link made behind dcfs's back (row F3013) is created and joins
// the open with O_APPEND (and its write lands at the end), and without it
// the backing refuses the create (EPERM).
TEST_F(DirCacheFSTest, CreateCarriesItsAppendFlag) {
  WriteFile(Path("f"));
  AppendToFile(Path("f"), "0123");
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("h"), 0),
      IsOk());
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  int append_only = flags | FS_APPEND_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &append_only), IsOk());
  absl::Cleanup restore = [&] {
    CHECK_OK(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags));
  };
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  EXPECT_EQ(Create(kRootInode, "h", O_WRONLY | O_CREAT).reply.error, -EPERM);
  Created joined = Create(kRootInode, "g", O_WRONLY | O_CREAT | O_APPEND);
  ASSERT_EQ(joined.reply.error, 0);
  EXPECT_EQ(Write(f, joined.fh, "XY", 0).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("f")), "0123XY");
  EXPECT_EQ(Release(f, joined.fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// A forged TMPFILE's mode and umask make the unnamed file's mode, and its
// access mode counts the open as writing; the reply's open part carries the
// handle and no open flag, and the passthrough one carries FOPEN_PASSTHROUGH
// with the backing id, as a CREATE's.
TEST_F(DirCacheFSTest, TmpfileAndCreateRepliesCarryTheirOpenPart) {
  constexpr mode_t kUmask = S_IWGRP | S_IRWXO;
  constexpr mode_t kAllBits = S_IRWXU | S_IRWXG | S_IRWXO;
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR, kAllBits, kUmask);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_THAT(Book()->SharedFileOf(tmp.id), SharedFileCounting(1, 1));
  EXPECT_EQ(Getattr(tmp.id).second.mode & kAllBits, kAllBits & ~kUmask);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);

  struct Variant {
    std::string name;
    bool passthrough;
    bool tmpfile;
  };
  Variant variants[] = {
      {.name = "declined_create", .passthrough = false, .tmpfile = false},
      {.name = "declined_tmpfile", .passthrough = false, .tmpfile = true},
      {.name = "passthrough_create", .passthrough = true, .tmpfile = false},
      {.name = "passthrough_tmpfile", .passthrough = true, .tmpfile = true}};
  for (const Variant &v : variants) {
    SCOPED_TRACE(v.name);
    Passthrough().enabled = v.passthrough;
    Created made = v.tmpfile ? Tmpfile(kRootInode, O_RDWR)
                             : Create(kRootInode, v.name, O_RDWR | O_CREAT);
    ASSERT_EQ(made.reply.error, 0);
    struct fuse_open_out open{};
    ASSERT_GE(made.reply.payload.size(),
              sizeof(struct fuse_entry_out) + sizeof(open));
    std::memcpy(&open, made.reply.payload.data() + sizeof(fuse_entry_out),
                sizeof(open));
    EXPECT_EQ(open.fh, made.fh);
    EXPECT_EQ(open.open_flags, v.passthrough ? FOPEN_PASSTHROUGH : 0u);
    EXPECT_EQ(open.backing_id > 0, v.passthrough);
    EXPECT_EQ(Release(made.id, made.fh).error, 0);
  }
}

// The writer leaving a reader whose held_inodes row cannot be written (its
// insert refused) does not end the protection the writer's mutation row
// gave the hold: a sync point keeps that row while the hold has none, and
// a reconcile at a later request's end writes the row, after which a sync
// point clears the mutation row as any.
TEST_F(AtimeTest, AHoldWhoseRowTheWriterCouldNotWriteKeepsItsDirtyRow) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_THAT(Dirty(), Contains(f));
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Contains(f)) << "the hold has no row yet";
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // Any request's end.
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// The same hold at a stop, its row still refused: the mutation's dirty row
// has no held row beside it (Context::unmarked_holds), so the shutdown is
// not recorded clean and the next start forgets the file's attributes
// (the dead mount's reader may still move its access time).
TEST_F(AtimeTest, AHoldWithNoRowKeepsItsDirtyRowThroughTheStop) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  // Not clean: a hold outlives the stop (FinishRun says so).
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
}

// A read-only CREATE whose reply cannot be built after its hold was
// written (here the new row cannot be read: its access time is corrupted as
// the hold is written) fails as a create that reached the backing does,
// and its undo ends the hold's held_inodes row with the hold.
TEST_F(AtimeTest, AFailedCreateForReadingEndsItsHoldsRow) {
  Start();
  checker_->RecordViolations(true);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER corrupt AFTER INSERT ON "
                       "held_inodes BEGIN UPDATE inodes SET atime_ns = "
                       "2000000000 WHERE id = NEW.inode; END"),
              IsOk());
  Created c = Create(kRootInode, "n", O_RDONLY);
  ASSERT_THAT(db_.Exec("DROP TRIGGER corrupt"), IsOk());
  RepairRows();
  EXPECT_EQ(c.reply.error, -EEXIST);
  ASSERT_OK_AND_ASSIGN(InodeId n, Id("n"));
  EXPECT_FALSE(fs_->HasOpenFiles(n));
  EXPECT_THAT(HeldRow(n), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
}

// The same CREATE when its undo cannot end the hold's row either (its
// DELETE refused): the hold stays, as a failed last release's does, so
// that no held_inodes row outlives its hold (the checker finds none).
TEST_F(AtimeTest, AFailedCreateForReadingWhoseHoldCannotEndKeepsIt) {
  Start();
  checker_->RecordViolations(true);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER corrupt AFTER INSERT ON "
                       "held_inodes BEGIN UPDATE inodes SET atime_ns = "
                       "2000000000 WHERE id = NEW.inode; END"),
              IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  Created c = Create(kRootInode, "n", O_RDONLY);
  ASSERT_THAT(db_.Exec("DROP TRIGGER corrupt"), IsOk());
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  RepairRows();
  EXPECT_EQ(c.reply.error, -EEXIST);
  ASSERT_OK_AND_ASSIGN(InodeId n, Id("n"));
  EXPECT_FALSE(fs_->HasOpenFiles(n));
  EXPECT_TRUE(ctx_.open_files->contains(n)) << "the hold was kept";
  EXPECT_THAT(HeldRow(n), IsOkAndHolds(Ne(std::nullopt)));
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));
}

// A hold a failed record kept, with no open left, is read as any held file
// is, recording nothing: by handle (it has no descriptor), with no
// transaction, at every GETATTR until a later record ends it.
TEST_F(AtimeTest, AHoldAFailedRecordKeptRecordsNothingAtAGetattr) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_dirty"), IsOk());
  ASSERT_TRUE(ctx_.open_files->contains(f));
  counter_.Reset();
  auto [getattr, served] = Getattr(f);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(counter_.counts().transactions, 0);
  EXPECT_EQ(served.atime, static_cast<uint64_t>(
                              absl::ToUnixSeconds(BackingAtime(Path("f")))));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// A read-only last release of an inode with no row (invalidated meanwhile)
// records nothing and ends the hold: the held_inodes row went with the
// inode's (the foreign key's cascade).
TEST_F(AtimeTest, ALastReleaseOfAnInodeWithNoRowEndsTheHold) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(InvalidateInode(ctx_, f), IsOk());
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_FALSE(ctx_.open_files->contains(f));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// A last release whose record fails keeps the hold with no open left (its
// record is the step that ends it), with whatever held_inodes row it had:
// here none, the writer's leaving having failed to write it. That is the
// model's last release in flight (formal/dcfs.tla's HeldMarkExact asks for
// nothing while fm.held # fm.opens), and held-row asks for no row either.
TEST_F(AtimeTest, AHoldWithNoOpenLeftAsksForNoHeldRow) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  // The writer's leaving with no row: the violation the test above pins.
  ASSERT_THAT(checker_->violations(), SizeIs(1));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, ro_fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_dirty"), IsOk());
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  EXPECT_THAT(checker_->violations(), SizeIs(1));
  // The next open writes the row; its last release ends the hold.
  auto [again, again_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(again.error, 0);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));
  EXPECT_EQ(Release(f, again_fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(checker_->violations(), SizeIs(1));
}

// The last writer's release ends the hold (ReconcileHold); one whose end
// fails keeps the hold, as a failed record does (the test above), so that
// its held_inodes row stands for a hold until a later last release ends
// it, and is never a row no hold has (formal/dcfs.tla's HeldMarkExact).
TEST_F(AtimeTest, ALastWriterWhoseHoldsEndFailsKeepsTheHold) {
  MakeOldFile();
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Release(f, ro_fh).error, 0);
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_EQ(Release(f, rw_fh).error, 0) << "a close does not fail over it";
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));
  EXPECT_THAT(checker_->violations(), IsEmpty());
  auto [again, again_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(Release(f, again_fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// A sync point clears a held file's dirty row like any other: its
// attributes are unknown, so the row stands for nothing the sync point
// could leave behind (formal/dcfs_sync.tla keeps a row at a sync point
// only for a file that may still be written: SyncKeepsWriting).
TEST_F(AtimeTest, ASyncPointClearsTheRowOfAHeldFile) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, fh).error, 0);
}

// The last release ends the hold: the held_inodes row goes in the
// transaction that records the attributes (formal/dcfs_atime.tla,
// EndHeld).
TEST_F(AtimeTest, TheLastReleaseEndsTheHold) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// The last release of a hold that changed nothing (no read: its statx is
// what the cold open copied) records the attributes current and the row
// clean, with no dirty mark (formal/dcfs_atime.tla, ReleaseClean;
// known_bugs/atime_release_always_clean marks every release).
TEST_F(AtimeTest, ALastReleaseThatFindsTheCopyRecordsClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  OpenAndRelease(f, O_RDONLY);
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A SETATTR while the file is held moves its ctime, so the last release's
// statx is not the copy: it marks the row (here after a sync point cleared
// the SETATTR's own mark).
TEST_F(AtimeTest, ALastReleaseAfterASetattrWhileHeldIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
}

// A copy taken from a row that is current but dirty (an earlier release's
// access time, not yet on disk) keeps that row dirty: the clean release
// leaves the row as it was, its mark included. A crash and a power loss
// that puts the access time back then find the row dirty, so the start
// forgets it and reads the backing's.
TEST_F(AtimeTest, ACleanReleaseKeepsTheRowsOwnMark) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  absl::Time before = BackingAtime(Path("f"));
  auto [read, read_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(read.error, 0);
  ReadBacking(Path("f"));
  ASSERT_GT(BackingAtime(Path("f")), before);
  ASSERT_EQ(Release(f, read_fh).error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  ASSERT_OK_AND_ASSIGN(CachedAttr recorded, GetAttr(ctx_, f));
  ASSERT_TRUE(recorded.valid);
  OpenAndRelease(f, O_RDONLY);  // Clean: nothing changed while held.
  EXPECT_THAT(Dirty(), Contains(f));
  // The power loss: the backing's lazy write-back of the access time lost.
  struct timespec times[2] = {absl::ToTimespec(before),
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("f"), times, 0), IsOk());
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(CachedAtime(f), before);
}

// A cold open whose fill ran beside a mutation (its phase 1, begun and
// ended inside the open's statx) keeps no copy: the row is unknown, so
// its held_inodes row has none, though the columns stay what they were.
// The last release, nothing read, finds a statx equal to those columns
// and is not clean all the same: no copy, nothing to compare (FindsTheCopy
// asks for a valid one). A sync point clears the mutation's mark first.
TEST_F(AtimeTest, ALastReleaseOfAHoldWithNoCopyIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StatxHook() = [&] {
    StatxHook() = {};
    EXPECT_THAT(BeginAttrChange(ctx_, f), IsOk());  // Ends at once.
  };
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(false));
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
}

// The same through a kept hold: a cold open takes a copy; its last
// release's record fails (here the hold's end is refused), so the hold
// goes on with the row unknown; the next cold open's HoldInode writes a
// row with no copy (the attributes are unknown) whose columns are the
// row's, equal to what its last release reads, nothing having been read:
// that release is not clean, for want of a copy.
TEST_F(AtimeTest, ALastReleaseAfterAKeptHoldIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [first, first_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  ASSERT_EQ(Release(f, first_fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  ASSERT_TRUE(ctx_.open_files->contains(f)) << "the hold was kept";
  auto [second, second_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(second.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(false));
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Release(f, second_fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
}

// A release that leaves another open of the file only drops its count: no
// statx, no transaction, the hold and its row as they were
// (formal/dcfs_atime.tla, FReleaseFrom).
TEST_F(AtimeTest, ANonLastReleaseOnlyDropsItsCount) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [first, first_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(first.error, 0);
  auto [second, second_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(second.error, 0);
  ReadBacking(Path("f"));
  counter_.Reset();
  ASSERT_EQ(Release(f, first_fh).error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0);
  EXPECT_EQ(counter_.counts().transactions, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(f), IsHeldRow(true));
  EXPECT_EQ(Release(f, second_fh).error, 0);
}

// DESTROY with a file still open for reading (a SIGTERM, a lazy unmount):
// passthrough reads go on without the daemon, so nothing is recorded, the
// attributes stay unknown and the held_inodes row stays, for the next
// start (formal/dcfs_atime.tla: the stop leaves the hold).
TEST_F(AtimeTest, DestroyKeepsTheHoldOfAFileOpenForReading) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ReadBacking(Path("f"));
  EndSession(se_);
  se_ = nullptr;
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(f), IsHeldRow(true));
}

// DESTROY with a file still open for writing writes its held_inodes row,
// with no copy, as a writer leaving a hold does (WriterLeavesMarkCode).
TEST_F(AtimeTest, DestroyWritesTheHeldRowOfAFileOpenForWriting) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EndSession(se_);
  se_ = nullptr;
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
}

// The writer's held_inodes row at DESTROY is as durable as its mutation's
// row (DestroyWriting): no WAL fsync of its own while that row is known
// durable (Context::dirty.durable) ...
TEST_F(AtimeTest, DestroyWritesAWritersHeldRowAsDurableAsItsMark) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(ctx_.dirty.durable, Contains(f));
  counter_.Reset();
  EndSession(se_);
  se_ = nullptr;
  EXPECT_EQ(counter_.counts().durable_transactions, 0);
}

// ... and one once a sync point has forgotten that (it empties the set).
TEST_F(AtimeTest, DestroyWritesAWritersHeldRowDurablyAfterASyncPoint) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(ctx_.dirty.durable, Not(Contains(f)));
  counter_.Reset();
  EndSession(se_);
  se_ = nullptr;
  EXPECT_EQ(counter_.counts().durable_transactions, 1);
}

// A file's own noatime flag (chattr +A): its reads leave the atime, and so
// does dcfs.
TEST_F(AtimeTest, NoatimeFlagIsRespected) {
  MakeOldFile();
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
    int flags = 0;
    ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags), IsOk());
    flags |= FS_NOATIME_FL;
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags), IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(BackingAtime(Path("f")), before);
  EXPECT_EQ(ServedAtime(f), before);
}

// O_NOATIME (the kernel passes the open's flags to the backing file a
// passthrough read goes through): the atime stays, and dcfs serves it.
TEST_F(AtimeTest, ONoatimeOpenServesTheUnchangedAtime) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY | O_NOATIME);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"), O_RDONLY | O_NOATIME);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(BackingAtime(Path("f")), before);
  EXPECT_EQ(ServedAtime(f), before);
}

// The costs: one statx of the held descriptor per attribute request while
// held, recording nothing (formal/dcfs_atime.tla, HeldRead; even after a
// read moved the access time: known_bugs/atime_fill_while_held records
// it), nothing at a FLUSH, one statx per RELEASE, and nothing new for an
// attribute request served from the cache.
TEST_F(AtimeTest, OneStatxPerReleaseAndHeldGetattr) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  counter_.Reset();
  ASSERT_EQ(Getattr(f).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 1) << "a GETATTR while held";
  EXPECT_EQ(counter_.counts().transactions, 0) << "a GETATTR while held";
  counter_.Reset();
  ASSERT_EQ(Flush(f, fh).error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0) << "a FLUSH";
  EXPECT_EQ(counter_.counts().transactions, 0) << "a FLUSH";
  counter_.Reset();
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 1) << "a RELEASE";
  counter_.Reset();
  ASSERT_EQ(Getattr(f).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0) << "a GETATTR from the cache";
  EXPECT_EQ(counter_.counts().transactions, 0) << "a GETATTR from the cache";
  // A written file, closed: a mapping that outlived its open may still
  // store to it until its last FORGET, so each attribute
  // request reads the O_PATH descriptor dcfs keeps of it until then, and
  // records nothing.
  Created w = Create(kRootInode, "w", O_WRONLY);
  ASSERT_EQ(w.reply.error, 0);
  EXPECT_EQ(Release(w.id, w.fh).error, 0);
  ASSERT_EQ(Getattr(w.id).first.error, 0);
  counter_.Reset();
  EXPECT_EQ(Getattr(w.id).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 1)
      << "a GETATTR of a written, closed file";
  EXPECT_EQ(counter_.counts().transactions, 0)
      << "a GETATTR of a written, closed file";
  // After its last FORGET (nothing stored since the release: one statx and
  // a fill), from the cache.
  Forget(w.id, 1);
  counter_.Reset();
  EXPECT_EQ(Getattr(w.id).first.error, 0);
  EXPECT_EQ(counter_.counts().backing_calls, 0)
      << "a GETATTR of a written file the kernel forgot";
  EXPECT_EQ(counter_.counts().transactions, 0)
      << "a GETATTR of a written file the kernel forgot";
}

// A read of a written file after its close, then its last FORGET with
// nothing stored since: the row stays dirty (atime only) until a sync point
// covers the access time the read gave, which the backing filesystem
// writes back lazily.
TEST_F(AtimeTest, AReadOfAWrittenFileStaysDirtyThroughItsLastForget) {
  MakeOldFile();
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  OpenAndRelease(f, O_RDWR);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  absl::Time before = BackingAtime(Path("f"));
  ReadBacking(Path("f"));
  ASSERT_GT(BackingAtime(Path("f")), before);
  ASSERT_EQ(Release(f, fh).error, 0);

  Forget(f, 1);

  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// No record makes a held file's attributes current, whichever path records
// them (here a refresh by handle, as a mutation's phase 3 or a
// population's probe records them): the kernel may read the file at any
// moment, which moves its access time unseen (formal/dcfs.tla,
// HeldUnknown; known_bugs/atime_fill_while_held records them).
TEST_F(AtimeTest, AFillWhileHeldRecordsNothingCurrent) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(RefreshAttrs(ctx_, f), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A power loss after a read and its release: the cache recorded the new
// access time, the backing filesystem lost its lazy write-back of it (put
// back here by hand, as the disk would have it). The recorded row is dirty,
// so the restart forgets it, reads the backing filesystem's value again and
// serves that.
TEST_F(AtimeTest, PowerLossAfterAReadServesTheBackingsAtime) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_GT(CachedAtime(f), before);
  const struct timespec times[2] = {absl::ToTimespec(before),
                                    {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("f"), times, 0), IsOk());

  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(CachedAtime(f), before);
}

// A last release whose statx fails (the RELEASE still succeeds) ends the
// hold with the attributes unknown and the row dirty, atime only: the
// reads' access time is unknown, and may not be durable yet.
TEST_F(AtimeTest, ALastReleaseWhoseStatxFailsEndsTheHoldUnknown) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  StatxFailure() = EIO;
  EXPECT_EQ(Release(f, fh).error, 0) << "a close does not fail over it";
  StatxFailure() = 0;
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  // The record committed, so the hold ended: a later fill records.
  ASSERT_THAT(RefreshAttrs(ctx_, f), IsOk());
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// A last release whose statx ran beside a mutation of the file (its phase
// 1, begun and ended inside the statx, as under coroutines) cannot record
// what it read (formal/dcfs_atime.tla, HeldFill: CanFillF): it ends the
// hold with the attributes unknown.
TEST_F(AtimeTest, ALastReleaseBesideAMutationRecordsTheAttributesUnknown) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  StatxHook() = [&] {
    StatxHook() = {};
    EXPECT_THAT(BeginAttrChange(ctx_, f), IsOk());  // Ends at once.
    // A sync point clears the mutation's mark, so that the release's own
    // is what is left: nothing read beside a mutation is clean.
    EXPECT_THAT(SyncBacking(ctx_), IsOk());
  };
  EXPECT_EQ(Release(f, fh).error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
}

// A last release whose record fails (its transaction rolls back: here the
// dirty insert is refused) leaves the attributes unknown, as the hold had
// them, and the held_inodes row in place.
TEST_F(AtimeTest, ALastReleaseWhoseRecordFailsLeavesTheAttributesUnknown) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_EQ(Release(f, fh).error, 0) << "a close does not fail over it";
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_dirty"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));
  // The hold did not end (its record is the step that ends it): a later
  // fill records nothing current either, so no access time the backing
  // has not written back becomes a clean record.
  ASSERT_THAT(RefreshAttrs(ctx_, f), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// A daemon crash while a file is held and has been read: the backing has
// the read's access time in memory only. The start finds the hold's
// held_inodes row and delivers the close that never came
// (formal/dcfs_steps.tla, LateClose; known_bugs/recovery_skips_late_close):
// a statx by handle, recorded as the last release would have, current but
// dirty (atime only), since it is not what the open copied
// (known_bugs/late_close_always_clean). A power loss that then loses the
// backing's write-back finds the row dirty, so the next start forgets it and
// reads the backing's.
TEST_F(AtimeTest, AHoldACrashEndedIsClosedDirtyAfterARead) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  absl::Time before = BackingAtime(Path("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  absl::Time read = BackingAtime(Path("f"));
  ASSERT_GT(read, before);
  ASSERT_THAT(Restart("boot",
                      [&](Context &ctx) {
                        EXPECT_THAT(ListDirty(ctx), IsOkAndHolds(Contains(f)));
                        EXPECT_THAT(HeldRow(f),
                                    IsOkAndHolds(::testing::Eq(std::nullopt)));
                        EXPECT_EQ(CachedAtime(f), read);
                      }),
              IsOk());
  // The power loss: the backing's lazy write-back of the access time lost.
  struct timespec times[2] = {absl::ToTimespec(before),
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("f"), times, 0), IsOk());
  ASSERT_THAT(Restart("boot2"), IsOk());
  EXPECT_EQ(CachedAtime(f), before);
}

// The same crash with nothing read while the file was held: the late
// close's statx is what the cold open copied, so the record is clean, as
// the last release's would have been (formal/dcfs_atime.tla, CloseClean;
// known_bugs/late_close_always_clean).
TEST_F(AtimeTest, AHoldACrashEndedIsClosedCleanWhenNothingChanged) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(true));
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// After a power loss (the boot id changed) the backing's state is all on
// its disk, so nothing a hold left can be undone by a later loss: the
// late close ends the hold with the attributes unknown and no dirty mark,
// and reads nothing of the backing. The start's re-read then makes the
// attributes known, once, while the disk is up, so that the first stat of
// a file that was open at the power loss does not wake it: the row stays
// clean, and it is the start's only open by handle.
TEST_F(AtimeTest, AHoldAPowerLossEndedIsClosedCleanAndReadAgainOnce) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(Dirty(), IsEmpty());
  AttrsAtTheProbesEnd at_probe(f);
  BackingCalls start;
  observers_->Add(&at_probe);
  observers_->Add(&start);
  ASSERT_THAT(Restart("boot2"), IsOk());
  observers_->Remove(&start);
  observers_->Remove(&at_probe);
  EXPECT_THAT(at_probe.valid, Optional(false));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), IsEmpty());
  EXPECT_EQ(absl::c_count(start.calls, "open_by_handle_at"), 1);
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// A start whose late close fails (here its end of the hold is refused)
// fails, and keeps the boot id the last start wrote: a crash during the
// recovery must not lose that the machine rebooted, so the start after it
// still closes the hold as after a power loss (formal/MC_atime_reboot_
// crash.cfg).
TEST_F(AtimeTest, AStartWhoseLateCloseFailsKeepsTheLastBootId) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_THAT(Restart("boot2"), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(Optional(std::string("boot"))));
  ASSERT_THAT(Restart("boot2"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_THAT(GetBootId(db_), IsOkAndHolds(Optional(std::string("boot2"))));
}

// The late close of a file whose last link went behind dcfs since the
// crash (still pinned, so its statx by handle finds it with nlink 0):
// recorded as the last release records it, its attributes unknown (a row
// is never current with nlink 0), and the hold ends; the start goes on.
TEST_F(AtimeTest, ALateCloseOfAFileUnlinkedSinceEndsTheHold) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(Dirty(), Contains(f));
}

// The late close of a file that is really gone (its open by handle fails
// with ESTALE, and no name holds it): OpenNode forgets the row, and the
// close only ends the hold, with no mark for a row that is gone
// (LateCloseCode's ~bCur.fn).
TEST_F(AtimeTest, ALateCloseOfAFileGoneSinceMarksNothing) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  OpenByHandleFailures().push_back(ESTALE);
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// A late close whose statx fails otherwise (EIO): the attributes stay
// unknown, the row is marked dirty (atime only: the reads' access time is
// unknown, and may not be durable), and the hold ends. (The start's re-read
// may then read them.)
TEST_F(AtimeTest, ALateCloseWhoseStatxFailsMarksTheRowUnknown) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  AttrsAtTheProbesEnd at_probe(f);
  observers_->Add(&at_probe);
  StatxFailure() = EIO;
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&at_probe);
  EXPECT_EQ(StatxFailure(), 0) << "no statx";
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(at_probe.valid, Optional(false));
}

// A copy the late close cannot read (its held_inodes row corrupt) is no
// copy: nothing read since is shown to match, so the row is marked.
TEST_F(AtimeTest, ALateCloseWhoseCopyCannotBeReadIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(true));
  ASSERT_THAT(db_.Exec("UPDATE held_inodes SET atime_ns = 2000000000"), IsOk());
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
}

// A late close whose statx reports a time that is no time records the
// attributes unknown and marks the row: never clean (CanFill and a
// recordable time are the clean record's premises).
TEST_F(AtimeTest, ALateCloseOfATimeThatIsNoTimeIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  NotATime().mtime = true;
  ASSERT_THAT(Restart("boot"), IsOk());
  NotATime().mtime = false;
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// A hold a writer joined has no copy (its writable open forgot it): once
// the writer has left and a sync point has cleared its mutation's row, the
// hold's late close on the same boot records the attributes current, and
// dirty.
TEST_F(AtimeTest, ALateCloseOfAHoldWithNoCopyIsDirty) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  ASSERT_THAT(HeldRow(f), IsHeldRow(false));
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// A clean stop with a reader left (DESTROY keeps its hold), a read through
// the dead mount, and a start on the same boot whose late close marks the
// row: that commit stops the database saying clean, so a start that then
// fails (here its boot id's update is refused) leaves it saying unclean.
TEST_F(AtimeTest, ALateCloseThatMarksTheRowEndsTheCleanShutdown) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EndSession(se_);  // DESTROY: the hold stays.
  se_ = nullptr;
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_boot BEFORE UPDATE OF "
                       "boot_id ON cache_state BEGIN SELECT RAISE(FAIL, "
                       "'refused'); END"),
              IsOk());
  EXPECT_THAT(Restart("boot"), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
}

// A stop with a file still open for writing leaves its held_inodes row
// (Destroy writes it, with no copy); the next start ends that hold too, so
// no row is left behind for a later start.
TEST_F(AtimeTest, TheStartEndsTheHoldsAStopLeft) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EndSession(se_);
  se_ = nullptr;
  ASSERT_THAT(HeldRow(f), IsHeldRow(false));
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// Collects every log line, VLOG lines included, with its severity while it
// lives (the lines a daemon would write to stderr at --stderrthreshold=0
// --v=N).
class AllLogCapture : public absl::LogSink {
 public:
  AllLogCapture() { absl::AddLogSink(this); }
  AllLogCapture(const AllLogCapture &) = delete;
  AllLogCapture &operator=(const AllLogCapture &) = delete;
  AllLogCapture(AllLogCapture &&) = delete;
  AllLogCapture &operator=(AllLogCapture &&) = delete;
  ~AllLogCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    lines.emplace_back(entry.log_severity(), std::string(entry.text_message()));
  }
  // How many lines at `min` or above contain `text` (all if empty).
  int Count(absl::LogSeverity min, std::string_view text = "") const {
    return static_cast<int>(absl::c_count_if(lines, [&](const auto &line) {
      return line.first >= min && absl::StrContains(line.second, text);
    }));
  }
  std::string Dump() const {
    std::string out;
    for (const auto &line : lines) {
      absl::StrAppend(&out, absl::LogSeverityName(line.first), " ", line.second,
                      "\n");
    }
    return out;
  }
  std::vector<std::pair<absl::LogSeverity, std::string>> lines;
};

// An unlinked file held for reading at a crash: its row is swept at the
// start (ForgetUnnamedRows), so the re-read has nothing of it to read, and
// that is no failure.
TEST_F(AtimeTest, ARemovedFileHeldAtAPowerLossIsNotReadAgain) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));
  AllLogCapture log;
  ASSERT_THAT(Restart("boot2"), IsOk());
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not re-read"), 0);
}

// Option 1 (row F1630; formal/dcfs_steps.tla): FUSE connections of earlier
// runs that outlive them. A directory of the test's own stands for dcfs's
// fusectl mount: a connection lives while its entry, named by its number,
// is there (ConnectionLives reads either the same way).
class DeadConnectionTest : public AtimeTest {
 protected:
  // chosen: two connection numbers.
  static constexpr uint32_t kConnection = 7;
  static constexpr uint32_t kOtherConnection = 8;

  void SetUp() override {
    AtimeTest::SetUp();
    // Beside the source tree, outside it.
    connections_path_ = absl::StrCat(source_, "-connections");
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), connections_path_, 0700), IsOk());
    ASSERT_OK_AND_ASSIGN(
        connections_,
        BackingOpenat(DirFd::Cwd(), connections_path_, O_RDONLY | O_DIRECTORY));
  }

  void TearDown() override {
    AtimeTest::TearDown();
    if (!connections_path_.empty()) RemoveAll(connections_path_);
  }

  // A connection numbered `number` that lives until EndConnection, as the
  // start looks at it.
  absl::StatusOr<DeadConnection> MakeConnection(uint32_t number) {
    RETURN_IF_ERROR(BackingMkdirat(connections_, absl::StrCat(number), 0700));
    std::optional<DeadConnection> seen = LookAtConnection(connections_, number);
    if (!seen.has_value()) return absl::InternalError("no connection");
    return *seen;
  }
  void EndConnection(uint32_t number) {
    ASSERT_THAT(
        BackingUnlinkat(connections_, absl::StrCat(number), AT_REMOVEDIR),
        IsOk());
  }

  // The daemon stopped (its DESTROY: the files still open stay on the dead
  // mount; FinishRun, clean or not) and started again over the same cache,
  // as main.cc starts it: Startup, told whether a connection lives, a new
  // DirCacheFS and session, and the connections handed to it.
  void StopAndStart(std::string_view boot_id,
                    std::vector<DeadConnection> connections) {
    EndSession(se_);
    se_ = nullptr;
    FinishRun(ctx_).IgnoreError();  // Not clean with writers left.
    fs_.reset();
    // A new process's MountFds is empty (Startup registers the source).
    ASSERT_OK_AND_ASSIGN(DeviceId device, GetSourceDeviceId(db_));
    ctx_.mounts.Erase(device);
    ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
    ASSERT_THAT(Startup(ctx_, std::move(source), boot_id, kMountId,
                        /*dead_connection_lives=*/!connections.empty()),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
    if (!connections.empty()) {
      fs_->KeepForDeadConnections(std::move(connections), connections_);
    }
  }

  // The file "f" (made by the caller) held for reading at a stop, and a
  // start that finds kConnection alive: f is kept for it.
  absl::StatusOr<InodeId> KeepAHeldFile() {
    Start();
    ASSIGN_OR_RETURN(InodeId f, Id("f"));
    if (Open(f, O_RDONLY).first.error != 0) {
      return absl::InternalError("the open failed");
    }
    ASSIGN_OR_RETURN(DeadConnection conn, MakeConnection(kConnection));
    StopAndStart("boot", {conn});
    return f;
  }

  std::string connections_path_;
  FileDescriptor connections_;
};

// The same start with nothing dirty: keeping the file makes its name
// unknown, and the re-read resolves it, so that the next `ls` lists nothing
// of the backing. The attributes stay unknown while the reader lives.
TEST_F(DeadConnectionTest, TheStartResolvesTheNameOfAFileKeptForAReader) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  EXPECT_THAT(GetAttr(ctx_, f), IsOkAndHolds(Field(&CachedAttr::valid, false)));
}

// A connection of an earlier run lives at the start: a file held when that
// run ended may be read or written through the dead mount at any moment,
// so the start makes its row a mutation's, keeps its held_inodes row with
// no copy, forgets its xattrs, and keeps it (formal/dcfs_steps.tla,
// DeadOpenRow; known_bugs/dead_open_unmarked).
TEST_F(DeadConnectionTest, TheStartMarksAFileOpenWhenTheRunEnded) {
  MakeOldFile();
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Getxattr(f, "user.k").error, 0);
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(true));
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  StopAndStart("boot", {conn});
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ctx_.dead_held, ElementsAre(f));
}

// After a crash with a file open for writing (its mutation's row and no
// held_inodes row) and a connection alive, the start gives the file a
// held_inodes row too, so a later clear of its row leaves the next start
// the same knowledge; a directory's mutation row gets none (only a file
// is opened through passthrough).
TEST_F(DeadConnectionTest, TheStartHoldsAWritersFile) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_EQ(Create(kRootInode, "n", O_RDWR).reply.error, 0);
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_THAT(Dirty(), Contains(kRootInode));
  ASSERT_THAT(Restart(
                  "boot",
                  [&](Context &ctx) {
                    EXPECT_THAT(ctx.dead_held, Contains(f));
                    EXPECT_THAT(ctx.dead_held, Not(Contains(kRootInode)));
                    // The re-read leaves it alone: the dead mount may write
                    // it after any read.
                    EXPECT_THAT(GetAttr(ctx, f),
                                IsOkAndHolds(Field(&CachedAttr::valid, false)));
                    EXPECT_THAT(GetAttr(ctx, kRootInode),
                                IsOkAndHolds(Field(&CachedAttr::valid, true)));
                  },
                  /*dead_connection_lives=*/true),
              IsOk());
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HeldRow(kRootInode), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A kept file's attributes are read from the backing at each GETATTR and
// never recorded, with a zero attribute timeout, as a written file's
// (formal/dcfs.tla, DeadConnUnknown): the dead mount's reads move its
// access time with no request.
TEST_F(DeadConnectionTest, AKeptFileIsReadAndNotRecorded) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ReadBacking(Path("f"));
  struct fuse_getattr_in in = {};
  std::string body;
  AppendBytes(body, in);
  Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(f), body);
  ASSERT_EQ(reply.error, 0);
  struct fuse_attr_out out{};
  ASSERT_GE(reply.payload.size(), sizeof(out));
  std::memcpy(&out, reply.payload.data(), sizeof(out));
  EXPECT_EQ(absl::FromUnixSeconds(static_cast<int64_t>(out.attr.atime)) +
                absl::Nanoseconds(out.attr.atimensec),
            BackingAtime(Path("f")));
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr_valid_nsec, 0u);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// No sync point clears a kept file's row: the dead mount may write after
// any syncfs (formal/dcfs_sync.tla, SyncKeepsWriting;
// known_bugs/sync_clears_dead_held).
TEST_F(DeadConnectionTest, ASyncPointKeepsAKeptFilesRow) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Contains(f));
}

// Nor is this run's stop clean while it keeps one: the dead mount may write
// it after the stop, and only an unclean stop makes the next start forget it
// (dcfs_steps.tla, StopKeepsF).
TEST_F(DeadConnectionTest, AStopThatKeepsAFileIsNotClean) {
  MakeOldFile();
  ASSERT_THAT(KeepAHeldFile(), IsOk());
  EXPECT_THAT(FinishRun(ctx_), StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
}

// No xattr of a kept file is recorded: a write through the dead mount
// removes security.capability on the backing alone (formal/dcfs_atime.tla,
// CapFillable).
TEST_F(DeadConnectionTest, AKeptFilesXattrIsNotRecorded) {
  MakeOldFile();
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  EXPECT_EQ(Getxattr(f, "user.k").error, 0);
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"), IsOkAndHolds(std::nullopt));
}

// This run's last release of a kept file records it unknown and marked,
// and keeps its held_inodes row, which the connection's late close needs
// (formal/dcfs_atime.tla, HeldFillMark's LastHold;
// known_bugs/stop_clears_writer_row's shape).
TEST_F(DeadConnectionTest, AReleaseOfAKeptFileKeepsItsHeldRow) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// While the connection lives, a check lets nothing go
// (known_bugs/late_close_before_gone).
TEST_F(DeadConnectionTest, NothingIsClosedWhileTheConnectionLives) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, ElementsAre(f));
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
}

// Once the connection's directory is gone, the next check delivers the late
// close (DeadGone), once: the row is a mutation's (DeadOpenRow), so the
// close only ends the hold, and the next sync point clears the row.
TEST_F(DeadConnectionTest, TheLateCloseComesWhenTheConnectionGoes) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  EndConnection(kConnection);
  {
    // Once: the check after it tracks nothing.
    AllLogCapture log;
    fs_->CheckDeadConnections();
    fs_->CheckDeadConnections();
    EXPECT_EQ(log.Count(absl::LogSeverity::kInfo,
                        "every dead connection of this cache is gone"),
              1)
        << log.Dump();
  }
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(Dirty(), Contains(f));
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// A late close at the going that cannot commit (its end of the hold
// refused) keeps the file kept, unknown, and is made again at each
// wake-up, its failure logged once: no held_inodes row outlives its
// keeping.
TEST_F(DeadConnectionTest, AFailedLateCloseAtTheGoingIsMadeAgain) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  EndConnection(kConnection);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_end BEFORE DELETE ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  {
    AllLogCapture log;
    fs_->CheckDeadConnections();
    fs_->CheckDeadConnections();
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                        absl::StrCat("the late close of inode ", f)),
              1)
        << log.Dump();
  }
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_end"), IsOk());
  EXPECT_THAT(ctx_.dead_held, ElementsAre(f));
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// Which connection held which file is not recorded, so the kept files wait
// for the last connection to go: a conservative stand-in for the model's
// single file's dead opens (DeadConnectionMayLive).
TEST_F(DeadConnectionTest, NothingIsClosedUntilTheLastConnectionGoes) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_OK_AND_ASSIGN(DeadConnection first, MakeConnection(kConnection));
  ASSERT_OK_AND_ASSIGN(DeadConnection second, MakeConnection(kOtherConnection));
  StopAndStart("boot", {first, second});
  EndConnection(kConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, ElementsAre(f));
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EndConnection(kOtherConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A dead connection whose number this run's own mount got has gone (a
// live superblock never shares a number): the next check closes the kept
// file, and the held_mounts row of that number, this run's own now, stays.
TEST_F(DeadConnectionTest, ThisRunsOwnNumberEndsTheDeadConnection) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  fs_->NoteOwnConnection(kConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(ElementsAre(kConnection)));
}

// A gone connection whose held_mounts row cannot be deleted (the delete
// refused) is said so at WARNING, and its row stays for the next start to
// look at; the kept files are closed all the same.
TEST_F(DeadConnectionTest, AGoneConnectionWhoseRowStaysStillCloses) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  EndConnection(kConnection);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_forget BEFORE DELETE ON "
                       "held_mounts BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  AllLogCapture log;
  fs_->CheckDeadConnections();
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_forget"), IsOk());
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning,
                absl::StrCat("could not forget FUSE connection ", kConnection)),
      1)
      << log.Dump();
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(ElementsAre(kConnection)));
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A start that keeps no file tracks no connection: no file of the cache
// is open on a dead mount it can see, so their rows go at once, with no
// watch and no look at a later wake-up. A program's mapping alone keeps
// no held_inodes row, so this misses it (the known gap of row F3014).
TEST_F(DeadConnectionTest, AStartThatKeepsNoFileTracksNoConnection) {
  MakeOldFile();
  Start();
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  StopAndStart("boot", {conn});
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(IsEmpty()));
  EXPECT_FALSE(fs_->DeadConnectionEvents().valid());
  EndConnection(kConnection);
  AllLogCapture log;
  fs_->CheckDeadConnections();
  EXPECT_EQ(log.Count(absl::LogSeverity::kInfo, "is gone"), 0) << log.Dump();
}

// After a reboot no connection of an earlier boot lives: a live number is
// another mount's. The start drops every held_mounts row, keeps nothing
// and closes what the last run held as a power loss leaves it.
TEST_F(DeadConnectionTest, AStartAfterARebootTracksNoConnection) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StopAndStart("boot", {});  // Records the boot id.
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_THAT(AddHeldMount(db_, kConnection), IsOk());
  ASSERT_THAT(AddHeldMount(db_, kOtherConnection), IsOk());
  ASSERT_OK_AND_ASSIGN(DeadConnection conn, MakeConnection(kConnection));
  StopAndStart("rebooted", {conn});
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(ListHeldMounts(db_), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_FALSE(fs_->DeadConnectionEvents().valid());
}

// A start that cannot watch its fusectl mount (inotify_init1's EMFILE: the
// per-user instance limit) says so and looks at each wake-up all the same.
TEST_F(DeadConnectionTest, AStartThatCannotWatchStillLooks) {
  MakeOldFile();
  InotifyInitErrno() = EMFILE;
  absl::Cleanup no_failure = [] { InotifyInitErrno() = 0; };
  AllLogCapture log;
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "cannot watch dcfs's fusectl mount"),
            1)
      << log.Dump();
  EXPECT_FALSE(fs_->DeadConnectionEvents().valid());
  EndConnection(kConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A file this run holds when the connection goes is no longer kept, but
// its held_inodes row is now its own hold's, beside the mutation's row the
// start gave it (DeadOpenRow, which only a sync point clears): its last
// release records and ends it.
TEST_F(DeadConnectionTest, AFileThisRunHoldsAtTheGoingEndsAtItsRelease) {
  MakeOldFile();
  ASSERT_OK_AND_ASSIGN(InodeId f, KeepAHeldFile());
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EndConnection(kConnection);
  fs_->CheckDeadConnections();
  EXPECT_THAT(ctx_.dead_held, IsEmpty());
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(CachedAtime(f), BackingAtime(Path("f")));
}

// A stop with a writer left keeps the file's mutation row beside its
// held_inodes row (formal/dcfs_steps.tla, StopKeepsF): the
// dead mount may still write, so the stop is not clean
// (known_bugs/stop_clears_writer_row).
TEST_F(DeadConnectionTest, TheStopKeepsAWritersRow) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EndSession(se_);
  se_ = nullptr;
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  EXPECT_THAT(HeldRow(f), IsHeldRow(false));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
}

// So does one whose writer's held_inodes row DESTROY could not write (its
// insert refused): the mutation row is then all that says the file may
// change, so the stop keeps it and is not clean.
TEST_F(DeadConnectionTest, TheStopKeepsAWritersRowWhoseHoldFailed) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EndSession(se_);
  se_ = nullptr;
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
}

// So does a stop with a reader left whose file a mutation marked
// (StopKeepsF asks for a held_inodes row and a mutation's row, whoever
// holds the file).
TEST_F(DeadConnectionTest, TheStopKeepsAMarkedReadersRow) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  EndSession(se_);
  se_ = nullptr;
  EXPECT_THAT(FinishRun(ctx_), Not(IsOk()));
  EXPECT_THAT(HasMutationMark(ctx_, f), IsOkAndHolds(true));
}

// A CREATE for reading holds the new file as a cold read-only open does:
// its attributes unknown and its held_inodes row with a copy.
TEST_F(AtimeTest, ACreateForReadingHoldsTheFile) {
  Start();
  Created c = Create(kRootInode, "n", O_RDONLY);
  ASSERT_EQ(c.reply.error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, c.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(c.id), IsHeldRow(true));
  EXPECT_EQ(Release(c.id, c.fh).error, 0);
}

// A CREATE for reading whose hold cannot be written (its insert refused)
// fails as a create that reached the backing does (EEXIST, so the kernel
// forgets its negative entry) and keeps no open of the file.
TEST_F(AtimeTest, ACreateForReadingWhoseHoldFailsKeepsNoOpen) {
  Start();
  Passthrough().enabled = true;
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  Created c = Create(kRootInode, "n", O_RDONLY);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  EXPECT_EQ(c.reply.error, -EEXIST);
  ASSERT_OK_AND_ASSIGN(InodeId n, Id("n"));
  EXPECT_FALSE(fs_->HasOpenFiles(n));
  EXPECT_THAT(Passthrough().closed, ::testing::SizeIs(1));
}

// Likewise a cold OPEN for reading whose hold cannot be written: it fails
// with the hold's error and gives its passthrough id back, keeping no open.
TEST_F(AtimeTest, AnOpenForReadingWhoseHoldFailsGivesBackItsId) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  Reply open = Open(f, O_RDONLY).first;
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_held"), IsOk());
  // The refused insert: FAILED_PRECONDITION (StatusToErrno: EBUSY).
  EXPECT_EQ(open.error, -EBUSY);
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_THAT(Passthrough().closed, ElementsAre(Passthrough().next_id - 1));
}

// A removed object (an O_TMPFILE file whose last open was released) held
// only by a read-only open (a cold open of a removed object: no row, so
// no held_inodes row) that gets a name again (a link) gets its row back
// with its attributes unknown (MayStoreUnseen covers the held file:
// formal/dcfs_base.tla, FAttrs) and its held_inodes row, with no copy, in
// the same transaction: a crash then leaves the start the hold to end, so
// a refresh after it is dirty, and the start after a power loss reads the
// backing's access time again.
TEST_F(AtimeTest, ARemovedFileHeldForReadingThatIsLinkedGetsItsHold) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(tmp.id), IsHeldRow(false));
  // Contents and old times behind dcfs, a sync point, then a read.
  AppendToFile(Path("named"), "contents");
  SetTimes(Path("named"), kOldAtimeAgo, kOldMtimeAgo);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  absl::Time before = BackingAtime(Path("named"));
  ReadBacking(Path("named"));
  ASSERT_GT(BackingAtime(Path("named")), before);
  ASSERT_THAT(Restart("boot",
                      [&](Context &ctx) {
                        EXPECT_THAT(RefreshAttrs(ctx, tmp.id), IsOk());
                      }),
              IsOk());
  struct timespec times[2] = {absl::ToTimespec(before),
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Path("named"), times, 0), IsOk());
  ASSERT_THAT(Restart("boot2"), IsOk());
  EXPECT_EQ(CachedAtime(tmp.id), before);
}

// A relinked file held for reading gets its hold's row (above) as an
// open's own, so that the hold ends with it: a writer that joins and
// releases last ends the hold and deletes the row, as for a file never
// removed.
TEST_F(AtimeTest, ARelinkedHeldFileEndsItsHoldAtItsLastRelease) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Release(tmp.id, ro_fh).error, 0);
  ASSERT_EQ(Release(tmp.id, rw_fh).error, 0);
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_FALSE(ctx_.open_files->contains(tmp.id));
}

// A removed object open for writing has a mutation's row standing for its
// hold: a link gives it no held_inodes row.
TEST_F(AtimeTest, ALinkOfARemovedFileHeldByAWriterWritesNoHeldRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(Release(tmp.id, rw_fh).error, 0);
}

// The same with a reader beside the writer: the link writes no row, and
// the writer's leaving the reader writes it (WriterLeavesMarkCode).
TEST_F(AtimeTest, ALinkOfARemovedFileHeldByAWriterAndAReaderWritesNoHeldRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  ASSERT_EQ(Release(tmp.id, rw_fh).error, 0);
  EXPECT_THAT(HeldRow(tmp.id), IsHeldRow(false));
  EXPECT_EQ(Release(tmp.id, ro_fh).error, 0);
}

// A removed object nothing holds gets no held_inodes row from a link.
TEST_F(AtimeTest, ALinkOfARemovedFileHeldByNobodyWritesNoHeldRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A writable open whose phase 1 fails (its dirty insert refused) does not
// end the hold a failed last-release record kept either.
TEST_F(AtimeTest, AWritableOpenWhosePhase1FailsKeepsTheHoldOfAFailedRecord) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_NE(Open(f, O_WRONLY).first.error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_dirty"), IsOk());
  EXPECT_TRUE(ctx_.open_files->contains(f));
}

// Trace A of the third review: a link whose record fails leaves the object
// named; a LOOKUP of the name gives the object its row back (UpsertInode's
// reinstatement) with no open, but the settle cannot read the row (here it
// is corrupted at the lookup's end), so the object stays a removed
// record. A read-only OPEN before the next settle must hold it with its
// held_inodes row: whether there is a row is the row's to say.
TEST_F(AtimeTest, AnOpenOfAnUnsettledReinstatedObjectHoldsItWithItsRow) {
  Start();
  checker_->RecordViolations(true);
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id)) << "settled since";
  EXPECT_THAT(HeldRow(tmp.id), IsHeldRow(false));
  EXPECT_EQ(Release(tmp.id, ro_fh).error, 0);
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
  // (The corrupt row is the checker's finding, recorded; no held-row one.)
  EXPECT_THAT(checker_->violations(), Not(Contains(HasSubstr("held-row"))));
}

// Trace B: a removed object held for reading gets its row (and its hold's)
// back from a LOOKUP's reinstatement whose settle cannot read the row, as
// above; its last RELEASE, before the next settle, then ends the hold and
// its held_inodes row, as for any file.
TEST_F(AtimeTest, AReleaseOfAnUnsettledReinstatedObjectEndsItsHold) {
  Start();
  checker_->RecordViolations(true);  // The corrupt row, a finding.
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  std::unique_ptr<AtLookupEnd> corrupt = CorruptRowAtLookupEnd(tmp.id);
  Lookup(kRootInode, "named");
  observers_->Remove(corrupt.get());
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "the settle failed";
  RepairRows();
  ASSERT_THAT(HeldRow(tmp.id), IsHeldRow(false));
  ASSERT_EQ(Release(tmp.id, ro_fh).error, 0);
  EXPECT_THAT(HeldRow(tmp.id), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// Finding 4: DESTROY with a removed object held for reading that a link
// named but could not record: DESTROY's record of the name gives it its
// row back while the dead mount still holds it, so its attributes stay
// unknown and its hold keeps its held_inodes row for the next start.
TEST_F(AtimeTest, DestroyKeepsTheHoldOfANamedRemovedObject) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  ASSERT_EQ(Open(tmp.id, O_RDONLY).first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_row BEFORE INSERT ON "
                       "inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  Link(tmp.id, kRootInode, "named");
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_row"), IsOk());
  EndSession(se_);
  se_ = nullptr;
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(HeldRow(tmp.id), IsHeldRow(false));
}

// Finding 2 (main's): an object written while removed, whose writer was
// released before the link (a MAP_SHARED mapping of it may still store),
// is a written file once linked: its attributes stay unknown past its
// reader's last release, until its last FORGET reconciles them.
TEST_F(AtimeTest, AnObjectWrittenWhileRemovedStaysUnknownAfterItsLink) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Now a removed object.
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(Release(tmp.id, rw_fh).error, 0);
  ASSERT_EQ(Link(tmp.id, kRootInode, "named").error, 0);
  ASSERT_EQ(Release(tmp.id, ro_fh).error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
}

// A failed open does not end a hold whose last release could not record
// (the release put the file back in the hold): only a record ends it.
TEST_F(AtimeTest, AFailedOpenKeepsTheHoldOfAFailedRecord) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_dirty"), IsOk());
  // chattr +i behind dcfs: the writable open fails its open-time check
  // (EPERM), before any phase 1.
  auto set_immutable = [&](bool on) {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
    int flags = 0;
    ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags), IsOk());
    flags = on ? (flags | FS_IMMUTABLE_FL) : (flags & ~FS_IMMUTABLE_FL);
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags), IsOk());
  };
  set_immutable(true);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  set_immutable(false);
  ASSERT_THAT(RefreshAttrs(ctx_, f), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// The start ends a hold whose file has a mutation's dirty row (a chmod
// while it was held) without touching that row: it stays a mutation's,
// with its seq (the late close of a mutation's row only ends the hold).
TEST_F(AtimeTest, TheStartKeepsAHeldFilesMutationRow) {
  MakeOldFile();
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Chmod(f, 0600).error, 0);
  auto row = [&]() -> absl::StatusOr<std::pair<int64_t, int64_t>> {
    absl::StatusOr<sqlite3::Statement *> stmt =
        db_.Prepared("SELECT atime_only, seq FROM dirty WHERE inode = ?");
    if (!stmt.ok()) return stmt.status();
    absl::Cleanup reset = [&stmt] { (*stmt)->Reset().IgnoreError(); };
    if (absl::Status bound = (*stmt)->Bind(1, f); !bound.ok()) return bound;
    absl::StatusOr<bool> found = (*stmt)->Step();
    if (!found.ok()) return found.status();
    if (!*found) return absl::NotFoundError("no dirty row");
    return std::pair<int64_t, int64_t>((*stmt)->Column<int64_t>(0),
                                       (*stmt)->Column<int64_t>(1));
  };
  ASSERT_OK_AND_ASSIGN(auto before, row());
  ASSERT_EQ(before.first, 0) << "a mutation's row";
  AttrsAtTheProbesEnd at_probe(f);
  observers_->Add(&at_probe);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&at_probe);
  EXPECT_THAT(row(), IsOkAndHolds(before));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  // Nothing recorded by the late close: the recovery's unknown row stands
  // to the probe's end (the start's re-read reads it after).
  EXPECT_THAT(at_probe.valid, ::testing::Optional(false));
}

// After a crash, an atime-only row (a file only read) makes its attributes
// unknown and nothing else: its names, xattrs and the listing it is in
// stay, and the start does not probe it. The start's re-read then reads the
// attributes again.
TEST_F(AtimeTest, RecoveryOfAnAtimeOnlyRowForgetsOnlyItsAttributes) {
  MakeOldFile();
  const uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Getxattr(f, "user.k").error, 0);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(Dirty(), ElementsAre(f));
  AttrsAtTheProbesEnd at_probe(f);
  observers_->Add(&at_probe);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&at_probe);
  EXPECT_THAT(at_probe.valid, ::testing::Optional(false));
  EXPECT_THAT(GetAttr(ctx_, f), IsOkAndHolds(Field(&CachedAttr::valid, true)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)))
      << "its name";
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true))
      << "the listing it is in";
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(::testing::Optional(::testing::Eq("v"))))
      << "its xattrs";
}

// On a noatime mount a listing stamps nothing.
TEST_F(AtimeTest, ReaddirOnANoatimeMountStampsNothing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  RemountSource(MS_NOATIME);
  Start();
  ASSERT_EQ(ctx_.atime, AtimePolicy::kNever);
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  const absl::Time listed = CachedAtime(d);
  ASSERT_THAT(List(d, false), IsOk());
  EXPECT_EQ(CachedAtime(d), listed);
}

// Today's numbers (steps per entry, and per listing), measured with
// RecordProperty below; lowering them after a reduction is welcome.
// (In tenths: steps * 10 <= per_entry * n + fixed.)
constexpr int64_t kReaddirStepsPerEntry = 13;      // measured 1.12 to 1.28
constexpr int64_t kReaddirplusStepsPerEntry = 13;  // measured 1.22 to 1.31
constexpr int64_t kReaddirStepsFixed = 100;

// Logging is initialized for the whole run, before any test (initializing
// per test would change what later tests print).
const bool kLogInitialized = (absl::InitializeLog(), true);

// --- readdir work counting (step N4) ----------------------------------------
//
// A listing of N cached entries costs SQLite steps linear in N: counting
// them replaces the wall-clock budget that failed under load. The bounds
// are today's numbers (steps <= a * N + b); a listing that re-checks
// completeness or re-reads attributes per entry, or one that rescans the
// directory from the start on every reply, exceeds them (and the 1000-entry
// case exceeds ten times the 100-entry one).

class ReaddirWorkTest : public DirCacheFSTest {
 protected:
  // The whole listing of `dir` through replies of `reply_size` bytes (each
  // resuming at the last entry's offset), as the kernel reads it; returns
  // the names without "." and "..".
  std::vector<std::string> ListAll(InodeId dir, bool plus,
                                   uint32_t reply_size = 4096) {
    std::vector<std::string> names;
    uint64_t off = 0;
    while (true) {
      struct fuse_read_in in = {};
      in.offset = off;
      in.size = reply_size;
      std::string body;
      AppendBytes(body, in);
      Reply reply = Send(plus ? FUSE_READDIRPLUS : FUSE_READDIR,
                         static_cast<uint64_t>(dir), body);
      EXPECT_EQ(reply.error, 0);
      if (reply.error != 0 || reply.payload.empty()) break;
      const std::string &p = reply.payload;
      size_t pos = 0;
      while (pos < p.size()) {
        const size_t at =
            plus ? pos + offsetof(struct fuse_direntplus, dirent) : pos;
        struct fuse_dirent d{};
        std::memcpy(&d, p.data() + at, FUSE_NAME_OFFSET);
        std::string name = p.substr(at + FUSE_NAME_OFFSET, d.namelen);
        if (name != "." && name != "..") names.push_back(std::move(name));
        off = d.off;
        pos += plus ? FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + d.namelen)
                    : FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + d.namelen);
      }
    }
    return names;
  }

  // Steps of one warm full listing of a directory of `n` entries.
  void WarmListingSteps(int n, bool plus, int64_t *steps) {
    EXPECT_THAT(BackingMkdirat(DirFd::Cwd(), Path("many"), 0755), IsOk());
    for (int i = 0; i < n; ++i) {
      WriteFile(Path(absl::StrFormat("many/file-%05d", i)));
    }
    Start();
    ASSERT_OK_AND_ASSIGN(InodeId many, Id("many"));
    // Cold: the first listing populates the cache.
    EXPECT_EQ(ListAll(many, plus).size(), static_cast<size_t>(n));
    counter_.Reset();
    EXPECT_EQ(ListAll(many, plus).size(), static_cast<size_t>(n));
    *steps = counter_.counts().steps;
    std::cerr << "READDIR-STEPS " << (plus ? "plus" : "plain") << " n=" << n
              << " steps=" << *steps << "\n";
  }
};

TEST_F(ReaddirWorkTest, WarmReaddirStepsAreLinearInTheEntries) {
  int64_t steps = 0;
  WarmListingSteps(100, /*plus=*/false, &steps);
  RecordProperty("steps_100", steps);
  EXPECT_LE(steps * 10, kReaddirStepsPerEntry * 100 + kReaddirStepsFixed);
}

TEST_F(ReaddirWorkTest, WarmReaddirplusStepsAreLinearInTheEntries) {
  int64_t steps = 0;
  WarmListingSteps(100, /*plus=*/true, &steps);
  RecordProperty("steps_100", steps);
  EXPECT_LE(steps * 10, kReaddirplusStepsPerEntry * 100 + kReaddirStepsFixed);
}

TEST_F(ReaddirWorkTest, ThousandEntriesAreLinearToo) {
  int64_t steps = 0;
  WarmListingSteps(1000, /*plus=*/false, &steps);
  RecordProperty("steps_1000", steps);
  EXPECT_LE(steps * 10, kReaddirStepsPerEntry * 1000 + kReaddirStepsFixed);
}

TEST_F(ReaddirWorkTest, ThousandEntriesPlusAreLinearToo) {
  int64_t steps = 0;
  WarmListingSteps(1000, /*plus=*/true, &steps);
  RecordProperty("steps_1000", steps);
  EXPECT_LE(steps * 10, kReaddirplusStepsPerEntry * 1000 + kReaddirStepsFixed);
}

// --- the injected clock (step 26.10) ----------------------------------------
//
// DirCacheFS reads the time only through Context::clock: the periodic sync
// point and relatime at read-open. A SimulatedClock makes both deterministic.

class ClockTest : public DirCacheFSTest {
 protected:
  // The kernel's default period, and an expiry of zero, so that every
  // dirty row drives the periodic sync point (the tests of the expiry set
  // their own).
  void SetUp() override {
    DirCacheFSTest::SetUp();
    ctx_.clock = &clock_;
    ctx_.writeback = {.period = WritebackSettings::kKernelPeriod,
                      .expiry = absl::ZeroDuration()};
  }

  // An empty request, at which the periodic sync point is considered.
  void Tick() {
    struct fuse_getattr_in in = {};
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(Send(FUSE_GETATTR, static_cast<uint64_t>(kRootInode), body).error,
              0);
  }

  // The access time in `id`'s row, current or not (a recovered row keeps
  // its last one as a hint).
  absl::Time RowAtime(InodeId id) {
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
    EXPECT_THAT(attr,
                IsOkAndHolds(Field(&CachedAttr::times, Ne(std::nullopt))));
    if (!attr.ok() || !attr->times.has_value()) return absl::InfinitePast();
    return attr->times->atime;
  }

  absl::SimulatedClock clock_{absl::FromUnixSeconds(1'800'000'000)};
};

// The periodic sync point runs once the interval has elapsed on the
// injected clock, not before, and exactly once; a descriptor held for a
// written file survives it (the FORGET after it still re-reads through the
// held descriptor).
TEST_F(ClockTest, PeriodicSyncPointFollowsTheInjectedClock) {
  WriteFile(Path("f"));
  Start();
  int syncs = 0;
  SyncfsHook() = [&] { ++syncs; };
  // A LOOKUP, not Id(): the FORGET below must forget a lookup the kernel
  // was handed (the invariant checks' lookup-count, step 26.2).
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);  // written, held
  ASSERT_THAT(Dirty(), Contains(f));
  ASSERT_EQ(syncs, 0);

  clock_.AdvanceTime(absl::Seconds(4));
  Tick();
  EXPECT_EQ(syncs, 0) << "before the interval has elapsed";

  clock_.AdvanceTime(absl::Seconds(2));
  Tick();
  EXPECT_EQ(syncs, 1) << "once, after it";
  Tick();
  EXPECT_EQ(syncs, 1) << "not again until another interval has elapsed";

  // The held descriptor is unchanged across the sync point.
  AppendToFile(Path("f"), "after");
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_size, 5);
}

// A sync point reads none of the dirty set's rows before its syncfs
// (docs/rules/design/bounded-memory.md): what it may clear afterwards is
// told by one number (the dirty table's clock at BeginSync), so a backing
// that cannot be synced, whose dirty set grows at every sync point, costs
// each attempt the same (row F150). Two failing sync points with 100 and
// with 1000 dirty rows make the same SQLite steps. The rows are marks
// alone (MarkDirty: a row may outlive its inode), and the line the first
// failure logs (with its count) comes before both, a minute apart.
TEST_F(ClockTest, AFailedSyncPointCostsTheSameWhateverTheDirtySetsSize) {
  Start();
  // Ids no inode has: past any this test's few files get.
  constexpr int64_t kFirst = int64_t{1} << 30;
  constexpr int64_t kFew = 100;
  constexpr int64_t kMany = 1000;
  auto mark = [this](int64_t from, int64_t to) {
    std::vector<InodeId> ids;
    for (int64_t id = from; id < to; ++id) ids.push_back(id);
    ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
  };
  mark(kFirst, kFirst + kFew);
  StatvfsReadOnly() = true;
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();  // The first failure, logged.
  ASSERT_THAT(Dirty(), testing::SizeIs(testing::Ge(kFew)));

  auto failed_sync_steps = [this] {
    clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
    counter_.Reset();
    Tick();
    return counter_.counts().steps;
  };
  int64_t with_few = failed_sync_steps();
  mark(kFirst + kFew, kFirst + kMany);
  int64_t with_many = failed_sync_steps();
  StatvfsReadOnly() = false;
  EXPECT_EQ(with_many, with_few);
}

// The periodic sync point that a mutation's dirty row drives also makes the
// cache durable (its WAL fsynced), so the commits since the last durable
// point stop depending on SQLite's autocheckpoint to become durable.
TEST_F(ClockTest, PeriodicSyncPointMakesTheCacheDurable) {
  Start();
  // Recorded: the one scenario whose traces take Trace.tla's T_ArriveSync,
  // T_SyncClearDirty and T_CacheDurable through a request's sync point
  // (the others call SyncBacking, which has no durable point).
  StartTrace();
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  ASSERT_THAT(Dirty(), Contains(d));
  counter_.Reset();

  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_THAT(Dirty(), ::testing::IsEmpty()) << "the sync point ran";
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "and made the cache durable";
}

// The opcodes dcfs serves no operation for (fuse_wire's UnsupportedRequest:
// here FUSE_POLL, and an opcode this protocol does not know) are answered
// ENOSYS, as libfuse answered the ops dcfs did not fill: no sync point,
// though one is due, and no request frame begins.
TEST_F(ClockTest, AnUnsupportedOpcodeIsAnsweredEnosysAndRunsNothing) {
  Start();
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  ASSERT_THAT(Dirty(), Contains(d));
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  // chosen: an opcode above every one the protocol names.
  constexpr uint32_t kUnknownOpcode = 9999;
  EXPECT_EQ(Send(FUSE_POLL, static_cast<uint64_t>(kRootInode), "").error,
            -ENOSYS);
  EXPECT_EQ(Send(kUnknownOpcode, static_cast<uint64_t>(kRootInode), "").error,
            -ENOSYS);
  observers_->Remove(&recorder);
  EXPECT_THAT(recorder.checked, ::testing::IsEmpty());
  EXPECT_THAT(recorder.begun, ::testing::IsEmpty());
  EXPECT_THAT(Dirty(), Contains(d)) << "no sync point ran";
}

// An ENOSYS the kernel no longer waits for (its write fails with ENOENT:
// the request was interrupted, or the connection aborted) is no failure of
// dcfs: no ERROR, as for any other reply (ReplyFailureAndLogIfNotOk).
TEST_F(DirCacheFSTest, AnUnsupportedOpcodesReplyNobodyWaitsForLogsNoError) {
  Start();
  AllLogCapture log;
  fail_next_reply_ = ENOENT;
  EXPECT_EQ(Send(FUSE_POLL, static_cast<uint64_t>(kRootInode), "").error,
            -ENOSYS);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
}

// SessionLoop hands no INIT or DESTROY (libfuse's) and no INTERRUPT (its
// own) to the dispatcher. One handed on all the same is dcfs's bug: logged
// at ERROR, and answered as any internal error is (ELIBBAD: StatusToErrno),
// so that no caller waits on it.
TEST_F(DirCacheFSTest, TheDispatcherAnswersASessionsOwnMessageAsABug) {
  Start();
  // The error of the last reply written to it.
  class LastError final : public ReplySink {
   public:
    absl::Status Write(std::span<const struct iovec> parts) override {
      struct fuse_out_header out{};
      std::memcpy(&out, parts[0].iov_base, sizeof(out));
      error = out.error;
      return absl::OkStatus();
    }
    int error = 0;
  };
  FuseDispatch dispatch(*fs_);
  AllLogCapture log;
  std::pair<uint32_t, RequestBody> own[] = {
      {FUSE_INIT, InitRequest{}},
      {FUSE_DESTROY, DestroyRequest{}},
      {FUSE_INTERRUPT, InterruptRequest{}}};
  for (const auto &[opcode, body] : own) {
    SCOPED_TRACE(opcode);
    LastError sink;
    dispatch.Serve(
        {.header = {.opcode = opcode, .unique = NextUnique()}, .body = body},
        sink);
    EXPECT_EQ(sink.error, -StatusToErrno(absl::InternalError("a bug")));
  }
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "reached the dispatcher"),
            static_cast<int>(std::size(own)))
      << log.Dump();
}

// A request on a name dcfs.mountpoints names, with nothing mounted over it,
// reaches DirCacheFS::ServeMountpoint through the dispatcher: one its
// handler answers (STATFS) runs that handler, and a change is refused.
TEST_F(DirCacheFSTest, ARequestOnAMountpointIsServedAsItsEmptyDirectory) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  ctx_.mountpoints.names.insert("mp");
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  uint64_t mp = entry.nodeid;
  EXPECT_EQ(Send(FUSE_STATFS, mp, "").error, 0);
  EXPECT_EQ(Mkdir(static_cast<InodeId>(mp), "x").first.error, -EROFS);
}

// The argument an FS_IOC_SETFLAGS carries to the request's protocol event
// (ProtocolRequest::ioctl_arg) is its input's int, and 0 for an input too
// short to hold one (none the kernel sends: the command's size is fixed).
TEST_F(DirCacheFSTest, ASetflagsArgumentIsItsInputsIntOrNone) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  class IoctlArgs final : public ProtocolEvents {
   public:
    void RequestBegin(Context &, const ProtocolRequest &request) override {
      if (request.op == Op::kIoctl) args.push_back(request.ioctl_arg);
    }
    std::vector<int> args;
  };
  IoctlArgs recorded;
  observers_->Add(&recorded);
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  std::string whole(reinterpret_cast<const char *>(&flags), sizeof(flags));
  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, whole, 0).error, 0);
  // chosen: one byte, short of an int, and not 0, so that a read of it
  // would show (FS_SECRM_FL, which the backing may keep or refuse).
  Ioctl(f, FS_IOC_SETFLAGS, std::string(1, '\1'), 0);
  observers_->Remove(&recorded);
  // The flags as they were, whatever the backing made of the short set.
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
  EXPECT_THAT(recorded.args, ElementsAre(flags, 0));
}

// With no dirty row, commits alone (a fill) drive the durable point, once an
// interval has passed since the last sync point, and with no backing
// syscall; with no commit since the last durable point, there is none. A
// periodic sync point with nothing to do still restarts the interval.
TEST_F(ClockTest, CommitsAloneDriveThePeriodicDurablePoint) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  WriteFile(Path("f"));
  Start();
  // A sync point now: the start's commits durable, nothing dirty.
  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  counter_.Reset();

  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "no commit since the last durable point";

  auto [lookup, entry] = Lookup(kRootInode, "f");  // A fill: root's listing.
  ASSERT_EQ(lookup.error, 0);
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  clock_.AdvanceTime(absl::Seconds(4));
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "before the interval has elapsed";
  clock_.AdvanceTime(absl::Seconds(1));
  counter_.Reset();
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "the fill's commit, once the interval has elapsed";
  EXPECT_EQ(counter_.counts().backing_calls, 0)
      << "a durable point alone reaches no backing filesystem";

  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "not again without another commit";
  auto [dir_lookup, dir_entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(dir_lookup.error, 0);
  auto [fill, fill_entry] =  // Another fill: d's listing.
      Lookup(static_cast<InodeId>(dir_entry.nodeid), "x");
  ASSERT_EQ(fill.error, 0);
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "nor within an interval of the last sync point, which had nothing "
         "to do";
}

// Records the replies, the sync points' syncfs and the cache's durable
// points, in order.
class ReplyAndDurableOrder : public ProtocolEvents {
 public:
  void Replied(Context &, int) override { order.emplace_back("reply"); }
  void SyncfsStarting(Context &) override { order.emplace_back("syncfs"); }
  void CacheMadeDurable(Context &) override { order.emplace_back("durable"); }
  std::vector<std::string> order;
};

// An FSYNC or FSYNCDIR is a sync point that runs no syncfs (step 25.28b): it
// makes durable what the backing filesystem's fsync does and the cache,
// before its reply, with no syncfs; the dirty set stays, and the periodic
// sync point keeps its cadence (an fsync does not restart the interval).
TEST_F(ClockTest, FsyncAndFsyncdirMakeTheCacheDurableBeforeTheReply) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);  // f's row: dirty
  ASSERT_EQ(open.error, 0);
  auto [mkdir, d] = Mkdir(kRootInode, "d");  // the root's and d's rows
  ASSERT_EQ(mkdir.error, 0);
  ReplyAndDurableOrder order;
  observers_->Add(&order);
  clock_.AdvanceTime(absl::Seconds(4));

  ASSERT_EQ(Fsync(f, fh).error, 0);
  EXPECT_THAT(order.order, ElementsAre("durable", "reply")) << "FSYNC";
  ASSERT_EQ(Mkdir(d, "e").first.error, 0);
  order.order.clear();
  ASSERT_EQ(Fsyncdir(d).error, 0);
  EXPECT_THAT(order.order, ElementsAre("durable", "reply")) << "FSYNCDIR";
  EXPECT_THAT(Dirty(), ::testing::IsSupersetOf({kRootInode, f, d}))
      << "no syncfs: the dirty set stays";

  clock_.AdvanceTime(absl::Seconds(1));
  order.order.clear();
  Tick();
  EXPECT_THAT(order.order, ElementsAre("syncfs", "reply", "durable"))
      << "the periodic sync point, an interval after the last one";
  observers_->Remove(&order);
  ASSERT_EQ(Release(f, fh).error, 0);
}

// An FSYNC with nothing committed since the last durable point fsyncs no WAL:
// the durable point is skipped, not repeated.
TEST_F(ClockTest, FsyncWithNothingCommittedLeavesTheCacheAlone) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Fsync(f, fh).error, 0);
  counter_.Reset();
  ASSERT_EQ(Fsync(f, fh).error, 0);
  EXPECT_EQ(counter_.counts().cache_durable_points, 0);
  ASSERT_EQ(Fsyncdir(kRootInode).error, 0);
  EXPECT_EQ(counter_.counts().cache_durable_points, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
}

// An FSYNC or FSYNCDIR whose durable point fails (the WAL's fsync: an I/O
// error of the cache disk) replies EIO: what dcfs cached about the file may
// not survive a power loss. Nothing marked the commits durable, and no
// later durable point can (DirCacheFS::FinishSyncPoint says why; row
// F1581): every later FSYNC and FSYNCDIR replies EIO too, though the WAL's
// fsync would return 0.
TEST_F(ClockTest, FailedDurablePointFailsTheFsync) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("gone"), 0755), IsOk());
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  auto [gone_lookup, gone_entry] = Lookup(kRootInode, "gone");
  ASSERT_EQ(gone_lookup.error, 0);
  const InodeId gone = static_cast<InodeId>(gone_entry.nodeid);
  std::string rmdir = "gone";
  rmdir.push_back('\0');
  ASSERT_EQ(Send(FUSE_RMDIR, kRootInode, rmdir).error, 0);  // removed
  ASSERT_EQ(Opendir(gone).error, 0);
  struct Case {
    std::string_view what;
    absl::AnyInvocable<Reply()> send;
  };
  Case cases[] = {
      {.what = "FSYNC", .send = [&] { return Fsync(f, fh); }},
      {.what = "FSYNCDIR", .send = [&] { return Fsyncdir(kRootInode); }},
      {.what = "FSYNCDIR of a removed directory",
       .send = [&] { return Fsyncdir(gone); }},
  };
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0) << "a commit";
  counter_.Reset();
  FsyncFailsFor() = WalInode();
  EXPECT_EQ(cases[0].send().error, -EIO) << cases[0].what;
  FsyncFailsFor() = 0;
  for (Case &c : cases) {
    ASSERT_EQ(Mkdir(kRootInode, c.what).first.error, 0) << "a commit";
    EXPECT_EQ(c.send().error, -EIO) << c.what << ", after the failure";
  }
  EXPECT_EQ(counter_.counts().cache_durable_points, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
}

// A read of the cache database that its filesystem refuses (ext4 after an
// error under errors=remount-ro on Linux 6.6 to 6.14, which shuts the
// filesystem down: fs/ext4/super.c:704, Linux v6.12) reaches the caller as
// the cache disk's EIO, as a failed write does, although SQLite reports it
// as a corrupt database: its unix VFS turns a pread's EIO into
// SQLITE_CORRUPT. The invariant checks that could not read the database
// find no violation.
TEST_F(DirCacheFSTest, RefusedCacheReadIsEio) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  checker_->RecordViolations(true);
  PreadFailsFor() = {DbInode(), WalInode()};
  // The pages the requests so far read are in SQLite's cache: drop them, as
  // SQLite itself does after a failed commit, so that the next request
  // reads.
  sqlite3_db_release_memory(db_.Get());

  EXPECT_EQ(Lookup(kRootInode, "d").first.error, -EIO);

  PreadFailsFor().clear();
  EXPECT_THAT(checker_->violations(), ::testing::IsEmpty());
}

// The request whose sync point it is does not wait for the durable point:
// it runs after the reply of the request whose start ran the periodic sync
// point, before the next request is served.
TEST_F(ClockTest, ThePeriodicDurablePointComesAfterTheReply) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ReplyAndDurableOrder order;
  observers_->Add(&order);
  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_THAT(order.order, ElementsAre("syncfs", "reply", "durable"));
  observers_->Remove(&order);
}

// A copy that cannot be read (a corrupt held_inodes row: here a
// nanosecond count out of range) is no copy: the last release marks the
// row, ends the hold, and says so at WARNING.
TEST_F(AtimeTest, ALastReleaseWhoseCopyCannotBeReadIsNotClean) {
  MakeOldFile();
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(HeldRow(f), IsHeldRow(true));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE held_inodes SET atime_ns = "
                                    "2000000000 WHERE inode = ",
                                    f)),
              IsOk());
  AllLogCapture log;
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not read the copy"),
            1)
      << log.Dump();
}

// Sets the global verbosity (--v) for the test's scope.
class ScopedVerbosity {
 public:
  explicit ScopedVerbosity(int level)
      : saved_(absl::SetGlobalVLogLevel(level)) {}
  ScopedVerbosity(const ScopedVerbosity &) = delete;
  ScopedVerbosity &operator=(const ScopedVerbosity &) = delete;
  ScopedVerbosity(ScopedVerbosity &&) = delete;
  ScopedVerbosity &operator=(ScopedVerbosity &&) = delete;
  ~ScopedVerbosity() { absl::SetGlobalVLogLevel(saved_); }

 private:
  int saved_;
};

// DCFS_IOC_SYNC (dcfs/dcfs_ioctl.h; row F1643): a sync point now, for any
// caller and on any node, from a 32-bit caller too: the backing synced, the
// dirty set cleared, the reply 0 only after.
TEST_F(DirCacheFSTest, TheSyncIoctlIsASyncPointForAnyCaller) {
  Start();
  AllLogCapture log;
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_THAT(Dirty(), Not(IsEmpty()));
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR, kNoCapsUid,
                  kNoCapsUid)
                .error,
            0);
  EXPECT_THAT(Dirty(), IsEmpty());
  ASSERT_EQ(Mkdir(kRootInode, "e").first.error, 0);
  EXPECT_EQ(
      Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR | FUSE_IOCTL_COMPAT)
          .error,
      0);
  EXPECT_THAT(Dirty(), IsEmpty());
  // Quiet at INFO: a program may ask any number of times. The line is
  // there at --v=1.
  EXPECT_EQ(log.Count(absl::LogSeverity::kInfo, "sync point: cleared"), 0)
      << log.Dump();
  ScopedVerbosity verbose(1);
  ASSERT_EQ(Mkdir(kRootInode, "f").first.error, 0);
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kInfo, "sync point: cleared"), 1)
      << log.Dump();
}

// The cache's durable point failing under the ioctl (the WAL's fsync: an
// I/O error of the cache disk) is answered EIO and logged at once, as a
// periodic one's is (FinishSyncPoint).
TEST_F(DirCacheFSTest, TheSyncIoctlLogsAFailedDurablePoint) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  AllLogCapture log;
  FsyncFailsFor() = WalInode();
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error, -EIO);
  FsyncFailsFor() = 0;
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kError, "fsync of the cache's WAL failed"),
      1)
      << log.Dump();
}

// A sync point that fails answers its errno, and keeps the dirty set: here
// a backing that went read-only during the run (SyncfsMadeDurable). Its
// warning is the periodic point's, once while it fails the same way.
TEST_F(DirCacheFSTest, TheSyncIoctlAnswersAFailedSync) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  std::vector<InodeId> dirty = Dirty();
  ASSERT_THAT(dirty, Not(IsEmpty()));
  AllLogCapture log;
  StatvfsReadOnly() = true;
  for (int i = 0; i < 2; ++i) {
    EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error,
              -EROFS);
  }
  StatvfsReadOnly() = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "periodic sync of the backing filesystems failed"),
            1)
      << log.Dump();
  EXPECT_THAT(Dirty(), ::testing::UnorderedElementsAreArray(dirty));
}

// A reply to the ioctl the kernel no longer waits for (its write fails with
// ENOENT: the request was interrupted, or the connection aborted) is no
// failure of dcfs: no ERROR, whether the sync point succeeded or failed, as
// for any other reply (FuseRequest::ReplyFailureAndLogIfNotOk).
TEST_F(DirCacheFSTest, TheSyncIoctlsReplyNobodyWaitsForLogsNoError) {
  Start();
  AllLogCapture log;
  fail_next_reply_ = ENOENT;
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error, 0);
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  StatvfsReadOnly() = true;
  fail_next_reply_ = ENOENT;
  EXPECT_EQ(Ioctl(kRootInode, kDcfsIocSync, "", 0, FUSE_IOCTL_DIR).error,
            -EROFS);
  StatvfsReadOnly() = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
}

// A periodic sync point that fails says how many dirty rows it keeps and
// how long the backing has gone without a sync point that succeeded, at
// most once a minute while sync points keep failing (row F150), so that a
// backing that cannot be made durable is seen without a line every period.
// The first failure after a success is logged whatever the minute, and so
// is one whose errno differs from the last line's (fault_shutdown_test's
// read-only case reads the second cause from the log). The backing's
// read-only mark, or a failing fsync of its root, makes each sync point
// fail (SyncfsMadeDurable).
TEST_F(ClockTest, AFailingSyncPointIsWarnedOnceAMinuteWithItsDirtyRows) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  std::string rows = absl::StrCat("keeping ", Dirty().size(), " dirty");
  AllLogCapture log;
  constexpr std::string_view kFailed = "periodic sync of the backing";
  StatvfsReadOnly() = true;

  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 1) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, rows), 1) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "no sync point has succeeded since the start 5s ago"),
            1)
      << log.Dump();

  // A sync point not due (the expiry raised past the rows' age, as a
  // sysctl write does) is no success: failing again within the minute
  // logs no line.
  ctx_.writeback.expiry = absl::Hours(1);
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  ctx_.writeback.expiry = absl::ZeroDuration();
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 1) << log.Dump();

  clock_.AdvanceTime(absl::Minutes(1));
  Tick();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 2) << log.Dump();

  // A failure of another errno within the minute is new: logged; the same
  // one again is not. The source's fsync after its syncfs fails now.
  StatvfsReadOnly() = false;
  ctx_.syncfs_fails_if_stopped = false;
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 3) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "refuses an fsync"), 1)
      << log.Dump();
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 3) << log.Dump();
  FsyncFailsFor() = 0;

  // A success, then a failure within the minute of the last line: logged,
  // with the success's age.
  StatvfsReadOnly() = false;
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  ASSERT_THAT(Dirty(), IsEmpty());
  ASSERT_EQ(Mkdir(kRootInode, "e").first.error, 0);
  StatvfsReadOnly() = true;
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  StatvfsReadOnly() = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, kFailed), 4) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "the last sync point that succeeded was 5s ago"),
            1)
      << log.Dump();
}

// A stub whose row cannot be read (a stored birth time with nanoseconds of a
// second or more, which GetSubvolume refuses) is refused like any other stub:
// the request gets ENOTSUP, and the log names the stub as unreadable, not
// gone.
TEST_F(DirCacheFSTest, AStubWhoseRowCannotBeReadIsStillRefused) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE subvolumes SET btime_ns = ",
                                    kNanosPerSecond, " WHERE id = ", stub)),
              IsOk());
  AllLogCapture log;
  EXPECT_EQ(Mkdir(stub, "x").first.error, -ENOTSUP);
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kError,
                "refusing mkdir on or inside the boundary stub (unreadable)"),
      1)
      << log.Dump();
}

constexpr uint32_t kNotATimeNanoseconds = kNanosPerSecond;
constexpr mode_t kDirMode = 0755;
constexpr uint32_t kReaddirBufferBytes = 64 * 1024;

// A backing statx whose modification time is no time (a nanosecond field of
// a second or more): the getattr replies it as the backing reported it, with
// no attribute timeout so the kernel asks again, logs a warning naming the
// inode, the field and the raw value, and leaves the row unknown: nothing of
// the statx is cached.
TEST_F(DirCacheFSTest, ABackingStatxWithANotATimeIsRepliedAsReportedUncached) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f));
  ASSERT_TRUE(before.valid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  struct fuse_getattr_in in = {};
  std::string body;
  AppendBytes(body, in);
  Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(f), body);
  ASSERT_EQ(reply.error, 0);
  struct fuse_attr_out out{};
  ASSERT_GE(reply.payload.size(), sizeof(out));
  std::memcpy(&out, reply.payload.data(), sizeof(out));
  EXPECT_EQ(out.attr.mtimensec, kNotATimeNanoseconds) << "as reported";
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr_valid_nsec, 0u);
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("inode ", f, ": the backing reports")),
            0)
      << log.Dump();
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning, "mtime"), 0) << log.Dump();
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning, "1000000000"), 0)
      << log.Dump();
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid) << "nothing cached";
  // Asked again, and a good statx is cached and replied with a timeout.
  NotATime().mtime = false;
  EXPECT_EQ(Getattr(f).first.error, 0);
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  // A statx that fails answers its failure.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  StatxFailure() = EIO;
  EXPECT_EQ(Getattr(f).first.error, -EIO);
}

// LOOKUP replies an entry for a name whose statx has a time that is no time
// as reported, with no attribute timeout, as a GETATTR does.
TEST_F(DirCacheFSTest, ALookupWithANotATimeRepliesAsReportedUncached) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  NotATime().mtime = true;
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.mtimensec, kNotATimeNanoseconds);
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);

  // READDIRPLUS: its entries are replied the same way.
  struct fuse_read_in in = {};
  in.size = kReaddirBufferBytes;
  std::string body;
  AppendBytes(body, in);
  Reply plus = Send(FUSE_READDIRPLUS, static_cast<uint64_t>(kRootInode), body);
  ASSERT_EQ(plus.error, 0);
  size_t pos = 0;
  int seen = 0;
  while (pos + sizeof(struct fuse_direntplus) <= plus.payload.size()) {
    struct fuse_direntplus entry_plus{};
    std::memcpy(&entry_plus, plus.payload.data() + pos, sizeof(entry_plus));
    std::string name = plus.payload.substr(pos + FUSE_NAME_OFFSET_DIRENTPLUS,
                                           entry_plus.dirent.namelen);
    pos += FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS +
                             entry_plus.dirent.namelen);
    if (name != "g") continue;
    ++seen;
    EXPECT_EQ(entry_plus.entry_out.attr.mtimensec, kNotATimeNanoseconds);
    EXPECT_EQ(entry_plus.entry_out.attr_valid, 0u);
    EXPECT_EQ(entry_plus.entry_out.attr_valid_nsec, 0u);
  }
  EXPECT_EQ(seen, 1);
}

// The mutation happened on the backing: a SETATTR whose refresh reads a time
// that is no time replies it as reported, with no attribute timeout, and
// caches nothing of it.
TEST_F(DirCacheFSTest, ASetattrWhoseRefreshReadsANotATimeRepliesItUncached) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  NotATime().mtime = true;
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  truncate.size = 0;
  std::string body;
  AppendBytes(body, truncate);
  Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
  ASSERT_EQ(reply.error, 0) << "the truncate happened on the backing";
  struct fuse_attr_out out{};
  ASSERT_GE(reply.payload.size(), sizeof(out));
  std::memcpy(&out, reply.payload.data(), sizeof(out));
  EXPECT_EQ(out.attr.mtimensec, kNotATimeNanoseconds);
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr_valid_nsec, 0u);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid) << "nothing cached";
}

// A link of a closed O_TMPFILE file whose relink statx reports a time that
// is no time replies it as reported with no attribute timeout.
TEST_F(DirCacheFSTest, ALinkWhoseRelinkReadsANotATimeRepliesItUncached) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  NotATime().mtime = true;
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(reply.error, 0) << "the link happened on the backing";
  EXPECT_EQ(entry.attr.mtimensec, kNotATimeNanoseconds);
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
}

// The daemon boundary: a GETATTR's reply carries the cached times as
// timespecs, exactly, and nothing but the fields decides them.
TEST_F(DirCacheFSTest, TheAttrReplyCarriesTheCachedTimes) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  auto [reply, st] = Getattr(f);
  ASSERT_EQ(reply.error, 0);
  auto reply_time = [](uint64_t sec, uint32_t nsec) {
    return absl::FromUnixSeconds(static_cast<int64_t>(sec)) +
           absl::Nanoseconds(nsec);
  };
  EXPECT_THAT(attr.times, Optional(StatxTimeSet{
                              .atime = reply_time(st.atime, st.atimensec),
                              .mtime = reply_time(st.mtime, st.mtimensec),
                              .ctime = reply_time(st.ctime, st.ctimensec)}));
}

// A directory changed behind dcfs's back is detected at a handle open even
// when its statx time is no time: the time cannot be compared, so it counts
// as a difference, and the cached negative entry for the new name is
// forgotten.
TEST_F(DirCacheFSTest, ADirectoryChangedBehindWithANotATimeIsRelisted) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirMode), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_EQ(Lookup(d, "new").second.nodeid, 0u) << "a negative entry";
  ASSERT_THAT(CachedLookup(ctx_, d, "new"),
              IsOkAndHolds(testing::Field(&LookupResult::kind,
                                          LookupResult::Kind::kNegative)));
  WriteFile(Path("d/new"));
  // An fsync of the directory opens it, and the handle check compares the
  // statx it reads with the row.
  NotATime().mtime = true;
  EXPECT_EQ(Fsyncdir(d).error, 0);
  NotATime().mtime = false;
  EXPECT_NE(Lookup(d, "new").second.nodeid, 0u)
      << "the stale negative entry was forgotten";
}

// A child row a listing inserts from a statx whose times are not times is
// left unknown (UpsertInode gives it the statx's other attributes and no
// times, its time columns NULL, and marks it unknown), so the trace must not
// say its attributes were filled: the model's getattr of it then refreshes
// them.
TEST_F(DirCacheFSTest, AChildListedWithANotATimeIsUnknownInTheTrace) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirMode), IsOk());
  Start();
  StartTrace();
  NotATime().mtime = true;
  auto [lookup, entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(lookup.error, 0);
  NotATime().mtime = false;
  InodeId d = static_cast<InodeId>(entry.nodeid);
  EXPECT_EQ(Getattr(d).first.error, 0);
  EXPECT_EQ(Getattr(d).first.error, 0);
}

// The same for the root a start records from a statx with such a time.
TEST_F(DirCacheFSTest, ARootStartedWithANotATimeIsUnknownInTheTrace) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  StartTrace();
  NotATime().mtime = true;
  ASSERT_THAT(Restart("another boot"), IsOk());
  NotATime().mtime = false;
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
}

// A statx whose time is no time, landing its fill on a row that a good getattr
// of the same inode made valid meanwhile, takes the row to unknown: the
// model's DFillRow, and the trace validates it.
TEST_F(DirCacheFSTest, ANotATimeFillOverAValidRowTakesItToUnknownInTheTrace) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  StartTrace();
  NotATime().mtime = true;
  StatxHook() = [this, entry] {
    NotATime().mtime = false;
    EXPECT_EQ(Getattr(static_cast<InodeId>(entry.nodeid)).first.error, 0);
    NotATime().mtime = true;
  };
  EXPECT_EQ(Getattr(f).first.error, 0);
  NotATime().mtime = false;
  EXPECT_EQ(Getattr(f).first.error, 0);
}

// A warning for a time that is no time is logged once per lookup lifetime of
// the inode, not on every stat of it.
TEST_F(DirCacheFSTest, ANotATimeIsWarnedAboutOncePerLookupLifetime) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  NotATime().mtime = true;
  AllLogCapture log;
  constexpr int kStats = 3;
  for (int i = 0; i < kStats; ++i) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    EXPECT_EQ(Getattr(f).first.error, 0);
  }
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "no time"), 1) << log.Dump();
}

// An inode the kernel holds no lookup of is not recorded as warned about: no
// FORGET would erase the record (a reply that fails after the warning gives
// the kernel no lookup), so each of its stats warns, a minute apart by the
// injected clock so that the daemon's limit
// (NotATimeWarningsAreLimitedToOneAMinuteForTheDaemon) allows each.
TEST_F(ClockTest, ANotATimeOfAnInodeWithNoLookupIsNotRecorded) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  NotATime().mtime = true;
  AllLogCapture log;
  constexpr int kStats = 2;
  for (int i = 0; i < kStats; ++i) {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    EXPECT_EQ(Getattr(f).first.error, 0);
    clock_.AdvanceTime(absl::Minutes(1));
  }
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "no time"), kStats)
      << log.Dump();
}

// The retired file's link whose relink statx fails replies the row's last
// attributes with no attribute timeout, as the kernel is to ask again.
TEST_F(DirCacheFSTest, ALinkWhoseRelinkStatxFailsRepliesWithNoTimeout) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(reply.error, 0) << "the link happened on the backing";
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
}

// Row F1632: that link leaves the file no row and its new name unknown,
// while the kernel holds the file's nodeid (through the tmpfile's
// descriptor) after it dropped the name's dentry. A LOOKUP of the name
// finds the object a removed record holds and gives the nodeid its row
// back, with its generation: one backing file, one nodeid, never a second.
TEST_F(DirCacheFSTest, ALookupAfterAnUnrecordedRelinkKeepsTheNodeid) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0) << "the link happened on the backing";
  ASSERT_EQ(linked.nodeid, static_cast<uint64_t>(tmp.id));
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  auto [lookup, entry] = Lookup(kRootInode, "t");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id)) << "its own nodeid";
  EXPECT_EQ(entry.generation, linked.generation);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id))
      << "the row answers for it again";
  EXPECT_FALSE(fs_->IsUnnamedTmpfile(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  // A relinked object is a written file (formal/kcache.tla's
  // RelinkWritten): its row unknown until its last FORGET, so a store
  // through a mapping that outlived its writer (here a write behind dcfs
  // stands in for it) is what a stat serves.
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(fs_->bookkeeping().WrittenEntries(), 1u);
  AppendToFile(Path("t"), "stored");
  auto [getattr, served] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 6u);
}

// The other roads by which a request resolves the name a failed record
// left unknown (phase 1 left it so: LookupOrPopulate goes to the backing)
// and so gives the object its row back (UpsertInode's reinstatement): a
// RENAME of the name, here while a writer reopened
// through the record's descriptor is open. The row comes back unknown and
// dirty for a mutation, the object a written file once settled, and a stat
// after more writes serves the current size.
class UnrecordedRelinkRoadTest : public DirCacheFSTest {
 protected:
  // A removed O_TMPFILE file, reopened for writing, linked as "t" with the
  // record failing; returns its id and the writer's handle.
  // The checker's findings are recorded, not fatal (main's code has one:
  // the writer of a reinstated object not in written_), and each test
  // expects none.
  std::pair<InodeId, uint64_t> RelinkUnrecorded() {
    checker_->RecordViolations(true);
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    EXPECT_EQ(tmp.reply.error, 0);
    EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Retired: removed.
    auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
    EXPECT_EQ(rw.error, 0);
    StatxFailure() = EIO;
    EXPECT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
    EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
    return {tmp.id, rw_fh};
  }
};

TEST_F(UnrecordedRelinkRoadTest, ARenameOfTheNameGivesTheRowBackWritten) {
  Start();
  auto [id, rw_fh] = RelinkUnrecorded();
  ASSERT_THAT(SyncBacking(ctx_), IsOk());  // The link's marks cleared.
  ASSERT_EQ(Rename(kRootInode, "t", kRootInode, "u").error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(id)) << "settled";
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(Dirty(), Contains(id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(id));
  AppendToFile(Path("u"), "written");
  auto [getattr, served] = Getattr(id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 7u);
  EXPECT_EQ(Release(id, rw_fh).error, 0);
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// The same LOOKUP after a sync point has cleared the link's mark of the
// parent: the row it gives back is dirty for a mutation all the same (a
// relinked object's row is a created one's: ReinstateInode), since a power
// loss may keep the row and lose the link; the start then checks it.
TEST_F(DirCacheFSTest, ALookupAfterAnUnrecordedRelinkMarksTheRowDirty) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "its record failed";
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  auto [lookup, entry] = Lookup(kRootInode, "t");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id));
  EXPECT_THAT(Dirty(), Contains(tmp.id));
}

// The same LOOKUP when the transaction that gave the row back is rolled
// back (here at the name's dentry, after the row's insert): the removed
// record still answers for the nodeid, and the next LOOKUP gives the row
// back.
TEST_F(DirCacheFSTest, ARolledBackRowOfAnUnrecordedRelinkKeepsItsRecord) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  for (std::string_view op : {"INSERT", "UPDATE"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "CREATE TEMP TRIGGER no_present_", op, " BEFORE ", op,
                    " ON dentries WHEN NEW.state = "
                    "'present' BEGIN SELECT RAISE(ABORT, 'cache "
                    "full'); END")),
                IsOk());
  }
  EXPECT_NE(Lookup(kRootInode, "t").first.error, 0) << "nothing recorded";
  for (std::string_view op : {"INSERT", "UPDATE"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat("DROP TRIGGER no_present_", op)), IsOk());
  }
  EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id))
      << "the record answers for it";
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Lookup(kRootInode, "t").second.nodeid,
            static_cast<uint64_t>(tmp.id));
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
}

// The same name put back by a READDIR, which replies no entry: the record
// goes at the request's end (SettleReinstated), so that the last FORGET
// finds no record to give a row and logs nothing.
TEST_F(DirCacheFSTest, AReaddirAfterAnUnrecordedRelinkLetsTheRecordGo) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_THAT(List(kRootInode, /*plus=*/false), IsOkAndHolds(Contains("t")));
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  uint64_t held = fs_->bookkeeping().Lookups(tmp.id).value_or(0);
  ASSERT_GT(held, 0u);
  AllLogCapture log;
  Forget(tmp.id, held);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "inode"), 0) << log.Dump();
}

// The lifetime steps of a nodeid, each with whether a removed record
// answered for it after the step.
class RecordedLifetimes : public ProtocolEvents {
 public:
  void LifetimeChanged(Context &, Ino id, LifetimeStep step, uint64_t,
                       LifetimeFn after) override {
    steps.emplace_back(id, step, after().removed);
  }
  std::vector<std::tuple<Ino, LifetimeStep, bool>> steps;
};

// The same name put back by a READDIRPLUS, whose entry hands the nodeid
// out: its lookup step already has no removed record (the reply's
// lifetime line says the row answers).
TEST_F(DirCacheFSTest, AReaddirplusAfterAnUnrecordedRelinkHandsOutTheRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  RecordedLifetimes recorded;
  observers_->Add(&recorded);
  EXPECT_THAT(List(kRootInode, /*plus=*/true), IsOkAndHolds(Contains("t")));
  observers_->Remove(&recorded);
  EXPECT_THAT(recorded.steps,
              Contains(std::make_tuple(Ino{tmp.id}, LifetimeStep::kLookup,
                                       /*removed=*/false)));
  EXPECT_THAT(recorded.steps,
              Not(Contains(std::make_tuple(Ino{tmp.id}, LifetimeStep::kLookup,
                                           /*removed=*/true))));
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  // A written file (formal/kcache.tla's RelinkWritten): unknown, and in
  // written_, though the listing's entry read it.
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(fs_->bookkeeping().WrittenEntries(), 1u);
}

// The request-end read of the put-back row failing (a fault after the
// READDIR replied: SQLite's progress handler interrupts the next
// statement, which is that read): the error is logged and the record
// stays, as nothing is known. The last FORGET then finds the row there
// and needs none: no ERROR that the handles will get ESTALE.
TEST_F(DirCacheFSTest,
       AFailedSettleReadLeavesTheRecordAndTheForgetFindsTheRow) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  static bool interrupted = false;
  interrupted = false;
  after_reply_ = [] {
    sqlite3_progress_handler(
        HarnessDb(), 1,
        [](void *) -> int { return std::exchange(interrupted, true) ? 0 : 1; },
        nullptr);
  };
  AllLogCapture log;
  EXPECT_THAT(List(kRootInode, /*plus=*/false), IsOkAndHolds(Contains("t")));
  sqlite3_progress_handler(HarnessDb(), 0, nullptr, nullptr);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "could not read whether"), 1)
      << log.Dump();
  EXPECT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id)) << "nothing known";
  uint64_t held = fs_->bookkeeping().Lookups(tmp.id).value_or(0);
  ASSERT_GT(held, 0u);
  Forget(tmp.id, held);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "ESTALE"), 0) << log.Dump();
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
}

// Row F1632's other half: when no LOOKUP of the name came first, the last
// FORGET of the nodeid gives it its row back, dirty, from the record's
// descriptor, so that an NFS handle of it (nodeid and generation) still
// reaches the file, which has a name; a LOOKUP of the name then finds the
// row.
TEST_F(DirCacheFSTest, TheLastForgetOfAnUnrecordedRelinkGivesItsRowBack) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  uint64_t held = fs_->bookkeeping().Lookups(tmp.id).value_or(0);
  ASSERT_GT(held, 0u);
  Forget(tmp.id, held);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  EXPECT_THAT(Dirty(), Contains(tmp.id)) << "as RecordRelinked's row";
  EXPECT_EQ(Lookup(kRootInode, "t").second.nodeid,
            static_cast<uint64_t>(tmp.id));
}

// ... and so does DESTROY, at which the kernel lets go of every nodeid
// with no FORGET: the row is there for the next run's NFS handles.
TEST_F(DirCacheFSTest, DestroyAfterAnUnrecordedRelinkGivesItsRowBack) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(link.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(attr.fuse_gen, linked.generation);
  // Unknown: a written file (formal/kcache.tla's RelinkKeepsUnknown), and
  // a mapping may outlive the dead mount.
  EXPECT_FALSE(attr.valid);
}

// The same DESTROY with the object's probe failing: no row (its NFS handles
// get ESTALE), said at ERROR.
TEST_F(DirCacheFSTest, DestroyThatCannotProbeAnUnrecordedRelinkSaysSo) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  AllLogCapture log;
  NameToHandleFailure() = EIO;
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(NameToHandleFailure(), 0) << "no probe";
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kError, "could not record, and no row"), 1)
      << log.Dump();
}

// A removed object (an O_TMPFILE file whose last open went) opened for
// writing again through a descriptor that pinned it, and linked while that
// writer is open: a write after the link is what a stat by the new name
// serves (formal/known_bugs/kcache_relink_writer_untracked). The checker's
// writable-open finding on main's code is recorded, not fatal, so that the
// size is the assertion that fails there.
TEST_F(DirCacheFSTest, ARelinkWithAWriterOpenServesTheWritesAfterIt) {
  Start();
  checker_->RecordViolations(true);
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  auto [rw, rw_fh] = Open(tmp.id, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [link, linked] = LinkEntry(tmp.id, kRootInode, "named");
  ASSERT_EQ(link.error, 0);
  AppendToFile(Path("named"), "written after the link");
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("named")));
  ASSERT_EQ(st.st_size, 22);
  auto [lookup, entry] = Lookup(kRootInode, "named");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.size, 22u);
  EXPECT_EQ(Release(tmp.id, rw_fh).error, 0);
  EXPECT_THAT(checker_->violations(), IsEmpty());
}

// The relink, traced (lifetimes too): an O_TMPFILE file, its retirement at
// its last release, a reopen of the removed object through the descriptor
// that pinned it, and a link naming it again (formal/lifetime.tla's Relink
// step validates it).
TEST_F(DirCacheFSTest, ARelinkOfAReopenedRemovedObjectIsTraced) {
  Start();
  StartTrace();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  auto [ro, ro_fh] = Open(tmp.id, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  EXPECT_EQ(Release(tmp.id, ro_fh).error, 0);
}

// The same link with no writer open: a store through a mapping that
// outlived the writer (a write behind dcfs stands in for it) is what a
// stat serves (formal/known_bugs/kcache_relink_mapping_untracked).
TEST_F(DirCacheFSTest, ARelinkWithNoWriterServesAStoreThroughAMapping) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  AppendToFile(Path("named"), "stored");
  auto [getattr, served] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 6u);
}

// The relinked object's last FORGET reconciles it (it is a written file):
// the row records what the backing has then, through the descriptor the
// removed record held.
TEST_F(DirCacheFSTest, ARelinkedObjectsLastForgetRecordsIt) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
  AppendToFile(Path("named"), "stored");
  Forget(tmp.id, fs_->bookkeeping().Lookups(tmp.id).value_or(0));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_size, 6);
}

// The relinked object holds no descriptor until its FORGET when the written
// files hold as many as they may, or when the reopen of the record's
// descriptor fails (logged at WARNING): a stat serves a store all the same
// (the row is unknown), and the last FORGET leaves the row unknown, as for
// any written file it cannot reconcile, with nothing logged at ERROR.
class RelinkHoldsNoDescriptorTest : public DirCacheFSTest {
 protected:
  // `no_room`: Options::max_held_fds is 0, so no reopen is tried; else
  // the reopen is tried and fails. Either way the next O_PATH reopen is
  // armed to fail, which tells the two apart.
  void ServesAndForgetsUnknown(bool no_room) {
    Start();
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    ASSERT_EQ(tmp.reply.error, 0);
    ASSERT_EQ(Release(tmp.id, tmp.fh).error, 0);
    AllLogCapture log;
    PathReopenFailure() = EIO;
    ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "named").first.error, 0);
    EXPECT_EQ(PathReopenFailure(), no_room ? EIO : 0)
        << (no_room ? "a reopen was tried" : "no reopen was tried");
    PathReopenFailure() = 0;
    EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not hold relinked"),
              no_room ? 0 : 1)
        << log.Dump();
    AppendToFile(Path("named"), "stored");
    auto [getattr, served] = Getattr(tmp.id);
    ASSERT_EQ(getattr.error, 0);
    EXPECT_EQ(served.size, 6u);
    Forget(tmp.id, fs_->bookkeeping().Lookups(tmp.id).value_or(0));
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
    EXPECT_FALSE(attr.valid);
    EXPECT_EQ(log.Count(absl::LogSeverity::kError), 0) << log.Dump();
  }
};

TEST_F(RelinkHoldsNoDescriptorTest, WithNoRoomForOne) {
  options_.max_held_fds = 0;
  ServesAndForgetsUnknown(/*no_room=*/true);
}

TEST_F(RelinkHoldsNoDescriptorTest, WhenItsReopenFails) {
  ServesAndForgetsUnknown(/*no_room=*/false);
}

// The same FORGET when the record's statx fails: the row cannot come back,
// which is logged at ERROR, and the record goes (the kernel holds the
// nodeid no more); a LOOKUP of the name then makes the file a new row.
TEST_F(DirCacheFSTest, AnUnrecordedRelinkWhoseForgetCannotRecordIsLogged) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, 0);
  uint64_t held = fs_->bookkeeping().Lookups(tmp.id).value_or(0);
  ASSERT_GT(held, 0u);
  AllLogCapture log;
  StatxFailure() = EIO;
  Forget(tmp.id, held);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "could not record"), 1)
      << log.Dump();
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_NE(Lookup(kRootInode, "t").second.nodeid, 0u);
}

// The same link when the retired file's row holds no times (inserted from a
// statx whose time was no time, not filled since): there are no times to
// reply, so the link is replied as not completed (EEXIST, which drops the
// kernel's negative entry of the name), never with a stand-in time, after a
// drop of the file's and the parent's attributes, which the link changed.
// Interim: row F1358 replies the raw times, uncached.
TEST_F(DirCacheFSTest, ALinkOfARetiredFileWithNoTimesRepliesEexist) {
  Start();
  NotATime().mtime = true;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NotATime().mtime = false;
  WatchDrops();
  StatxFailure() = EIO;
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_THAT(BackingFstatat(DirFd::Cwd(), Path("t")), IsOk())
      << "the link reached the backing";
  EXPECT_EQ(reply.error, -EEXIST)
      << "replied mtime " << entry.attr.mtime << "." << entry.attr.mtimensec;
  EXPECT_THAT(TakeDropsBeforeReply(), UnorderedElementsAre(kRootInode, tmp.id));
}

// Whether the backing has an entry at `path`, by fstatat, not statx.
bool BackingHas(const std::string &path) {
  return BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW).ok();
}

// After that EEXIST the kernel's inode is still linkable (vfs_link clears
// I_LINKABLE only on success), so a program may LINK it again. To another
// name: the backing makes a second name (the first stays, as the EEXIST
// said), and the record, now with times to reply, gives the row back with
// both names counted, unknown, a written file.
TEST_F(DirCacheFSTest, ALinkRetriedToAnotherNameAfterEexistMakesASecondName) {
  Start();
  NotATime().mtime = true;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NotATime().mtime = false;
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, -EEXIST);
  ASSERT_TRUE(fs_->bookkeeping().IsRemoved(tmp.id));
  auto [retry, entry] = LinkEntry(tmp.id, kRootInode, "t2");
  ASSERT_EQ(retry.error, 0);
  EXPECT_TRUE(BackingHas(Path("t")));
  EXPECT_TRUE(BackingHas(Path("t2")));
  EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id));
  EXPECT_EQ(entry.attr.nlink, 2u);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(attr.st.st_nlink, 2u);
  // An unlink of one of the two names leaves it a written file (the
  // model's known_bugs/kcache_relink_unlink_drops_written forgets it): a
  // store after it is what a stat serves.
  ASSERT_EQ(Unlink(kRootInode, "t").error, 0);
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  AppendToFile(Path("t2"), "stored");
  auto [getattr, served] = Getattr(tmp.id);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(served.size, 6u);
}

// The same retry to the same name: the backing refuses it (EEXIST, the
// reply), and the name's resolution after the failure gives the object its
// row back under its nodeid, unknown and dirty, a written file.
TEST_F(DirCacheFSTest, ALinkRetriedToTheSameNameAfterEexistGivesTheRowBack) {
  Start();
  NotATime().mtime = true;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);
  NotATime().mtime = false;
  StatxFailure() = EIO;
  ASSERT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, -EEXIST);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_EQ(LinkEntry(tmp.id, kRootInode, "t").first.error, -EEXIST);
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(tmp.id));
  EXPECT_TRUE(fs_->bookkeeping().IsWritten(tmp.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(attr.st.st_nlink, 1u);
  EXPECT_THAT(Dirty(), Contains(tmp.id));
}

// A statx hook (StatxHook) that fails every statx from the first one at
// which `done` holds (a check of the backing that makes no statx of its
// own), after letting `let_through` such statxes pass, so that a
// mutation's phase 2 reaches the backing and what follows it fails.
template <typename Done>
struct FailingStatxes {
  Done done;
  int let_through = 0;
  bool failing = false;
  void operator()() {
    if (!failing && done()) {
      if (let_through > 0) {
        --let_through;
      } else {
        failing = true;
      }
    }
    if (failing) StatxFailure() = EIO;
    StatxHook() = *this;
  }
};

template <typename Done>
FailingStatxes<Done> FailEveryStatxFrom(Done done, int let_through = 0) {
  return {.done = std::move(done), .let_through = let_through};
}

// A SETATTR of a removed object that changed it but whose reply cannot be
// made (the read of its descriptor fails) replies the error after a drop
// of its attributes: the kernel keeps them on an error reply.
TEST_F(DirCacheFSTest, ASetattrOfARemovedFileWhoseReplyFailsDropsIt) {
  WriteFile(Path("f"), "data");
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  // Removed while the kernel holds it (HoldForRemoval).
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  WatchDrops();
  struct fuse_setattr_in in = {};
  in.valid = FATTR_SIZE;
  in.size = 1;
  std::string body;
  AppendBytes(body, in);
  // Every statx fails once the truncate has reached the backing.
  StatxHook() = FailEveryStatxFrom([&held] {
    absl::StatusOr<struct stat> st = BackingFstat(held);
    return st.ok() && st->st_size == 1;
  });
  Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
  StatxHook() = {};
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held));
  ASSERT_EQ(st.st_size, 1) << "the truncate reached the backing";
  EXPECT_EQ(reply.error, -EIO);
  EXPECT_THAT(TakeDropsBeforeReply(), ElementsAre(f));
}

// A SETATTR whose phase-3 statx and refresh both fail still replies what
// happened, from the row's last attributes, with no attribute timeout.
TEST_F(DirCacheFSTest, ASetattrWhoseStatxesFailRepliesWithNoTimeout) {
  WriteFile(Path("f"), "data");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  truncate.size = 0;
  std::string body;
  AppendBytes(body, truncate);
  std::string path = Path("f");
  StatxHook() =
      FailEveryStatxFrom([path] { return FileSize(path).value_or(-1) == 0; });
  Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
  StatxHook() = {};
  ASSERT_EQ(reply.error, 0) << "the truncate happened on the backing";
  struct fuse_attr_out out{};
  ASSERT_GE(reply.payload.size(), sizeof(out));
  std::memcpy(&out, reply.payload.data(), sizeof(out));
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr_valid_nsec, 0u);
}

// A reply dcfs makes from what it could not record is logged under the
// daemon's one limit for what it serves uncached, the limit a time that is no
// time shares (NotATimeWarningsAreLimitedToOneAMinuteForTheDaemon): one line
// a minute, so a cache that cannot record logs no line per request. Each
// SETATTR here truncates a file and then every statx of it fails, so its
// reply comes from the row (EntryAfterPhase2's fallback).
TEST_F(ClockTest, UncachedFallbackRepliesShareTheDaemonsOneMinuteLimit) {
  for (std::string_view name : {"f", "c1", "c2", "c3"}) {
    WriteFile(Path(name), "data");
  }
  Start();
  // A truncate of `name` to one byte whose every statx after it fails.
  auto truncate_unrecorded = [&](InodeId id, std::string_view name) {
    std::string path = Path(name);
    StatxHook() =
        FailEveryStatxFrom([path] { return FileSize(path).value_or(-1) == 1; });
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE;
    in.size = 1;
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(id), body);
    StatxHook() = {};
    return reply.error;
  };
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId c1, Id("c1"));
  ASSERT_OK_AND_ASSIGN(InodeId c2, Id("c2"));
  ASSERT_OK_AND_ASSIGN(InodeId c3, Id("c3"));
  AllLogCapture log;
  constexpr std::string_view kFallback = "reply: the backing change happened";
  EXPECT_EQ(truncate_unrecorded(c1, "c1"), 0);
  EXPECT_EQ(truncate_unrecorded(c2, "c2"), 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, kFallback), 1) << log.Dump();
  clock_.AdvanceTime(absl::Minutes(1));
  EXPECT_EQ(truncate_unrecorded(c3, "c3"), 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, kFallback), 2) << log.Dump();
  // The same minute's limit holds back a time that is no time.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  NotATime().mtime = true;
  EXPECT_EQ(Getattr(f).first.error, 0);
  NotATime().mtime = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "no time"), 0) << log.Dump();
}

// A MKDIR whose probe reads a time that is no time inserts the row with no
// times (its time columns NULL), unknown; when the refresh after it fails,
// the reply is still what the backing reported (the probe's statx), with no
// attribute timeout and a warning.
TEST_F(DirCacheFSTest, ACreateWhoseRefreshFailsRepliesTheProbedNotATime) {
  Start();
  NotATime().mtime = true;
  // Once the directory exists, the first statx (the create's probe) is let
  // through and every later one fails.
  std::string path = Path("d");
  StatxHook() = FailEveryStatxFrom([path] { return BackingHas(path); },
                                   /*let_through=*/1);
  struct fuse_mkdir_in in = {};
  in.mode = kDirMode;
  std::string body;
  AppendBytes(body, in);
  AllLogCapture log;
  Reply reply = Send(FUSE_MKDIR, kRootInode, body + NameBody("d"));
  StatxHook() = {};
  NotATime().mtime = false;
  ASSERT_EQ(reply.error, 0) << "the mkdir happened on the backing";
  struct fuse_entry_out entry{};
  ASSERT_GE(reply.payload.size(), sizeof(entry));
  std::memcpy(&entry, reply.payload.data(), sizeof(entry));
  EXPECT_EQ(entry.attr.mtimensec, kNotATimeNanoseconds) << "as reported";
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
  EXPECT_GT(
      log.Count(absl::LogSeverity::kWarning,
                absl::StrCat("inode ", entry.nodeid, ": the backing reports")),
      0)
      << log.Dump();
  ASSERT_OK_AND_ASSIGN(CachedAttr attr,
                       GetAttr(ctx_, static_cast<InodeId>(entry.nodeid)));
  EXPECT_FALSE(attr.valid) << "nothing cached";
}

// A SETATTR on a row inserted from a statx whose time is no time, which no
// statx has filled since, whose every statx after the change fails: the row
// has no times to reply (its time columns are NULL, not the epoch), so the
// reply is the refresh's error, never a stand-in time.
TEST_F(DirCacheFSTest, ASetattrWithNoTimesToReplyRepliesTheRefreshError) {
  constexpr mode_t kBefore = 0644;
  constexpr mode_t kAfter = 0600;
  constexpr mode_t kPermissions = 07777;
  WriteFile(Path("f"));
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f"), kBefore, 0), IsOk());
  Start();
  NotATime().mtime = true;
  auto [lookup, entry] = Lookup(kRootInode, "f");
  NotATime().mtime = false;
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  WatchDrops();
  std::string path = Path("f");
  StatxHook() = FailEveryStatxFrom([path] {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), path);
    return st.ok() && (st->st_mode & kPermissions) == kAfter;
  });
  Reply reply = Chmod(f, S_IFREG | kAfter);
  StatxHook() = {};
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), path));
  ASSERT_EQ(st.st_mode & kPermissions, kAfter)
      << "the chmod reached the backing";
  struct fuse_attr_out out{};
  if (reply.error == 0 && reply.payload.size() >= sizeof(out)) {
    std::memcpy(&out, reply.payload.data(), sizeof(out));
  }
  EXPECT_EQ(reply.error, -EIO)
      << "replied mtime " << out.attr.mtime << "." << out.attr.mtimensec;
  // The chmod happened: the kernel, which keeps its cache on an error reply
  // (fs/fuse/dir.c:fuse_do_setattr, Linux v7.3-rc7), is told to drop it.
  EXPECT_THAT(TakeDropsBeforeReply(), ElementsAre(f));
}

// LINK, as SETATTR above: the source's row holds no times, so no entry can
// be replied; the link happened, so it is replied as not completed
// (EEXIST, which drops the kernel's negative entry of the new name), after
// a drop of the source's attributes (its link count and ctime) and the
// parent's (fs/fuse/dir.c:fuse_link keeps them on an error reply, Linux
// v7.3-rc7).
TEST_F(DirCacheFSTest, ALinkWithNoTimesToReplyRepliesEexistAndDropsIt) {
  WriteFile(Path("f"));
  Start();
  NotATime().mtime = true;
  auto [lookup, entry] = Lookup(kRootInode, "f");
  NotATime().mtime = false;
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  WatchDrops();
  std::string path = Path("g");
  StatxHook() = FailEveryStatxFrom([path] { return BackingHas(path); });
  Reply reply = Link(f, kRootInode, "g");
  StatxHook() = {};
  ASSERT_THAT(BackingFstatat(DirFd::Cwd(), path), IsOk())
      << "the link reached the backing";
  struct fuse_entry_out out{};
  if (reply.error == 0 && reply.payload.size() >= sizeof(out)) {
    std::memcpy(&out, reply.payload.data(), sizeof(out));
  }
  EXPECT_EQ(reply.error, -EEXIST)
      << "replied mtime " << out.attr.mtime << "." << out.attr.mtimensec;
  EXPECT_THAT(TakeDropsBeforeReply(), UnorderedElementsAre(kRootInode, f));
}

// A boundary root whose statx reports a time that is no time: the stub keeps
// the times it holds (an existing stub's, from an earlier good statx), a
// warning names the stub and the raw values, and nothing writes the epoch
// over them (russ, 2026-12-01, option (a) of row F1357).
TEST_F(DirCacheFSTest, ABoundaryRootsNotATimeKeepsTheStubsTimes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [first, first_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(first.error, 0);
  ASSERT_GE(first_entry.nodeid, kSubvolumeNodeidBase);
  ASSERT_NE(first_entry.attr.mtime, 0u);
  InodeId stub = static_cast<InodeId>(first_entry.nodeid);

  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"mp"}),
              IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  auto [second, second_entry] = Lookup(kRootInode, "mp");
  NotATime().mtime = false;
  ASSERT_EQ(second.error, 0);
  ASSERT_EQ(second_entry.nodeid, first_entry.nodeid);
  EXPECT_EQ(second_entry.attr.mtime, first_entry.attr.mtime);
  EXPECT_EQ(second_entry.attr.mtimensec, first_entry.attr.mtimensec);
  EXPECT_EQ(second_entry.attr.atime, first_entry.attr.atime);
  EXPECT_EQ(second_entry.attr.ctime, first_entry.attr.ctime);
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning,
                absl::StrCat("boundary stub ", static_cast<uint64_t>(stub),
                             " (mp in directory ", kRootInode,
                             "): the backing root reports a time "
                             "that is no time")),
      1)
      << log.Dump();
  ASSERT_OK_AND_ASSIGN(SubvolumeRow row, GetSubvolume(ctx_, stub));
  EXPECT_THAT(row.attr.times,
              Optional(Field(&StatxTimeSet::mtime, Not(absl::UnixEpoch()))))
      << "no epoch overwrites";
}

// The daemon's own compares take a statx time that is no time for no answer
// and cache nothing of it: the last release's record leaves the row
// unknown, the out-of-band detector at a handle open has no time to
// compare, and the FORGET reconciliation leaves the row unknown.
TEST_F(DirCacheFSTest, ANotATimeMakesTheDaemonComparesRecordNothing) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  // The last release of a read-only open whose statx reports a time that
  // is no time records nothing and leaves the attributes unknown, the row
  // dirty (formal/dcfs_atime.tla, HeldFill: TimeRecordable).
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  NotATime().mtime = true;
  EXPECT_EQ(Release(f, fh).error, 0) << "a close does not fail over it";
  ASSERT_OK_AND_ASSIGN(CachedAttr held, GetAttr(ctx_, f));
  EXPECT_FALSE(held.valid) << "the release recorded nothing of the bad time";
  EXPECT_THAT(Dirty(), Contains(f));

  // The out-of-band detector at a cold open's handle check: no time to
  // compare, the open succeeds, and its probe's statx is not recorded: the
  // row goes unknown rather than hold the time.
  NotATime().mtime = false;
  ASSERT_EQ(Getattr(f).first.error, 0);
  NotATime().mtime = true;
  auto [cold_open, cold_fh] = Open(f, O_RDONLY);
  EXPECT_EQ(cold_open.error, 0);
  EXPECT_EQ(Release(f, cold_fh).error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr kept, GetAttr(ctx_, f));
  EXPECT_FALSE(kept.valid) << "the open recorded nothing of the bad time";

  // The FORGET reconciliation: its compare is no answer either, the row
  // goes unknown and durably dirty, and nothing is refreshed or cached; the
  // next access reads the backing again.
  NotATime().mtime = false;
  auto [rewrite, wfh] = Open(f, O_RDWR);
  ASSERT_EQ(rewrite.error, 0);
  ASSERT_EQ(Release(f, wfh).error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr unknown, GetAttr(ctx_, f));
  EXPECT_FALSE(unknown.valid)
      << "the reconciliation recorded nothing of the bad time";
  EXPECT_THAT(Dirty(), Contains(f));
  // The warning of a FORGET, which sends no reply, says nothing was cached
  // and claims no reply.
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("inode ", f,
                                   ": the backing reports a time that is no "
                                   "time")),
            1)
      << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      "; caching nothing of it (a reply carries it as "
                      "reported)"),
            1)
      << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "replying"), 0)
      << log.Dump();
}

// The FORGET reconciliation's warning names the inode, the field and the raw
// values, as every reply path's does.
TEST_F(DirCacheFSTest, AForgetReconciliationWarnsOfANotATime) {
  WriteFile(Path("g"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "g");
  ASSERT_EQ(lookup.error, 0);
  InodeId g = static_cast<InodeId>(entry.nodeid);
  auto [rewrite, wfh] = Open(g, O_RDWR);
  ASSERT_EQ(rewrite.error, 0);
  ASSERT_EQ(Release(g, wfh).error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  Forget(g, 1);
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("inode ", g, ": the backing reports")),
            0)
      << log.Dump();
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning, "mtime "), 0) << log.Dump();
  EXPECT_GT(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat(".", kNanosPerSecond)),
            0)
      << log.Dump();
}

// The warning set does not outlive the inode's lookups: after the last
// FORGET the kernel has dropped the inode, and a later lookup of it is a new
// lifetime that warns again (the set stays bounded by the live inodes). A
// minute apart, by the injected clock, so the daemon's limit
// (NotATimeWarningsAreLimitedToOneAMinuteForTheDaemon) allows both.
TEST_F(ClockTest, ANotATimeIsWarnedAboutAgainAfterTheLastForget) {
  WriteFile(Path("f"));
  Start();
  AllLogCapture log;
  for (int lifetime = 0; lifetime < 2; ++lifetime) {
    auto [lookup, entry] = Lookup(kRootInode, "f");
    ASSERT_EQ(lookup.error, 0);
    InodeId f = static_cast<InodeId>(entry.nodeid);
    NotATime().mtime = true;
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    EXPECT_EQ(Getattr(f).first.error, 0);
    EXPECT_EQ(Getattr(f).first.error, 0);
    NotATime().mtime = false;
    Forget(f, 1);
    clock_.AdvanceTime(absl::Minutes(1));
  }
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "no time"), 2) << log.Dump();
}

// Beyond once per inode, the warnings of what dcfs serves uncached share one
// limit for the whole daemon, one a minute (docs/rules/design/
// error-worse-than-miss.md), so that a backing full of such times does not
// flood the log: a second inode's warning within the minute is not logged,
// and not recorded as given either, so its next stat after the minute names
// it. The minute is the injected clock's; one set back (the real clock is the
// wall clock) allows a warning at once.
TEST_F(ClockTest, NotATimeWarningsAreLimitedToOneAMinuteForTheDaemon) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  WriteFile(Path("h"));
  Start();
  auto [lookup_f, entry_f] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup_f.error, 0);
  auto [lookup_g, entry_g] = Lookup(kRootInode, "g");
  ASSERT_EQ(lookup_g.error, 0);
  auto [lookup_h, entry_h] = Lookup(kRootInode, "h");
  ASSERT_EQ(lookup_h.error, 0);
  InodeId f = static_cast<InodeId>(entry_f.nodeid);
  InodeId g = static_cast<InodeId>(entry_g.nodeid);
  InodeId h = static_cast<InodeId>(entry_h.nodeid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, g), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, h), IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  std::string warned_f = absl::StrCat("inode ", f, ": the backing");
  std::string warned_g = absl::StrCat("inode ", g, ": the backing");
  EXPECT_EQ(Getattr(f).first.error, 0);
  EXPECT_EQ(Getattr(g).first.error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_f), 1) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_g), 0) << log.Dump();
  // Still within the minute.
  clock_.AdvanceTime(absl::Minutes(1) - absl::Seconds(1));
  EXPECT_EQ(Getattr(g).first.error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_g), 0) << log.Dump();
  clock_.AdvanceTime(absl::Seconds(1));
  EXPECT_EQ(Getattr(g).first.error, 0);
  EXPECT_EQ(Getattr(f).first.error, 0);
  clock_.AdvanceTime(-absl::Hours(1));
  EXPECT_EQ(Getattr(h).first.error, 0);
  NotATime().mtime = false;
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("inode ", h, ": the backing")),
            1)
      << "a clock set back" << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_g), 1) << log.Dump();
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, warned_f), 1)
      << "once per inode still" << log.Dump();
}

// A row whose access, modification or change time is no time (a nanosecond
// field of a second or more) is corrupt: a getattr over it answers EIO, as
// a read of a corrupt cache disk does, and never the bad time.
TEST_F(DirCacheFSTest, ARowWithANotATimeAnswersEio) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  for (std::string_view column : {"atime_ns", "mtime_ns", "ctime_ns"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET ", column, " = ",
                                      kNanosPerSecond, " WHERE id = ", f)),
                IsOk());
    EXPECT_EQ(Getattr(f).first.error, -EIO);
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET ", column,
                                      " = 0 WHERE id = ", f)),
                IsOk());
  }
  EXPECT_EQ(Getattr(f).first.error, 0);
}

// A last RELEASE whose record fails because the row cannot be read (a
// corrupt time) leaves the attributes unknown, as the hold kept them
// (HeldUnknown), and says so.
TEST_F(DirCacheFSTest, AReleaseThatCannotReadTheRowLeavesItUnknown) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET atime_ns = ",
                                    kNanosPerSecond, " WHERE id = ", f)),
              IsOk());
  AllLogCapture log;
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("Release: could not record the attributes "
                                   "of inode ",
                                   f)),
            1)
      << log.Dump();
  ASSERT_OK_AND_ASSIGN(sqlite3::Statement * valid,
                       db_.Prepared("SELECT attrs_valid FROM inodes "
                                    "WHERE id = ?"));
  ASSERT_THAT(valid->Bind(1, f), IsOk());
  ASSERT_THAT(valid->Step(), IsOkAndHolds(true));
  EXPECT_THAT(valid->ColumnInRange<bool>(0), IsOkAndHolds(false));
  ASSERT_THAT(valid->Reset(), IsOk());
  // The fixture's DESTROY checks the rows: leave this one a time.
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE inodes SET atime_ns = 0 WHERE id = ", f)),
      IsOk());
  // The hold did not end: a later fill records nothing current.
  ASSERT_THAT(RefreshAttrs(ctx_, f), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// The last writer leaving a reader, and DESTROY, write a held_inodes row
// only for an inode that has a row: one invalidated meanwhile has nothing
// cached to keep, and that is no error.
TEST_F(DirCacheFSTest, AHoldOfAnInvalidatedRowWritesNoHeldRowAndNoError) {
  MakeOldFileAt(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(InvalidateInode(ctx_, f), IsOk());
  AllLogCapture log;
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  EndSession(se_);
  se_ = nullptr;
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "could not record that"), 0)
      << log.Dump();
}

// DESTROY whose write of a held_inodes row fails (the insert refused) says
// so at ERROR: the next start will not find the hold.
TEST_F(DirCacheFSTest, ADestroyThatCannotWriteAHeldRowSaysSo) {
  MakeOldFileAt(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  AllLogCapture log;
  EndSession(se_);
  se_ = nullptr;
  EXPECT_EQ(log.Count(absl::LogSeverity::kError,
                      absl::StrCat("Destroy: could not record that inode ", f,
                                   " stays open on the dead mount")),
            1)
      << log.Dump();
}

// A periodic durable point that fails (the WAL's fsync: an I/O error of the
// cache disk) is logged, and the sync point's backing half has still
// cleared the dirty set. Every later durable point fails too, though its
// fsync would return 0, and is logged again; none is recorded
// (DirCacheFS::FinishSyncPoint says why; row F1581).
TEST_F(ClockTest, FailedPeriodicDurablePointFailsEveryLaterOne) {
  Start();
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  counter_.Reset();
  {
    AllLogCapture capture;
    FsyncFailsFor() = WalInode();
    clock_.AdvanceTime(absl::Seconds(5));
    Tick();
    FsyncFailsFor() = 0;
    EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning,
                            "fsync of the cache's WAL failed"),
              1)
        << capture.Dump();
  }
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
  EXPECT_EQ(counter_.counts().cache_durable_points, 0);

  AllLogCapture capture;
  clock_.AdvanceTime(absl::Seconds(5));
  Tick();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning,
                          "fsync of the cache's WAL failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "the next sync point's durable point returns the failure";
}

// A FORGET or BATCH_FORGET that starts the periodic sync point (they have no
// reply) finishes it too: the durable point runs after the handler, not at
// the next request.
TEST_F(ClockTest, ForgetsFinishTheSyncPointTheyStart) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  auto [lf, ef] = Lookup(kRootInode, "f");
  ASSERT_EQ(lf.error, 0);
  auto [lg, eg] = Lookup(kRootInode, "g");
  ASSERT_EQ(lg.error, 0);
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  counter_.Reset();
  clock_.AdvanceTime(absl::Seconds(5));
  Forget(static_cast<InodeId>(ef.nodeid), 1);
  EXPECT_EQ(counter_.counts().cache_durable_points, 1) << "FORGET";
  ASSERT_EQ(Mkdir(kRootInode, "e").first.error, 0);
  clock_.AdvanceTime(absl::Seconds(5));
  BatchForget({{static_cast<InodeId>(eg.nodeid), 1}});
  EXPECT_EQ(counter_.counts().cache_durable_points, 2) << "BATCH_FORGET";
}

// A writable open refused for the backing file's flag says which flag, in
// the failure the request's log shows at -v=2 (the errno alone is replied).
TEST_F(DirCacheFSTest, RefusedWritableOpenNamesTheBackingFlag) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  ScopedVerbosity v(2);
  for (const auto &[flag, said] : {std::pair{FS_IMMUTABLE_FL, "immutable"},
                                   std::pair{FS_APPEND_FL, "append-only"}}) {
    const int changed = flags | flag;
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &changed), IsOk());
    OutOfBand(f);
    AllLogCapture capture;
    EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM) << said;
    EXPECT_GE(capture.Count(absl::LogSeverity::kInfo,
                            absl::StrCat("the backing file is ", said)),
              1)
        << said << "\n"
        << capture.Dump();
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
    OutOfBand(f);
  }
  EXPECT_EQ(Release(f, fh).error, 0);
}

// docs/design.md "Logging": each sync point is one INFO line with the rows
// it cleared and its duration; none when nothing was dirty.
TEST_F(ClockTest, ASyncPointIsLoggedAtInfoWithItsRows) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);  // written: dirty
  ASSERT_THAT(Dirty(), Contains(f));
  AllLogCapture capture;
  Tick();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "sync point"), 0)
      << "before the interval has elapsed\n"
      << capture.Dump();
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  ASSERT_EQ(capture.Count(absl::LogSeverity::kInfo, "sync point"), 1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "sync point: cleared 1 dirty rows in "),
            1)
      << capture.Dump();
  Tick();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "sync point"), 1)
      << "nothing dirty, no sync point\n"
      << capture.Dump();
}

// The first request to reach the backing after more than 60 seconds says so
// at INFO; a shorter pause does not, and
// neither does a request answered from the cache.
TEST_F(ClockTest, TheFirstBackingAccessAfterAnIdlePeriodIsLoggedAtInfo) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  AllLogCapture capture;
  auto reach_backing = [&] {
    ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
    ASSERT_EQ(Getattr(f).first.error, 0);
  };
  reach_backing();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "idle"), 0)
      << "the first access of the run\n"
      << capture.Dump();
  clock_.AdvanceTime(absl::Seconds(30));
  reach_backing();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "idle"), 0)
      << "a short pause\n"
      << capture.Dump();
  clock_.AdvanceTime(absl::Seconds(90));
  EXPECT_EQ(Getattr(f).first.error, 0);  // from the cache: attributes valid
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "idle"), 0)
      << "a request that did not reach the backing\n"
      << capture.Dump();
  reach_backing();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "first backing access after 1m30s idle"),
            1)
      << capture.Dump();
}

// --v=1: one line per request that reached the backing filesystem; --v=2:
// every request with its reply; nothing of either by default.
TEST_F(DirCacheFSTest, VerboseLevelsShowRequestsAndTheirReplies) {
  WriteFile(Path("f"));
  Start();
  {
    AllLogCapture capture;
    auto [lookup, entry] = Lookup(kRootInode, "f");
    ASSERT_EQ(lookup.error, 0);
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "Lookup(ino="), 0)
        << "--v=0\n"
        << capture.Dump();
  }
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  {
    ScopedVerbosity v(1);
    AllLogCapture capture;
    ASSERT_EQ(Getattr(f).first.error, 0);
    EXPECT_EQ(capture.Count(
                  absl::LogSeverity::kInfo,
                  absl::StrCat("Getattr(ino=", f, ") reached the backing: ")),
              1)
        << "--v=1\n"
        << capture.Dump();
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, ") -> "), 0)
        << "--v=1 shows no replies\n"
        << capture.Dump();
    ASSERT_EQ(Getattr(f).first.error, 0);  // cached now
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "reached the backing"), 1)
        << "a cached request is not shown at --v=1\n"
        << capture.Dump();
  }
  {
    ScopedVerbosity v(2);
    AllLogCapture capture;
    ASSERT_EQ(Getattr(f).first.error, 0);
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                            absl::StrCat("Getattr(ino=", f, ") -> OK")),
              1)
        << "--v=2\n"
        << capture.Dump();
    EXPECT_EQ(Getattr(9999).first.error, -ESTALE);
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "Getattr(ino=9999) -> "),
              1)
        << capture.Dump();
    EXPECT_EQ(
        capture.Count(absl::LogSeverity::kInfo, "Getattr(ino=9999) -> OK"), 0)
        << "a failed reply shows its status\n"
        << capture.Dump();
  }
}

// docs/style.md 1.7: an error dcfs produced is logged once, at ERROR, by
// the handler that replies, and not again by the function below it. Here a
// mkdir whose backing change succeeds but whose record fails (the old code
// logged "created ... could not record it" at WARNING and the handler
// logged the same status at ERROR). Since step 11.4 it replies EEXIST
// (CreatedButNotCompleted), an errno dcfs chose.
TEST_F(DirCacheFSTest, AnErrorDcfsProducedIsLoggedOnceAtError) {
  Start();
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_new_inodes BEFORE INSERT ON "
                       "inodes BEGIN SELECT RAISE(ABORT, 'no inserts'); END"),
              IsOk());
  AllLogCapture capture;
  auto [reply, id] = Mkdir(kRootInode, "d");
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_new_inodes"), IsOk());
  EXPECT_EQ(reply.error, -EEXIST);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 1) << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "Could not complete a create that reached the "
                          "backing filesystem"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError, "for d in directory 1"), 1)
      << capture.Dump();
}

// An errno the backing filesystem answered with is the answer, not a
// failure of dcfs: no ERROR line. (A mkdir of an existing name fails in
// mkdirat with EEXIST, which CreateChild returns as a Status.)
TEST_F(DirCacheFSTest, AnErrnoFromTheBackingIsNotLoggedAtError) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), 0755), IsOk());
  Start();
  AllLogCapture capture;
  EXPECT_EQ(Mkdir(kRootInode, "e").first.error, -EEXIST);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 0) << capture.Dump();
}

// The create happened but recording it failed with an errno of the backing
// filesystem: still dcfs's failure to record a backing change, so logged
// once at ERROR, not dropped as a forwarded errno.
TEST_F(DirCacheFSTest, ABackingErrnoWhileRecordingACreateIsLoggedAtError) {
  Start();
  // The first statx of the request is RecordNewChild's probe of the new
  // directory.
  StatxFailure() = EIO;
  AllLogCapture capture;
  auto [reply, id] = Mkdir(kRootInode, "d");
  EXPECT_NE(reply.error, 0) << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 1) << capture.Dump();
  EXPECT_EQ(
      capture.Count(absl::LogSeverity::kError, "while probing the new child"),
      1)
      << capture.Dump();
}

// A ProducedErrnoToStatus status, through the whole request: one ERROR line, at
// the handler (RefuseReservedIno no longer logs itself).
TEST_F(DirCacheFSTest, ADcfsErrnoStatusIsLoggedOnceAtErrorByTheHandler) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(struct statx stx,
                       BackingStatx(DirFd::Cwd(), Path("f"), 0, STATX_INO));
  FakeInodeNumbers()[stx.stx_ino] = uint64_t{1} << 63;
  AllLogCapture capture;
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, -ENOTSUP) << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 1) << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError, "2^63"), 1)
      << capture.Dump();
}

// --v=3: the SQL statements, and one line per step with its outcome.
TEST_F(DirCacheFSTest, VerbosityThreeShowsSqlAndSteps) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  {
    AllLogCapture capture;
    ASSERT_EQ(Getattr(f).first.error, 0);
    EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo, "sqlite3_step"), 0)
        << "--v=0\n"
        << capture.Dump();
  }
  ScopedVerbosity v(3);
  AllLogCapture capture;
  ASSERT_EQ(Getattr(f).first.error, 0);
  EXPECT_GE(capture.Count(absl::LogSeverity::kInfo, "sqlite3_step: SELECT"), 1)
      << capture.Dump();
  EXPECT_GE(capture.Count(absl::LogSeverity::kInfo, "sqlite3_step: -> "), 1)
      << capture.Dump();
}

// The missing-capability branch of Init: a kernel that does not offer
// passthrough (the harness's INIT does not) is a WARNING, once.
TEST_F(DirCacheFSTest, NoPassthroughIsAWarningAtInit) {
  AllLogCapture capture;
  Start();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning,
                          "FUSE_PASSTHROUGH NOT granted"),
            1)
      << capture.Dump();
}

// Records the lifetime steps with their argument.
class LifetimeSteps : public ProtocolEvents {
 public:
  void LifetimeChanged(Context &, Ino, LifetimeStep step, uint64_t arg,
                       LifetimeFn) override {
    steps.emplace_back(step, arg);
  }
  std::vector<std::pair<LifetimeStep, uint64_t>> steps;
};

// Recovery says what it probed: the INFO summary counts the rows probed, the
// ones gone and the ones that could not be probed.
TEST_F(DirCacheFSTest, RecoveryLogsItsProbeSummary) {
  WriteFile(Path("f"));
  WriteFile(Path("kept"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId kept, Id("kept"));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  const InodeId dirty[] = {f, kept};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "recovery: probed 2 recovered rows, 1 gone, 0 "
                          "could not be probed"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "forgot 1 rows"), 1)
      << capture.Dump();
}

// A recovered row whose object is gone for good (its handle opens ENOENT) is
// forgotten by the probe and counted as gone, with the lifetime model's
// probe (formal/lifetime.tla's ProbeRow) told so.
TEST_F(DirCacheFSTest, RecoveryCountsARowWhoseObjectIsGone) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const InodeId dirty[] = {f};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  LifetimeSteps steps;
  observers_->Add(&steps);
  OpenByHandleFailures() = {ENOENT};
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&steps);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "recovery: probed 1 recovered rows, 1 gone, 0 "
                          "could not be probed"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "forgot 1 rows"), 1)
      << capture.Dump();
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(steps.steps, Contains(::testing::Pair(LifetimeStep::kProbed, 1u)))
      << "the probe reports the row as gone";
}

// A recovered row the start's sweep already took (an unlinked file whose
// last release never came: ForgetUnnamedRows) is not probed: it is neither
// gone nor a failure in the summary.
TEST_F(DirCacheFSTest, RecoveryDoesNotProbeARowTheSweepTook) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  LifetimeSteps steps;
  observers_->Add(&steps);
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&steps);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "recovery: probed 2 recovered rows, 0 gone, 0 "
                          "could not be probed"),
            1)
      << capture.Dump();
  EXPECT_THAT(steps.steps,
              Not(Contains(::testing::Pair(LifetimeStep::kProbed, 1u))));
}

// A row that cannot be probed (here its deletion fails) is an ERROR of its
// own and counts in the summary.
TEST_F(DirCacheFSTest, RecoveryCountsTheRowsItCouldNotProbe) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  const InodeId dirty[] = {f};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());
  AllLogCapture capture;
  ASSERT_THAT(Restart("boot"), IsOk());
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "could not probe recovered inode"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kInfo,
                          "recovery: probed 1 recovered rows, 0 gone, 1 could "
                          "not be probed"),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "forgot"), 0)
      << "no row was forgotten\n"
      << capture.Dump();
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());  // Left for next time.
  ASSERT_THAT(DeleteInode(ctx_, f), IsOk());
}

// A row invalidated while a mutation's phase 3 refreshes it (NotFound: it is
// gone, nothing to record) is not "a backing change that could not be
// recorded".
TEST_F(DirCacheFSTest, ARowGoneDuringPhase3IsNotLoggedAsAFailure) {
  WriteFile(Path("a"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "a");
  ASSERT_EQ(lookup.error, 0);
  const InodeId a = static_cast<InodeId>(entry.nodeid);
  // The first statx after the rename is the root's refresh; the row of the
  // renamed file goes then, before its own refresh.
  StatxHook() = [&] { EXPECT_THAT(DeleteInode(ctx_, a), IsOk()); };
  AllLogCapture capture;
  EXPECT_EQ(Rename(kRootInode, "a", kRootInode, "b").error, 0)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning), 0) << capture.Dump();
}

// Step 23.8: a listing stamps the access time the backing mount's rule
// gives (relatime: if the cached one is not after the modification or
// change time, or is a day old) in the cache, from the injected clock, and
// never on the backing filesystem, whose listing was dcfs's own population.
// A later refresh from the backing filesystem keeps the later stamp, an
// explicit SETATTR replaces it, and it survives a restart.
TEST_F(ClockTest, ReaddirStampsTheAtimeInTheCacheOnly) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, List(d, false));
  ASSERT_THAT(names, Contains("f"));
  const absl::Time backing = BackingAtime(Path("d"));
  // The simulated clock is months after the directory's times.
  const absl::Time first = clock_.TimeNow();
  EXPECT_EQ(RowAtime(d), first);
  // Within the day: unchanged, by either kind of listing.
  clock_.AdvanceTime(absl::Hours(2));
  ASSERT_THAT(List(d, true), IsOk());
  EXPECT_EQ(RowAtime(d), first);
  // A day later: the new time.
  clock_.AdvanceTime(absl::Hours(23));
  ASSERT_THAT(List(d, false), IsOk());
  const absl::Time second = clock_.TimeNow();
  EXPECT_EQ(RowAtime(d), second);
  EXPECT_EQ(BackingAtime(Path("d")), backing) << "written to the backing";

  // A create in d: phase 3 re-reads d's attributes from the backing
  // filesystem, whose atime is older; the stamp stays.
  Created g = Create(d, "g", O_WRONLY);
  ASSERT_EQ(g.reply.error, 0);
  ASSERT_EQ(Release(g.id, g.fh).error, 0);
  EXPECT_EQ(RowAtime(d), second);

  // An explicit access time replaces it, older or not.
  const absl::Time set = absl::FromUnixSeconds(1'000'000'000);
  ASSERT_EQ(SetAtime(d, set).error, 0);
  EXPECT_EQ(BackingAtime(Path("d")), set);
  EXPECT_EQ(RowAtime(d), set);
  // Then a listing stamps again (not after mtime).
  ASSERT_THAT(List(d, false), IsOk());
  EXPECT_EQ(RowAtime(d), second);

  // The next process finds the stamp in the row.
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(RowAtime(d), second);
}

// Step 23.8: so does a READLINK of a symlink, whose target the cache serves.
TEST_F(ClockTest, ReadlinkStampsTheAtimeInTheCacheOnly) {
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("s")), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId s, Id("s"));
  ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
  const absl::Time backing = BackingAtime(Path("s"));
  clock_.AdvanceTime(absl::Hours(48));
  ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
  EXPECT_EQ(RowAtime(s), clock_.TimeNow());
  EXPECT_EQ(BackingAtime(Path("s")), backing) << "written to the backing";
}

// Step 23.8: the atime-only dirty rows (a last release's after a read) do
// not drive the periodic sync point (its syncfs would force the backing
// filesystem's lazy atime write-back, which lazytime defers by a day); one
// that runs for a mutation clears them. A file held across it has no row
// to keep (its attributes are unknown); its release records the truth.
TEST_F(ClockTest, AtimeOnlyDirtyRowsDoNotDriveSyncPoints) {
  MakeOldFileAt(Path("f"));
  WriteFile(Path("g"));
  MakeOldFileAt(Path("h"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  ASSERT_OK_AND_ASSIGN(InodeId h, Id("h"));
  // A first sync point settles Context::dirty.any (conservatively true
  // until one has run).
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  int syncs = 0;
  SyncfsHook() = [&] { ++syncs; };  // (Once.)
  // A read and the last release mark the row dirty, atime only.
  {
    auto [open, fh] = Open(f, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    ReadBacking(Path("f"));
    ASSERT_EQ(Release(f, fh).error, 0);
  }
  EXPECT_THAT(Dirty(), Contains(f));
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  EXPECT_EQ(syncs, 0) << "a sync point for atime-only rows";
  EXPECT_THAT(Dirty(), Contains(f));

  // h held across a sync point that a mutation (g's chmod) drives.
  auto [open, fh] = Open(h, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("h"));
  ASSERT_EQ(Chmod(g, 0600).error, 0);
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  EXPECT_EQ(syncs, 1);
  EXPECT_THAT(Dirty(), Not(Contains(f))) << "released: cleared";
  EXPECT_THAT(Dirty(), Not(Contains(g)));
  EXPECT_EQ(Release(h, fh).error, 0);
  EXPECT_THAT(Dirty(), Contains(h)) << "recorded at the release";
}

// Step 23.8 (review): atime-only rows do drive a sync point once they are
// older than the kernel's dirtytime expiry (by then it writes the access
// times back anyway).
TEST_F(ClockTest, AtimeOnlyRowsDriveASyncPointAfterTheDirtytimeExpiry) {
  ctx_.writeback.atime_expiry = absl::Seconds(30);
  MakeOldFileAt(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  {
    auto [open, fh] = Open(f, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    ReadBacking(Path("f"));  // A read: the release's row is atime-only.
    ASSERT_EQ(Release(f, fh).error, 0);
  }
  ASSERT_THAT(Dirty(), Contains(f));
  int syncs = 0;
  SyncfsHook() = [&] { ++syncs; };
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  EXPECT_EQ(syncs, 0) << "within the expiry";
  clock_.AdvanceTime(absl::Seconds(30));
  Tick();
  EXPECT_EQ(syncs, 1) << "past it";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
  SyncfsHook() = {};
}

// Counts the sync points' syncfs calls while it observes (SyncfsStarting).
class SyncfsCount : public ProtocolEvents {
 public:
  void SyncfsStarting(Context & /*ctx*/) override { ++count; }
  int count = 0;
};

// The rows a clean stop leaves, carried by the next start on the same boot
// and instance, drive a sync point as any row does, at the first request
// once they are older than the kernel's expiry for their kind, their age
// counted from the start (formal/durability.tla, StopAndCarry): no sooner,
// so that a restart never spins the disk up early, and then, so that no
// row outlives a run longer than its expiry.
TEST_F(ClockTest, CarriedRowsAreSyncedAnExpiryAfterTheStart) {
  constexpr absl::Duration kExpiry = absl::Seconds(30);
  constexpr absl::Duration kAtimeExpiry = absl::Hours(12);
  ctx_.writeback.expiry = kExpiry;
  ctx_.writeback.atime_expiry = kAtimeExpiry;
  MakeOldFileAt(Path("f"));
  Start();
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(Dirty(), testing::IsEmpty());
  SyncfsCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [this, &syncs] { observers_->Remove(&syncs); };

  // A mutation's row, nearly due when the daemon stops.
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  clock_.AdvanceTime(kExpiry - absl::Seconds(1));
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  ASSERT_THAT(Dirty(), Contains(kRootInode));
  clock_.AdvanceTime(kExpiry - absl::Seconds(1));
  Tick();
  EXPECT_EQ(syncs.count, 0) << "before an expiry from the start";
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_EQ(syncs.count, 1) << "at the first request after it";
  EXPECT_THAT(Dirty(), testing::IsEmpty());

  // An access time's row alone waits for the dirtytime expiry.
  {
    auto [open, fh] = Open(f, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    ReadBacking(Path("f"));
    ASSERT_EQ(Release(f, fh).error, 0);
  }
  ASSERT_THAT(Dirty(), Contains(f));
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  clock_.AdvanceTime(kAtimeExpiry - absl::Seconds(1));
  Tick();
  EXPECT_EQ(syncs.count, 1) << "before the dirtytime expiry";
  EXPECT_THAT(Dirty(), Contains(f));
  clock_.AdvanceTime(WritebackSettings::kKernelPeriod);
  Tick();
  EXPECT_EQ(syncs.count, 2);
  EXPECT_THAT(Dirty(), testing::IsEmpty());
}

// The kernel's default expiry, and a period the kernel's settings may change
// to (ClockTest's own is the kernel's default, 5 s).
constexpr absl::Duration kExpiry = WritebackSettings::kKernelExpiry;
constexpr int64_t kChangedPeriodSeconds = 60;
constexpr absl::Duration kChangedPeriod = absl::Seconds(kChangedPeriodSeconds);

// docs/rules/design/dirty-row-no-sooner.md: a mutation's dirty row drives
// no syncfs before the kernel's own writeback would write its state back
// (vm.dirty_expire_centisecs); the periodic sync point runs every period
// meanwhile, with its durable point and no syncfs (formal/durability.tla's
// NoEarlySyncfs).
TEST_F(ClockTest, AMutationsRowDrivesNoSyncfsBeforeTheKernelsExpiry) {
  ctx_.writeback.expiry = kExpiry;
  absl::Duration period = ctx_.writeback.period;
  Start();
  SyncfsCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [this, &syncs] { observers_->Remove(&syncs); };
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  counter_.Reset();
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(syncs.count, 0) << "a period, within the expiry";
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "the periodic sync point ran, its durable point too";
  clock_.AdvanceTime(kExpiry - period - absl::Seconds(1));
  Tick();
  EXPECT_EQ(syncs.count, 0) << "a second within the expiry";
  EXPECT_THAT(Dirty(), Contains(d));
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(syncs.count, 1) << "past it";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// With the kernel's periodic writeback off (vm.dirty_writeback_centisecs =
// 0), dcfs runs no periodic sync point either (russ, 2026-12-18: "No
// periodic sync"): no durable point for commits alone, however long; a
// mutation's row still drives a sync point once past the expiry
// (formal/durability.tla's NoPeriodicPointAtZero).
TEST_F(ClockTest, APeriodOfZeroRunsNoPeriodicSyncPoint) {
  ctx_.writeback = {.period = absl::ZeroDuration(), .expiry = kExpiry};
  WriteFile(Path("f"));
  Start();
  SyncfsCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [this, &syncs] { observers_->Remove(&syncs); };
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);  // A fill.
  counter_.Reset();
  clock_.AdvanceTime(absl::Hours(1));
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "no periodic durable point";

  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  clock_.AdvanceTime(kExpiry - absl::Seconds(1));
  Tick();
  EXPECT_EQ(syncs.count, 0) << "within the expiry";
  clock_.AdvanceTime(absl::Seconds(1));
  counter_.Reset();
  Tick();
  EXPECT_EQ(syncs.count, 1) << "at the expiry";
  EXPECT_EQ(counter_.counts().cache_durable_points, 1)
      << "the row's sync point makes the cache durable too";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// With no period, a sync point whose syncfs failed is not run again at the
// next request: the row is still past its expiry, but the next attempt
// waits an expiry after this one.
TEST_F(ClockTest, APeriodOfZeroDoesNotRepeatAFailedSyncAtEveryRequest) {
  ctx_.writeback = {.period = absl::ZeroDuration(), .expiry = kExpiry};
  Start();
  SyncfsCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [this, &syncs] { observers_->Remove(&syncs); };
  ctx_.syncfs_fails_if_stopped = false;  // The source's fsync follows.
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  clock_.AdvanceTime(kExpiry);
  Tick();
  ASSERT_EQ(syncs.count, 1);
  ASSERT_THAT(Dirty(), Contains(kRootInode)) << "the sync point failed";
  clock_.AdvanceTime(kExpiry - absl::Seconds(1));
  Tick();
  EXPECT_EQ(syncs.count, 1) << "not again within an expiry of the failed one";
  FsyncFailsFor() = 0;
  clock_.AdvanceTime(absl::Seconds(1));
  Tick();
  EXPECT_EQ(syncs.count, 2) << "an expiry after it";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// A sync point whose clear fails (here a trigger, as a full cache disk
// would) is a failed sync point like one whose syncfs fails: with no period
// and an expiry of zero, the next request runs none until a row is added
// (Context::dirty.seq), so it does not run a syncfs at every request. The
// failed clear must leave the table's clock where it was.
TEST_F(ClockTest, AFailedClearDoesNotRepeatTheSyncAtEveryRequest) {
  ctx_.writeback = {.period = absl::ZeroDuration(),
                    .expiry = absl::ZeroDuration()};
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_clear BEFORE DELETE ON dirty "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  SyncfsCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [this, &syncs] { observers_->Remove(&syncs); };
  Tick();
  ASSERT_EQ(syncs.count, 1);
  ASSERT_THAT(Dirty(), Contains(kRootInode)) << "the clear failed";
  Tick();
  EXPECT_EQ(syncs.count, 1) << "not again before a row is added";
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_clear"), IsOk());
}

// The expiry counts from the oldest row (Context::dirty.any_since): a row
// added later does not hold back an older one's syncfs.
TEST_F(ClockTest, TheOldestRowsAgeDrivesTheSyncfs) {
  ctx_.writeback.expiry = kExpiry;
  absl::Duration period = ctx_.writeback.period;
  Start();
  SyncfsCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [this, &syncs] { observers_->Remove(&syncs); };
  ASSERT_EQ(Mkdir(kRootInode, "a").first.error, 0);
  clock_.AdvanceTime(kExpiry - period - period);
  Tick();
  ASSERT_EQ(Mkdir(kRootInode, "b").first.error, 0);
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(syncs.count, 0) << "the older row within the expiry";
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(syncs.count, 1) << "the older row at the expiry, the younger not";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// With a period, a syncfs that failed is tried again at the next period:
// the rows keep their age, so they are due still.
TEST_F(ClockTest, AFailedSyncfsIsTriedAgainAPeriodLater) {
  ctx_.writeback.expiry = kExpiry;
  absl::Duration period = ctx_.writeback.period;
  Start();
  SyncfsCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [this, &syncs] { observers_->Remove(&syncs); };
  ctx_.syncfs_fails_if_stopped = false;  // The source's fsync follows.
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  clock_.AdvanceTime(kExpiry);
  Tick();
  ASSERT_EQ(syncs.count, 1);
  ASSERT_THAT(Dirty(), Contains(kRootInode)) << "the sync point failed";
  FsyncFailsFor() = 0;
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(syncs.count, 2) << "a period later";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// With no period and an expiry of zero, a sync point whose syncfs failed is
// not run again at every request, where the expiry no longer spaces them:
// the next waits for a new dirty row.
TEST_F(ClockTest, AFailedSyncfsWithNoPeriodAndNoExpiryWaitsForANewRow) {
  ctx_.writeback = {.period = absl::ZeroDuration(),
                    .expiry = absl::ZeroDuration()};
  Start();
  SyncfsCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [this, &syncs] { observers_->Remove(&syncs); };
  ctx_.syncfs_fails_if_stopped = false;  // The source's fsync follows.
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  Tick();
  ASSERT_EQ(syncs.count, 1);
  ASSERT_THAT(Dirty(), Contains(kRootInode)) << "the sync point failed";
  Tick();
  Tick();
  EXPECT_EQ(syncs.count, 1) << "not again without a new row";
  FsyncFailsFor() = 0;
  ASSERT_EQ(Mkdir(kRootInode, "e").first.error, 0);
  Tick();
  EXPECT_EQ(syncs.count, 2) << "again after one";
  EXPECT_THAT(Dirty(), ::testing::IsEmpty());
}

// A row added while a failed syncfs ran (what a last release's mark does,
// atime only, under coroutines: here without a request, which would run a
// sync point of its own) is a new row: with no period and no expiry, the
// next request tries again.
TEST_F(ClockTest, ARowAddedDuringAFailedSyncfsCountsAsNew) {
  ctx_.writeback = {.period = absl::ZeroDuration(),
                    .expiry = absl::ZeroDuration()};
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  SyncfsCount syncs;
  observers_->Add(&syncs);
  absl::Cleanup stop = [this, &syncs] { observers_->Remove(&syncs); };
  ctx_.syncfs_fails_if_stopped = false;  // The source's fsync follows.
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  SyncfsHook() = [this, f] { EXPECT_THAT(MarkAtimeDirty(ctx_, f), IsOk()); };
  Tick();
  ASSERT_EQ(syncs.count, 1);
  ASSERT_THAT(Dirty(), Contains(kRootInode)) << "the sync point failed";
  FsyncFailsFor() = 0;
  Tick();
  EXPECT_EQ(syncs.count, 2) << "the row is new";
}

// The period is the one ctx_.writeback holds when the request starts: a
// change (WritebackWatch, on the kernel's IN_MODIFY) moves the next
// periodic sync point.
TEST_F(ClockTest, ThePeriodicSyncPointFollowsAChangedPeriod) {
  WriteFile(Path("f"));
  Start();
  absl::Duration period = ctx_.writeback.period;
  clock_.AdvanceTime(period);
  Tick();  // A sync point now: the start's commits durable.
  ctx_.writeback.period = kChangedPeriod;
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);  // A fill.
  counter_.Reset();
  clock_.AdvanceTime(period);
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 0)
      << "the old period has passed, the new one has not";
  clock_.AdvanceTime(kChangedPeriod - period);
  Tick();
  EXPECT_EQ(counter_.counts().cache_durable_points, 1) << "the new one has";
}

// Step 23.8 (review): a last release during a sync point's syncfs, after a
// read, adds an atime-only row; ClearDirty must not delete it (its seq is
// past BeginSync's, Context::dirty.seq, and the record touched its guard).
TEST_F(ClockTest, ASyncPointKeepsARowAddedDuringItsSyncfs) {
  MakeOldFileAt(Path("f"));
  WriteFile(Path("g"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  EXPECT_EQ(Chmod(g, 0600).error, 0);  // What drives the sync point.
  std::optional<Reply> release;
  SyncfsHook() = [&] { release = Release(f, fh); };
  clock_.AdvanceTime(absl::Seconds(6));
  Tick();
  EXPECT_THAT(release, Optional(Field(&Reply::error, 0)))
      << "the release during the syncfs";
  EXPECT_THAT(Dirty(), Contains(f));
}

// Step 23.8 (review): an explicit access time that the backing filesystem
// refuses (an immutable directory: EPERM) leaves the cached stamp.
TEST_F(ClockTest, AFailedAtimeSetKeepsTheStamp) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  const absl::Time stamp = RowAtime(d);
  ASSERT_EQ(stamp, clock_.TimeNow());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), Path("d"), O_RDONLY));
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags), IsOk());
  const int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &immutable), IsOk());
  EXPECT_EQ(SetAtime(d, absl::FromUnixSeconds(1'000'000'000)).error, -EPERM);
  EXPECT_EQ(RowAtime(d), stamp);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags), IsOk());
}

// Row F1513 (review D1): an explicit access time drops the cached stamp
// even when another mutation of the directory overlaps the setattr's phase 3
// (Mutation::Owns false: its attributes are not recorded). A kept stamp would
// win over the backing's earlier time at the next fill (kAttrAssignments'
// kKeepStamp, dcfs/sql_statements.h), serving an access time the backing
// does not have. The overlap begins and ends at the setattr's phase-3 statx,
// the first statx after the backing took the new time.
TEST_F(ClockTest, AnOverlappedAtimeSetStillDropsTheStamp) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_EQ(RowAtime(d), clock_.TimeNow());
  constexpr int64_t kSetSeconds = 1'000'000'000;
  absl::Time set = absl::FromUnixSeconds(kSetSeconds);
  auto overlapped = std::make_shared<bool>(false);
  auto overlap = std::make_shared<absl::AnyInvocable<void()>>();
  *overlap = [&, overlap, overlapped] {
    if (BackingAtime(Path("d")) != set) {  // Before the setattr's syscall.
      StatxHook() = [overlap] { (*overlap)(); };
      return;
    }
    absl::StatusOr<Mutation> other = BeginAttrChange(ctx_, d);
    ASSERT_THAT(other, IsOk());
    other->End();
    *overlapped = true;
  };
  StatxHook() = [overlap] { (*overlap)(); };
  ASSERT_EQ(SetAtime(d, set).error, 0);
  StatxHook() = {};
  ASSERT_TRUE(*overlapped) << "the hook did not run after the syscall";
  auto [getattr, attr] = Getattr(d);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.atime, static_cast<uint64_t>(kSetSeconds));
  EXPECT_EQ(RowAtime(d), set);
}

// copy_file_range into, and ioctls of, a removed object (no row: no
// bookkeeping, through its descriptor).
TEST_F(DirCacheFSTest, RemovedFileCopyAndIoctl) {
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "abc");
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);

  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  EXPECT_EQ(get.error, 0);
  auto [in, in_fh] = Open(src, O_RDONLY);
  auto [out, out_fh] = Open(f, O_RDWR);
  ASSERT_EQ(in.error, 0);
  ASSERT_EQ(out.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, f, out_fh, 100), 3);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held_fd));
  EXPECT_EQ(st.st_size, 3);
  // Set the flags it has (ext4 refuses to clear its extents flag).
  const std::string set = get.payload.substr(sizeof(struct fuse_ioctl_out));
  ASSERT_EQ(set.size(), sizeof(int));
  EXPECT_EQ(Ioctl(f, FS_IOC_SETFLAGS, set, 0).error, 0);
  EXPECT_EQ(Release(f, out_fh).error, 0);
  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// A writable open that shares a backing fd opened read-only (the file was
// immutable then) and passes the writability check gets a descriptor that
// can write: fallocate and copy_file_range into it work, as on the backing
// filesystem (review L1; they got EBADF from the read-only shared fd).
TEST_F(DirCacheFSTest, WritableOpenAfterChattrMinusIWritesThroughItsFd) {
  WriteFile(Path("f"));
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "abc");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  StartTrace();  // and the files' (formal/reval.tla)
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  auto [ro, ro_fh] = Open(f, O_RDONLY);  // Shared fd: read-only.
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
  auto [rw, rw_fh] = Open(f, O_WRONLY);
  ASSERT_EQ(rw.error, 0);

  struct fuse_fallocate_in falloc = {};
  falloc.fh = rw_fh;
  falloc.length = 4096;
  std::string body;
  AppendBytes(body, falloc);
  EXPECT_EQ(Send(FUSE_FALLOCATE, static_cast<uint64_t>(f), body).error, 0);
  EXPECT_EQ(FileSize(Path("f")).value_or(-1), 4096);
  auto [in, in_fh] = Open(src, O_RDONLY);
  ASSERT_EQ(in.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, f, rw_fh, 3), 3);
  for (auto [id, fh] :
       {std::pair{f, rw_fh}, std::pair{f, ro_fh}, std::pair{src, in_fh}}) {
    EXPECT_EQ(Release(id, fh).error, 0);
  }
}

// The descriptors this process has open.
int OpenFdCount() {
  absl::StatusOr<std::vector<std::string>> fds = ListDirectory("/proc/self/fd");
  EXPECT_THAT(fds, IsOk());
  // The listing's own descriptor is among them, as in the iterator's.
  return fds.ok() ? static_cast<int>(fds->size()) : 0;
}

// Writable opens sharing a read-only backing descriptor (review L-a): the
// write fd is kept from the first, and replaced only by one without
// O_APPEND, so a later O_APPEND writer does not make the first writer's
// copy_file_range fail (EBADF: the kernel refuses an O_APPEND destination)
// or move its fallback writes to the end of the file.
TEST_F(DirCacheFSTest, AnAppendingWriterKeepsTheFirstWritersFd) {
  WriteFile(Path("f"));
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "abc");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  StartTrace();  // and the files' (formal/reval.tla)
  const uint64_t ro_fh = OpenReadOnlySharedFd("f", f);
  ASSERT_NE(ro_fh, 0u);
  auto [a, a_fh] = Open(f, O_WRONLY);
  ASSERT_EQ(a.error, 0);
  auto [b, b_fh] = Open(f, O_WRONLY | O_APPEND);
  ASSERT_EQ(b.error, 0);
  auto [in, in_fh] = Open(src, O_RDONLY);
  ASSERT_EQ(in.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, f, a_fh, 3), 3);
  struct fuse_write_in write = {};
  write.fh = a_fh;
  write.offset = 1;
  write.size = 1;
  std::string body;
  AppendBytes(body, write);
  body.append("x");
  EXPECT_EQ(Send(FUSE_WRITE, static_cast<uint64_t>(f), body).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("f")), "axc");
  for (auto [id, fh] : {std::pair{f, a_fh}, std::pair{f, b_fh},
                        std::pair{f, ro_fh}, std::pair{src, in_fh}}) {
    EXPECT_EQ(Release(id, fh).error, 0);
  }
}

// The write fd goes with the last writable open (review L-a), at its
// release or when the open fails after it was made, while the read-only
// shared descriptor stays for the reader.
TEST_F(DirCacheFSTest, TheWriteFdGoesWithTheLastWriter) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  const uint64_t ro_fh = OpenReadOnlySharedFd("f", f);
  ASSERT_NE(ro_fh, 0u);
  const int base = OpenFdCount();
  auto [w, w_fh] = Open(f, O_WRONLY);
  ASSERT_EQ(w.error, 0);
  EXPECT_EQ(OpenFdCount(), base + 1);
  ASSERT_EQ(Release(f, w_fh).error, 0);
  EXPECT_EQ(OpenFdCount(), base) << "after the last writer's release";

  ASSERT_THAT(db_.Exec("PRAGMA query_only = 1"), IsOk());  // Phase 1 fails.
  auto [failed, failed_fh] = Open(f, O_WRONLY);
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 0"), IsOk());
  EXPECT_NE(failed.error, 0);
  EXPECT_EQ(OpenFdCount(), base) << "after a writable open failed";
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// --- FORGET reconciliation (step 23.1) ------------------------------------
//
// A store through a shared writable mapping after the last close reaches
// the backing file with no request at all (passthrough's mapping holds
// only the backing file), after the last RELEASE recorded the attributes.
// When the kernel lets go of such an inode (its last FORGET), dcfs re-reads
// its attributes; if they changed, as a mutation (durably dirty first), so
// that a power loss cannot keep the new attributes and lose the stores.
// The harness stands for the stores with writes to the backing file.

TEST_F(DirCacheFSTest, LastForgetOfAWrittenFileReconcilesItsAttributes) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());  // A sync point: f is clean.
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f));
  // Kept unknown until the last FORGET.
  ASSERT_FALSE(before.valid);

  // Trace validation (formal/README.md): the reconciliation is a file's
  // mutation and refresh, outside any request, which no directory's trace
  // may show a change for.
  StartTrace();
  AppendToFile(Path("f"), "stored");  // The mapping's stores.
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, f));
  EXPECT_TRUE(after.valid);
  EXPECT_EQ(after.st.st_size, 6);
  // Recorded as a mutation records: dirty until a sync point covers it.
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));

  // Once is enough: forgotten again (after a new lookup) with no writable
  // open meanwhile, it is not looked at again.
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  AppendToFile(Path("f"), "more");  // Behind dcfs's back now.
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr later, GetAttr(ctx_, f));
  EXPECT_EQ(later.st.st_size, 6);
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// What the kernel caches from dcfs never expires: every change comes through
// dcfs, which drops what it changes (formal/kcache.tla's KernelServesCurrent,
// MC_kcache.cfg, with nothing expiring). A name, a missing name and the
// attributes of a file nobody writes are replied with the longest timeout
// libfuse can send, ULONG_MAX seconds and 999999999 ns, its reply for an
// infinite one (lib/fuse_lowlevel.c:calc_timeout_sec and calc_timeout_nsec,
// libfuse 3.18.2), which the kernel never reaches
// (test/qemu/guest/kernel_facts_test.cc's
// FuseTimeoutFactsTest.TheLongestTimeoutHasNotEndedAtTheNextWalk).
TEST_F(DirCacheFSTest, NamesAndAttributesAreRepliedWithTheLongestTimeout) {
  WriteFile(Path("f"));
  Start();
  constexpr std::tuple<uint64_t, uint32_t> kLongest(
      std::numeric_limits<uint64_t>::max(), 999'999'999);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(std::make_tuple(entry.entry_valid, entry.entry_valid_nsec),
            kLongest);
  EXPECT_EQ(std::make_tuple(entry.attr_valid, entry.attr_valid_nsec), kLongest);

  auto [negative, missing] = Lookup(kRootInode, "missing");
  ASSERT_EQ(negative.error, 0);
  ASSERT_EQ(missing.nodeid, 0u) << "a negative entry";
  EXPECT_EQ(std::make_tuple(missing.entry_valid, missing.entry_valid_nsec),
            kLongest);

  struct fuse_getattr_in in = {};
  std::string body;
  AppendBytes(body, in);
  Reply getattr = Send(FUSE_GETATTR, entry.nodeid, body);
  ASSERT_EQ(getattr.error, 0);
  struct fuse_attr_out out{};
  ASSERT_GE(getattr.payload.size(), sizeof(out));
  std::memcpy(&out, getattr.payload.data(), sizeof(out));
  EXPECT_EQ(std::make_tuple(out.attr_valid, out.attr_valid_nsec), kLongest);

  ASSERT_OK_AND_ASSIGN(auto listed, PlusEntries(kRootInode));
  ASSERT_TRUE(listed.contains("f"));
  const struct fuse_entry_out &plus = listed.at("f");
  EXPECT_EQ(std::make_tuple(plus.entry_valid, plus.entry_valid_nsec), kLongest);
  EXPECT_EQ(std::make_tuple(plus.attr_valid, plus.attr_valid_nsec), kLongest);
}

// A writable MAP_SHARED mapping outlives its open (formal/kcache.tla's
// unknown_until_forget): the kernel may store to the
// file with no request until its last FORGET. Until then each attribute
// reply carries a zero timeout and reads the backing, and the row stays
// unknown; a removed object, which has left written_, is replied with a
// zero timeout too. The harness stands for the stores with writes to the
// backing file; what a stat through the kernel shows is test/qemu/guest/
// kernel_cache_test.cc's.
TEST_F(DirCacheFSTest, AWrittenFilesAttributesAreAskedForUntilItsLastForget) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto timeout_of = [&](InodeId id) {
    struct fuse_getattr_in in = {};
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(id), body);
    struct fuse_attr_out out{};
    EXPECT_EQ(reply.error, 0);
    EXPECT_GE(reply.payload.size(), sizeof(out));
    if (reply.payload.size() >= sizeof(out)) {
      std::memcpy(&out, reply.payload.data(), sizeof(out));
    }
    return std::make_tuple(out.attr_valid, out.attr_valid_nsec, out.attr.size);
  };
  // The longest timeout (NamesAndAttributesAreRepliedWithTheLongestTimeout).
  constexpr uint64_t kLongest = std::numeric_limits<uint64_t>::max();
  constexpr uint32_t kLongestNs = 999'999'999;
  EXPECT_EQ(timeout_of(f), std::make_tuple(kLongest, kLongestNs, 0u));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);

  EXPECT_EQ(timeout_of(f), std::make_tuple(0u, 0u, 0u));
  AppendToFile(Path("f"), "stored");  // The mapping's store.
  EXPECT_EQ(timeout_of(f), std::make_tuple(0u, 0u, 6u));
  ASSERT_OK_AND_ASSIGN(CachedAttr unknown, GetAttr(ctx_, f));
  EXPECT_FALSE(unknown.valid);

  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr current, GetAttr(ctx_, f));
  EXPECT_TRUE(current.valid);
  EXPECT_EQ(current.st.st_size, 6);
  EXPECT_EQ(timeout_of(f), std::make_tuple(kLongest, kLongestNs, 6u));

  // Removed while open for writing, released with the kernel still holding
  // it: a removed object, answered from its held descriptor.
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  auto [reopen, refh] = Open(f, O_RDWR);
  ASSERT_EQ(reopen.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_EQ(Release(f, refh).error, 0);
  ASSERT_TRUE(Book()->IsRemoved(f));
  EXPECT_EQ(timeout_of(f), std::make_tuple(0u, 0u, 6u));
}

// A written file listed again after its close (here a readdirplus of its
// directory, whose listing went incomplete): the listing's record of it
// stays unknown too (Context::written), so a later store shows.
TEST_F(DirCacheFSTest, AWrittenFileListedAfterItsCloseStaysUnknown) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  auto [lookup, entry] = Lookup(d, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "f")));
  ASSERT_OK_AND_ASSIGN(CachedAttr listed, GetAttr(ctx_, f));
  EXPECT_FALSE(listed.valid);

  AppendToFile(Path("d/f"), "stored");  // The mapping's store.

  EXPECT_EQ(Getattr(f).second.size, 6u);
}

// Past the held-descriptor cap a written file's attribute requests read
// the backing by handle until its last FORGET, recording nothing: no
// transaction each.
TEST_F(DirCacheFSTest, PastTheCapAWrittenFilesGetattrRecordsNothing) {
  WriteFile(Path("f"));
  options_.max_held_fds = 0;
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  AppendToFile(Path("f"), "stored");
  counter_.Reset();

  auto [getattr, attr] = Getattr(f);

  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.size, 6u);
  EXPECT_EQ(counter_.counts().transactions, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, f));
  EXPECT_FALSE(row.valid);
}

// Nothing changed since the last release: one statx, no mutation (the
// inode stays clean), whether the FORGET comes alone or in a batch.
TEST_F(DirCacheFSTest, LastForgetOfAnUnchangedFileChangesNothing) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  auto [lf, ef] = Lookup(kRootInode, "f");
  auto [lg, eg] = Lookup(kRootInode, "g");
  ASSERT_EQ(lf.error, 0);
  ASSERT_EQ(lg.error, 0);
  const InodeId f = static_cast<InodeId>(ef.nodeid);
  const InodeId g = static_cast<InodeId>(eg.nodeid);
  for (InodeId id : {f, g}) {
    auto [open, fh] = Open(id, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  }
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  AppendToFile(Path("g"), "stored");

  BatchForget({{f, 1}, {g, 1}});
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_THAT(Dirty(), Contains(g));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr_g, GetAttr(ctx_, g));
  EXPECT_TRUE(attr_g.valid);
  EXPECT_EQ(attr_g.st.st_size, 6);
}

// A file that is gone from the backing filesystem by the time of its last
// FORGET: the re-read finds its handle stale and forgets the row, as any
// open by handle would.
TEST_F(DirCacheFSTest, LastForgetOfARemovedWrittenFileForgetsItsRow) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0),
              IsOk());  // Behind dcfs's back.
  Forget(f, 1);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// Without a held descriptor (none could be opened at its last close: here
// the descriptor limit), the last FORGET still makes the attributes
// unknown and the inode durably dirty, with no backing I/O; the next
// access re-reads them.
TEST_F(DirCacheFSTest, LastForgetWithoutAHeldDescriptorMarksUnknown) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  ASSERT_OK_AND_ASSIGN(int lowest_free, LowestFreeDescriptor());
  struct rlimit tight = saved;
  tight.rlim_cur = static_cast<rlim_t>(lowest_free);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, tight), IsOk());
  Reply release = Release(f, fh);  // Cannot hold a descriptor now.
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  ASSERT_EQ(release.error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());  // A sync point: f is clean.
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(Dirty(), Contains(f));
}

// Held descriptors stop at Options::max_held_fds (review M-1), leaving the
// rest of the descriptor limit to requests: with the limit a few above the
// cap, opens of other files still succeed after more files than that were
// written. A written file beyond the cap holds nothing (its last FORGET is
// the phase 1 alone), and a FORGET gives its held descriptor's place back.
TEST_F(DirCacheFSTest, HeldDescriptorsStopAtTheCap) {
  constexpr int kCap = 2;
  constexpr int kWritten = kCap + 6;
  constexpr int kReaders = 3;
  for (int i = 0; i < kWritten; ++i) WriteFile(Path(absl::StrCat("w", i)));
  for (int i = 0; i < kReaders; ++i) WriteFile(Path(absl::StrCat("r", i)));
  WriteFile(Path("later"));
  options_.max_held_fds = kCap;
  Start();
  auto lookup = [&](std::string_view name) {
    auto [reply, entry] = Lookup(kRootInode, name);
    EXPECT_EQ(reply.error, 0) << name;
    return static_cast<InodeId>(entry.nodeid);
  };
  std::vector<InodeId> written, readers;
  for (int i = 0; i < kWritten; ++i) {
    written.push_back(lookup(absl::StrCat("w", i)));
  }
  for (int i = 0; i < kReaders; ++i) {
    readers.push_back(lookup(absl::StrCat("r", i)));
  }
  const InodeId later = lookup("later");

  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  ASSERT_OK_AND_ASSIGN(int lowest_free, LowestFreeDescriptor());
  struct rlimit tight = saved;
  tight.rlim_cur = static_cast<rlim_t>(lowest_free + kCap + kReaders + 2);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, tight), IsOk());
  std::vector<std::pair<InodeId, uint64_t>> opened;
  for (InodeId id : written) {
    auto [open, fh] = Open(id, O_RDWR);
    EXPECT_EQ(open.error, 0);
    if (fh != 0) {
      EXPECT_EQ(Release(id, fh).error, 0);
    }
  }
  for (InodeId id : readers) {
    auto [open, fh] = Open(id, O_RDONLY);
    EXPECT_EQ(open.error, 0)
        << "open of reader " << id << " with " << kWritten << " files written";
    if (fh != 0) opened.emplace_back(id, fh);
  }
  for (auto [id, fh] : opened) EXPECT_EQ(Release(id, fh).error, 0);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());

  // Within the cap: held, so its FORGET re-reads through it.
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  Forget(written[0], 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr held, GetAttr(ctx_, written[0]));
  EXPECT_TRUE(held.valid);
  EXPECT_THAT(Dirty(), Not(Contains(written[0])));
  // Beyond it: the phase 1 alone.
  Forget(written[kCap], 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr unheld, GetAttr(ctx_, written[kCap]));
  EXPECT_FALSE(unheld.valid);
  EXPECT_THAT(Dirty(), Contains(written[kCap]));
  // written[0]'s FORGET gave its place back: a file written now is held.
  auto [open, fh] = Open(later, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(later, fh).error, 0);
  AppendToFile(Path("later"), "stored");
  Forget(later, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr refreshed, GetAttr(ctx_, later));
  EXPECT_TRUE(refreshed.valid);
  EXPECT_EQ(refreshed.st.st_size, 6);
}

// The reserve is half the limit, but at least 16Ki and at most 64Ki: a
// container's 64Ki limit still holds half of it.
TEST(DefaultMaxHeldFdsTest, LeavesAReserve) {
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(1024), 0u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(16384), 0u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(20000), 3616u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(65536), 32768u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(131072), 65536u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(1048576), 983040u);
}

// Holding no descriptor at all (cap 0) disables the workaround: said once,
// at WARNING, when dcfs starts, with what it costs; not again at each
// release.
TEST_F(DirCacheFSTest, NoHeldDescriptorsIsAWarningAtStartup) {
  WriteFile(Path("f"));
  options_.max_held_fds = 0;
  WarningCapture capture;
  Start();
  auto said = [&](std::string_view text) {
    return absl::c_count_if(capture.lines, [&](const std::string &line) {
      return absl::StrContains(line, text);
    });
  };
  EXPECT_EQ(said("no descriptors on written files"), 1)
      << absl::StrJoin(capture.lines, "\n");
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  for (int i = 0; i < 2; ++i) {
    auto [open, fh] = Open(f, O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(f, fh).error, 0);
  }
  EXPECT_EQ(said("hold a descriptor"), 0) << absl::StrJoin(capture.lines, "\n");
}

// A held descriptor is closed at the file's last FORGET, when dcfs removes
// the file (the removed record holds its own until the last FORGET), and at
// DESTROY: none outlives what it is held for.
TEST_F(DirCacheFSTest, HeldDescriptorsAreClosed) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  WriteFile(Path("h"));
  Start();
  absl::btree_map<std::string, InodeId> ids;
  for (const char *name : {"f", "g", "h"}) {
    auto [reply, entry] = Lookup(kRootInode, name);
    ASSERT_EQ(reply.error, 0);
    ids[name] = static_cast<InodeId>(entry.nodeid);
  }
  auto write_file = [&](InodeId id) {
    auto [open, fh] = Open(id, O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  };
  const int base = OpenFdCount();
  write_file(ids["f"]);
  EXPECT_EQ(OpenFdCount(), base + 1);
  Forget(ids["f"], 1);
  EXPECT_EQ(OpenFdCount(), base) << "after the last FORGET";

  write_file(ids["g"]);
  ASSERT_EQ(Unlink(kRootInode, "g").error, 0);
  EXPECT_EQ(OpenFdCount(), base + 1) << "the removed record's alone";
  Forget(ids["g"], 1);
  EXPECT_EQ(OpenFdCount(), base) << "after the removed file's last FORGET";

  write_file(ids["h"]);
  EXPECT_EQ(OpenFdCount(), base + 1);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(OpenFdCount(), base) << "after DESTROY";
}

// Counts phase 1s: each is a transaction, durable (a WAL fsync) unless
// every inode it names is already durably dirty.
class CountMutations : public ProtocolEvents {
 public:
  void MutationBegun(Context &, IdsFn ids, bool synced) override {
    ++begun;
    if (synced) ++synced_begun;
    ids([&](InodeId) { ++ids_named; });
  }
  int begun = 0;
  int synced_begun = 0;
  int ids_named = 0;
};

// The written files of one FORGET batch (or of DESTROY) that hold no
// descriptor -- or whose attributes changed -- share one phase 1, not one
// durable transaction each (review M-1).
TEST_F(DirCacheFSTest, ForgetBatchReconcilesInOnePhase1) {
  options_.max_held_fds = 0;
  const std::vector<std::string> names = {"a", "b", "c", "d", "e", "f"};
  for (const std::string &name : names) WriteFile(Path(name));
  Start();
  std::vector<InodeId> ids;
  for (const std::string &name : names) {
    auto [reply, entry] = Lookup(kRootInode, name);
    ASSERT_EQ(reply.error, 0);
    const InodeId id = static_cast<InodeId>(entry.nodeid);
    ids.push_back(id);
    auto [open, fh] = Open(id, O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  }
  ASSERT_THAT(SyncBacking(ctx_), IsOk());  // A sync point: all clean.
  CountMutations count;
  observers_->Add(&count);
  BatchForget({{ids[0], 1}, {ids[1], 1}, {ids[2], 1}});
  EXPECT_EQ(count.begun, 1);
  EXPECT_EQ(count.synced_begun, 1);
  EXPECT_EQ(count.ids_named, 3);
  // DESTROY likewise, for the rest.
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(count.begun, 2);
  EXPECT_EQ(count.ids_named, 6);
  observers_->Remove(&count);
  for (InodeId id : ids) {
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
    EXPECT_FALSE(attr.valid) << id;
    EXPECT_THAT(Dirty(), Contains(id));
  }
}

// A file written again after its last close keeps the descriptor it
// holds (no reopen): one that cannot be opened now (EMFILE) does not cost
// the one it has.
TEST_F(DirCacheFSTest, WrittenAgainKeepsItsHeldDescriptor) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [first, first_fh] = Open(f, O_RDWR);
  ASSERT_EQ(first.error, 0);
  ASSERT_EQ(Release(f, first_fh).error, 0);  // Held from here.
  auto [again, again_fh] = Open(f, O_RDWR);
  ASSERT_EQ(again.error, 0);
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  ASSERT_OK_AND_ASSIGN(int lowest_free, LowestFreeDescriptor());
  struct rlimit tight = saved;
  tight.rlim_cur = static_cast<rlim_t>(lowest_free);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, tight), IsOk());
  Reply release = Release(f, again_fh);  // No new descriptor possible.
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  ASSERT_EQ(release.error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  AppendToFile(Path("f"), "stored");
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_size, 6);
}

// At unmount the kernel sends no FORGETs: a written file the kernel still
// held is reconciled at DESTROY instead.
TEST_F(DirCacheFSTest, DestroyReconcilesWrittenFiles) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  AppendToFile(Path("f"), "stored");
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, f));
  EXPECT_TRUE(after.valid);
  EXPECT_EQ(after.st.st_size, 6);
  EXPECT_THAT(Dirty(), Contains(f));
}

// A removexattr of a fifo: the kernel keeps user.* xattrs to regular files
// and directories (fs/xattr.c:xattr_permission, Linux v7.3-rc7), so the
// test uses trusted.*, which the daemon (root, CAP_SYS_ADMIN) may change on
// any object. A fifo cannot be reopened as a file, so the backing call goes
// through its O_PATH descriptor (RemoveXattrOPath, by /proc/self/fd).
TEST_F(DirCacheFSTest, RemovexattrOfAFifoReachesTheBackingThroughItsOPathFd) {
  ASSERT_THAT(BackingMknodat(DirFd::Cwd(), Path("p"), S_IFIFO | 0644, 0),
              IsOk());
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("p"), "trusted.k", v, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId p, Id("p"));
  char buf[sizeof(v)];
  ASSERT_THAT(BackingGetxattr(Path("p"), "trusted.k", buf, sizeof(buf)),
              IsOkAndHolds(sizeof(v)));
  ASSERT_EQ(Getxattr(p, "trusted.k", uint32_t{sizeof(buf)}).error, 0);

  EXPECT_EQ(Removexattr(p, "trusted.k").error, 0);

  // The backing lost it, and the cache agrees.
  EXPECT_EQ(
      ErrnoOf(
          BackingGetxattr(Path("p"), "trusted.k", buf, sizeof(buf)).status()),
      ENODATA);
  EXPECT_EQ(Getxattr(p, "trusted.k", uint32_t{sizeof(buf)}).error, -ENODATA);
  EXPECT_THAT(ListXattrs(ctx_, p),
              IsOkAndHolds(::testing::Optional(IsEmpty())));
}

// --- Changing removed objects (step 23.2) ---------------------------------
//
// An object removed while the kernel still holds its nodeid (an O_PATH
// descriptor on an unlinked file, a removed working directory) has no row;
// its removed_ record answers the kernel. Changes to it are applied through
// the descriptor the record holds, and every read of it goes to that
// descriptor, so nothing cached can be stale after one.

TEST_F(DirCacheFSTest, RemovedFileCanBeChanged) {
  WriteFile(Path("f"));
  AppendToFile(Path("f"), "hello");
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  // Keep the object alive as the kernel's reference would (the record
  // holds its own descriptor; this one lets the test look at the object).
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));

  EXPECT_EQ(Chmod(f, S_IFREG | 0600).error, 0);
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  truncate.size = 2;
  std::string body;
  AppendBytes(body, truncate);
  EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(f), body).error, 0);
  EXPECT_EQ(Setxattr(f, "user.k", "v").error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held_fd));
  EXPECT_EQ(st.st_mode & 07777, 0600u);
  EXPECT_EQ(st.st_size, 2);
  EXPECT_EQ(st.st_nlink, 0u);
  auto [getattr, attr] = Getattr(f);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.mode & 07777, 0600u);
  EXPECT_EQ(attr.size, 2u);
  Reply value = Getxattr(f, "user.k");
  ASSERT_EQ(value.error, 0);
  struct fuse_getxattr_out size{};
  ASSERT_GE(value.payload.size(), sizeof(size));
  std::memcpy(&size, value.payload.data(), sizeof(size));
  EXPECT_EQ(size.size, 1u);

  std::string name = "user.k";
  name.push_back('\0');
  EXPECT_EQ(Send(FUSE_REMOVEXATTR, static_cast<uint64_t>(f), name).error, 0);
  EXPECT_EQ(Getxattr(f, "user.k").error, -ENODATA);

  // A change the backing filesystem refuses is replied as it refused it.
  struct fuse_setxattr_in replace = {};
  replace.size = 1;
  replace.flags = XATTR_REPLACE;
  std::string replace_body(reinterpret_cast<const char *>(&replace),
                           FUSE_COMPAT_SETXATTR_IN_SIZE);
  replace_body.append("user.absent");
  replace_body.push_back('\0');
  replace_body.append("v");
  EXPECT_EQ(Send(FUSE_SETXATTR, static_cast<uint64_t>(f), replace_body).error,
            -ENODATA);

  // Reopened (an open of /proc/<pid>/fd/<n>): through the held descriptor.
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  EXPECT_TRUE(fs_->HasOpenFiles(f));
  EXPECT_EQ(Fsync(f, fh).error, 0);
  // A fallocate has no row to begin a mutation on: it goes through the open's
  // descriptor, and the object grows.
  struct fuse_fallocate_in falloc = {};
  falloc.fh = fh;
  falloc.length = 4096;
  std::string falloc_body;
  AppendBytes(falloc_body, falloc);
  EXPECT_EQ(Send(FUSE_FALLOCATE, static_cast<uint64_t>(f), falloc_body).error,
            0);
  ASSERT_OK_AND_ASSIGN(struct stat grown, BackingFstat(held_fd));
  EXPECT_EQ(grown.st_size, 4096);
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  // Still answered after the release, until the kernel forgets it.
  EXPECT_EQ(Getattr(f).first.error, 0);
  Forget(f, 1);
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  EXPECT_EQ(Chmod(f, S_IFREG | 0644).error, -ESTALE);
}

TEST_F(DirCacheFSTest, RemovedDirectoryCanBeChanged) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(lookup.error, 0);
  const InodeId d = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held_fd,
      BackingOpenat(DirFd::Cwd(), Path("d"), O_RDONLY | O_DIRECTORY));
  std::string body = "d";
  body.push_back('\0');
  ASSERT_EQ(Send(FUSE_RMDIR, kRootInode, body).error, 0);

  EXPECT_EQ(Chmod(d, S_IFDIR | 0700).error, 0);
  EXPECT_EQ(Setxattr(d, "user.k", "v").error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(held_fd));
  EXPECT_EQ(st.st_mode & 07777, 0700u);
  auto [getattr, attr] = Getattr(d);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.mode & 07777, 0700u);
  // A truncate of a directory: the backing filesystem's EISDIR.
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  std::string truncate_body;
  AppendBytes(truncate_body, truncate);
  EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(d), truncate_body).error,
            -EISDIR);
  // fsync of the removed directory (through an OPENDIR'd handle).
  ASSERT_EQ(Opendir(d).error, 0);
  EXPECT_EQ(Fsyncdir(d).error, 0);
}

// Step 23.9: LINK of a removed object answers what the backing filesystem
// answers for the same object: a link of the descriptor dcfs holds
// (linkat AT_EMPTY_PATH). An unlinked file: ENOENT (vfs_link refuses an
// inode with no link that O_TMPFILE did not make linkable); a removed
// directory: EPERM (no directory is hard-linked). Each is compared with the
// same operation on the backing filesystem, through a descriptor the test
// holds on the same object.
TEST_F(DirCacheFSTest, LinkOfARemovedObjectAnswersAsTheBacking) {
  WriteFile(Path("f"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  auto [lookup_f, entry_f] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup_f.error, 0);
  auto [lookup_d, entry_d] = Lookup(kRootInode, "d");
  ASSERT_EQ(lookup_d.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor f_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_OK_AND_ASSIGN(FileDescriptor d_fd,
                       BackingOpenat(DirFd::Cwd(), Path("d"), O_PATH));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root_fd,
                       BackingOpenat(DirFd::Cwd(), Path(""), O_RDONLY));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  std::string rmdir_body = "d";
  rmdir_body.push_back('\0');
  ASSERT_EQ(Send(FUSE_RMDIR, kRootInode, rmdir_body).error, 0);

  const int f_backing =
      ErrnoOf(BackingLinkat(f_fd, "", root_fd, "f-back", AT_EMPTY_PATH));
  EXPECT_EQ(f_backing, ENOENT) << "the backing filesystem's answer";
  EXPECT_EQ(
      Link(static_cast<InodeId>(entry_f.nodeid), kRootInode, "f-link").error,
      -f_backing)
      << "an unlinked file";
  const int d_backing =
      ErrnoOf(BackingLinkat(d_fd, "", root_fd, "d-back", AT_EMPTY_PATH));
  EXPECT_EQ(d_backing, EPERM) << "the backing filesystem's answer";
  EXPECT_EQ(
      Link(static_cast<InodeId>(entry_d.nodeid), kRootInode, "d-link").error,
      -d_backing)
      << "a removed directory";
  // Neither name appeared, and the cache says so after the failed links.
  EXPECT_EQ(
      ErrnoOf(BackingFstatat(DirFd::Cwd(), Path("f-link"), AT_SYMLINK_NOFOLLOW)
                  .status()),
      ENOENT);
  EXPECT_EQ(Lookup(kRootInode, "f-link").second.nodeid, 0u)
      << "a negative entry (nodeid 0)";
  EXPECT_EQ(Lookup(kRootInode, "d-link").second.nodeid, 0u)
      << "a negative entry (nodeid 0)";
}

// Step 23.9 (review): the one removed object Linux links back: an
// O_TMPFILE file (not O_EXCL) that was closed without a name while the
// kernel still holds it (an O_PATH descriptor through /proc/self/fd). Its
// last release retired its row into a removed record; the LINK succeeds on
// the backing filesystem as it does there, and is recorded as a create is:
// the record's nodeid comes back with its row, the name links to it, and
// the row is dirty (a power loss that loses the link must not leave it
// valid).
TEST_F(DirCacheFSTest, LinkOfAClosedTmpfileGivesItsNodeidAName) {
  Start();
  // The backing filesystem's own answer, for the same sequence.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor ref,
      BackingOpenat(DirFd::Cwd(), Path(""), O_TMPFILE | O_RDWR, 0644));
  ASSERT_OK_AND_ASSIGN(FileDescriptor ref_path,
                       BackingOpenat(DirFd::Cwd(), ProcFdPath(ref), O_PATH));
  ref = FileDescriptor();
  EXPECT_THAT(
      BackingLinkat(ref_path, "", DirFd::Cwd(), Path("ref"), AT_EMPTY_PATH),
      IsOk())
      << "the backing filesystem links it";

  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  auto [reply, entry] = LinkEntry(tmp.id, kRootInode, "t");
  ASSERT_EQ(reply.error, 0) << "as the backing filesystem";
  EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(tmp.id)) << "its own nodeid";
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, tmp.id));
  EXPECT_EQ(attr.backing_ino, InoOf(Path("t")));
  EXPECT_EQ(Cached(kRootInode, "t"),
            std::make_pair(LookupResult::Kind::kFound, attr.backing_ino));
  EXPECT_THAT(Dirty(), Contains(tmp.id)) << "a created row is dirty";
}

// A mount the host makes below the source after the start is not seen: the
// source is read through a clone of its mount, which has no mounts below it,
// so the directory the mount covers is served as itself, and writable
// (CloneSource).
TEST_F(DirCacheFSTest, AMountBelowTheSourceServesTheDirectoryItCovers) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("mp/covered"));
  ino_t covered = InoOf(Path("mp"));
  Start();
  ASSERT_THAT(BackingMount("tmpfs", Path("mp"), "tmpfs", 0, nullptr), IsOk());
  absl::Cleanup unmount = [this] {
    EXPECT_THAT(BackingUmount2(Path("mp"), 0), IsOk());
  };
  WriteFile(Path("mp/on_tmpfs"));

  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.ino, covered);
  InodeId mp = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(List(mp, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "covered")));
  EXPECT_EQ(Mkdir(mp, "made").first.error, 0);
  std::move(unmount).Invoke();
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("mp/made")), IsOk());
}

// --- Boundary stubs (step 23.5) -------------------------------------------
//
// A subvolume boundary below the source is served as a stub directory:
// listed, looked up as a directory with its subvolume's nodeid, 2^63 plus
// its tree id (as its inode number too), and generation, from its uuid
// (dcfs/subvolume.h), and anything inside it ENOTSUP; renaming it, or a
// rename or link into it, EXDEV.

TEST_F(DirCacheFSTest, BoundaryIsAStubDirectory) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // After d's row, before its listing.
  SubvolumeIdentity mp = FakeSubvolume("d/mp");
  WriteFile(Path("d/mp/inside"));

  EXPECT_THAT(List(d, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "f", "mp")));
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "f", "mp")));
  auto [lookup, entry] = Lookup(d, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.nodeid, mp.nodeid);
  EXPECT_EQ(entry.attr.ino, entry.nodeid);
  EXPECT_EQ(entry.generation, mp.generation);
  EXPECT_TRUE(S_ISDIR(entry.attr.mode));
  EXPECT_EQ(entry.attr.mode & 07777, 0751u);  // The boundary root's.
  const InodeId stub = static_cast<InodeId>(entry.nodeid);

  // The same stub every time.
  auto [again, entry_again] = Lookup(d, "mp");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(entry_again.nodeid, entry.nodeid);
  EXPECT_EQ(entry_again.generation, entry.generation);
  auto [getattr, attr] = Getattr(stub);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.ino, entry.nodeid);
  EXPECT_TRUE(S_ISDIR(attr.mode));
  auto [dotdot, dotdot_entry] = Lookup(stub, "..");
  ASSERT_EQ(dotdot.error, 0);
  EXPECT_EQ(dotdot_entry.nodeid, static_cast<uint64_t>(d));

  // Anything inside: ENOTSUP.
  EXPECT_EQ(Lookup(stub, "inside").first.error, -ENOTSUP);
  EXPECT_EQ(Opendir(stub).error, -ENOTSUP);
  EXPECT_EQ(Mkdir(stub, "x").first.error, -ENOTSUP);
  EXPECT_EQ(Create(stub, "x", O_RDWR | O_CREAT).reply.error, -ENOTSUP);
  EXPECT_EQ(Unlink(stub, "inside").error, -ENOTSUP);
  EXPECT_EQ(Chmod(stub, S_IFDIR | 0700).error, -ENOTSUP);
  EXPECT_EQ(Setxattr(stub, "user.x", "v").error, -ENOTSUP);
  // No xattrs (the kernel asks for its ACLs in permission checks).
  EXPECT_EQ(Getxattr(stub, "system.posix_acl_access").error, -ENODATA);
  // Across it: EXDEV.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d));
  EXPECT_EQ(Rename(d, "f", stub, "f").error, -EXDEV);
  EXPECT_EQ(Rename(stub, "inside", d, "g").error, -EXDEV);
  EXPECT_EQ(Rename(d, "mp", d, "mp2").error, -EXDEV);
  EXPECT_EQ(Link(f, stub, "f").error, -EXDEV);

  // Nothing reached either side of the boundary.
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d/mp/inside")), IsOk());
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), Path("d/mp/x")).ok());
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), Path("d/mp/f")).ok());
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d/f")), IsOk());
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), Path("d/mp2")).ok());
}

// For coverage only: the branches of Lookup's "." and ".." on a stub with
// no row, off btrfs. All answer ESTALE, as they did before subvolume
// handles decoded (RequireAttr's), so this shows no behaviour: a
// subvolume's ".." asks the backing (SubvolumeParent), where no
// btrfs tree opens on ext4, and a placeholder has no tree to ask (B9). The
// decode itself is tested in backing_boundary_test and subvolume_test.
TEST_F(DirCacheFSTest, StubsWithNoRowAreStaleOffBtrfs) {
  Start();
  // chosen: a tree id no subvolume has here (nothing is made).
  constexpr uint64_t kTreeId = 5;
  InodeId stub = static_cast<InodeId>(kSubvolumeNodeidBase + kTreeId);
  EXPECT_EQ(Lookup(stub, "..").first.error, -ESTALE);
  InodeId placeholder = static_cast<InodeId>(kPlaceholderNodeidBase);
  EXPECT_EQ(Lookup(placeholder, ".").first.error, -ESTALE);
  EXPECT_EQ(Lookup(placeholder, "..").first.error, -ESTALE);
}

// Writes inside a subvolume never pass through dcfs: a stub's replies carry
// its root's attributes as they are now, read through a descriptor pinned
// on the root, with no attribute timeout, so that the kernel asks again at
// each stat (formal/subvol_pins.tla, AttrsLive).
TEST_F(DirCacheFSTest, AStubAnswersItsRootsAttributesNow) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
  InodeId stub = static_cast<InodeId>(entry.nodeid);

  // Behind dcfs's back: a file written inside, and the root's mode (which,
  // unlike its times, always differs afterwards).
  WriteFile(Path("mp/written"));
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("mp"), 0700, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat root,
                       BackingFstatat(DirFd::Cwd(), Path("mp")));
  auto [getattr, attr] = Getattr(stub);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.ino, entry.nodeid);
  EXPECT_EQ(attr.mode, root.st_mode);
  EXPECT_EQ(attr.size, static_cast<uint64_t>(root.st_size));
  EXPECT_EQ(attr.mtime, static_cast<uint64_t>(root.st_mtim.tv_sec));
  EXPECT_EQ(attr.mtimensec, static_cast<uint32_t>(root.st_mtim.tv_nsec));
  EXPECT_EQ(attr.ctime, static_cast<uint64_t>(root.st_ctim.tv_sec));
  EXPECT_EQ(attr.ctimensec, static_cast<uint32_t>(root.st_ctim.tv_nsec));
  auto [again, again_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(again_entry.attr.mode, root.st_mode);
}

// One pin per stub dcfs has handed out, taken by its first entry reply (a
// LOOKUP, a READDIRPLUS entry) and kept until DESTROY, through the kernel's
// FORGETs (so that a stat after the host evicted the root's inode reads
// nothing: F1549, formal/subvol_pins.tla, PinsKept); a reply that did not
// reach the kernel keeps the pin it took, and no stub has more than one.
TEST_F(DirCacheFSTest, AStubIsPinnedUntilDcfsStops) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  ASSERT_THAT(List(kRootInode, false), IsOk());
  int base = OpenFdCount();
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  EXPECT_EQ(OpenFdCount(), base + 1);
  ASSERT_EQ(Lookup(kRootInode, "mp").first.error, 0);
  ASSERT_EQ(Getattr(stub).first.error, 0);
  EXPECT_EQ(OpenFdCount(), base + 1) << "one pin per stub";
  Forget(stub, 1);
  EXPECT_EQ(OpenFdCount(), base + 1) << "after a FORGET that is not the last";
  Forget(stub, 1);
  EXPECT_EQ(OpenFdCount(), base + 1) << "after the last FORGET";

  ASSERT_EQ(Lookup(kRootInode, "mp").first.error, 0);
  EXPECT_EQ(OpenFdCount(), base + 1) << "a LOOKUP after it reuses the pin";
  Forget(stub, 1);
  EXPECT_EQ(Getattr(stub).first.error, 0);
  EXPECT_EQ(OpenFdCount(), base + 1) << "after a GETATTR of a stub not held";
  fail_next_reply_ = ENOENT;
  Lookup(kRootInode, "mp");
  EXPECT_EQ(OpenFdCount(), base + 1) << "after a LOOKUP reply that failed";
  fail_next_reply_ = ENOENT;
  ASSERT_THAT(List(kRootInode, true), IsOkAndHolds(Contains("mp")));
  EXPECT_EQ(OpenFdCount(), base + 1) << "after a READDIRPLUS reply that failed";

  ASSERT_THAT(List(kRootInode, true), IsOkAndHolds(Contains("mp")));
  EXPECT_EQ(OpenFdCount(), base + 1) << "a READDIRPLUS entry";
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(OpenFdCount(), base) << "after DESTROY";
}

// A stub whose row went after the kernel forgot its nodeid (a relisting, or
// the cascade of its parent's inode row) is named by no request any more:
// the next sync point's sweep checks its pin live and lets go of a deleted
// subvolume's, so that its space is freed and the descriptors do not grow
// (formal/subvol_pins.tla, Sweep; DeadUnlistedPinDropped). A live
// subvolume's pin stays: its row, made again, has the same nodeid.
TEST_F(ClockTest, ASweepDropsTheUnlistedPinOfADeletedSubvolume) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeSubvolume("d/mp");
  int base = OpenFdCount();
  auto [lookup, entry] = Lookup(d, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(OpenFdCount(), base + 1);
  Forget(stub, 1);
  ASSERT_THAT(DeleteInode(ctx_, d), IsOk());
  ASSERT_TRUE(absl::IsNotFound(GetSubvolume(ctx_, stub).status()))
      << "its row went with its parent's";

  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base + 1) << "a live subvolume's pin stays";

  OpenByHandleFailures() = {ESTALE};
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base) << "a deleted one's goes";
}

// The sweep's other cases, over the same stub whose row went with its
// parent's.
class SweepTest : public ClockTest {
 protected:
  // A pinned stub the kernel forgot, whose row went; `base_` is the fd count
  // without its pin.
  void PinAStubAndLoseItsRow(bool count_the_drop = true) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
    Start();
    ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
    FakeSubvolume("d/mp");
    base_ = OpenFdCount();
    auto [lookup, entry] = Lookup(d, "mp");
    ASSERT_EQ(lookup.error, 0);
    stub_ = static_cast<InodeId>(entry.nodeid);
    Forget(stub_, 1);
    if (!count_the_drop) {
      ASSERT_THAT(db_.Exec("DROP TRIGGER subvolumes_dropped"), IsOk());
    }
    ASSERT_THAT(DeleteInode(ctx_, d), IsOk());
  }

  int base_ = 0;
  InodeId stub_ = 0;
};

// The sweep looks at the pins only once a row was dropped since the last
// sweep (cache_state.subvolume_rows_dropped, a trigger's count). Here the
// trigger is dropped, so that a row goes with the count unmoved: the sweep
// makes no per-pin lookup, so the pin of the row-less stub is not reopened
// (a failing reopen stays unused) and stays.
TEST_F(SweepTest, ASweepWithNoRowDroppedLooksAtNoPin) {
  ASSERT_NO_FATAL_FAILURE(PinAStubAndLoseItsRow(/*count_the_drop=*/false));
  ASSERT_TRUE(absl::IsNotFound(GetSubvolume(ctx_, stub_).status()));
  OpenByHandleFailures() = {EIO};
  AllLogCapture log;
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base_ + 1);
  EXPECT_THAT(OpenByHandleFailures(), ::testing::SizeIs(1))
      << "no pin was reopened";
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not check the pin"),
            0)
      << log.Dump();
  OpenByHandleFailures().clear();
}

// A sweep that settled every pin records the counter it saw: a row that goes
// afterwards without moving it (the trigger is dropped here) is not looked
// for, so the pin of the second stub is not reopened and stays.
TEST_F(SweepTest, ASettledSweepRecordsTheCounter) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d2"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d2/mp2"), 0755), IsOk());
  FakeSubvolume("d2/mp2");
  ASSERT_NO_FATAL_FAILURE(PinAStubAndLoseItsRow());
  ASSERT_OK_AND_ASSIGN(InodeId d2, Id("d2"));
  auto [lookup, entry] = Lookup(d2, "mp2");
  ASSERT_EQ(lookup.error, 0);
  Forget(static_cast<InodeId>(entry.nodeid), 1);
  ASSERT_EQ(OpenFdCount(), base_ + 2);

  // The first sweep: the first stub's row is gone and it is deleted.
  OpenByHandleFailures() = {ESTALE};
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  ASSERT_EQ(OpenFdCount(), base_ + 1) << "the deleted subvolume's pin went";
  ASSERT_THAT(OpenByHandleFailures(), ::testing::IsEmpty());

  // The second stub's row goes, uncounted: the next sweep does not look.
  ASSERT_THAT(db_.Exec("DROP TRIGGER subvolumes_dropped"), IsOk());
  ASSERT_THAT(DeleteInode(ctx_, d2), IsOk());
  OpenByHandleFailures() = {EIO};
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base_ + 1);
  EXPECT_THAT(OpenByHandleFailures(), ::testing::SizeIs(1))
      << "no pin was reopened";
  OpenByHandleFailures().clear();
}

// A row dropped for another subvolume makes the sweep look at the pins: the
// one whose row is gone is checked (deleted: dropped), the one whose row is
// listed stays unchecked and held.
TEST_F(SweepTest, ADroppedRowOfAnotherSubvolumeMakesTheSweepLook) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("live"), 0755), IsOk());
  FakeSubvolume("live");
  ASSERT_NO_FATAL_FAILURE(PinAStubAndLoseItsRow());
  // The pin of "live", whose row stays.
  ASSERT_EQ(Lookup(kRootInode, "live").first.error, 0);
  ASSERT_EQ(OpenFdCount(), base_ + 2);
  OpenByHandleFailures() = {ESTALE};
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base_ + 1)
      << "the deleted subvolume's pin went, the listed one's stayed";
  EXPECT_THAT(OpenByHandleFailures(), ::testing::IsEmpty())
      << "one pin was reopened: the one with no row";
}

// The sweep checks the pins one inode after the other, not in a hash
// table's order (which an absl hash seeds with an address): each check is a
// row read and a reopen of the pin's handle, here failing with EIO so that
// the log names each pin as it is checked. Twelve stubs, a hash order equal
// to the inode order by chance is one in 12!.
TEST_F(SweepTest, ASweepChecksThePinsInInodeOrder) {
  constexpr int kStubs = 12;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < kStubs; ++i) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(),
                               Path(absl::StrFormat("d/mp%02d", i)), 0755),
                IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  for (int i = 0; i < kStubs; ++i) {
    FakeSubvolume(absl::StrFormat("d/mp%02d", i));  // Before d's listing.
  }
  std::vector<InodeId> stubs;
  for (int i = 0; i < kStubs; ++i) {
    auto [lookup, entry] = Lookup(d, absl::StrFormat("mp%02d", i));
    ASSERT_EQ(lookup.error, 0);
    stubs.push_back(static_cast<InodeId>(entry.nodeid));
  }
  absl::c_sort(stubs);
  for (InodeId stub : stubs) Forget(stub, 1);
  ASSERT_THAT(DeleteInode(ctx_, d), IsOk());
  OpenByHandleFailures().assign(kStubs, EIO);
  AllLogCapture log;
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  std::vector<InodeId> in_log_order;
  for (const auto &[severity, line] : log.lines) {
    for (InodeId stub : stubs) {
      if (absl::StrContains(
              line, absl::StrCat("could not check the pin of subvolume "
                                 "nodeid ",
                                 static_cast<uint64_t>(stub), " with"))) {
        in_log_order.push_back(stub);
      }
    }
  }
  EXPECT_THAT(in_log_order, ElementsAreArray(stubs)) << log.Dump();
  OpenByHandleFailures().clear();
}

// DESTROY lets go of the pins in inode order (the descriptors of the
// subvolumes' roots; the last close of a deleted subvolume's frees it).
TEST_F(SweepTest, DestroyClosesThePinsInInodeOrder) {
  constexpr int kStubs = 12;  // As ASweepChecksThePinsInInodeOrder.
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < kStubs; ++i) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(),
                               Path(absl::StrFormat("d/mp%02d", i)), 0755),
                IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  for (int i = 0; i < kStubs; ++i) {
    FakeSubvolume(absl::StrFormat("d/mp%02d", i));  // Before d's listing.
  }
  std::vector<std::pair<InodeId, ino_t>> stubs;
  for (int i = 0; i < kStubs; ++i) {
    std::string name = absl::StrFormat("mp%02d", i);
    auto [lookup, entry] = Lookup(d, name);
    ASSERT_EQ(lookup.error, 0);
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::Cwd(), Path("d/" + name));
    ASSERT_THAT(st, IsOk());
    stubs.emplace_back(static_cast<InodeId>(entry.nodeid), st->st_ino);
  }
  absl::c_sort(stubs);
  std::vector<ino_t> expected;
  expected.reserve(stubs.size());
  for (const auto &[id, ino] : stubs) expected.push_back(ino);
  CloseRecorder recorder;
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_THAT(recorder.Among(expected), ElementsAreArray(expected));
}

// A pin whose reopen fails other than with ESTALE says nothing of its
// subvolume: it stays, and the failure is logged.
TEST_F(SweepTest, ASweepKeepsAPinItCannotCheck) {
  ASSERT_NO_FATAL_FAILURE(PinAStubAndLoseItsRow());
  ASSERT_TRUE(absl::IsNotFound(GetSubvolume(ctx_, stub_).status()));
  OpenByHandleFailures() = {EIO};
  AllLogCapture log;
  clock_.AdvanceTime(ctx_.writeback.period);
  Tick();
  EXPECT_EQ(OpenFdCount(), base_ + 1) << "the pin stays";
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not check the pin"),
            1)
      << log.Dump();
}

// A stub not pinned yet whose name no longer holds its subvolume (gone,
// another subvolume, a file) is an out-of-band change: ESTALE, and the
// name is marked unknown, so that the kernel's LOOKUP_REVAL retry finds
// what it holds now. Each change is made after a listing, as the parent's
// own out-of-band change makes the next request relist it.
TEST_F(DirCacheFSTest, AStubWhoseNameNoLongerHoldsItIsStale) {
  for (std::string_view name : {"gone", "other", "file"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  Start();
  for (std::string_view name : {"gone", "other", "file"}) {
    FakeSubvolume(name);
  }
  ASSERT_THAT(List(kRootInode, false), IsOk());
  int base = OpenFdCount();
  AllLogCapture log;

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("gone"), AT_REMOVEDIR),
              IsOk());
  EXPECT_EQ(Lookup(kRootInode, "gone").first.error, -ESTALE);
  EXPECT_EQ(Cached(kRootInode, "gone").first, LookupResult::Kind::kUnknown);
  auto [absent, absent_entry] = Lookup(kRootInode, "gone");
  EXPECT_EQ(absent.error, 0);
  EXPECT_EQ(absent_entry.nodeid, 0u) << "a negative entry";

  ASSERT_THAT(List(kRootInode, false), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("other"), AT_REMOVEDIR),
              IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("other"), 0755), IsOk());
  SubvolumeIdentity other = FakeSubvolume("other");
  EXPECT_EQ(Lookup(kRootInode, "other").first.error, -ESTALE);
  auto [now, now_entry] = Lookup(kRootInode, "other");
  ASSERT_EQ(now.error, 0);
  EXPECT_EQ(now_entry.nodeid, other.nodeid);
  EXPECT_EQ(now_entry.generation, other.generation);
  Forget(static_cast<InodeId>(now_entry.nodeid), 1);

  ASSERT_THAT(List(kRootInode, false), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("file"), AT_REMOVEDIR),
              IsOk());
  WriteFile(Path("file"));
  EXPECT_EQ(Lookup(kRootInode, "file").first.error, -ESTALE);
  auto [file, file_entry] = Lookup(kRootInode, "file");
  ASSERT_EQ(file.error, 0);
  EXPECT_TRUE(S_ISREG(file_entry.attr.mode));

  EXPECT_EQ(OpenFdCount(), base + 1) << "the pin of the new subvolume";
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning, "no longer holds its subvolume"),
      3)
      << log.Dump();
}

// A READDIRPLUS that meets a stub whose name no longer holds its subvolume
// (PinBoundary: ESTALE, the name marked unknown) lists it as a READDIR
// would, from its row, with no entry for the kernel to link (nodeid 0), and
// goes on with the rest: getdents is not retried, so failing it would lose
// the listing. A lookup of the name then finds what it holds now.
TEST_F(DirCacheFSTest, AReaddirplusMeetingAMovedStubListsItPlainly) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("a"));
  WriteFile(Path("z"));
  Start();
  SubvolumeIdentity mp = FakeSubvolume("mp");
  ASSERT_THAT(List(kRootInode, false), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("mp"), AT_REMOVEDIR), IsOk());
  WriteFile(Path("mp"));  // behind dcfs's back

  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(kRootInode));
  EXPECT_THAT(entries,
              ElementsAre(Key("."), Key(".."), Key("a"), Key("mp"), Key("z")));
  EXPECT_EQ(entries["mp"].nodeid, 0u) << "nothing for the kernel to link";
  EXPECT_EQ(entries["mp"].attr.ino, mp.nodeid) << "the row's, as READDIR's";
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_TRUE(S_ISREG(entry.attr.mode));
}

// A pinned stub's root is checked live before each reply, by reopening its
// handle (CheckPinLive; russ, 2026-12-15: "Check on each stat,
// accept residue"). ESTALE means it is gone: the pin goes, the name is
// marked unknown, and the reply is ESTALE, as for any name that changed.
// Any other error (EMFILE here) says nothing of the subvolume: it comes
// back as it is, and the pin stays.
TEST_F(DirCacheFSTest, APinnedStubIsCheckedLiveBeforeEachReply) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  ASSERT_THAT(List(kRootInode, false), IsOk());
  int base = OpenFdCount();
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(OpenFdCount(), base + 1);

  OpenByHandleFailures() = {EMFILE};
  EXPECT_EQ(Getattr(stub).first.error, -EMFILE);
  EXPECT_EQ(OpenFdCount(), base + 1) << "the pin stays";
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kRefused);
  EXPECT_EQ(Getattr(stub).first.error, 0);

  AllLogCapture log;
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(stub).first.error, -ESTALE);
  EXPECT_EQ(OpenFdCount(), base) << "the pin goes";
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning, "no longer holds its subvolume"),
      1)
      << log.Dump();
}

// A root moved out of SOURCE behind dcfs's back still lives, so its pin
// still answers; dcfs learns its name is gone from a listing of the
// parent, which drops the stub's row. From then on the stub is ESTALE and
// its pin is gone, through a GETATTR or any request on it
// (formal/subvol_pins.tla, UnlistedNotServed).
TEST_F(DirCacheFSTest, AStubsPinGoesOnceAListingFindsItGone) {
  for (std::string_view name : {"a", "b"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  Start();
  FakeSubvolume("a");
  FakeSubvolume("b");
  ASSERT_THAT(List(kRootInode, false), IsOk());
  int base = OpenFdCount();
  absl::btree_map<std::string, InodeId> stubs;
  for (std::string_view name : {"a", "b"}) {
    auto [lookup, entry] = Lookup(kRootInode, name);
    ASSERT_EQ(lookup.error, 0);
    stubs[std::string(name)] = static_cast<InodeId>(entry.nodeid);
    ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                                 absl::StrCat(source_, "-moved-", name), 0),
                IsOk());
  }
  absl::Cleanup moved = [this] {
    for (std::string_view name : {"a", "b"}) {
      RemoveAll(absl::StrCat(source_, "-moved-", name));
    }
  };
  EXPECT_EQ(Getattr(stubs["a"]).first.error, 0) << "the pin still answers";
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  EXPECT_THAT(List(kRootInode, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
  EXPECT_EQ(OpenFdCount(), base + 2);
  EXPECT_EQ(Getattr(stubs["a"]).first.error, -ESTALE);
  EXPECT_EQ(OpenFdCount(), base + 1);
  EXPECT_EQ(Opendir(stubs["b"]).error, -ESTALE);
  EXPECT_EQ(OpenFdCount(), base);
}

// Inode 2 is a btrfs snapshot's placeholder of a nested subvolume only on
// btrfs: ext4's root directory is inode 2 too (fs/ext4/ext4.h:
// EXT4_ROOT_INO). A boundary of inode 2 on another filesystem is a
// subvolume like any other, its identity asked of it.
TEST_F(DirCacheFSTest, InodeTwoIsAPlaceholderOnlyOnBtrfs) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  SubvolumeIdentity p = FakeSubvolume("p");
  FakeInodeNumbers()[InoOf(Path("p"))] = 2;
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.nodeid, p.nodeid);
  EXPECT_EQ(entry.generation, p.generation);
}

// A placeholder is made at each LOOKUP of its name, its atime its parent's
// then, and kept until the kernel forgets it: a GETATTR in between answers
// the instance the lookup made, as btrfs answers a held one
// (kernel_facts_btrfs_subvol_test's AHeldPlaceholderIsNotMadeAnew).
TEST_F(DirCacheFSTest, APlaceholderIsMadeAtEachLookupAndKeptBetween) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  FakePlaceholder("p");
  // chosen: atimes no clock gives now.
  constexpr int64_t kFirstAtime = 1000000000;
  constexpr int64_t kSecondAtime = 1100000000;
  absl::Time first_atime = absl::FromUnixSeconds(kFirstAtime);
  absl::Time second_atime = absl::FromUnixSeconds(kSecondAtime);
  ASSERT_EQ(SetAtime(kRootInode, first_atime).error, 0);
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_GE(entry.nodeid, kPlaceholderNodeidBase);
  InodeId p = static_cast<InodeId>(entry.nodeid);
  EXPECT_EQ(entry.attr.atime, uint64_t{kFirstAtime});
  EXPECT_EQ(entry.entry_valid, 0U) << "each walk looks it up again";
  EXPECT_EQ(entry.entry_valid_nsec, 0U);

  ASSERT_EQ(SetAtime(kRootInode, second_atime).error, 0);
  auto [held, attr] = Getattr(p);
  ASSERT_EQ(held.error, 0);
  EXPECT_EQ(attr.atime, uint64_t{kFirstAtime})
      << "the instance the lookup made";
  EXPECT_EQ(attr.ctime, entry.attr.ctime);
  EXPECT_EQ(attr.ctimensec, entry.attr.ctimensec);

  auto [again, next] = Lookup(kRootInode, "p");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(next.attr.atime, uint64_t{kSecondAtime}) << "a new instance";
  // The kernel's held inode follows the newest lookup's instance: the
  // documented gap (DirCacheFS::placeholders_).
  auto [after, newest] = Getattr(p);
  ASSERT_EQ(after.error, 0);
  EXPECT_EQ(newest.atime, uint64_t{kSecondAtime});
  EXPECT_EQ(newest.ctime, next.attr.ctime);
  EXPECT_EQ(newest.ctimensec, next.attr.ctimensec);
  // The kernel forgets both lookups: the next GETATTR's instance is new.
  Forget(p, 2);
  ASSERT_EQ(SetAtime(kRootInode, first_atime).error, 0);
  EXPECT_EQ(Getattr(p).second.atime, uint64_t{kFirstAtime});
}

// A placeholder instance made for a reply that never counted a lookup (a
// LOOKUP or READDIRPLUS reply the kernel no longer waited for, a GETATTR of
// a nodeid it holds no lookup of) is dropped again (SettlePlaceholder): the
// next GETATTR makes a new one, from the parent's atime then, where a kept
// instance would answer the old atime for as long as dcfs runs, as btrfs
// makes a placeholder anew at each instantiation.
class UnheldPlaceholderTest : public DirCacheFSTest {
 protected:
  // chosen: atimes no clock gives now.
  static constexpr int64_t kFirstAtime = 1000000000;
  static constexpr int64_t kSecondAtime = 1100000000;

  // The placeholder `p`, its nodeid known and no lookup of it held, and the
  // root's atime the first one.
  InodeId StartWithAnUnheldPlaceholder() {
    EXPECT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
    Start();
    FakePlaceholder("p");
    EXPECT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kFirstAtime)).error,
              0);
    auto [lookup, entry] = Lookup(kRootInode, "p");
    EXPECT_EQ(lookup.error, 0);
    InodeId p = static_cast<InodeId>(entry.nodeid);
    Forget(p, 1);
    return p;
  }

  // After the instance made, the root's atime moves: a GETATTR then answers
  // the new atime if no instance was kept.
  void ExpectNoInstanceKept(InodeId p) {
    ASSERT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kSecondAtime)).error,
              0);
    EXPECT_EQ(Getattr(p).second.atime, uint64_t{kSecondAtime});
  }
};

// A LOOKUP of its own name makes the instance only once its reply reached
// the kernel (Lookup); a LOOKUP of "." of its nodeid, the decode of a handle,
// makes it before.
TEST_F(UnheldPlaceholderTest, ALookupReplyThatFailedKeepsNoInstance) {
  InodeId p = StartWithAnUnheldPlaceholder();
  fail_next_reply_ = ENOENT;
  Lookup(p, ".");
  ExpectNoInstanceKept(p);
}

// A LOOKUP of a held placeholder's name whose reply fails leaves the held
// instance: the new one replaces it only once its reply reached the kernel
// (Lookup's insert_or_assign), as btrfs keeps a held one.
TEST_F(UnheldPlaceholderTest, ALostLookupReplyKeepsTheHeldInstance) {
  InodeId p = StartWithAnUnheldPlaceholder();
  ASSERT_EQ(Lookup(kRootInode, "p").first.error, 0);  // held again
  ASSERT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kSecondAtime)).error, 0);
  fail_next_reply_ = ENOENT;
  Lookup(kRootInode, "p");
  EXPECT_EQ(Getattr(p).second.atime, uint64_t{kFirstAtime})
      << "the held instance";
}

TEST_F(UnheldPlaceholderTest, AReaddirplusReplyThatFailedKeepsNoInstance) {
  InodeId p = StartWithAnUnheldPlaceholder();
  fail_next_reply_ = ENOENT;
  ASSERT_THAT(List(kRootInode, true), IsOkAndHolds(Contains("p")));
  ExpectNoInstanceKept(p);
}

TEST_F(UnheldPlaceholderTest, AGetattrOfAnUnheldNodeidKeepsNoInstance) {
  InodeId p = StartWithAnUnheldPlaceholder();
  ASSERT_EQ(Getattr(p).first.error, 0);
  ExpectNoInstanceKept(p);
}

// A LOOKUP of a held placeholder's name that fails (here its parent's
// refresh) leaves the instance the kernel holds, as btrfs keeps a held one:
// only a lookup whose reply reaches the kernel makes a new one.
TEST_F(DirCacheFSTest, AFailedLookupKeepsAPlaceholdersInstance) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  FakePlaceholder("p");
  // chosen: an atime no clock gives now.
  constexpr int64_t kLaterAtime = 1100000000;
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_GE(entry.nodeid, kPlaceholderNodeidBase);
  InodeId p = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  StatxFailure() = EIO;
  ASSERT_EQ(Lookup(kRootInode, "p").first.error, -EIO);
  StatxFailure() = 0;
  ASSERT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kLaterAtime)).error, 0);
  auto [held, attr] = Getattr(p);
  ASSERT_EQ(held.error, 0);
  EXPECT_EQ(attr.atime, entry.attr.atime);
  EXPECT_EQ(attr.atimensec, entry.attr.atimensec);
  EXPECT_EQ(attr.ctime, entry.attr.ctime);
  EXPECT_EQ(attr.ctimensec, entry.attr.ctimensec);
}

// A placeholder's atime is its parent's as dcfs replies it: when that is no
// time (a nanosecond field of a second or more), the placeholder's is the
// same, as btrfs copies the field (fs/btrfs/inode.c:new_simple_dir), and
// its ctime and mtime are now.
TEST_F(DirCacheFSTest, APlaceholderTakesItsParentsAtimeAsReplied) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  FakePlaceholder("p");
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  NotATime().atime = true;
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_GE(entry.nodeid, kPlaceholderNodeidBase);
  EXPECT_EQ(entry.attr.atimensec, kNotATimeNanoseconds);
  EXPECT_LT(entry.attr.ctimensec, kNotATimeNanoseconds);
  EXPECT_EQ(entry.attr.mtime, entry.attr.ctime);
  EXPECT_EQ(entry.attr.mtimensec, entry.attr.ctimensec);
}

// A placeholder's attributes need its parent's: a parent whose refresh
// fails fails the placeholder's reply with the refresh's errno.
TEST_F(DirCacheFSTest, APlaceholderWhoseParentCannotBeReadFails) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  FakePlaceholder("p");
  auto [first, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(first.error, 0);
  ASSERT_GE(entry.nodeid, kPlaceholderNodeidBase);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  StatxFailure() = EIO;
  EXPECT_EQ(Lookup(kRootInode, "p").first.error, -EIO);
}

// A boundary whose subvolume cannot be read (BTRFS_IOC_GET_SUBVOL_INFO
// fails) is left unknown, with the ioctl's errno for a lookup of it, and
// the rest of the listing is served: the most useful answer. The listing is
// not complete (its one name is unknown), so a readdir is EAGAIN.
TEST_F(DirCacheFSTest, ABoundaryWhoseSubvolumeCannotBeReadIsLeftUnknown) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("f"));
  Start();
  FakeSubvolume("mp");
  FsIoctl() = {.enabled = true,
               .cmd = static_cast<uint32_t>(BTRFS_IOC_GET_SUBVOL_INFO),
               .err = EIO};
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.ino, InoOf(Path("f")));
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kFound);
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(Lookup(kRootInode, "mp").first.error, -EIO);
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
  // The listing cannot be served whole: the ioctl's errno, not EAGAIN (the
  // directory did not change while it was listed).
  EXPECT_EQ(ErrnoOf(List(kRootInode, false).status()), EIO);
  EXPECT_EQ(ErrnoOf(List(kRootInode, true).status()), EIO);

  // Once it can be read, it is the stub it is.
  FsIoctl() = {};
  auto [later, stub] = Lookup(kRootInode, "mp");
  ASSERT_EQ(later.error, 0);
  EXPECT_GE(stub.nodeid, kSubvolumeNodeidBase);
}

// Counts the syncfs calls announced (ProtocolEvents::BackingCall).
class SyncfsCalls final : public ProtocolEvents {
 public:
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what == "syncfs") ++count;
  }
  int count = 0;
};

// A fresh start over an older cache first makes the backing durable, once
// (one syncfs): a fresh cache has no dirty set to say what an earlier run
// changed, so nothing the new cache reads may be lost by a power loss after
// it. So over a clean older cache too.
TEST_F(DirCacheFSTest, AFreshStartOverAnOlderCacheSyncsTheSourceOnce) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));
  // An older cache whose run did not end cleanly.
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                            kSchemaVersion - 1, ", clean_shutdown = 0")),
      IsOk());
  ASSERT_THAT(Migrate(db_, root), IsOk());
  SyncfsCalls unclean;
  ctx_.events = &unclean;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(unclean.count, 1);
  // Owed once: the next start over the same cache syncs nothing.
  SyncfsCalls again;
  ctx_.events = &again;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(again.count, 0);

  // A clean older cache: a syncfs too.
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                            kSchemaVersion - 1, ", clean_shutdown = 1")),
      IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
  ASSERT_THAT(Migrate(db_, root), IsOk());
  SyncfsCalls clean;
  ctx_.events = &clean;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(clean.count, 1);
  ctx_.events = &NoProtocolEvents();
}

// The order of a start's syncfs calls and its recording of the root.
class StartOrder final : public ProtocolEvents {
 public:
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*loc*/) override {
    if (what == "syncfs") events.emplace_back("syncfs");
  }
  void RootRecorded(Context & /*ctx*/, bool /*filled*/) override {
    events.emplace_back("root");
  }
  std::vector<std::string> events;
};

// The sync a fresh database owes comes before the start caches anything it
// read from the backing (the root's attributes, InitRoot): a fill committed
// before it could reach the cache's disk while the backing's state it read
// was still only in the page cache, and a power loss would then leave the
// cache naming a state the backing lost, with no dirty row to say so.
TEST_F(DirCacheFSTest, AFreshDatabaseSyncsTheBackingBeforeItRecordsTheRoot) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));
  // An older cache, so that Migrate starts a fresh one.
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                            kSchemaVersion - 1, ", clean_shutdown = 1")),
      IsOk());
  ASSERT_THAT(Migrate(db_, root), IsOk());
  StartOrder order;
  ctx_.events = &order;

  ASSERT_THAT(Restart("boot"), IsOk());

  EXPECT_THAT(order.events, ElementsAre("syncfs", "root"));
  ctx_.events = &NoProtocolEvents();
}

// An FSYNC replies with the failure the connection holds though nothing
// committed since its last durable point: a kNormal COMMIT that failed and
// rolled back leaves the data version where the durable point found it.
// Here the first COMMIT after a TRUNCATE checkpoint, which restarts the WAL
// and fsyncs its header (walFrames, SQLite 3.53.4), as a request's fill or
// phase 3 would be.
TEST_F(ClockTest, FsyncAfterAFailedNormalCommitRepliesTheHeldFailure) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Fsync(f, fh).error, 0) << "a durable point";
  ASSERT_THAT(db_.Checkpoint(), IsOk());
  FsyncFailsFor() = WalInode();
  ASSERT_THAT(db_.Transaction([&] {
    return db_.Exec("UPDATE cache_state SET boot_id = 'x'");
  }),
              Not(IsOk()));
  FsyncFailsFor() = 0;
  ASSERT_THAT(db_.StorageFailure(), Not(IsOk()));

  EXPECT_EQ(Fsync(f, fh).error, -EIO);
  ASSERT_EQ(Release(f, fh).error, 0);
}

// A listing that met an unidentifiable subvolume and could not be recorded
// (a mutation of the directory overlapped it: here its completeness
// cleared during the probes) still names it: a lookup of it is the ioctl's
// error, never ENOENT for a name that exists.
TEST_F(DirCacheFSTest, AnUnidentifiedNameOfAListingNotRecordedIsNotAbsent) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("f"));
  Start();
  FakeSubvolume("mp");
  FsIoctl() = {.enabled = true,
               .cmd = static_cast<uint32_t>(BTRFS_IOC_GET_SUBVOL_INFO),
               .err = EIO};
  StatxHook() = [this] {
    EXPECT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  };
  EXPECT_EQ(Lookup(kRootInode, "mp").first.error, -EIO);
}

// The sync a fresh start owes, failed: the backing went read-only during it
// (SyncfsMadeDurable: its syncfs made nothing durable), so the start fails
// and the debt stays; the next start pays it, once.
TEST_F(DirCacheFSTest, AnOwedSyncThatFailsFailsTheStartAndStaysOwed) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE cache_state SET schema_version = ",
                            kSchemaVersion - 1, ", clean_shutdown = 0")),
      IsOk());
  ASSERT_THAT(Migrate(db_, root), IsOk());
  SyncfsHook() = [] { StatvfsReadOnly() = true; };
  SyncfsCalls failed;
  ctx_.events = &failed;
  EXPECT_EQ(ErrnoOf(Restart("boot")), EROFS);
  EXPECT_EQ(failed.count, 1);
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));

  StatvfsReadOnly() = false;
  SyncfsCalls paid;
  ctx_.events = &paid;
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_EQ(paid.count, 1);
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(false));
  ctx_.events = &NoProtocolEvents();
}

// The start's checkpoint (Migrate's first step), failed: the cache
// filesystem refuses the fsync of the database file that ends the copy of
// the WAL's frames. The start fails with the cache disk's EIO, a Status
// main.cc returns before it serves, and a start after the fault clears
// succeeds over the same database.
TEST_F(DirCacheFSTest, AFailedCheckpointAtStartFailsTheStart) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0) << "a commit, in the WAL";
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, source));

  FsyncFailsFor() = DbInode();
  absl::Status started = Migrate(db_, root);
  FsyncFailsFor() = 0;
  EXPECT_EQ(ErrnoOf(started), EIO) << started;
  EXPECT_THAT(started,
              StatusIs(::testing::_, HasSubstr("the start's checkpoint")));

  EXPECT_THAT(Migrate(db_, root), IsOk());
}

// Every refused operation on a stub, with its errno (review L2): removing
// it is EBUSY (as for a mount point), linking it EXDEV, and anything
// inside it ENOTSUP.
TEST_F(DirCacheFSTest, EveryOperationOnAStubIsRefused) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeSubvolume("d/mp");
  auto [lookup, entry] = Lookup(d, "mp");
  ASSERT_EQ(lookup.error, 0);
  const InodeId stub = static_cast<InodeId>(entry.nodeid);
  auto name = [](std::string_view n) {
    std::string body(n);
    body.push_back('\0');
    return body;
  };
  EXPECT_EQ(Send(FUSE_RMDIR, static_cast<uint64_t>(d), name("mp")).error,
            -EBUSY);
  EXPECT_EQ(Unlink(d, "mp").error, -EBUSY);
  EXPECT_EQ(Link(stub, d, "mp2").error, -EXDEV);
  EXPECT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(stub), "").error,
            -ENOTSUP);
  struct fuse_mknod_in mknod = {};
  mknod.mode = S_IFIFO | 0644;
  std::string mknod_body;
  AppendBytes(mknod_body, mknod);
  mknod_body.append(name("fifo"));
  EXPECT_EQ(Send(FUSE_MKNOD, static_cast<uint64_t>(stub), mknod_body).error,
            -ENOTSUP);
  EXPECT_EQ(Send(FUSE_SYMLINK, static_cast<uint64_t>(stub),
                 name("link") + name("target"))
                .error,
            -ENOTSUP);
  EXPECT_EQ(Send(FUSE_RMDIR, static_cast<uint64_t>(stub), name("x")).error,
            -ENOTSUP);
  EXPECT_EQ(ErrnoOf(List(stub, false).status()), ENOTSUP);
  EXPECT_EQ(ErrnoOf(List(stub, true).status()), ENOTSUP);
  EXPECT_EQ(Fsyncdir(stub).error, -ENOTSUP);
  EXPECT_EQ(
      Send(FUSE_REMOVEXATTR, static_cast<uint64_t>(stub), name("user.x")).error,
      -ENOTSUP);
  EXPECT_EQ(Ioctl(stub, FS_IOC_GETFLAGS, "", sizeof(int), FUSE_IOCTL_DIR).error,
            -ENOTTY);
  EXPECT_EQ(Tmpfile(stub, O_RDWR).reply.error, -ENOTSUP);
  // Its reads are answered.
  EXPECT_EQ(Send(FUSE_STATFS, static_cast<uint64_t>(stub), "").error, 0);
  struct fuse_getxattr_in list = {};
  std::string list_body;
  AppendBytes(list_body, list);
  EXPECT_EQ(Send(FUSE_LISTXATTR, static_cast<uint64_t>(stub), list_body).error,
            0);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d/mp")), IsOk());
}

// A stub whose row is gone (its dentry relisted or recovered) is a stale
// nodeid: ESTALE, so the kernel's path walk retries with LOOKUP_REVAL and
// finds what the name is now, rather than ENOTSUP (review L3).
TEST_F(DirCacheFSTest, AGoneStubIsStale) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  const InodeId stub = static_cast<InodeId>(entry.nodeid);
  // Relisted as something else (here: gone).
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "mp"), IsOk());
  EXPECT_EQ(Lookup(stub, "x").first.error, -ESTALE);
  EXPECT_EQ(Opendir(stub).error, -ESTALE);
  EXPECT_EQ(Mkdir(stub, "x").first.error, -ESTALE);
  EXPECT_EQ(Rename(kRootInode, "a", stub, "a").error, -ESTALE);
}

// The stub's nodeid is recorded with its dentry: a lookup resolved by a
// single probe (an unknown name in a complete listing) gets a stub, and a
// name that is no longer a boundary drops it (the old nodeid is stale).
TEST_F(DirCacheFSTest, BoundaryStubIsRecordedWithItsDentry) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("a"));
  Start();
  FakeSubvolume("mp");
  ASSERT_THAT(Id("a"), IsOk());  // Populates the root.
  auto [first, first_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(first.error, 0);
  ASSERT_GE(first_entry.nodeid, kSubvolumeNodeidBase);

  // Forgotten and probed again: the same stub, refreshed in place.
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"mp"}),
              IsOk());
  ASSERT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  auto [second, second_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(second.error, 0);
  EXPECT_EQ(second_entry.nodeid, first_entry.nodeid);
  EXPECT_EQ(second_entry.generation, first_entry.generation);
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kRefused);

  // Once the name is no longer a boundary, the stub goes with the refusal.
  FakeSubvolumes().clear();
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  auto [plain, plain_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(plain.error, 0);
  EXPECT_LT(plain_entry.nodeid, kSubvolumeNodeidBase);
  EXPECT_EQ(plain_entry.attr.ino, InoOf(Path("mp")));
  // The old stub's nodeid is stale now.
  EXPECT_EQ(Getattr(static_cast<InodeId>(second_entry.nodeid)).first.error,
            -ESTALE);
}

// An out-of-band change in a directory holding two boundaries forgets
// their refusals (ForgetNegativeDentries, before its relisting): each
// stub's nodeid still answers for its own boundary meanwhile, and the
// names refused again, in the other order, keep their nodeids and
// generations; no nodeid passes to the other boundary
// (formal/findings/lifetime_stub_nodeid_reused, fixed).
TEST_F(DirCacheFSTest, ForgottenStubsKeepTheirNodeids) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp1"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp2"), 0755), IsOk());
  Start();
  FakeSubvolume("mp1");
  FakeSubvolume("mp2");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("mp1"), 0700, 0), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("mp2"), 0755, 0), IsOk());
  auto [l1, e1] = Lookup(kRootInode, "mp1");
  auto [l2, e2] = Lookup(kRootInode, "mp2");
  ASSERT_EQ(l1.error, 0);
  ASSERT_EQ(l2.error, 0);
  ASSERT_NE(e1.nodeid, e2.nodeid);
  const InodeId stub1 = static_cast<InodeId>(e1.nodeid);
  const InodeId stub2 = static_cast<InodeId>(e2.nodeid);

  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  auto [g1, a1] = Getattr(stub1);
  ASSERT_EQ(g1.error, 0);
  EXPECT_EQ(a1.mode & 07777, 0700u);

  auto [m2, f2] = Lookup(kRootInode, "mp2");
  auto [m1, f1] = Lookup(kRootInode, "mp1");
  ASSERT_EQ(m2.error, 0);
  ASSERT_EQ(m1.error, 0);
  EXPECT_EQ(f1.nodeid, e1.nodeid);
  EXPECT_EQ(f1.generation, e1.generation);
  EXPECT_EQ(f2.nodeid, e2.nodeid);
  EXPECT_EQ(f2.generation, e2.generation);
  auto [h1, b1] = Getattr(stub1);
  auto [h2, b2] = Getattr(stub2);
  ASSERT_EQ(h1.error, 0);
  ASSERT_EQ(h2.error, 0);
  EXPECT_EQ(b1.mode & 07777, 0700u);
  EXPECT_EQ(b2.mode & 07777, 0755u);
}

// Backing inode numbers at or above 2^63 are the stubs' (and, from Phase
// 14, nodeids are backing inode numbers): an object with one is refused,
// ENOTSUP, not served under a nodeid a stub may hold.
TEST_F(DirCacheFSTest, BackingInodeNumbersInTheStubRangeAreRefused) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/big"));
  WriteFile(Path("d/small"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInodeNumbers()[InoOf(Path("d/big"))] = kSubvolumeNodeidBase + 5;
  // Listing d probes every name, so the whole listing is refused (and
  // recorded as nothing: neither name is cached absent).
  AllLogCapture capture;
  EXPECT_EQ(Lookup(d, "big").first.error, -ENOTSUP);
  EXPECT_GE(capture.Count(absl::LogSeverity::kError,
                          absl::StrCat("Backing inode number ",
                                       kSubvolumeNodeidBase + 5, " of ")),
            1)
      << "the ERROR names the number after its label\n"
      << capture.Dump();
  EXPECT_EQ(Lookup(d, "small").first.error, -ENOTSUP);
  EXPECT_EQ(ErrnoOf(List(d, false).status()), ENOTSUP);
  EXPECT_EQ(Cached(d, "big").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(Cached(d, "small").first, LookupResult::Kind::kUnknown);

  // A number below the range is served again.
  FakeInodeNumbers().clear();
  auto [lookup, entry] = Lookup(d, "big");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.ino, InoOf(Path("d/big")));
}

// --- Nodeids' lifetimes (formal/lifetime.tla) ------------------------------
//
// Forged FORGETs with any nlookup, batches, removals and a crash: what dcfs
// keeps for a nodeid (its row, a removed record, the written_ entry and its
// held descriptor) must go exactly when the model says. Each records its
// trace, which //dcfs:dir_cache_fs_trace_test validates against
// formal/LifetimeTrace.tla (formal/trace_tests/life_*.log keep some of them
// for the known-bug variants).

// A FORGET of part of a written file's lookups keeps its held descriptor:
// a store after it is seen at the last FORGET.
TEST_F(DirCacheFSTest, NonFinalForgetKeepsTheHeldDescriptor) {
  WriteFile(Path("f"));
  Start();
  StartTrace();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());  // A sync point: f is clean.
  Forget(f, 1);
  EXPECT_THAT(Dirty(), Not(Contains(f)));  // Not reconciled yet.
  AppendToFile(Path("f"), "stored");       // The mapping's stores.
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_size, 6);
  EXPECT_THAT(Dirty(), Contains(f));
}

// Identity (formal/ident.tla): a reopen by handle that reaches another
// object than the row's answers ESTALE and forgets the row (OpenNode's
// VerifyBackingIdentity). Here the row's recorded generation is made not
// the object's: what an inode number recycled behind dcfs's back looks
// like where the handle carries no generation (on ext4 the handle itself
// would be refused: OutOfBandReplacementGetsEstaleFromItsHandle). An NFS
// client's handle for the nodeid (its LOOKUP(nodeid, ".")) then gets
// ESTALE too, and the name gets a new nodeid and generation. Its identity
// trace is formal/trace_tests/ident_mismatch.log.
TEST_F(DirCacheFSTest, IdentityCheckRefusesAnotherObjectBehindTheHandle) {
  WriteFile(Path("f"));
  Start();
  StartTrace(/*identities_only=*/true);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  // An NFS client's reconnection, answered from the row.
  auto [dot, dot_entry] = Lookup(f, ".");
  ASSERT_EQ(dot.error, 0);
  EXPECT_EQ(dot_entry.generation, entry.generation);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  ASSERT_NE(attr.backing_gen, 0u) << "ext4 reports generations";
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * doctor,
      db_.Prepared("UPDATE inodes SET backing_gen = ? WHERE id = ?"));
  ASSERT_THAT(doctor->BindAll(attr.backing_gen + 1, f), IsOk());
  ASSERT_THAT(doctor->ExecuteOnce(), IsOk());

  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Lookup(f, ".").first.error, -ESTALE);
  auto [again, again_entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(again.error, 0);
  EXPECT_NE(again_entry.nodeid, entry.nodeid);
  EXPECT_NE(again_entry.generation, entry.generation);
  Forget(f, 2);
  Forget(static_cast<InodeId>(again_entry.nodeid), 1);
}

// The birth time tells apart objects that share an inode number and a
// generation: a row whose birth time differs from the object's in its
// nanoseconds alone, or whose seconds are 0, is another object's.
TEST_F(DirCacheFSTest, IdentityCheckRefusesAnotherBirthTimeBehindTheHandle) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  struct timespec btime = BtimeOrZero(attr);
  ASSERT_NE(btime.tv_sec, 0) << "ext4 reports birth times";
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * doctor,
      db_.Prepared("UPDATE inodes SET btime_s = ?, btime_ns = ? WHERE id = ?"));
  ASSERT_THAT(doctor->BindAll(int64_t{0}, int64_t{5}, f), IsOk());
  ASSERT_THAT(doctor->ExecuteOnce(), IsOk());

  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  Forget(f, 1);
}

TEST_F(DirCacheFSTest, IdentityCheckRefusesABirthTimeOffByANanosecond) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  struct timespec btime = BtimeOrZero(attr);
  ASSERT_NE(btime.tv_sec, 0) << "ext4 reports birth times";
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * doctor,
      db_.Prepared("UPDATE inodes SET btime_ns = ? WHERE id = ?"));
  ASSERT_THAT(doctor->BindAll(static_cast<int64_t>(btime.tv_nsec ^ 1), f),
              IsOk());
  ASSERT_THAT(doctor->ExecuteOnce(), IsOk());

  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  Forget(f, 1);
}

// The inodes whose out-of-band change dcfs noticed (ReconcileAttrs).
class OutOfBandRecorder final : public ProtocolEvents {
 public:
  void OutOfBandChange(Context &, Ino id) override { noticed.push_back(id); }
  std::vector<Ino> noticed;
};

// A listing that finds the row's inode and generation but another birth
// time (a nanosecond off, or a second) does not reuse the row: the name gets
// a new object. The row's size is doctored too, so that reusing the row would
// be seen: ReconcileAttrs would notice the size and report an out-of-band
// change of the row.
TEST_F(DirCacheFSTest, ListingDoesNotReuseARowWithAnotherBirthTime) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/x"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  for (const std::string &doctoring : std::vector<std::string>{
           "btime_ns = btime_ns + 1", "btime_s = btime_s + 1"}) {
    ASSERT_OK_AND_ASSIGN(InodeId x, Id("x", d));
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, x));
    ASSERT_TRUE(attr.valid);
    ASSERT_NE(BtimeOrZero(attr).tv_sec, 0) << "ext4 reports birth times";
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET ", doctoring,
                                      ", size = size + 1 WHERE id = ", x)),
                IsOk());
    OutOfBandRecorder recorder;
    observers_->Add(&recorder);
    absl::Cleanup drop_recorder = [this, &recorder] {
      observers_->Remove(&recorder);
    };
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE directories SET "
                                      "children_complete = 0 WHERE inode = ",
                                      d)),
                IsOk());

    absl::StatusOr<std::vector<std::string>> names = List(d, false);
    ASSERT_OK_AND_ASSIGN(InodeId x_again, Id("x", d));
    EXPECT_THAT(names, IsOkAndHolds(UnorderedElementsAre(".", "..", "x")))
        << doctoring;
    EXPECT_NE(x_again, x) << doctoring;
    EXPECT_THAT(recorder.noticed, Not(Contains(x))) << doctoring;
  }
}

// A row that holds no birth time (NULL) cannot tell the object from another
// by it: the check goes by the inode number and the generation, and the
// reopen succeeds.
TEST_F(DirCacheFSTest, IdentityCheckPassesARowWithoutABirthTime) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f));
  ASSERT_NE(BtimeOrZero(before).tv_sec, 0) << "ext4 reports birth times";
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET btime_s = NULL, "
                                    "btime_ns = NULL WHERE id = ",
                                    f)),
              IsOk());

  auto [open, fh] = Open(f, O_RDONLY);
  EXPECT_EQ(open.error, 0);
  // The row kept its attributes through the check: the hold copied them
  // as current (they are unknown while held).
  EXPECT_THAT(HeldRow(f), IsHeldRow(true));
  EXPECT_EQ(Release(f, fh).error, 0);
  Forget(f, 1);
}

// ... and a file replaced behind dcfs's back (unlinked and created again,
// which on ext4 usually recycles its inode number): its handle is stale
// (open_by_handle_at: ESTALE, the handle's generation or a freed inode),
// the row goes, and the nodeid the kernel holds answers ESTALE from then
// on, never the new file.
TEST_F(DirCacheFSTest, OutOfBandReplacementGetsEstaleFromItsHandle) {
  WriteFile(Path("f"));
  Start();
  StartTrace(/*identities_only=*/true);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  WriteFile(Path("f"));

  EXPECT_EQ(Open(f, O_RDONLY).first.error, -ESTALE);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  EXPECT_EQ(Lookup(f, ".").first.error, -ESTALE);
  Forget(f, 1);
}

// Identity (formal/ident.tla, OneObjectOneNodeid): the backing reuses an
// inode number for another object (here the row's recorded generation is
// made not the object's, as in the test above, so the inode number stays
// the same) while the kernel still holds the
// nodeid. UpsertInode invalidates the old row; a LOOKUP of the name then
// hands out a new nodeid and generation, never the held pair, and the held
// nodeid answers ESTALE. The identity trace cannot tell this from a
// removed file regaining its name (its "gone" line has no cause: row
// F3008), so this test is what fails if the stale row were reused.
TEST_F(DirCacheFSTest, AReusedInodeNumberNeverGetsTheHeldNodeidAgain) {
  WriteFile(Path("f"), "old");
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  ASSERT_NE(attr.backing_gen, 0u) << "ext4 reports generations";
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET backing_gen = ",
                                    attr.backing_gen + 1, " WHERE id = ", f)),
              IsOk());
  // Nothing cached answers the name: the next LOOKUP asks the backing.
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE dentries SET state = 'unknown', inode = NULL "
                  "WHERE parent = ",
                  kRootInode, " AND name = CAST('f' AS BLOB)")),
              IsOk());

  auto [again, again_entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(again.error, 0);
  EXPECT_NE(again_entry.nodeid, entry.nodeid);
  EXPECT_NE(again_entry.generation, entry.generation);
  EXPECT_EQ(Getattr(static_cast<InodeId>(again_entry.nodeid)).second.size, 3u)
      << "the new object's attributes";
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
  EXPECT_EQ(Lookup(f, ".").first.error, -ESTALE);
  Forget(f, 1);
  Forget(static_cast<InodeId>(again_entry.nodeid), 1);
}

// ... and the same after a retirement that keeps no removed record: an
// rmdir of a directory the kernel holds whose descriptor could not be
// opened (HoldForRemoval) deletes the row and keeps nothing
// (RetiredInMemory). The kernel's nodeid answers ESTALE, and a new
// directory under the name (which on ext4 takes the removed one's inode
// number) is handed a new nodeid and generation.
TEST_F(DirCacheFSTest, ARetirementWithNoRecordNeverHandsTheNodeidOutAgain) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "d");
  ASSERT_EQ(lookup.error, 0);
  InodeId d = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, d));
  OpenByHandleFailures() = {EIO};
  AllLogCapture capture;
  ASSERT_EQ(Send(FUSE_RMDIR, kRootInode, NameBody("d")).error, 0);
  OpenByHandleFailures().clear();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kWarning, "cannot be held"), 1)
      << capture.Dump();
  EXPECT_FALSE(fs_->bookkeeping().IsRemoved(d)) << "no record was kept";
  EXPECT_THAT(GetAttr(ctx_, d).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  auto [made, made_id] = Mkdir(kRootInode, "d");
  ASSERT_EQ(made.error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, made_id));
  ASSERT_EQ(row.backing_ino, before.backing_ino)
      << "ext4 reuses the freed inode number";
  EXPECT_NE(made_id, d);
  EXPECT_NE(row.fuse_gen, before.fuse_gen);
  EXPECT_EQ(Getattr(d).first.error, -ESTALE);
  Forget(d, 1);
  Forget(made_id, 1);
}

// An unlinked file the kernel holds two lookups of is answered from its
// removed record until both are forgotten, one at a time.
TEST_F(DirCacheFSTest, RemovedFileIsServedUntilItsLastForget) {
  WriteFile(Path("f"));
  Start();
  StartTrace();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Getattr(f).second.nlink, 0u);
  Forget(f, 1);
  EXPECT_EQ(Getattr(f).first.error, 0);
  Forget(f, 1);
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
}

// A FORGET_MULTI takes each entry's nlookup off its nodeid's count: both
// are forgotten, and the removed one's record goes.
TEST_F(DirCacheFSTest, ForgetMultiTakesOffEachEntrysCount) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  StartTrace();
  InodeId f = 0, g = 0;
  for (int i = 0; i < 2; ++i) {
    auto [lf, ef] = Lookup(kRootInode, "f");
    auto [lg, eg] = Lookup(kRootInode, "g");
    ASSERT_EQ(lf.error, 0);
    ASSERT_EQ(lg.error, 0);
    f = static_cast<InodeId>(ef.nodeid);
    g = static_cast<InodeId>(eg.nodeid);
  }
  ASSERT_EQ(Unlink(kRootInode, "g").error, 0);
  EXPECT_EQ(Getattr(g).first.error, 0);
  BatchForget({{f, 2}, {g, 2}});
  EXPECT_EQ(Getattr(g).first.error, -ESTALE);
  // f's row stays (a named object's row is a cache record), and the next
  // lookups count from 0 again, by its name or as ".", which an NFS
  // handle's reconnection sends.
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_EQ(Lookup(f, ".").first.error, 0);
  Forget(f, 2);
}

// A rename over an open file keeps its row until its last release (with
// nlink 0 in it), which retires it into a removed record while the kernel
// holds the nodeid.
TEST_F(DirCacheFSTest, RenameOverAnOpenFileRetiresItAtTheLastRelease) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  StartTrace();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Rename(kRootInode, "g", kRootInode, "f").error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_EQ(attr.st.st_nlink, 0u);
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Getattr(f).first.error, 0);
  Forget(f, 1);
  EXPECT_EQ(Getattr(f).first.error, -ESTALE);
}

// DESTROY lets go of every nodeid: a written file's held descriptor and
// written_ entry with them (its reconciliation is
// DestroyReconcilesWrittenFiles's). With no writable open left the
// shutdown is clean, and the next start sweeps nothing.
TEST_F(DirCacheFSTest, DestroyLetsGoOfEveryNodeid) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  // A running daemon's flag (StartRun clears it), boot and instance (it
  // records them): the trace begins in a run, which FinishRun ends, and the
  // start after it, on the same boot and instance, carries the dirty rows.
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
  ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
  StartTrace();
  auto [lf, ef] = Lookup(kRootInode, "f");
  ASSERT_EQ(lf.error, 0);
  const InodeId f = static_cast<InodeId>(ef.nodeid);
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_EQ(Lookup(kRootInode, "g").first.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "g").error, 0);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
}

// The number of rows in `inodes`.
absl::StatusOr<int64_t> InodeRows(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared("SELECT COUNT(*) FROM inodes"));
  ASSIGN_OR_RETURN(bool row, stmt->Step());
  if (!row) return absl::InternalError("no row");
  const int64_t n = stmt->Column<int64_t>(0);
  RETURN_IF_ERROR(stmt->Reset());
  return n;
}

// A crash between an unlink's backing syscall and its phase 3 (here: phase
// 1 and the unlink made by hand), then the start that follows a crash, in
// main.cc's order (Restart): the removed file's row, its nlink column still
// 1, is probed by handle (it was in the dirty set) and goes, as phase 3
// would have deleted it; a dirty directory removed the same way goes too,
// and a dirty file that still exists stays
// (formal/known_bugs/lifetime_crash_before_settle). Recorded from the
// crash on: the directory's trace ends ("gone") at the probe, and the kept
// file's nodeid trace has its probe.
TEST_F(DirCacheFSTest, CrashBetweenUnlinkAndPhase3LeavesNoRow) {
  WriteFile(Path("f"));
  WriteFile(Path("kept"));
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId kept, Id("kept"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(const int64_t before, InodeRows(db_));
  for (const auto &[name, id] : {std::pair<std::string, InodeId>{"f", f},
                                 std::pair<std::string, InodeId>{"d", d}}) {
    ASSERT_OK_AND_ASSIGN(Mutation phase1,
                         BeginRemove(ctx_, kRootInode, name, id));
    phase1.End();  // In memory only: the database keeps phase 1 alone.
  }
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR), IsOk());
  const InodeId touched[] = {kept};
  ASSERT_THAT(MarkDirty(ctx_, touched), IsOk());
  StartTrace();
  ASSERT_EQ(Lookup(kRootInode, "kept").first.error, 0);

  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, d).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, kept), IsOk());
  EXPECT_THAT(InodeRows(db_), IsOkAndHolds(before - 2));
}

// Step 23.11, born-dirty create, path B (the review of its model half): a
// create whose phase 3 cannot record the new row (here no row can be
// inserted) replies EEXIST (CreatedButNotCompleted) and leaves the name
// unknown and the parent dirty; the kernel drops its negative dentry, and
// the next lookup's fill inserts the row. While the create may still be
// lost (no sync point since), that row must be born dirty: otherwise a
// power loss that loses the create leaves a clean row with the attributes
// of an object that is gone, answered by nodeid (formal/known_bugs/
// borndirty_fill_unmarked_after_failed_phase3). The power loss is the
// object's removal on the backing filesystem, then a start with another
// boot id: the start's probe deletes a dirty row whose object is gone.
TEST_F(DirCacheFSTest, ARowAFillInsertsAfterAFailedPhase3IsBornDirty) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_new_inodes BEFORE INSERT ON "
                       "inodes BEGIN SELECT RAISE(ABORT, 'no inserts'); END"),
              IsOk());
  EXPECT_EQ(Mkdir(kRootInode, "f").first.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_new_inodes"), IsOk());
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId id = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(HasMutationMark(ctx_, id), IsOkAndHolds(true));

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), AT_REMOVEDIR), IsOk());
  ASSERT_THAT(Restart("another boot"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Getattr(id).first.error, -ESTALE);
}

// Step 23.11, path A: as above, but the create's phase 3 never ran (the
// daemon died between its syscall and its phase 3; the same boot). The
// start keeps the parent dirty (its phase 1 was durable), and the first
// lookup of the name after it inserts the row, which must be born dirty
// (formal/known_bugs/borndirty_fill_unmarked_after_crash).
TEST_F(DirCacheFSTest, ARowAFillInsertsAfterACrashBeforePhase3IsBornDirty) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  {
    ASSERT_OK_AND_ASSIGN(Mutation phase1, BeginCreate(ctx_, kRootInode, "f"));
    phase1.End();  // In memory only: the database keeps phase 1 alone.
  }
  WriteFile(Path("f"));                  // The create's syscall.
  ASSERT_THAT(Restart("boot"), IsOk());  // A daemon crash: the same boot.
  // From here ctx_ stands for the restarted process's memory (as in
  // CrashDuringRecoveryRecoversAgain): nothing is durably dirty in it.
  ctx_.dirty.durable.clear();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId id = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(HasMutationMark(ctx_, id), IsOkAndHolds(true));

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  ASSERT_THAT(Restart("another boot"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// --- Phase 3 as one transaction (row F1513) ------------------------------
//
// A mutation's phase 3 records what it read (the names, its directories'
// attributes, a removed file's row) in one transaction, each record in a
// savepoint of its own. The trigger below stands for a record the cache
// refuses: RAISE(ABORT) undoes the one statement, as a failing write does;
// RAISE(ROLLBACK) undoes the whole transaction, as SQLite does for a full
// disk or an I/O error (https://sqlite.org/lang_transaction.html, "Response
// To Errors Within A Transaction"). Phase 3 failing whole is the model's
// CRecFailed and U3Failed (formal/dcfs_ns_mutations.tla), and what a crash
// right after the syscall leaves: the names and attributes stay unknown, as
// phase 1 left them. In-memory bookkeeping that mirrors a record (a removed
// file's record, Context::dirty.durable for a born-dirty row) changes only
// once the record is committed; the invariant checker's removed-record and
// dirty-set checks, at the request's end, refuse it otherwise.

// The trigger that refuses recording the root's attributes as valid, with
// `action` (ABORT or ROLLBACK).
std::string RefuseRootAttrs(std::string_view action) {
  return absl::StrCat(
      "CREATE TEMP TRIGGER refuse_root_attrs BEFORE UPDATE ON inodes WHEN "
      "NEW.id = ",
      kRootInode, " AND NEW.attrs_valid = 1 BEGIN SELECT RAISE(", action,
      ", 'refused'); END");
}

// One record of an unlink's phase 3 refused (the parent's attributes):
// logged, it alone is undone; the name is still recorded absent and the
// removed file's row deleted.
TEST_F(DirCacheFSTest, APhase3RecordThatFailsIsUndoneAlone) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec(RefuseRootAttrs("ABORT")), IsOk());
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_root_attrs"), IsOk());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(CachedAttr root, GetAttr(ctx_, kRootInode));
  EXPECT_FALSE(root.valid);
}

// An unlink whose phase 3 is rolled back whole records nothing: the name
// stays unknown and the file's row stays (no removed record stands for it:
// the checker's removed-record check), as phase 1 left them; the unlink
// happened, so it replies 0, and the next lookup finds the name gone.
TEST_F(DirCacheFSTest, AnUnlinkWhosePhase3RollsBackRecordsNothing) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec(RefuseRootAttrs("ROLLBACK")), IsOk());
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_root_attrs"), IsOk());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, f));
  EXPECT_FALSE(row.valid);
  EXPECT_EQ(Lookup(kRootInode, "f").first.error, 0);  // negative: no error
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
}

// A create whose phase 3 is rolled back whole cannot name the object it
// made: it replies EEXIST, as for a row that cannot be inserted
// (CreateThatCannotBeRecordedRepliesEexist; the model's CRecFailed), the
// name stays unknown and no row is born dirty (Context::dirty.durable has
// none: the checker's dirty-set check); once the cache records again a
// lookup finds the file.
TEST_F(DirCacheFSTest, ACreateWhosePhase3RollsBackRepliesEexist) {
  Start();
  ASSERT_THAT(db_.Exec(RefuseRootAttrs("ROLLBACK")), IsOk());
  EXPECT_EQ(Create(kRootInode, "new", O_WRONLY).reply.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_root_attrs"), IsOk());
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("new"), AT_SYMLINK_NOFOLLOW),
              IsOk());
  EXPECT_EQ(Cached(kRootInode, "new").first, LookupResult::Kind::kUnknown);
  EXPECT_NE(Lookup(kRootInode, "new").second.nodeid, 0u);
}

// A removed file's row that cannot be deleted (a refused record of an
// unlink's phase 3) stays, with no removed record standing for it (the
// checker's removed-record check); the name is still recorded absent.
TEST_F(DirCacheFSTest, AnUnlinkedRowThatCannotBeDeletedStays) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  // Leave the cache as the checker expects it.
  ASSERT_THAT(DeleteInode(ctx_, f), IsOk());
}

// A link whose new name cannot be recorded (a refused record of its phase
// 3) still replies 0 with the linked file's entry, not EEXIST: the link
// names an object the cache has a row for (the model's CRecFailedReply).
// The name stays unknown; the rest of phase 3 is recorded.
TEST_F(DirCacheFSTest, ALinkWhoseNameCannotBeRecordedRepliesItsEntry) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_present BEFORE INSERT ON "
                       "dentries WHEN NEW.state = 'present' BEGIN SELECT "
                       "RAISE(ABORT, 'refused'); END"),
              IsOk());
  AllLogCapture capture;
  auto [link, linked] =
      LinkEntry(static_cast<InodeId>(entry.nodeid), kRootInode, "g");
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_present"), IsOk());
  EXPECT_EQ(link.error, 0);
  EXPECT_EQ(linked.nodeid, entry.nodeid);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_EQ(Cached(kRootInode, "g").first, LookupResult::Kind::kUnknown);
}

// A link whose phase 3 is rolled back whole records nothing (the new name
// stays unknown) and replies 0 with the linked file's entry, as above.
TEST_F(DirCacheFSTest, ALinkWhosePhase3RollsBackRepliesItsEntry) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_THAT(db_.Exec(RefuseRootAttrs("ROLLBACK")), IsOk());
  auto [link, linked] =
      LinkEntry(static_cast<InodeId>(entry.nodeid), kRootInode, "g");
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_root_attrs"), IsOk());
  EXPECT_EQ(link.error, 0);
  EXPECT_EQ(linked.nodeid, entry.nodeid);
  EXPECT_EQ(Cached(kRootInode, "g").first, LookupResult::Kind::kUnknown);
}

// Makes the next COMMIT of the cache's connection fail, from the next statx
// on: a commit hook's nonzero return turns the COMMIT into a ROLLBACK
// (https://sqlite.org/c3ref/commit_hook.html), as a COMMIT that fails
// does. Armed at the next statx, which for an unlink or rename of a name
// the kernel looked up is HoldForRemoval's, after phase 1 committed, so the
// commit that fails is phase 3's. The caller removes the hook.
void FailCommitsFromTheNextStatx() {
  StatxHook() = [] {
    sqlite3_commit_hook(
        HarnessDb(), [](void *) { return 1; },  // the commit rolls back
        nullptr);
  };
}

// Row F1513 (review T1): an unlink whose phase 3 reached its last step (the
// removed file's row deleted) and whose COMMIT then fails records nothing:
// the row stays, so no removed record stands for it and the descriptor held
// across the unlink is closed (SettleRemoval runs only after a commit).
TEST_F(DirCacheFSTest, AnUnlinkWhosePhase3CommitFailsKeepsNoRecord) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  int fds = OpenFdCount();
  FailCommitsFromTheNextStatx();
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(OpenFdCount(), fds) << "the held descriptor is still open";
}

// ... and so does a rename over a file the kernel looked up.
TEST_F(DirCacheFSTest, ARenameOverAFileWhosePhase3CommitFailsKeepsNoRecord) {
  WriteFile(Path("a"));
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "a").first.error, 0);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  int fds = OpenFdCount();
  FailCommitsFromTheNextStatx();
  AllLogCapture capture;
  EXPECT_EQ(Rename(kRootInode, "a", kRootInode, "f").error, 0);
  sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(OpenFdCount(), fds) << "the held descriptor is still open";
}

// Row F1513 (review F3): an explicit access time on a directory whose
// phase-3 COMMIT fails leaves no stamp behind: the attributes stay unknown,
// and the next fill records the backing's (earlier) access time, not the
// stamp a listing left (kKeepStamp would prefer it). The drop is phase 1's,
// which committed before the syscall.
TEST_F(ClockTest, AnAtimeSetWhosePhase3CommitFailsLeavesNoStamp) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_EQ(RowAtime(d), clock_.TimeNow());
  constexpr int64_t kSetSeconds = 1'000'000'000;
  absl::Time set = absl::FromUnixSeconds(kSetSeconds);
  FailCommitsFromTheNextStatx();
  AllLogCapture capture;
  EXPECT_EQ(SetAtime(d, set).error, 0);
  sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  ASSERT_EQ(Getattr(d).first.error, 0);
  EXPECT_EQ(RowAtime(d), set);
}

// Row F1513 (review): a removed file neither open nor held is read by its
// handle in phase 3 (ReadRemovedAttrs). A handle that no longer
// decodes, with the row's last link removed, retires the row ...
TEST_F(DirCacheFSTest, AnUnlinkedFileWhoseHandleIsStaleIsForgotten) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenByHandleFailures().push_back(ESTALE);
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
}

// ... but with another link known (the row's link count above 1), ESTALE
// is no evidence the object is gone (xfs and btrfs answer it for an inode
// they cannot read, as OpenNode says): the row stays, its attributes
// unknown.
TEST_F(DirCacheFSTest, AnUnlinkedFileWithAnotherLinkKeepsItsRowOnEstale) {
  WriteFile(Path("f"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenByHandleFailures().push_back(ESTALE);
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, f));
  EXPECT_FALSE(row.valid);
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
}

// ... and when the row's link count was already unknown before the unlink
// (a link whose phase 3 never ran: its phase 1 alone, here a mutation of
// the row begun and ended with nothing recorded), the count it still holds
// (1) is no evidence either: the row stays (review F2 of row F1513).
TEST_F(DirCacheFSTest, AnUnlinkedFileWhoseLinkCountWasUnknownKeepsItsRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  {
    ASSERT_OK_AND_ASSIGN(Mutation link, BeginAttrChange(ctx_, f));
    link.End();
  }
  OpenByHandleFailures().push_back(ESTALE);
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, f));
  EXPECT_FALSE(row.valid);
}

// A stale handle whose row is kept (another link known) says nothing to the
// identity model: its stale_handle resolve makes the row go next
// (formal/IdentTrace.tla's T_IdResolve), so the kept row's next line, the
// entry reply of its other name, would be refused (review F1 of row F1513).
// Its identity trace runs through //dcfs:dir_cache_fs_trace_test.
TEST_F(DirCacheFSTest, AStaleHandleOfAKeptRowLeavesItsIdentityTrace) {
  WriteFile(Path("f"));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  Start();
  StartTrace(/*identities_only=*/true);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  Forget(f, 1);  // Not held: phase 3 reads it by its handle.
  OpenByHandleFailures().push_back(ESTALE);
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  auto [again, again_entry] = Lookup(kRootInode, "g");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(again_entry.nodeid, entry.nodeid);
}

// The same when the retire runs (the last link known, the handle stale)
// but the row's delete is refused alone (a step of phase 3 that fails by
// itself): the row stays, so no stale_handle resolve may be sent for it,
// or its next identity line (a getattr of the nodeid, whose reopen finds
// the handle stale) is refused (review D1 of the stale-handle
// fix). Its identity trace runs through //dcfs:dir_cache_fs_trace_test.
TEST_F(DirCacheFSTest, ARefusedRetireLeavesTheIdentityTraceWhole) {
  WriteFile(Path("f"));
  Start();
  StartTrace(/*identities_only=*/true);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  Forget(f, 1);  // Not held: phase 3 reads it by its handle.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());
  OpenByHandleFailures().push_back(ESTALE);
  AllLogCapture capture;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty()) << "no open by handle";
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          "recording it in the cache failed"),
            1)
      << capture.Dump();
  ASSERT_THAT(GetAttr(ctx_, f), IsOk());
  // The nodeid again: a getattr of its unknown attributes reopens it by
  // its handle (OpenNode), which finds the object gone and forgets the row.
  EXPECT_NE(Getattr(f).first.error, 0);
  EXPECT_THAT(GetAttr(ctx_, f).status(), StatusIs(absl::StatusCode::kNotFound));
}

// Step 23.11, rule 1: only a row that the create's phase 3 itself inserts
// is born dirty, durably (Context::dirty.durable), so that BeginWriting on
// it needs no WAL fsync. Here a lookup of the new name (inside the
// create's probe) inserts the row first, born dirty, and a sync point then
// covers the create and clears that row's mark; a crash may still leave
// the row clean, so the writable create's BeginWriting must commit with a
// WAL fsync of its own (formal/known_bugs/borndirty_not_born_here): two in
// all, its phase 1's and BeginWriting's.
TEST_F(DirCacheFSTest, AWritableCreateWhoseRowAFillInsertedSyncsBeginWriting) {
  Start();
  NameToHandleHook() = [&] {
    EXPECT_EQ(Lookup(kRootInode, "f").first.error, 0);
    EXPECT_THAT(SyncBacking(ctx_), IsOk());
  };
  counter_.Reset();
  Created c = Create(kRootInode, "f", O_WRONLY);
  ASSERT_EQ(c.reply.error, 0);
  EXPECT_EQ(counter_.counts().durable_transactions, 2);
  Release(c.id, c.fh);
}

// Step 23.11, the fill rule over a listing: a mkdir leaves d dirty, and a
// file put in d out of band is first recorded by d's listing, which
// inserts its row under a directory with a mutation's mark: born dirty.
// After a sync point (d clean) a row a listing inserts is clean: the rule
// costs a mark only while the directory may hold a create that is not yet
// durable.
TEST_F(DirCacheFSTest, AListedRowIsBornDirtyOnlyUnderAMarkedDirectory) {
  Start();
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  WriteFile(Path("d/g"));
  // The mkdir recorded d's listing complete (and empty); g is out of band.
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(List(d, /*plus=*/true), IsOkAndHolds(Contains("g")));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g", d));
  EXPECT_THAT(HasMutationMark(ctx_, g), IsOkAndHolds(true));

  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(Dirty(), ::testing::IsEmpty());
  WriteFile(Path("d/h"));
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(List(d, /*plus=*/true), IsOkAndHolds(Contains("h")));
  ASSERT_OK_AND_ASSIGN(InodeId h, Id("h", d));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(Not(Contains(h))));
}

// A crash during recovery (steps 12.6, 12.6b): recovery may stop anywhere
// and run again, and what it recovered stays dirty until a sync point. The
// start that follows a crash between an unlink's syscall and its phase 3
// probes the unlinked file's row away; the recovered rows stay in the dirty
// set (the crashed run's backing changes may not be durable yet: only a
// sync point's syncfs makes them so), and the cache answers from the
// backing filesystem meanwhile. Built with DCFS_CRASH_DURING_RECOVERY
// (//dcfs:dir_cache_fs_crash_during_recovery_test, whose traces trace
// validation checks; trace_tests/recover_crash.log keeps the root's), the
// first start dies in RecoverDirty and the second's probe of the file's row
// fails: the row stays dirty, unprobed, and the third start probes it.
TEST_F(DirCacheFSTest, CrashDuringRecoveryRecoversAgain) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  {
    ASSERT_OK_AND_ASSIGN(Mutation phase1,
                         BeginRemove(ctx_, kRootInode, "f", f));
    phase1.End();  // In memory only: the database keeps phase 1 alone.
  }
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0), IsOk());
  StartTrace();

#ifdef DCFS_CRASH_DURING_RECOVERY
  // The daemon dies in RecoverDirty: nothing of it was recorded.
  ASSERT_FALSE(Restart("boot").ok());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(Contains(kRootInode)));
  // The next start's probe of the file's row fails: the row stays, its
  // attributes unknown, and dirty, for the next start.
  ASSERT_THAT(Restart("boot"), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(Contains(f)));
#endif
  ASSERT_THAT(Restart("boot"), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  // The start's re-read listed the root again, as the backing has it.
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "g"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  // Still dirty until a sync point: the unlink may not be durable yet.
  EXPECT_THAT(ListDirty(ctx_),
              IsOkAndHolds(::testing::IsSupersetOf({kRootInode, f})));
  // Meanwhile the cache answers from the backing filesystem. (Through
  // ctx_, given the memory the last start's process had: Restart's Context
  // is gone, and ctx_'s is the crashed process's.)
  ctx_.dirty.durable.clear();
  ctx_.dirty.any = true;
  EXPECT_THAT(LookupOrPopulate(ctx_, kRootInode, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(LookupOrPopulate(ctx_, kRootInode, "g"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kFound)));
  EXPECT_THAT(ListDirty(ctx_),
              IsOkAndHolds(::testing::IsSupersetOf({kRootInode, f})));
  // The first sync point (syncfs, then ClearDirty) takes them out.
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));
}

// DESTROY while an unlinked file is still open for reading (SIGTERM, a
// lazy unmount): its row, kept by phase 3 with nlink 0 until the last
// release that never comes, goes at the next start although that start is
// clean (no writable open kept anything dirty)
// (formal/findings/lifetime_destroy_with_open_files, fixed).
TEST_F(DirCacheFSTest, CleanStartSweepsTheRowOfAFileOpenAtDestroy) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  ASSERT_EQ(attr.st.st_nlink, 0u);
  // The unlink's mutation row made durable and cleared first: the stop
  // keeps a held file's mutation row (StopKeepsF), and this stop is to be
  // clean.
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// Matches a StartRun that recovered the mutation's rows `inodes` matches.
template <typename Inodes>
auto Recovers(Inodes inodes) {
  return IsOkAndHolds(Field(&RowsToRecover::mutated, inodes));
}

// The stop and the start in the stop's tests below: a mkdir's rows dirty
// (beside a symlink, "link", whose row is clean), then an orderly stop.
class StopStartTest : public DirCacheFSTest {
 protected:
  void SetUp() override {
    DirCacheFSTest::SetUp();
    ASSERT_THAT(BackingSymlinkat("new", DirFd::Cwd(), Path("link")), IsOk());
    Start();
    // A running daemon, started on boot "boot" over SOURCE's mount
    // kMountId (what its StartRun recorded).
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
    // The kernel looks a name up before it makes it, which lists the root.
    ASSERT_EQ(Lookup(kRootInode, "new").second.nodeid, 0u);
    ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
    ASSERT_OK_AND_ASSIGN(new_, Id("new"));
    ASSERT_THAT(Dirty(), Contains(kRootInode));
    EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  }

  // Whether the root's listing still answers "new" from the cache alone.
  bool NewIsKnown() {
    absl::StatusOr<LookupResult> found = CachedLookup(ctx_, kRootInode, "new");
    return found.ok() && found->kind == LookupResult::Kind::kFound;
  }

  // What the cache of a new process knows of the root and "new" after its
  // start: what a walk would serve without a backing read.
  struct RereadState {
    bool new_known = false;
    bool root_listed = false;
    bool root_valid = false;
    bool root_xattrs = false;
    bool new_xattrs = false;
    bool new_valid = false;
    bool new_listed = false;
  };
  RereadState Reread(Context &ctx) const {
    RereadState state;
    absl::StatusOr<LookupResult> found = CachedLookup(ctx, kRootInode, "new");
    state.new_known = found.ok() && found->kind == LookupResult::Kind::kFound &&
                      found->id == new_;
    state.root_listed = IsDirComplete(ctx, kRootInode).value_or(false);
    absl::StatusOr<CachedAttr> root = GetAttr(ctx, kRootInode);
    state.root_valid = root.ok() && root->valid;
    absl::StatusOr<CachedAttr> made = GetAttr(ctx, new_);
    state.new_valid = made.ok() && made->valid;
    state.new_listed = IsDirComplete(ctx, new_).value_or(false);
    state.root_xattrs =
        ListXattrs(ctx, kRootInode).value_or(std::nullopt).has_value();
    state.new_xattrs = ListXattrs(ctx, new_).value_or(std::nullopt).has_value();
    return state;
  }

  // The inode "new" has (SetUp).
  InodeId new_ = 0;

  // Fails the first statx after the start's probe (RecoveryDone) with EIO.
  class FailTheFirstStatxAfterTheProbe final : public ProtocolEvents {
   public:
    void RecoveryDone(Context & /*ctx*/) override {
      StatxFailure() = EIO;
      armed = true;
    }
    bool armed = false;
  };
};

// The stop makes no call that can reach the backing device (russ,
// 2026-12-22: "One thing we should optimize around here is avoiding spinups
// during shutdown"): no syncfs, no fsync, no read. It is clean, and the dirty
// rows stay as they are.
TEST_F(StopStartTest, TheStopMakesNoBackingCallAndKeepsTheDirtySet) {
  BackingCalls stop;
  ctx_.events = &stop;
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ctx_.events = &NoProtocolEvents();
  EXPECT_THAT(stop.calls, testing::IsEmpty());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(true));
  EXPECT_THAT(Dirty(), Contains(kRootInode));
}

// A start after a clean stop on the same boot over the same instance of
// the backing filesystem is as if dcfs had never stopped: it forgets nothing,
// carries the dirty rows as they are, probes nothing and makes no backing
// call (formal/dcfs_steps.tla, StartTrusts).
TEST_F(StopStartTest, TheSameBootAndInstanceCarryTheDirtyRows) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  BackingCalls start;
  ctx_.events = &start;
  absl::StatusOr<RowsToRecover> recovered = StartRun(ctx_, "boot", kMountId);
  ctx_.events = &NoProtocolEvents();
  ASSERT_THAT(recovered, Recovers(IsEmpty()));
  EXPECT_THAT(start.calls, testing::IsEmpty());
  EXPECT_TRUE(NewIsKnown());
  EXPECT_THAT(Dirty(), Contains(kRootInode));
}

// After a reboot (a new boot id) the rows a clean stop carried are
// recovered as after a crash: the stop's machine may have lost what they
// stand for (known_bugs/start_trusts_after_reboot).
TEST_F(StopStartTest, ANewBootRecoversTheCarriedRows) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(StartRun(ctx_, "boot2", kMountId),
              Recovers(Contains(kRootInode)));
  EXPECT_FALSE(NewIsKnown());
  EXPECT_THAT(Dirty(), Contains(kRootInode));
}

// Over another instance of the backing filesystem (a new unique mount id:
// it was unmounted and mounted again, perhaps after it failed) the carried
// rows are recovered too (known_bugs/start_trusts_new_instance).
TEST_F(StopStartTest, AnotherInstanceRecoversTheCarriedRows) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId + 1),
              Recovers(Contains(kRootInode)));
  EXPECT_FALSE(NewIsKnown());
}

// A start that recovers (here: over another instance of the backing, which
// was just mounted, so its disk is up) re-reads at once what the recovery
// forgot: the dirty directory's listing, its attributes and xattrs, so that
// the first requests after it read nothing from the backing (russ's
// standing order to minimise spin-ups: a lazy later read is a spin-up).
TEST_F(StopStartTest, ARecoveringStartRereadsWhatItForgot) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  mount_id_ = kMountId + 1;
  ASSERT_THAT(Restart("boot"), IsOk());
  // The database the new process left, read through ctx_.
  RereadState state = Reread(ctx_);
  EXPECT_TRUE(state.new_known);
  EXPECT_TRUE(state.root_listed);
  EXPECT_TRUE(state.root_xattrs);
  EXPECT_TRUE(state.new_xattrs);
  EXPECT_TRUE(state.root_valid);
  EXPECT_TRUE(state.new_valid);
  EXPECT_TRUE(state.new_listed);
}

// A start that trusts its rows (the same boot and instance) re-reads
// nothing: no listing reaches the backing (its zero device requests are
// the spin-up ratchet's w38 to w41).
TEST_F(StopStartTest, ATrustingStartRereadsNothing) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  BackingCalls start;
  observers_->Add(&start);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&start);
  EXPECT_THAT(start.calls, Not(Contains("getdents64")));
  EXPECT_TRUE(NewIsKnown());
}

// The re-read is best effort, one row and one part at a time: a read that
// fails (here the first statx after the probe, the probe of "new" in the
// root's listing: the root's attributes are InitRoot's) is logged and
// leaves that part unknown, as the recovery left it, and the rest is read
// ("new"'s own attributes and listing); nothing is tried again.
TEST_F(StopStartTest, ARereadThatFailsLeavesThatPartUnknown) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  mount_id_ = kMountId + 1;
  FailTheFirstStatxAfterTheProbe fail;
  observers_->Add(&fail);
  AllLogCapture log;
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&fail);
  StatxFailure() = 0;
  RereadState state = Reread(ctx_);
  EXPECT_TRUE(fail.armed);
  EXPECT_TRUE(state.root_valid);
  EXPECT_FALSE(state.root_listed);
  EXPECT_FALSE(state.new_known);
  EXPECT_TRUE(state.new_valid);
  EXPECT_TRUE(state.new_listed);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not re-read"), 1);
}

// The re-read is the daemon's own read, which no user asked for: it lists
// each directory through a descriptor opened with O_NOATIME, so no access
// time on the backing moves (xfstests generic/003: a directory's access
// time must not move on a read-only mount; the backing's results match
// what its users did). A user's readdir through dcfs is not one of these:
// AtimeTest.
TEST_F(StopStartTest, ARecoveringStartsRereadMovesNoAccessTime) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  // Access times older than the modification times, which a listing moves
  // under relatime as under strictatime (fs/inode.c:relatime_need_update,
  // Linux v7.3-rc7). That a listing does here is checked on "probe" first.
  ASSERT_THAT(MakeDirectory(Path("probe")), IsOk());
  SetTimes(Path("probe"), kOldAtimeAgo, kOldMtimeAgo);
  absl::Time probe_before = BackingAtime(Path("probe"));
  ASSERT_THAT(ListDirectory(Path("probe")), IsOk());
  ASSERT_NE(BackingAtime(Path("probe")), probe_before)
      << "a listing on this backing filesystem does not move access times";
  SetTimes(Path("new"), kOldAtimeAgo, kOldMtimeAgo);
  SetTimes(Path("link"), kOldAtimeAgo, kOldMtimeAgo);
  SetTimes(Path(""), kOldAtimeAgo, kOldMtimeAgo);
  absl::Time new_before = BackingAtime(Path("new"));
  absl::Time link_before = BackingAtime(Path("link"));
  absl::Time root_before = BackingAtime(Path(""));
  mount_id_ = kMountId + 1;
  ASSERT_THAT(Restart("boot"), IsOk());
  RereadState state = Reread(ctx_);
  ASSERT_TRUE(state.root_listed);
  ASSERT_TRUE(state.new_listed);
  EXPECT_EQ(BackingAtime(Path("new")), new_before);
  EXPECT_EQ(BackingAtime(Path("")), root_before);
  // The listing of the root probed "link", whose target the cache still
  // holds: reading it again would move its access time (fs/stat.c:
  // do_readlinkat touches it always, Linux v7.3-rc7).
  EXPECT_EQ(BackingAtime(Path("link")), link_before);
  ASSERT_OK_AND_ASSIGN(InodeId link, Id("link"));
  EXPECT_THAT(CachedReadlink(ctx_, link), IsOkAndHolds("new"));
}

// What a recovering start's re-read asks of the backing: exactly what the
// recovery forgot. A directory "listed" of kFiles files and a symlink, all
// of it cached and clean; a test marks rows dirty and calls
// StartAgainOverAnotherInstance.
class RereadTest : public DirCacheFSTest {
 protected:
  static constexpr size_t kFiles = 8;

  void SetUp() override {
    DirCacheFSTest::SetUp();
    ASSERT_THAT(MakeDirectory(Path("listed")), IsOk());
    for (size_t i = 0; i < kFiles; ++i) {
      WriteFile(Path(absl::StrCat("listed/f", i)));
    }
    ASSERT_THAT(BackingSymlinkat("f0", DirFd::Cwd(), Path("listed/link")),
                IsOk());
    Start();
    // A running daemon, started on boot "boot" over SOURCE's mount
    // kMountId.
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
    ASSERT_OK_AND_ASSIGN(listed_, Id("listed"));
    for (size_t i = 0; i < kFiles; ++i) {
      ASSERT_OK_AND_ASSIGN(files_[i], Id(absl::StrCat("f", i), listed_));
    }
    ASSERT_OK_AND_ASSIGN(link_, Id("link", listed_));
    ASSERT_THAT(IsDirComplete(ctx_, listed_), IsOkAndHolds(true));
    ASSERT_THAT(Dirty(), IsEmpty());
  }

  void MarkMutated(InodeId id) {
    InodeId ids[] = {id};
    ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
  }

  // The daemon stopped, the backing mounted again (a new unique mount id),
  // and the daemon started, as main.cc starts it; the start's backing calls
  // are in `start_calls_`.
  void StartAgainOverAnotherInstance() {
    EndSession(se_);
    se_ = nullptr;
    ASSERT_THAT(FinishRun(ctx_), IsOk());
    fs_.reset();
    // A new process's MountFds is empty (Startup registers the source).
    ASSERT_OK_AND_ASSIGN(DeviceId device, GetSourceDeviceId(db_));
    ctx_.mounts.Erase(device);
    ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
    BackingCalls start;
    observers_->Add(&start);
    absl::Status started =
        Startup(ctx_, std::move(source), "boot", ++mount_id_);
    observers_->Remove(&start);
    ASSERT_THAT(started, IsOk());
    start_calls_ = std::move(start.calls);
    ASSERT_NO_FATAL_FAILURE(Start(/*after_startup=*/true));
  }

  int64_t StartMade(std::string_view call) const {
    return absl::c_count(start_calls_, call);
  }

  // A LOOKUP of `name` in "listed", which must find `id`, and a GETATTR of
  // it make no backing call.
  void ExpectNamedAndStattedFromTheCache(std::string_view name, InodeId id) {
    BackingCalls request;
    observers_->Add(&request);
    auto [lookup, entry] = Lookup(listed_, name);
    EXPECT_EQ(lookup.error, 0);
    EXPECT_EQ(entry.nodeid, static_cast<uint64_t>(id));
    EXPECT_EQ(Getattr(id).first.error, 0);
    observers_->Remove(&request);
    EXPECT_THAT(request.calls, IsEmpty());
  }

  InodeId listed_ = 0;
  std::array<InodeId, kFiles> files_{};
  InodeId link_ = 0;
  std::vector<std::string> start_calls_;
};

// A modified file in a directory whose listing the recovery kept: only the
// file's own name is unknown, so only it is probed, and the directory is not
// listed.
TEST_F(RereadTest, AModifiedFileCostsItsOwnProbe) {
  MarkMutated(files_[0]);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("ProbeChild"), 1);
  EXPECT_EQ(StartMade("getdents64"), 0);
  EXPECT_THAT(IsDirComplete(ctx_, listed_), IsOkAndHolds(true));
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);
}

// The probe of a name fills the object's attributes, xattrs and target too:
// it is not read a second time by its handle, whichever of it and its
// directory has the smaller inode id (here the object, moved into a newer
// directory). The opens are the probe of the recovered row
// (ProbeRecoveredRows) and the directory's own.
TEST_F(RereadTest, AnObjectReadByItsNameIsNotReadByItsHandleToo) {
  auto [mkdir, later] = Mkdir(kRootInode, "later");
  ASSERT_EQ(mkdir.error, 0);
  ASSERT_LT(link_, later);
  ASSERT_EQ(Rename(listed_, "link", later, "link").error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(Dirty(), IsEmpty());
  MarkMutated(link_);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("open_by_handle_at"), 2);
  EXPECT_THAT(CachedReadlink(ctx_, link_), IsOkAndHolds("f0"));
  EXPECT_THAT(ListXattrs(ctx_, link_), IsOkAndHolds(Optional(IsEmpty())));
  listed_ = later;
  ExpectNamedAndStattedFromTheCache("link", link_);
}

// A mutated directory is listed again only if its listing was complete: one
// that was never listed lost nothing a listing would bring back.
TEST_F(RereadTest, OnlyADirectoryThatWasListedIsListedAgain) {
  MarkMutated(listed_);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("getdents64"), 2) << "the entries, then the end";
  EXPECT_EQ(StartMade("ProbeChild"), kFiles + 2)
      << "\"listed\" in the root, and all it holds";
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);

  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, listed_, false), IsOk());
  MarkMutated(listed_);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("getdents64"), 0);
  EXPECT_EQ(StartMade("ProbeChild"), 1) << "\"listed\" in the root";
  EXPECT_THAT(IsDirComplete(ctx_, listed_), IsOkAndHolds(false));
  EXPECT_THAT(GetAttr(ctx_, listed_),
              IsOkAndHolds(Field(&CachedAttr::valid, true)));
}

// A modified file whose directory was not listed: a lookup of its name would
// list the directory before the recovery as after it, so the name stays
// unknown; the file's own attributes are read by its handle, for a holder of
// that (an NFS client).
TEST_F(RereadTest, AFileInAnUnlistedDirectoryIsReadByItsHandle) {
  ASSERT_THAT(MarkDirComplete(ctx_, listed_, false), IsOk());
  MarkMutated(files_[0]);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("ProbeChild"), 0);
  EXPECT_EQ(StartMade("getdents64"), 0);
  EXPECT_THAT(GetAttr(ctx_, files_[0]),
              IsOkAndHolds(Field(&CachedAttr::valid, true)));
  EXPECT_THAT(ListXattrs(ctx_, files_[0]), IsOkAndHolds(Optional(IsEmpty())));
}

// A user's own listing does not read a target the cache holds either.
TEST_F(RereadTest, AUsersListingLeavesAHeldTargetsAccessTime) {
  SetTimes(Path("listed/link"), kOldAtimeAgo, kOldMtimeAgo);
  absl::Time before = BackingAtime(Path("listed/link"));
  ASSERT_THAT(MarkDirComplete(ctx_, listed_, false), IsOk());
  ASSERT_THAT(List(listed_, false), IsOkAndHolds(Contains("link")));
  EXPECT_EQ(BackingAtime(Path("listed/link")), before);
}

// Rows that stand for an access time alone (a file only read): the recovery
// forgets their attributes, so the start reads those again, and nothing
// else.
TEST_F(RereadTest, AnAccessTimesRowCostsAStatx) {
  ASSERT_THAT(MarkAtimeDirty(ctx_, files_[0]), IsOk());
  ASSERT_THAT(MarkAtimeDirty(ctx_, files_[1]), IsOk());
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("open_by_handle_at"), 2);
  EXPECT_EQ(StartMade("ProbeChild"), 0);
  EXPECT_EQ(StartMade("getdents64"), 0);
  EXPECT_EQ(StartMade("XattrsOf"), 0);
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);
  ExpectNamedAndStattedFromTheCache("f1", files_[1]);
}

// Rows of both kinds.
TEST_F(RereadTest, AnAccessTimesRowBesideAMutationsIsReadToo) {
  ASSERT_THAT(MarkAtimeDirty(ctx_, files_[0]), IsOk());
  MarkMutated(files_[1]);
  StartAgainOverAnotherInstance();
  EXPECT_EQ(StartMade("ProbeChild"), 1);
  EXPECT_EQ(StartMade("getdents64"), 0);
  ExpectNamedAndStattedFromTheCache("f0", files_[0]);
  ExpectNamedAndStattedFromTheCache("f1", files_[1]);
}

// A crash of the daemon alone in a run that changed nothing, over rows
// carried from an orderly stop: the start carries them again, forgets and
// probes nothing, and makes no backing call that a start does not always
// make (the ratchet's start-recovery-carried window; formal/dcfs_steps.tla,
// CarriedAcross).
TEST_F(StopStartTest, ACrashOfARunThatWroteNothingRecoversNothing) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  std::vector<InodeId> carried = Dirty();
  ASSERT_THAT(carried, Contains(kRootInode));
  // The daemon dies (no FinishRun).
  BackingCalls start;
  observers_->Add(&start);
  ASSERT_THAT(Restart("boot"), IsOk());
  observers_->Remove(&start);
  EXPECT_THAT(start.calls, Not(Contains("getdents64")));
  EXPECT_THAT(start.calls, Not(Contains("open_by_handle_at")));
  EXPECT_TRUE(NewIsKnown());
  EXPECT_THAT(Dirty(), testing::UnorderedElementsAreArray(carried));
}

// The same crash after the run marked one of the carried objects again
// (known_bugs/carry_touched_row): that row is recovered, the others are not.
TEST_F(StopStartTest, ACrashRecoversTheCarriedRowsItsRunTouched) {
  InodeId made[] = {new_};
  ASSERT_THAT(MarkDirty(ctx_, made), IsOk());
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  ASSERT_THAT(Dirty(), testing::IsSupersetOf({kRootInode, new_}));
  ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginAttrChange(ctx_, new_));
  mutation.End();
  // The daemon dies.
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId), Recovers(ElementsAre(new_)));
  EXPECT_THAT(GetAttr(ctx_, new_),
              IsOkAndHolds(Field(&CachedAttr::valid, false)));
  EXPECT_THAT(GetAttr(ctx_, kRootInode),
              IsOkAndHolds(Field(&CachedAttr::valid, true)));
}

// The rows of a run that crashed are not carried, however many starts
// follow it (known_bugs/crash_rows_carried): a crash during a recovery
// leaves them to the next start.
TEST_F(StopStartTest, ACrashedRunsRowsAreRecoveredByEveryStart) {
  constexpr int kCrashes = 3;
  for (int crash = 0; crash < kCrashes; ++crash) {
    EXPECT_THAT(StartRun(ctx_, "boot", kMountId),
                Recovers(Contains(kRootInode)))
        << "crash " << crash;
  }
  // An orderly stop carries them.
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId), Recovers(IsEmpty()));
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId), Recovers(IsEmpty()));
}

// Where the start may trust no row, it carries none, and neither does a
// start after it: another boot (the machine lost power), another instance of
// the backing, and a dead connection of an earlier run.
TEST_F(StopStartTest, ACrashOnAnotherBootOrInstanceCarriesNothing) {
  struct Start {
    std::string_view boot;
    uint64_t mount;
    bool dead_connection;
  };
  for (Start other :
       {Start{.boot = "boot2", .mount = kMountId, .dead_connection = false},
        Start{.boot = "boot", .mount = kMountId + 1, .dead_connection = false},
        Start{.boot = "boot", .mount = kMountId, .dead_connection = true}}) {
    SCOPED_TRACE(
        absl::StrCat(other.boot, " ", other.mount, " ", other.dead_connection));
    ASSERT_THAT(SetBootId(db_, "boot"), IsOk());
    ASSERT_THAT(SetMountId(db_, kMountId), IsOk());
    ASSERT_THAT(FinishRun(ctx_), IsOk());
    ASSERT_THAT(StartRun(ctx_, "boot", kMountId), Recovers(IsEmpty()));
    EXPECT_THAT(StartRun(ctx_, other.boot, other.mount, other.dead_connection),
                Recovers(Contains(kRootInode)));
    EXPECT_THAT(StartRun(ctx_, other.boot, other.mount),
                Recovers(Contains(kRootInode)));
  }
}

// A dead connection of this cache alive at the start: the start recovers
// (what the dead mount may still change is not told row by row).
TEST_F(StopStartTest, ALiveDeadConnectionRecoversTheCarriedRows) {
  ASSERT_THAT(FinishRun(ctx_), IsOk());
  EXPECT_THAT(StartRun(ctx_, "boot", kMountId,
                       /*dead_connection_lives=*/true),
              Recovers(Contains(kRootInode)));
  EXPECT_FALSE(NewIsKnown());
}

// Stops and starts on one boot and instance carry the rows a run dirtied
// and add none: the set stays what the last run left until a sync point
// clears it.
TEST_F(StopStartTest, StopsAndStartsKeepTheDirtySetAsItWas) {
  constexpr int kCycles = 5;
  std::vector<InodeId> dirtied = Dirty();
  for (int i = 0; i < kCycles; ++i) {
    ASSERT_THAT(FinishRun(ctx_), IsOk());
    ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
    EXPECT_THAT(Dirty(), testing::UnorderedElementsAreArray(dirtied))
        << "cycle " << i;
  }
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(Dirty(), testing::IsEmpty());
  EXPECT_TRUE(NewIsKnown());
}

// A backing filesystem that went read-only during the run (by itself, after
// an error) answers syncfs with success without making anything durable: a
// sync point must keep the dirty set (fault_shutdown_test's
// "ro"), which a start over the instance mounted again recovers
// (StopStartTest.AnotherInstanceRecoversTheCarriedRows). Once it is
// writable again a sync point clears it.
TEST_F(DirCacheFSTest, SyncPointKeepsTheDirtySetIfTheBackingWentReadOnly) {
  Start();
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  ASSERT_THAT(Dirty(), Contains(kRootInode));
  StatvfsReadOnly() = true;
  absl::Status synced = SyncBacking(ctx_);
  EXPECT_THAT(GetErrnoFromStatus(synced), IsOkAndHolds(EROFS));
  EXPECT_THAT(synced, StatusIs(absl::StatusCode::kPermissionDenied,
                               HasSubstr("read-only")));
  EXPECT_THAT(Dirty(), Contains(kRootInode));
  StatvfsReadOnly() = false;
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
}

// A source read-only at the start but remounted read-write during the run
// can lose changes again: the exemption ends at the first sync point that
// finds it writable, and a later one that finds it read-only fails.
TEST_F(DirCacheFSTest, ReadOnlyAtStartExemptionEndsOnceWritable) {
  Start();
  ctx_.source_read_only_at_start = true;
  EXPECT_THAT(SyncBacking(ctx_), IsOk());  // Found writable.
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  StatvfsReadOnly() = true;
  EXPECT_THAT(GetErrnoFromStatus(SyncBacking(ctx_)), IsOkAndHolds(EROFS));
  EXPECT_THAT(Dirty(), Contains(kRootInode));
}

// A source read-only from the start never had a change to lose: its sync
// points clear the dirty set (of failed mutations) as usual.
TEST_F(DirCacheFSTest, SyncPointOfASourceReadOnlyFromTheStartClears) {
  Start();
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  ctx_.source_read_only_at_start = true;
  StatvfsReadOnly() = true;
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
}

// An ext4 that stopped (FS_IOC_SHUTDOWN, or its own error under
// errors=remount-ro) answers syncfs with success on Linux 6.12 while making
// nothing durable, and fails every fsync. Here syncfs is the real one, the
// Context says the kernel is such a 6.12 whatever the guest runs, and the
// source's fsync fails as a stopped ext4's does: the sync point must keep the
// dirty set (which a start over the instance mounted again recovers), and
// once an fsync succeeds again a sync point clears it.
TEST_F(DirCacheFSTest, SyncPointKeepsTheDirtySetIfTheBackingFailsFsync) {
  Start();
  ctx_.syncfs_fails_if_stopped = false;
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  ASSERT_THAT(Dirty(), Contains(kRootInode));
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  EXPECT_THAT(GetErrnoFromStatus(SyncBacking(ctx_)), IsOkAndHolds(EIO));
  EXPECT_THAT(Dirty(), Contains(kRootInode));
  FsyncFailsFor() = 0;
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
}

// A source read-only from the start is not fsynced at a sync point: it has
// nothing to make durable, and a read-only filesystem may have no fsync of a
// directory at all (erofs has none, fs/erofs/dir.c:125, so fsync fails with
// EINVAL: fs/sync.c:182; both Linux v7.3-rc7).
TEST_F(DirCacheFSTest, SyncPointOfASourceReadOnlyFromTheStartDoesNotFsyncIt) {
  Start();
  ctx_.syncfs_fails_if_stopped = false;  // As on 6.12: the fsync is due.
  ASSERT_EQ(Mkdir(kRootInode, "new").first.error, 0);
  ctx_.source_read_only_at_start = true;
  StatvfsReadOnly() = true;
  ASSERT_OK_AND_ASSIGN(struct stat source,
                       BackingFstatat(DirFd::Cwd(), source_));
  FsyncFailsFor() = source.st_ino;
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(testing::IsEmpty()));
}

// An O_TMPFILE file left open by a crash: the next start (unclean) sweeps
// its row.
TEST_F(DirCacheFSTest, TmpfileRowGoesAtTheStartAfterACrash) {
  Start();
  // A running daemon's flag (StartRun clears it): the trace begins in a
  // run, and the crash is the daemon's dying with the tmpfile open.
  ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());
  StartTrace();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_THAT(StartRun(ctx_, "boot", kMountId), IsOk());
  EXPECT_THAT(GetAttr(ctx_, tmp.id).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// --- Runtime invariant checks (step 26.2) ----------------------------------
//
// Each test breaks one invariant on purpose and expects the checker the
// fixture installs (dcfs/testonly/invariant_checker.h) to abort, naming the
// invariant and the request. What breaks it is the test's own doing (a
// transaction it opens, a row it rewrites, DirCacheFS bookkeeping it
// shows the checker through InvariantChecker::TamperBookkeeping, a copy of
// the bookkeeping DirCacheFS reports with one entry changed), inside the
// death test's child, so that the fixture's own checks at DESTROY still
// pass: no production code is faulted. The child is a fresh process
// ("threadsafe" style), which runs the test again with a cache of its own:
// a forked one would share the parent's database file and its WAL index,
// and what it broke would reach the parent's DESTROY.

class DirCacheFSDeathTest : public DirCacheFSTest {
 protected:
  DirCacheFSDeathTest() { GTEST_FLAG_SET(death_test_style, "threadsafe"); }

  // Runs `request`, which must die of `violation`.
  static void ExpectViolation(absl::FunctionRef<void()> request,
                              const std::string &violation) {
    // gtest's EXPECT_DEATH expands to an unchecked fprintf and an unbraced if.
    // NOLINTNEXTLINE(cert-err33-c,readability-inconsistent-ifelse-braces)
    EXPECT_DEATH(request(), violation);
  }
};

// A regex for "in request <op> nodeid <id>" in a violation's message.
std::string InRequest(std::string_view op, InodeId id) {
  return absl::StrCat("in request ", op, " nodeid ", id, "[,)]");
}

TEST_F(DirCacheFSDeathTest, TransactionOpenAtABackingSyscall) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  // Its GETATTR must reach the backing file (open_by_handle_at).
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec("BEGIN"), IsOk());
        Getattr(f);
      },
      "invariant violated: FAILED_PRECONDITION: "
      "no-transaction-at-backing-call: a transaction is "
      "open.*open_by_handle_at.*" +
          InRequest("GETATTR", f));
}

TEST_F(DirCacheFSDeathTest, StatementMidStepAtABackingSyscall) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, f), IsOk());
  EXPECT_DEATH(
      {
        // A read cursor part way through its rows holds a read transaction.
        absl::StatusOr<sqlite3::Statement> cursor =
            sqlite3::Statement::Prepare(db_, "SELECT id FROM inodes");
        ASSERT_THAT(cursor, IsOk());
        ASSERT_THAT(cursor->Step(), IsOkAndHolds(true));
        Getattr(f);
      },
      "invariant violated: FAILED_PRECONDITION: "
      "no-transaction-at-backing-call: a statement is "
      "part way through its rows: SELECT id FROM inodes.*" +
          InRequest("GETATTR", f));
}

TEST_F(DirCacheFSDeathTest, TransactionOpenAtARequestEnd) {
  Start();
  // The root's attributes are cached: its GETATTR makes no backing syscall.
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec("BEGIN"), IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: no-transaction-at-request-end: "
      "a transaction is "
      "open.*" +
          InRequest("GETATTR", kRootInode));
}

// no-phase-1-refusal: d's entries change during an unlink's or rename's
// resolve in d, which the kernel's lock on d rules out: here a rename in d
// from the resolve's probe (as formal/'s finding rename_stale_source has
// it), or a create of the root's begun outside any request and still in
// flight. The code that verified refused the phase 1; the code that does
// not would act on a stale resolve.
class NoPhase1RefusalDeathTest : public DirCacheFSDeathTest {
 protected:
  // d with "a" and "c", "a"'s dentry gone, so that its resolve probes.
  void Build() {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    WriteFile(Path("d/a"));
    WriteFile(Path("d/c"));
    Start();
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_THAT(Id("a", d_), IsOk());  // Populates d.
    ASSERT_THAT(UnlinkDentry(ctx_, d_, "a"), IsOk());
  }

  std::string Changed(std::string_view op) const {
    return absl::StrCat(
        "invariant violated: FAILED_PRECONDITION: no-phase-1-refusal: the "
        "entries of directory ",
        d_, " changed between the request's start and its phase 1.*",
        InRequest(op, d_));
  }

  InodeId d_ = 0;
};

TEST_F(NoPhase1RefusalDeathTest, EntriesChangedDuringAnUnlinksResolve) {
  Build();
  ExpectViolation(
      [this] {
        MutateDuringFills(1, [this](int) { Rename(d_, "c", d_, "a"); });
        Unlink(d_, "a");
      },
      Changed("UNLINK"));
}

TEST_F(NoPhase1RefusalDeathTest, EntriesChangedDuringARenamesResolve) {
  Build();
  ExpectViolation(
      [this] {
        MutateDuringFills(1, [this](int) { Rename(d_, "c", d_, "a"); });
        Rename(d_, "a", d_, "b");
      },
      Changed("RENAME"));
}

// A create of the root's, begun outside any request, is in flight when the
// request in the root reaches its phase 1.
std::string ChangingAtPhase1(std::string_view op) {
  return absl::StrCat(
      "invariant violated: FAILED_PRECONDITION: no-phase-1-refusal: the "
      "entries of directory 1 are changing \\(1 in flight\\) at the phase "
      "1.*",
      InRequest(op, kRootInode));
}

TEST_F(NoPhase1RefusalDeathTest, EntriesChangingAtAnUnlinksPhase1) {
  WriteFile(Path("a"));
  Start();
  ASSERT_THAT(Id("a"), IsOk());
  ExpectViolation(
      [this] {
        absl::StatusOr<Mutation> other = BeginCreate(ctx_, kRootInode, "x");
        ASSERT_THAT(other, IsOk());
        Unlink(kRootInode, "a");
      },
      ChangingAtPhase1("UNLINK"));
}

TEST_F(NoPhase1RefusalDeathTest, EntriesChangingAtARenamesPhase1) {
  WriteFile(Path("a"));
  Start();
  ASSERT_THAT(Id("a"), IsOk());
  ExpectViolation(
      [this] {
        absl::StatusOr<Mutation> other = BeginCreate(ctx_, kRootInode, "x");
        ASSERT_THAT(other, IsOk());
        Rename(kRootInode, "a", kRootInode, "b");
      },
      ChangingAtPhase1("RENAME"));
}

// The dirty-set bug phase 1's fast path could hide: an inode taken for
// durably dirty that has no dirty row, so that a phase 1 skips its insert.
TEST_F(DirCacheFSDeathTest, MutationInFlightWithoutADirtyRow) {
  Start();
  ASSERT_THAT(Dirty(), Not(Contains(kRootInode)));
  EXPECT_DEATH(
      {
        ctx_.dirty.durable.insert(kRootInode);
        Mkdir(kRootInode, "d");
      },
      "invariant violated: FAILED_PRECONDITION: dirty-set: inode 1 has a "
      "mutation in "
      "flight but no dirty row.*" +
          InRequest("MKDIR", kRootInode));
}

TEST_F(DirCacheFSDeathTest, DurablyDirtyWithoutADirtyRow) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_DEATH(
      {
        ctx_.dirty.durable.insert(f);
        Getattr(f);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: dirty-set: inode ",
                   f,
                   " is in Context::dirty.durable but has no dirty "
                   "row.*",
                   InRequest("GETATTR", f)));
}

// Step 23.11, the fill rule (RecordChild): a row a fill inserts
// under a directory with a mutation's mark must be born with one too.
TEST_F(DirCacheFSDeathTest, AFillInsertsAnUnmarkedRowUnderAMarkedDirectory) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  const InodeId root[] = {kRootInode};
  ASSERT_THAT(MarkDirty(ctx_, root), IsOk());
  EXPECT_DEATH(
      ctx_.events->ChildRowRecorded(ctx_, kRootInode, f,
                                    /*filled=*/true, /*created=*/true),
      absl::StrCat("invariant violated: FAILED_PRECONDITION: dirty-set: inode ",
                   f,
                   " was inserted by a fill of directory 1, which "
                   "has a mutation's dirty row, but has none"));
}

TEST_F(DirCacheFSDeathTest, DirtySetSaidEmptyButIsNot) {
  Start();
  // A checked request first: the checker has read the table by now, so the
  // row below reaches it through the update hook alone.
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  ASSERT_THAT(Dirty(), Contains(kRootInode));
  EXPECT_DEATH(
      {
        ctx_.dirty.any = false;
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: dirty-set: Context::dirty.any "
      "is false "
      "but the dirty table has rows.*" +
          InRequest("GETATTR", kRootInode));
}

// Step 23.8: the atime-only half of dirty-set, and held-unknown.
TEST_F(DirCacheFSDeathTest, DirtyAtimeSaidEmptyButIsNot) {
  MakeOldFileAt(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  // A checked request first, as in DirtySetSaidEmptyButIsNot.
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  // A read and the last release: an atime-only row.
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ReadBacking(Path("f"));
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  EXPECT_DEATH(
      {
        ctx_.dirty.atime = false;
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: dirty-set: "
      "Context::dirty.atime is false "
      "but the dirty table has atime-only rows.*" +
          InRequest("GETATTR", kRootInode));
}

// A dirty row written by SQL on the connection, between two requests, is
// seen by the update hook too: with the flag forged, the next request's end
// finds it.
TEST_F(DirCacheFSTest, ADirtyRowInsertedBetweenRequestsIsSeen) {
  Start();
  checker_->RecordViolations(true);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_THAT(db_.Exec("INSERT INTO dirty VALUES (1, 0, 1, 0)"), IsOk());
  ctx_.dirty.any = false;
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("dirty-set: Context::dirty.any is false "
                                 "but the dirty table has rows")));
  ctx_.dirty.any = true;
}

TEST_F(DirCacheFSTest, AnAtimeRowInsertedBetweenRequestsIsSeen) {
  Start();
  checker_->RecordViolations(true);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_THAT(db_.Exec("INSERT INTO dirty VALUES (1, 1, 1, 0)"), IsOk());
  ctx_.dirty.atime = false;
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("dirty-set: Context::dirty.atime is false "
                                 "but the dirty table has atime-only rows")));
  ctx_.dirty.atime = true;
}

// held-unknown (formal/dcfs.tla, HeldUnknown): a held file's attributes
// are never recorded as current.
TEST_F(DirCacheFSTest, HeldFileWithCurrentAttributesIsAViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(db_.Exec(absl::StrCat(
                  "UPDATE inodes SET attrs_valid = 1 WHERE id = ", f)),
              IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr(absl::StrCat(
                  "held-unknown: inode ", f,
                  " is held but its attributes are recorded as current"))));
}

// known-copy-only-when-held: a file open for writing keeps no copy of its
// attributes in its held_inodes row (formal/dcfs_atime.tla, FOpenW and
// WriterLeavesMark: a writer's last release is never clean).
TEST_F(DirCacheFSTest, AWriterWithACopyOfTheAttributesIsAViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(
      db_.Exec(absl::StrCat("INSERT INTO held_inodes (inode, copied) VALUES (",
                            f, ", 1)")),
      IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr(absl::StrCat(
                  "known-copy-only-when-held: inode ", f,
                  " is open for writing but its held_inodes row keeps a "
                  "copy of its attributes"))));
}

// known-copy-only-when-held (formal/dcfs.tla, KnownCopyOnlyWhenHeld): a
// held_inodes row, and so a copy of attributes, exists only for an inode
// with a row (the foreign key's cascade; here bypassed).
TEST_F(DirCacheFSTest, AHeldRowOfNoInodeIsAViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_THAT(db_.Exec("PRAGMA foreign_keys = OFF"), IsOk());
  ASSERT_THAT(
      db_.Exec("INSERT INTO held_inodes (inode, copied) VALUES (999, 0)"),
      IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("known-copy-only-when-held: held_inodes row "
                                 "of inode 999, which has no row")));
}

// held-row: a held_inodes row stands for a hold of this run. Two rows no
// open holds (written behind dcfs here): the smaller inode is named.
TEST_F(DirCacheFSTest, AHeldRowNoOpenHoldsIsAViolation) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  ASSERT_THAT(
      db_.Exec(absl::StrCat("INSERT INTO held_inodes (inode, copied) VALUES (",
                            g, ", 0), (", f, ", 0)")),
      IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              ElementsAre(HasSubstr(absl::StrCat(
                  "held-row: held_inodes row of inode ", std::min(f, g),
                  ", which no open of this run holds"))));
}

// held-row: a file held only for reading has its held_inodes row (here
// deleted behind dcfs).
TEST_F(DirCacheFSTest, AHoldForReadingWithNoHeldRowIsAViolation) {
  WriteFile(Path("f"));
  Start();
  checker_->RecordViolations(true);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(db_.Exec("DELETE FROM held_inodes"), IsOk());
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              ElementsAre(HasSubstr(absl::StrCat(
                  "held-row: inode ", f,
                  " is held for reading but has no held_inodes row"))));
}

TEST_F(DirCacheFSDeathTest, AttributesCurrentWithNoLinks) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET nlink = 0 WHERE id = ", f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: tri-state: inode ",
                   f, ": attributes recorded as current with nlink 0"));
}

TEST_F(DirCacheFSDeathTest, RefusedDentryWithoutAStub) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec("UPDATE dentries SET state = 'refused', inode = NULL "
                     "WHERE parent = 1 AND name = CAST('f' AS BLOB)"),
            IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: tri-state: dentry \"f\" of "
      "inode 1 is "
      "refused but has no subvolume row");
}

TEST_F(DirCacheFSDeathTest, NonRootGenerationZero) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET fuse_gen = 0 WHERE id = ", f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: identity: inode ",
                   f, " has FUSE generation 0"));
}

TEST_F(DirCacheFSDeathTest, AttributesCurrentWhileOpenForWriting) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET attrs_valid = 1 WHERE id = ", f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but its attributes are "
          "recorded as current"));
}

TEST_F(DirCacheFSDeathTest, OpenForWritingWithoutADirtyRow) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec(absl::StrCat("DELETE FROM dirty WHERE inode = ", f)),
            IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but has no dirty row"));
}

TEST_F(DirCacheFSDeathTest, OpenForWritingButNotInWritten) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.written.erase(f); });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but not in written_.*",
          InRequest("GETATTR", f)));
}

TEST_F(DirCacheFSDeathTest, ForgetOfMoreLookupsThanCounted) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      Forget(f, 2),
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: lookup-count: FORGET of 2 "
          "lookups of nodeid ",
          f, ", but 1 counted.*", InRequest("FORGET", f)));
}

// The same nodeid twice in one BATCH_FORGET counts as one FORGET of both.
TEST_F(DirCacheFSDeathTest, BatchForgetOfMoreLookupsThanCounted) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      BatchForget({{f, 1}, {f, 1}}),
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: lookup-count: FORGET of 2 "
          "lookups of nodeid ",
          f, ", but 1 counted.*", InRequest("BATCH_FORGET", f)));
}

TEST_F(DirCacheFSDeathTest, ZeroLookupCountKept) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.lookups[f] = 0; });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: lookup-count: nodeid ", f,
          " has a lookup count of 0"));
}

// A held descriptor dropped without telling the count. WrittenFiles keeps
// the count and the entries together, so the daemon cannot make this state
// and a request's check no longer counts the entries again; the check made
// as DESTROY begins (FuseDispatch::Destroy), before Destroy empties them,
// still does, and a bookkeeping that disagrees with itself fails it.
TEST_F(DirCacheFSDeathTest, HeldDescriptorDroppedBehindTheCount) {
  Start();
  Created f = Create(kRootInode, "f", O_RDWR);
  ASSERT_EQ(f.reply.error, 0);
  ASSERT_EQ(Release(f.id, f.fh).error, 0);
  ASSERT_TRUE(FakeBookkeeping::CopyOf(fs_->bookkeeping()).written.at(f.id));
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.written[f.id] = false; });
        EndSession(se_);
      },
      "invariant violated: FAILED_PRECONDITION: held-fds: held_fds_ is 1 but 0 "
      "entries of written_ hold a descriptor \\(in DESTROY\\)");
}

TEST_F(DirCacheFSDeathTest, RemovedRecordWithoutALookup) {
  Start();
  constexpr InodeId kGone = 12345;
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.removed.insert(kGone); });
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: removed-record: nodeid 12345 "
      "has a "
      "removed record but the kernel holds no lookup of it");
}

// The cost counters (step 26.4b): FUSE requests by opcode, SQLite steps and
// transactions (durable ones apart), backing calls; the invariant
// checker's own statements are not the daemon's cost.
TEST_F(DirCacheFSTest, CostCounterCountsRequestsStepsAndTransactions) {
  WriteFile(Path("f"));
  Start();
  counter_.Reset();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_EQ(Mkdir(kRootInode, "d").first.error, 0);
  const CostCounter::Counts counts = counter_.counts();
  EXPECT_EQ(counts.requests.at("LOOKUP"), 2);
  EXPECT_EQ(counts.requests.at("MKDIR"), 1);
  EXPECT_GT(counts.steps, 0);
  EXPECT_GT(counts.transactions, 0);
  // The mkdir's phase 1 is durable: the root was not yet durably dirty.
  EXPECT_GE(counts.durable_transactions, 1);
  EXPECT_GT(counts.backing_calls, 0);
  // The checker's statements are left out.
  ASSERT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  EXPECT_EQ(counter_.counts().steps, counts.steps);
}

// A daemon killed right after it replied has no chance to run the end of its
// request: what the counters file says must not depend on whether it did. The
// request is in the file by its reply (Replied), not by its end, which comes
// after it: the file read here is that of a daemon killed after replying, with
// no CheckRequestEnd, and a request that began is counted before it replies.
TEST_F(DirCacheFSTest, CostCounterFileHasTheCountsOfARepliedRequest) {
  Start();
  std::string counters = Path("cost-counters");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      BackingOpenat(DirFd::Cwd(), Path("."), O_RDONLY | O_DIRECTORY));
  CostCounter killed(dir, "cost-counters");
  ProtocolRequest request{.op = Op::kLookup};
  killed.CheckRequestBegin(ctx_, *Book(), request);
  killed.SqliteStep("SELECT 1");
  killed.SqliteTransaction(/*durable=*/true);
  killed.BackingCall(ctx_, "StatFd", absl::SourceLocation::current());
  killed.SqliteStep("SELECT 2");
  killed.Replied(ctx_, 0);
  // No CheckRequestEnd: the daemon is gone.
  ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(counters));
  EXPECT_EQ(text, killed.Text());
  EXPECT_THAT(text, HasSubstr("steps 2\n"));
  EXPECT_THAT(text, HasSubstr("transactions 1\n"));
  EXPECT_THAT(text, HasSubstr("durable_transactions 1\n"));
  EXPECT_THAT(text, HasSubstr("backing_calls 1\n"));
}

// A value is a plain decimal, never padded with zeros: the guest scripts do
// arithmetic on them in the shell ($(( ))), where 08 is an error and 010 is
// eight (destroy.sh's backing_calls difference). Every opcode still has its
// line from the start, so a line that is there says nothing of whether its
// request came.
TEST_F(DirCacheFSTest, CostCounterValuesHaveNoLeadingZero) {
  Start();
  CostCounter counter;
  std::string empty = counter.Text();
  EXPECT_THAT(empty, HasSubstr("request.LOOKUP 0\n"));
  EXPECT_THAT(empty, HasSubstr("request.FORGET 0\n"));
  EXPECT_THAT(empty, HasSubstr("steps 0\n"));
  ProtocolRequest request{.op = Op::kLookup};
  constexpr int kRequests = 12;
  for (int i = 0; i < kRequests; ++i) {
    counter.CheckRequestBegin(ctx_, *Book(), request);
    counter.SqliteStep("SELECT 1");
  }
  request.op = Op::kReaddirplus;
  counter.CheckRequestBegin(ctx_, *Book(), request);
  std::string later = counter.Text();
  EXPECT_THAT(later, HasSubstr("request.LOOKUP 12\n"));
  EXPECT_THAT(later, HasSubstr("request.READDIRPLUS 1\n"));
  EXPECT_THAT(later, HasSubstr("steps 12\n"));
  // Every opcode up to the sentinel has its line.
  for (int op = 0; op < static_cast<int>(Op::kCount); ++op) {
    EXPECT_THAT(empty, HasSubstr(absl::StrCat(
                           "request.", OpName(static_cast<Op>(op)), " 0\n")));
  }
  for (std::string_view line : absl::StrSplit(later, '\n', absl::SkipEmpty())) {
    size_t space = line.rfind(' ');
    ASSERT_NE(space, std::string_view::npos) << line;
    std::string_view value = line.substr(space + 1);
    EXPECT_TRUE(value == "0" || !value.starts_with('0')) << line;
  }
}

// Records each lifetime step with what the daemon keeps after it.
class LifetimeAfter : public ProtocolEvents {
 public:
  struct Step {
    Ino id;
    LifetimeStep step;
    uint64_t arg;
    uint64_t lookups;
  };
  void LifetimeChanged(Context &, Ino id, LifetimeStep step, uint64_t arg,
                       LifetimeFn after) override {
    steps.push_back(
        {.id = id, .step = step, .arg = arg, .lookups = after().lookups});
  }
  std::vector<Step> steps;
};

// A FORGET of more lookups than dcfs counted (a reply it failed to count,
// or a kernel bug) is taken as the last, and logged: the shipped daemon's
// path, which the invariant checker's lookup-count check stops in the
// other tests (DirCacheFSDeathTest.ForgetOfMoreLookupsThanCounted), so the
// requests here go to a recorder instead.
TEST_F(DirCacheFSTest, AForgetOfMoreThanCountedIsTakenAsTheLast) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  ASSERT_EQ(Book()->Lookups(g), std::nullopt);
  LifetimeAfter after;
  AllLogCapture capture;
  ctx_.events = &after;
  Forget(f, 2);
  Forget(g, 1);
  ctx_.events = &NoProtocolEvents();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          absl::StrCat("FORGET of 2 lookups of nodeid ", f,
                                       ", but only 1 counted")),
            1)
      << capture.Dump();
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError,
                          absl::StrCat("FORGET of 1 lookups of nodeid ", g,
                                       ", but only 0 counted")),
            1)
      << capture.Dump();
  EXPECT_THAT(
      after.steps,
      ElementsAre(
          AllOf(Field(&LifetimeAfter::Step::id, f),
                Field(&LifetimeAfter::Step::step, LifetimeStep::kForgot),
                Field(&LifetimeAfter::Step::arg, 2u),
                Field(&LifetimeAfter::Step::lookups, 0u)),
          AllOf(Field(&LifetimeAfter::Step::id, g),
                Field(&LifetimeAfter::Step::step, LifetimeStep::kForgot),
                Field(&LifetimeAfter::Step::lookups, 0u))));
  EXPECT_EQ(Book()->Lookups(f), std::nullopt);
  // Gone with it: the next lookup counts one again.
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_THAT(Book()->Lookups(f), Optional(1u));
}

// lookup_nodes is the number of inodes the daemon holds a kernel lookup for
// (nlookup > 0), exact after each request: it rises with the LOOKUP that
// hands out a node, and falls with the FORGET that drops its last lookup.
TEST_F(DirCacheFSTest, CostCounterLookupNodesFollowsLookupsAndForgets) {
  WriteFile(Path("f"));
  Start();
  size_t before = Book()->LookupEntries();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Book()->LookupEntries(), before + 1);
  EXPECT_THAT(counter_.Text(),
              HasSubstr(absl::StrCat("lookup_nodes ", before + 1, "\n")));
  // A second lookup of the same node is one more lookup, not one more node.
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_THAT(counter_.Text(),
              HasSubstr(absl::StrCat("lookup_nodes ", before + 1, "\n")));
  Forget(f, 1);
  EXPECT_THAT(counter_.Text(),
              HasSubstr(absl::StrCat("lookup_nodes ", before + 1, "\n")));
  Forget(f, 1);
  ASSERT_EQ(Book()->LookupEntries(), before);
  EXPECT_THAT(counter_.Text(),
              HasSubstr(absl::StrCat("lookup_nodes ", before, "\n")));
}

// An OPEN the daemon refuses is in request.OPEN and not in ok.OPEN; one it
// grants is in both: the kernel sends a RELEASE for the second only.
TEST_F(DirCacheFSTest, CostCounterOkCountsOnlyTheOpensThatSucceeded) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(counter_.Text(), HasSubstr("ok.OPEN 0\n"));
  auto [granted, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(granted.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("request.OPEN 1\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ok.OPEN 1\n"));
  // A directory is not opened for writing (EISDIR).
  ASSERT_NE(Open(kRootInode, O_WRONLY).first.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("request.OPEN 2\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ok.OPEN 1\n"));
}

// root_lookups is the root's own lookup count: a LOOKUP of ".." from a
// top-level directory hands the kernel the root's entry and raises it by one;
// a lookup of a child does not.
TEST_F(DirCacheFSTest, CostCounterRootLookupsCountsDotDotOfATopLevelDirectory) {
  Start();
  auto [made, dir] = Mkdir(kRootInode, "d");
  ASSERT_EQ(made.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("root_lookups 0\n"));
  ASSERT_EQ(Lookup(dir, "..").first.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("root_lookups 1\n"));
  ASSERT_EQ(Lookup(dir, "..").first.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("root_lookups 2\n"));
}

// A request is counted when it begins (request.) and again when its work is
// over (ended.): a waiter compares a RELEASE's two with its OPEN's.
TEST_F(DirCacheFSTest, CostCounterEndedCountsCompletedRequests) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  counter_.Reset();
  auto [opened, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(opened.error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("request.OPEN 1\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ended.OPEN 1\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ended.RELEASE 0\n"));
  ASSERT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(counter_.Text(), HasSubstr("request.RELEASE 1\n"));
  EXPECT_THAT(counter_.Text(), HasSubstr("ended.RELEASE 1\n"));
}

// The sentinel of the enum has no name.
TEST(OpNameTest, TheSentinelHasNoName) {
  EXPECT_EQ(OpName(Op::kCount), "?");
  EXPECT_EQ(OpName(Op::kLookup), "LOOKUP");
}

// A daemon's file is named by its pid and the process's own start time (field
// 22 of /proc/<pid>/stat, in clock ticks since boot: an attribute of the
// process, not a reading of the clock; a pid that comes round again in a long
// guest starts later): it must not open the counts of an earlier daemon.
TEST_F(DirCacheFSTest, CostCounterFileOfAReusedPidHasAnotherName) {
  EXPECT_EQ(CountersFileIn("/tmp/c", 516, 1000), "/tmp/c/daemon.516.1000");
  EXPECT_NE(CountersFileIn("/tmp/c", 516, 1000),
            CountersFileIn("/tmp/c", 516, 2000));
}

// proc(5): the command name is in parentheses and may hold spaces and
// parentheses, so the fields are counted from the last ")": state is field 3,
// starttime field 22.
TEST_F(DirCacheFSTest, ProcessStartTicksIsField22OfProcStat) {
  constexpr int kFirstUnused = 4;  // state is field 3
  constexpr int kLastUnused = 21;
  constexpr int64_t kStart = 98765;
  std::string stat = "123 (ev il) x) S";
  for (int field = kFirstUnused; field <= kLastUnused; ++field) {
    absl::StrAppend(&stat, " ", field);
  }
  absl::StrAppend(&stat, " ", kStart, " 99 100\n");
  EXPECT_THAT(ProcessStartTicks(stat), testing::Optional(kStart));
  EXPECT_EQ(ProcessStartTicks("123 (x) S 1 2\n"), std::nullopt);
  EXPECT_EQ(ProcessStartTicks("no parenthesis"), std::nullopt);
}

// What step 26.6 calls after an injected fault: the checks as a status.
TEST_F(DirCacheFSTest, InvariantChecksReportAsAStatus) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  EXPECT_THAT(checker_->CheckBackingCall(ctx_), IsOk());
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  book.lookups[f] = 0;
  absl::Status all = checker_->CheckAll(ctx_, &book);
  EXPECT_EQ(all.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(all, StatusIs(absl::StatusCode::kFailedPrecondition,
                            ::testing::StartsWith("lookup-count: ")));
  book.lookups[f] = 1;
  EXPECT_THAT(checker_->CheckAll(ctx_, &book), IsOk());
}

// The checker names the same violation in every build: where a walk stops
// at the first violation, that is the smallest id, not the first one the
// hash table yields (which follows the binary's layout).
TEST_F(DirCacheFSTest, InvariantCheckerNamesTheSmallestInFlightId) {
  Start();
  // kCount ids with no dirty row, inserted in a scrambled order: kStep is
  // coprime to kCount, so the ids are a permutation of kFirst..kFirst+63.
  constexpr int64_t kFirst = 1000;
  constexpr int64_t kCount = 64;
  constexpr int64_t kStep = 37;
  for (int64_t i = 0; i < kCount; ++i) {
    ctx_.fills.inflight[kFirst + ((i * kStep) % kCount)] = 1;
  }
  EXPECT_THAT(checker_->CheckBackingCall(ctx_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith("dirty-set: inode 1000 ")));
  ctx_.fills.inflight.clear();
}

TEST_F(DirCacheFSTest, InvariantCheckerNamesTheSmallestLookuplessNodeid) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  constexpr Ino kFirst = 1000;
  constexpr Ino kEnd = kFirst + 64;
  for (Ino id = kFirst; id < kEnd; ++id) book.lookups[id] = 0;
  EXPECT_THAT(checker_->CheckAll(ctx_, &book),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith("lookup-count: nodeid 1000 ")));
}

// A sync point's one-statement clear, DELETE FROM dirty with no WHERE
// (SQLite's truncate optimisation, which its update hook does not see),
// dropping the row of an inode open for writing that the request does not
// name (a passthrough-written file: no WRITE reaches dcfs).
TEST_F(DirCacheFSDeathTest, DirtyRowOfAnOpenFileTruncatedAway) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but has no dirty row.*",
          InRequest("GETATTR", kRootInode)));
}

// The same for a durably dirty inode the request does not name.
TEST_F(DirCacheFSDeathTest, DurableDirtyRowTruncatedAway) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [mkdir, d] = Mkdir(kRootInode, "d");
  ASSERT_EQ(mkdir.error, 0);
  ASSERT_TRUE(ctx_.dirty.durable.contains(kRootInode));
  // Step 23.11: the new row is born durably dirty too; the checker names
  // whichever of the two it looks at first.
  ASSERT_TRUE(ctx_.dirty.durable.contains(d));
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: dirty-set: inode (1|", d,
          ") is in Context::dirty.durable but has no dirty row.*",
          InRequest("GETATTR", f)));
}

constexpr std::string_view kInsertStub =
    "INSERT INTO subvolumes (id, parent, name, fuse_gen, mode, nlink, uid, "
    "gid, rdev, size, blocks, blksize, atime_s, atime_ns, mtime_s, mtime_ns, "
    "ctime_s, ctime_ns, btime_s, btime_ns) VALUES (-5, 1, CAST('";
constexpr std::string_view kInsertStubEnd =
    "' AS BLOB), 7, 16877, 2, 0, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 0, 0, 0, 0)";

TEST_F(DirCacheFSDeathTest, StubWithoutARefusedDentry) {
  Start();
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(kInsertStub, "x", kInsertStubEnd)),
                    IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: tri-state: stub [0-9]+ of "
      "dentry \"x\" of inode 1 "
      "whose dentry is missing");
}

TEST_F(DirCacheFSDeathTest, DentryWithAStubButNotRefused) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(kInsertStub, "f", kInsertStubEnd)),
                    IsOk());
        ASSERT_THAT(db_.Exec("UPDATE dentries SET inode = inode "
                             "WHERE parent = 1 AND name = CAST('f' AS BLOB)"),
                    IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: tri-state: dentry \"f\" of "
      "inode 1 is present but "
      "has a stub");
}

TEST_F(DirCacheFSDeathTest, AttributesCurrentWithAColumnNull) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET mode = NULL WHERE id = ", f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: tri-state: inode ",
                   f, ": attributes recorded as current with a column NULL"));
}

// Schema v7 (btime design note, T19): an unknown birth time is both columns
// NULL, so exactly one of them NULL is a corrupt row. The check does not wait
// for the attributes to be recorded as current, and it names the pair, not
// "a column NULL".
TEST_F(DirCacheFSDeathTest, HalfABirthTimeSeconds) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ExpectViolation(
      [&] {
        EXPECT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET btime_s = NULL, btime_ns = 5 "
                        "WHERE id = ",
                        f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: tri-state: inode ",
                   f, ": btime_s and btime_ns are not both NULL or both set"));
}

TEST_F(DirCacheFSDeathTest, HalfABirthTimeNanoseconds) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ExpectViolation(
      [&] {
        EXPECT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET btime_s = 5, btime_ns = NULL "
                        "WHERE id = ",
                        f)),
                    IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: tri-state: inode ",
                   f, ": btime_s and btime_ns are not both NULL or both set"));
}

TEST_F(DirCacheFSDeathTest, GenerationAbove32Bits) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec(absl::StrCat(
                "UPDATE inodes SET fuse_gen = 4294967296 WHERE id = ", f)),
            IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: identity: inode ",
                   f, " has FUSE generation 4294967296"));
}

TEST_F(DirCacheFSDeathTest, HeldDescriptorsAboveTheCap) {
  Start();
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [](FakeBookkeeping &book) { book.held_fds = 65; });
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: held-fds: held_fds_ is 65, "
      "above max_held_fds_ "
      "64");
}

TEST_F(DirCacheFSDeathTest, SharedFileWithNoRefs) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.shared.at(f).refs = 0; });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          "'s shared backing file has refs 0 and writable_refs 1"));
}

TEST_F(DirCacheFSDeathTest, SharedFileWithMoreWritableRefsThanRefs) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping([&](FakeBookkeeping &book) {
          book.shared.at(f).writable_refs = 2;
        });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          "'s shared backing file has refs 1 and writable_refs 2"));
}

// open-count, recorded at a request's end over a tampered copy of the
// bookkeeping (two read-only opens of f): a shared backing file counting
// one open fewer than the kernel holds (row F3013's join that counted
// nothing), open files whose shared backing file is gone (its undo that
// erased the other opens' entry), and a shared backing file no open file
// counts.
TEST_F(DirCacheFSTest, OpenCountComparesTheSharedFileWithTheOpenFiles) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  ASSERT_EQ(Open(f, O_RDONLY).first.error, 0);
  checker_->RecordViolations(true);
  struct Case {
    absl::AnyInvocable<void(FakeBookkeeping &)> tamper;
    std::string violation;
  };
  std::string shared =
      absl::StrCat("open-count: inode ", f, "'s shared backing file has refs ");
  Case cases[] = {
      {.tamper = [&](FakeBookkeeping &book) { book.shared.at(f).refs = 1; },
       .violation = absl::StrCat(shared,
                                 "1 and writable_refs 0 but the kernel holds "
                                 "2 open files, 0 writable, 0 more opening")},
      {.tamper = [&](FakeBookkeeping &book) { book.shared.erase(f); },
       .violation =
           absl::StrCat("open-count: inode ", f,
                        " has 2 open files but no shared backing file")},
      {.tamper = [&](FakeBookkeeping &book) { book.open_files.clear(); },
       .violation = absl::StrCat(shared,
                                 "2 and writable_refs 0 but the kernel holds "
                                 "0 open files, 0 writable, 0 more opening")},
  };
  for (Case &c : cases) {
    SCOPED_TRACE(c.violation);
    checker_->TamperBookkeeping(std::move(c.tamper));
    EXPECT_EQ(Getattr(f).first.error, 0);
    EXPECT_THAT(checker_->violations(), Contains(HasSubstr(c.violation)));
  }
  checker_->TamperBookkeeping({});
}

TEST_F(DirCacheFSDeathTest, WritableSharedFileNotOpenForWriting) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping(
            [&](FakeBookkeeping &book) { book.open_for_write.erase(f); });
        Getattr(f);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " has writable opens but is not open for writing"));
}

TEST_F(DirCacheFSDeathTest, OpenForWriteSetNotDirCacheFSs) {
  Start();
  absl::flat_hash_set<int64_t> other;
  EXPECT_DEATH(
      {
        ctx_.open_for_write = &other;
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: writable-open: "
      "Context::open_for_write is not "
      "DirCacheFS's set");
}

TEST_F(DirCacheFSDeathTest, RemovedRecordBesideAWrittenEntry) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        checker_->TamperBookkeeping([&](FakeBookkeeping &book) {
          book.removed.insert(f);
          book.written[f] = false;
        });
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: removed-record: nodeid ", f,
          " has both a removed record and a written_ entry"));
}

// Startup's full check (after its probe of the recovered rows) finds what
// no request changed, and names itself.
TEST_F(DirCacheFSDeathTest, FullCheckAtStartup) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_DEATH(
      {
        ASSERT_THAT(db_.Exec(absl::StrCat(
                        "UPDATE inodes SET nlink = 0 WHERE id = ", f)),
                    IsOk());
        ASSERT_THAT(Restart("boot"), IsOk());
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: tri-state: inode ",
                   f,
                   ": attributes recorded as current with nlink 0 \\(in "
                   "Startup\\)"));
}

// Schema v5: a stub outlives its refusal while the name is unknown (a
// mutation's phase 1 forgot it, so that refusing it again keeps its
// nodeid), not once the name is recorded present or absent.
TEST_F(DirCacheFSTest, StubOfAnUnknownDentryIsLegal) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ASSERT_THAT(db_.Exec(absl::StrCat(kInsertStub, "u", kInsertStubEnd)), IsOk());
  ASSERT_THAT(db_.Exec("INSERT INTO dentries (parent, name, state) "
                       "VALUES (1, CAST('u' AS BLOB), 'unknown')"),
              IsOk());
  EXPECT_THAT(checker_->CheckChanged(ctx_, Book(), {}), IsOk());
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM subvolumes WHERE id = -5"), IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM dentries WHERE name = CAST('u' AS BLOB)"),
              IsOk());
}

// Schema v7: the both-or-neither rule holds for a stub's birth time too, which
// `GetSubvolume` reads as unknown whenever the seconds are NULL.
TEST_F(DirCacheFSDeathTest, StubWithHalfABirthTimeSeconds) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ExpectViolation(
      [&] {
        EXPECT_THAT(
            db_.Exec(absl::StrCat(
                kInsertStub, "u",
                "' AS BLOB), 7, 16877, 2, 0, 0, 0, 0, 0, 4096, 0, 0, 0, 0, "
                "0, 0, NULL, 5)")),
            IsOk());
        EXPECT_THAT(db_.Exec("INSERT INTO dentries (parent, name, state) "
                             "VALUES (1, CAST('u' AS BLOB), 'unknown')"),
                    IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: tri-state: stub [0-9]+: "
      "btime_s and btime_ns are not both NULL or both set");
}

TEST_F(DirCacheFSDeathTest, StubWithHalfABirthTimeNanoseconds) {
  WriteFile(Path("f"));
  Start();
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  ExpectViolation(
      [&] {
        EXPECT_THAT(
            db_.Exec(absl::StrCat(
                kInsertStub, "u",
                "' AS BLOB), 7, 16877, 2, 0, 0, 0, 0, 0, 4096, 0, 0, 0, 0, "
                "0, 0, 5, NULL)")),
            IsOk());
        EXPECT_THAT(db_.Exec("INSERT INTO dentries (parent, name, state) "
                             "VALUES (1, CAST('u' AS BLOB), 'unknown')"),
                    IsOk());
        Getattr(kRootInode);
      },
      "invariant violated: FAILED_PRECONDITION: tri-state: stub [0-9]+: "
      "btime_s and btime_ns are not both NULL or both set");
}

// Schema v7 (btime design note, T18): attributes recorded as current may have
// no birth time (both columns NULL: the backing did not report one), where
// every other attribute column must be set.
TEST_F(DirCacheFSTest, AttributesCurrentWithAnUnknownBirthTimeAreLegal) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET btime_s = NULL, "
                                    "btime_ns = NULL WHERE id = ",
                                    f)),
              IsOk());
  EXPECT_THAT(checker_->CheckChanged(ctx_, Book(), {}), IsOk());
  EXPECT_THAT(checker_->CheckAll(ctx_, Book()), IsOk());
  // The fixture's DESTROY checks again; leave the row as a v6 writer would.
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET btime_s = 0, "
                                    "btime_ns = 0 WHERE id = ",
                                    f)),
              IsOk());
}

// DESTROY's full check names itself, and finds a file that was still open
// for writing without its dirty row (Destroy ended its writes, so the dirty
// set's check names it, not the open's).
TEST_F(DirCacheFSDeathTest, FullCheckAtDestroy) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec(absl::StrCat("DELETE FROM dirty WHERE inode = ", f)),
            IsOk());
        EndSession(se_);
      },
      absl::StrCat("invariant violated: FAILED_PRECONDITION: dirty-set: inode ",
                   f,
                   " is in Context::dirty.durable but has no dirty row \\(in "
                   "DESTROY\\)"));
}

// The exemption itself: DESTROY with a file still open for writing (a lazy
// unmount, a SIGTERM) passes, although Destroy emptied written_ and ended
// the file's writes while its opens are still counted.
TEST_F(DirCacheFSTest, DestroyWithAFileStillOpenForWriting) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  EndSession(se_);  // Would abort on a violation.
  se_ = nullptr;
  EXPECT_EQ(fs_->bookkeeping().WrittenEntries(), 0u);
}

class IoOrderTest : public DirCacheFSTest {
 protected:
  static constexpr int kFiles = 30;

  // Makes the files "f00" .. "f29" on the backing, and after Start, looks
  // each up: their inodes with their names, in ascending order of the
  // inodes (not that of their names).
  void MakeFilesNamed(std::vector<std::pair<InodeId, std::string>> &files) {
    std::vector<std::string> names;
    names.reserve(kFiles);
    for (int i = 0; i < kFiles; ++i) {
      names.push_back(absl::StrFormat("f%02d", i));
      WriteFile(Path(names.back()));
    }
    Start();
    for (const std::string &name : names) {
      auto [lookup, entry] = Lookup(kRootInode, name);
      ASSERT_EQ(lookup.error, 0);
      files.emplace_back(static_cast<InodeId>(entry.nodeid), name);
    }
    absl::c_sort(files);
  }

  // As MakeFilesNamed: the names, and the inodes in ascending order.
  void MakeFiles(std::vector<std::string> &names, std::vector<InodeId> &ids) {
    std::vector<std::pair<InodeId, std::string>> files;
    ASSERT_NO_FATAL_FAILURE(MakeFilesNamed(files));
    for (const auto &[id, name] : files) {
      ids.push_back(id);
      names.push_back(name);
    }
  }

  // The backing inode of the file `rel`.
  ino_t BackingIno(std::string_view rel) {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), Path(rel));
    EXPECT_THAT(st, IsOk());
    return st.ok() ? st->st_ino : 0;
  }
};

// DESTROY keeps the files still open for writing one inode after the
// other: each gets its held_inodes row (KeepHolds), logged here beside the
// phase-1 writes.
TEST_F(IoOrderTest, DestroyKeepsTheOpenFilesInInodeOrder) {
  std::vector<std::string> names;
  std::vector<InodeId> ids;
  ASSERT_NO_FATAL_FAILURE(MakeFiles(names, ids));
  for (InodeId id : std::views::reverse(ids)) {
    ASSERT_EQ(Open(id, O_WRONLY).first.error, 0);
  }
  ASSERT_THAT(StartPhase1OrderLog(db_), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER held_insert AFTER INSERT ON "
                       "main.held_inodes BEGIN INSERT INTO phase1_writes "
                       "(inode) VALUES (NEW.inode); END"),
              IsOk());
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> touched, Phase1Order(db_));
  EXPECT_THAT(touched, ElementsAreArray(ids));
}

// DESTROY reconciles the written files the kernel still held (it sends no
// FORGETs at unmount) in inode order.
TEST_F(IoOrderTest, DestroyReconcilesWrittenFilesInInodeOrder) {
  std::vector<std::string> names;
  std::vector<InodeId> ids;
  ASSERT_NO_FATAL_FAILURE(MakeFiles(names, ids));
  for (InodeId id : std::views::reverse(ids)) {
    auto [open, fh] = Open(id, O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  }
  for (const std::string &name : names) AppendToFile(Path(name), "stored");
  ASSERT_THAT(StartPhase1OrderLog(db_), IsOk());
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> touched, Phase1Order(db_));
  EXPECT_THAT(touched, ElementsAreArray(ids));
}

// The last close of an unlinked file evicts it, and that is the backing
// filesystem's metadata I/O: dcfs lets go of the descriptors the kernel's
// nodeids pinned (removed objects, below) and of its open files in inode
// order. The descriptors' backing inodes are read from the closes
// (CloseRecorder).

// DESTROY lets go of the removed objects the kernel still held in inode
// order. Each file is replaced by another under its name after its lookup, so
// that its object has no row and its record holds the descriptor.
TEST_F(IoOrderTest, DestroyClosesTheRemovedObjectsInInodeOrder) {
  for (int i = 0; i < kFiles; ++i) WriteFile(Path(absl::StrFormat("g%02d", i)));
  std::vector<std::pair<InodeId, std::string>> files;
  ASSERT_NO_FATAL_FAILURE(MakeFilesNamed(files));
  std::vector<ino_t> expected;
  expected.reserve(files.size());
  for (const auto &[id, name] : files) {
    expected.push_back(BackingIno(name));
    std::string other = "g" + name.substr(1);
    ASSERT_EQ(Rename(kRootInode, other, kRootInode, name).error, 0);
    ASSERT_TRUE(fs_->bookkeeping().IsRemoved(id));
  }
  CloseRecorder recorder;
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_THAT(recorder.Among(expected), ElementsAreArray(expected));
}

// The daemon's destruction lets go of the open files' descriptors in inode
// order (DirCacheFS::~DirCacheFS).
TEST_F(IoOrderTest, DestructionClosesTheOpenFilesInInodeOrder) {
  std::vector<std::pair<InodeId, std::string>> files;
  ASSERT_NO_FATAL_FAILURE(MakeFilesNamed(files));
  std::vector<ino_t> expected;
  for (const auto &[id, name] : std::views::reverse(files)) {
    ASSERT_EQ(Open(id, O_RDONLY).first.error, 0);
  }
  expected.reserve(files.size());
  for (const auto &[id, name] : files) expected.push_back(BackingIno(name));
  EndSession(se_);
  se_ = nullptr;
  CloseRecorder recorder;
  fs_.reset();
  EXPECT_THAT(recorder.Among(expected), ElementsAreArray(expected));
}

// DESTROY with a removed object open for writing (its last link gone, the
// kernel still holding its nodeid): it has no row for DESTROY's phase 1 to
// mark, which is no failure, so its writes end there as any other's.
TEST_F(DirCacheFSTest, DestroyEndsTheWritesOfARemovedObject) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Rename(kRootInode, "g", kRootInode, "f").error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  ASSERT_EQ(Open(f, O_WRONLY).first.error, 0);
  ASSERT_TRUE(fs_->bookkeeping().IsOpenForWrite(f));
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_FALSE(fs_->bookkeeping().IsOpenForWrite(f));
}

// An open older than the run (the harness standing for a crash: StartRun
// under a live DirCacheFS) is left out, but only until it is released: a
// writable open of this run is checked again.
TEST_F(DirCacheFSDeathTest, OpenOlderThanTheRunIsLeftOutUntilReleased) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  absl::StatusOr<RowsToRecover> recovered = StartRun(ctx_, "boot", kMountId);
  // Recovered; and taken out of the dirty set, as the first sync point
  // after the start would (the old open is not one of this run's).
  ASSERT_THAT(recovered, Recovers(Contains(f)));
  ASSERT_THAT(db_.Exec(absl::StrCat("DELETE FROM dirty WHERE inode = ", f)),
              IsOk());
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // Left out: no abort.
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(Dirty(), Contains(f));
  EXPECT_DEATH(
      {
        ASSERT_THAT(
            db_.Exec(absl::StrCat("DELETE FROM dirty WHERE inode = ", f)),
            IsOk());
        Getattr(kRootInode);
      },
      absl::StrCat(
          "invariant violated: FAILED_PRECONDITION: writable-open: inode ", f,
          " is open for writing but has no dirty row"));
}

// held-fds: the whole check counts the entries that hold a descriptor and
// compares the number with the count the run keeps. (A request's check does
// not: InvariantChecksDoNotWalkTheWrittenEntries.)
TEST_F(DirCacheFSTest, InvariantChecksCountTheHeldEntriesInTheWholeCheck) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  constexpr InodeId kFake = 1'000'000;
  book.written[kFake] = false;  // An entry holding no descriptor.
  ++book.held_fds;              // The count says one does.
  EXPECT_THAT(checker_->CheckAll(ctx_, &book),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith("held-fds: ")));
  --book.held_fds;
  EXPECT_THAT(checker_->CheckAll(ctx_, &book), IsOk());
}

// A request's end hands out no entry of written_ to the check, whatever
// their number. (A walk of every entry for each request, up to
// kRecountLimit, was 12 to 19% of the checking daemon's CPU in setid_diff,
// growing with the files written.)
TEST_F(DirCacheFSTest, InvariantChecksDoNotWalkTheWrittenEntries) {
  Start();
  auto visits_of_a_request_with = [&](size_t entries) {
    FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
    constexpr InodeId kFake = 1'000'000;
    for (InodeId id = kFake; book.written.size() < entries; ++id) {
      book.written[id] = false;
    }
    book.written_visits = 0;
    EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
    return book.written_visits;
  };
  constexpr size_t kFew = 100;
  constexpr size_t kMany = 10 * kFew;
  size_t few = visits_of_a_request_with(kFew);
  size_t many = visits_of_a_request_with(kMany);
  std::cout << "WRITTEN-VISITS entries=" << kFew << " visits=" << few
            << " entries=" << kMany << " visits=" << many << '\n';
  EXPECT_EQ(few, 0);
  EXPECT_EQ(many, 0);
}

// A fake bookkeeping with `files` more files, each open once read-only and
// counted by its shared backing file (the counts agree).
constexpr InodeId kFakeFirstId = 2'000'000;
constexpr size_t kOthersOpen = 200;
constexpr InodeId kHiddenId = kFakeFirstId + static_cast<InodeId>(kOthersOpen);
constexpr InodeId kBrokenId = kFakeFirstId + 100;
constexpr InodeId kUnsharedId = kFakeFirstId + 150;
constexpr size_t kManyOpen = 3 * InvariantChecker::kRecountLimit;

void AddFakeOpenFiles(FakeBookkeeping &book, size_t files) {
  for (InodeId id = kFakeFirstId;
       id < kFakeFirstId + static_cast<InodeId>(files); ++id) {
    book.shared[id] = Bookkeeping::SharedFile{.refs = 1, .writable_refs = 0};
    book.open_files.emplace_back(id, false);
  }
}

// open-count is checked over every open file at every request's end: a
// count broken on a file the request did not touch is found at that
// request, with many other files open.
TEST_F(DirCacheFSTest, OpenCountFindsABrokenCountOfAnUntouchedFile) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  AddFakeOpenFiles(book, kOthersOpen);
  ASSERT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  book.shared.at(kBrokenId).refs = 0;
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith(absl::StrCat(
                           "open-count: inode ", kBrokenId,
                           "'s shared backing file has refs 0 and "
                           "writable_refs 0 but the kernel holds 1 open "
                           "files, 0 writable, 0 more opening"))));
  book.shared.at(kBrokenId).refs = 1;
  book.shared.erase(kUnsharedId);
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StartsWith(absl::StrCat(
                           "open-count: inode ", kUnsharedId,
                           " has 1 open files but no shared backing "
                           "file"))));
}

// A request's end hands each open file to the open-count check once: one
// pass, not a sort of them (two walks and a sort of each) for every request.
// (Release of 1000 open files took 411 s in dir_cache_fs_slope_test.)
TEST_F(DirCacheFSTest, OpenCountVisitsEachOpenFileOnce) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  AddFakeOpenFiles(book, kManyOpen);
  book.open_file_visits = 0;
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  std::cout << "OPEN-FILE-VISITS open=" << book.open_files.size()
            << " visits=" << book.open_file_visits << '\n';
  EXPECT_LE(book.open_file_visits, book.open_files.size());
}

// ... and looks no shared backing file up by its inode when the counts
// hold: the pass over the shared backing files has each one's counts
// already. (The ordered walk that names a violation looks each up, once per
// open inode, so a check that always took it did kOthersOpen lookups.)
TEST_F(DirCacheFSTest, OpenCountLooksUpNoSharedFileWhenItHolds) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  // The first check of a view sees its holds appear and looks them up.
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  book.shared_file_lookups = 0;
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  size_t without = book.shared_file_lookups;  // the request's own
  AddFakeOpenFiles(book, kOthersOpen);
  book.shared_file_lookups = 0;
  EXPECT_THAT(checker_->CheckChanged(ctx_, &book, {}), IsOk());
  std::cout << "SHARED-FILE-LOOKUPS open=" << book.open_files.size()
            << " lookups=" << book.shared_file_lookups << " without=" << without
            << '\n';
  EXPECT_EQ(book.shared_file_lookups, without);
}

// A view whose passes over the shared backing files disagree with its
// lookups by inode (ForEachSharedFile yields a file with a wrong count that
// SharedFileOf denies having) is a violation of its own, not an OK.
TEST_F(DirCacheFSTest, OpenCountViolationTheOrderedWalkCannotNameIsOne) {
  Start();
  FakeBookkeeping book = FakeBookkeeping::CopyOf(*Book());
  AddFakeOpenFiles(book, kOthersOpen);
  book.shared[kHiddenId] =
      Bookkeeping::SharedFile{.refs = 1, .writable_refs = 0};  // no open file
  book.shared_hidden_from_lookup.insert(kHiddenId);
  EXPECT_THAT(
      checker_->CheckChanged(ctx_, &book, {}),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               ::testing::StartsWith(
                   "open-count: the one-pass check found a violation the "
                   "ordered walk could not name")));
}

// A request's end checks the dirty set's flags (Context::dirty.any and
// .atime false: no row of that kind) without reading the table: the work of
// a request, in SQLite instructions, does not grow with the rows in it. (A
// scan of every row for each request made the checking build quadratic in
// the files written, 52% of its daemon CPU at 8,000 files.)
TEST_F(DirCacheFSTest, InvariantChecksDoNotScanTheDirtyTable) {
  Start();
  auto create_files = [&](int first, int count) {
    for (int i = first; i < first + count; ++i) {
      Created c = Create(kRootInode, absl::StrCat("f", i), O_WRONLY);
      ASSERT_EQ(c.reply.error, 0);
      ASSERT_EQ(Release(c.id, c.fh).error, 0);
    }
  };
  // The instructions SQLite runs for one cached GETATTR, the checks at its
  // end included.
  auto getattr_instructions = [&] {
    EXPECT_EQ(Getattr(kRootInode).first.error, 0);  // Warm.
    int64_t count = 0;
    sqlite3_progress_handler(
        db_.Get(), 1,
        [](void *arg) {
          ++*static_cast<int64_t *>(arg);
          return 0;
        },
        &count);
    EXPECT_EQ(Getattr(kRootInode).first.error, 0);
    sqlite3_progress_handler(db_.Get(), 0, nullptr, nullptr);
    return count;
  };
  constexpr int kFew = 50;
  constexpr int kMany = 20 * kFew;
  ASSERT_NO_FATAL_FAILURE(create_files(0, kFew));
  // Every row so far is a mutation's, none atime-only: the flag may say so.
  ctx_.dirty.atime = false;
  size_t few_rows = Dirty().size();
  int64_t few = getattr_instructions();
  ASSERT_NO_FATAL_FAILURE(create_files(kFew, kMany - kFew));
  ctx_.dirty.atime = false;
  size_t many_rows = Dirty().size();
  int64_t many = getattr_instructions();
  std::cout << "INSTRUCTIONS dirty_rows=" << few_rows << " instructions=" << few
            << " dirty_rows=" << many_rows << " instructions=" << many << '\n';
  ASSERT_GE(many_rows, 10 * few_rows);
  EXPECT_GT(few, 0);
  EXPECT_EQ(many, few) << "with " << few_rows << " and " << many_rows
                       << " dirty rows";
}

// A check whose update of the checker's view of the dirty table fails (a
// read the cache's storage refuses) leaves it unknown, and the next request's
// end reads the table whole: a row the failed update was to see, under a
// flag forged false, is found then.
TEST_F(DirCacheFSTest, AFailedReadOfADirtyRowIsRedoneAtTheNextRequest) {
  Start();
  checker_->RecordViolations(true);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);  // The table is read.
  ASSERT_THAT(db_.Exec("INSERT INTO dirty VALUES (1, 0, 1, 0)"), IsOk());
  {
    // The update, as the pages of the table are refused.
    PreadFailsFor() = {DbInode(), WalInode()};
    sqlite3_db_release_memory(db_.Get());
    EXPECT_THAT(checker_->CheckChanged(ctx_, Book(), {}), Not(IsOk()));
    PreadFailsFor().clear();
  }
  ctx_.dirty.any = false;  // False, over the row the update could not read.
  EXPECT_EQ(Getattr(kRootInode).first.error, 0);
  EXPECT_THAT(checker_->violations(),
              Contains(HasSubstr("dirty-set: Context::dirty.any is false")));
  ctx_.dirty.any = true;
}

// A checker that attaches to another connection starts over there: its view
// of the dirty table is read again, and the TEMP trigger that makes a DELETE
// with no WHERE name each row it removes is made on that connection too (it
// is the connection's only), so a table emptied by one is not still full in
// the checker's view.
TEST_F(DirCacheFSTest, ACheckerAttachedToAnotherConnectionStartsOver) {
  Start();
  checker_->RecordViolations(true);
  ASSERT_EQ(Getattr(kRootInode).first.error, 0);
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection other,
                       sqlite3::ConnectionFactory{.path = DbPath()}.Open());
  Context other_ctx{.db = other, .mounts = mounts_, .rng = bitgen_};
  checker_->BackingCall(other_ctx, "attach", absl::SourceLocation::current());
  ASSERT_THAT(checker_->CheckChanged(other_ctx, nullptr, {}), IsOk());
  ASSERT_THAT(
      other.Exec("INSERT OR REPLACE INTO dirty (inode, atime_only, seq) "
                 "VALUES (1, 0, 1)"),
      IsOk());
  ASSERT_THAT(checker_->CheckChanged(other_ctx, nullptr, {}), IsOk());
  ASSERT_THAT(other.Exec("DELETE FROM dirty"), IsOk());
  other_ctx.dirty.any = false;
  other_ctx.dirty.atime = false;
  EXPECT_THAT(checker_->CheckChanged(other_ctx, nullptr, {}), IsOk());
  // Back on the fixture's connection, which outlives `other`.
  checker_->BackingCall(ctx_, "attach", absl::SourceLocation::current());
}

// --- 8.2: survivors of the first mutation run (tools/mutation) -----------

// A tmpfile whose create fails after its row was recorded takes the row
// back (ForgetRemoved). Here the row is already gone by then (invalidated
// meanwhile): "already gone is fine", the create's own error is replied and
// the undo reports nothing.
TEST_F(DirCacheFSTest, TmpfileUndoToleratesARowThatIsAlreadyGone) {
  Start();
  // As TmpfileUndoForgetsItsRow: the statx after RecordTmpfile's probe is the
  // reply's attribute refresh, which fails; just before it the row goes.
  NameToHandleHook() = [&] {
    StatxHook() = [&] {
      ASSERT_THAT(db_.Exec("DELETE FROM inodes WHERE id <> 1"), IsOk());
      StatxFailure() = EIO;
    };
  };
  WarningCapture capture;
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  EXPECT_EQ(tmp.reply.error, -EIO);
  // (The create's own error is logged too, at ERROR, when replied.)
  EXPECT_THAT(capture.lines, Not(Contains(HasSubstr("Tmpfile undo"))))
      << absl::StrJoin(capture.lines, "\n");
}

// The other side: a row that cannot be deleted (here by a trigger) is
// reported at WARNING, once, and the RELEASE still replies 0 (the kernel
// ignores its errors); the row stays for the next start's sweep.
TEST_F(DirCacheFSTest, ReleaseOfAnUnlinkedFileWhoseRowCannotBeDeletedWarns) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_delete BEFORE DELETE ON inodes "
                       "BEGIN SELECT RAISE(ABORT, 'no deletes'); END"),
              IsOk());

  WarningCapture capture;
  EXPECT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_delete"), IsOk());
  EXPECT_THAT(capture.lines,
              ElementsAre(HasSubstr("Release: could not delete the row of "
                                    "unlinked inode")));
  EXPECT_THAT(GetAttr(ctx_, f), IsOk());  // Left for next time.
  // Leave the cache as the checker expects it.
  ASSERT_THAT(DeleteInode(ctx_, f), IsOk());
}

// A copy_file_range's phase 3 reads the destination's attributes with its
// mutation still in flight, and records them in its one transaction (row
// F1513), under Mutation::Owns, not as a fill after the End; then it Ends:
// once it has replied nothing is in flight.
TEST_F(DirCacheFSTest, CopyFileRangeReadsItsAttributesInFlightThenEnds) {
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "0123456789");
  WriteFile(Path("dst"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  ASSERT_OK_AND_ASSIGN(InodeId dst, Id("dst"));
  auto [in, in_fh] = Open(src, O_RDONLY);
  auto [out, out_fh] = Open(dst, O_WRONLY);
  ASSERT_EQ(in.error, 0);
  ASSERT_EQ(out.error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());

  // Phase 1 and the backing copy make no statx: the first is the refresh.
  std::optional<size_t> in_flight;
  StatxHook() = [&] { in_flight = ctx_.fills.inflight.size(); };
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, 100), 10);
  ASSERT_TRUE(in_flight.has_value()) << "the hook did not run";
  EXPECT_EQ(*in_flight, 1u) << "the copy's mutation was not in flight when "
                               "its phase 3 read the attributes";
  EXPECT_THAT(ctx_.fills.inflight, IsEmpty()) << "the copy did not End";
  EXPECT_EQ(in_flight_at_reply_, 0u) << "the copy replied before its End";
  EXPECT_EQ(Release(dst, out_fh).error, 0);
  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// A removexattr's phase 3 reads the attributes in flight, then Ends (see
// CopyFileRangeReadsItsAttributesInFlightThenEnds).
TEST_F(DirCacheFSTest, RemovexattrReadsItsAttributesInFlightThenEnds) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Setxattr(f, "user.k", "v").error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());

  std::string name = "user.k";
  name.push_back('\0');
  // The backing removexattr reopens the inode (a statx or more, inside the
  // mutation); the last statx is phase 3's.
  std::vector<size_t> in_flight;
  auto observe = std::make_shared<absl::AnyInvocable<void()>>();
  *observe = [&, observe] {
    in_flight.push_back(ctx_.fills.inflight.size());
    StatxHook() = [observe] { (*observe)(); };
  };
  StatxHook() = [observe] { (*observe)(); };
  EXPECT_EQ(Send(FUSE_REMOVEXATTR, static_cast<uint64_t>(f), name).error, 0);
  StatxHook() = {};
  ASSERT_FALSE(in_flight.empty()) << "the hook did not run";
  EXPECT_EQ(in_flight.back(), 1u) << "the removexattr's mutation was not in "
                                     "flight when its phase 3 read the "
                                     "attributes";
  EXPECT_THAT(ctx_.fills.inflight, IsEmpty()) << "the removexattr did not End";
  EXPECT_EQ(in_flight_at_reply_, 0u)
      << "the removexattr replied before its End";
}

// Trace validation of a copy_file_range: the files' trace (formal/reval.tla)
// has its open, write and releases. (A missing End of the copy's mutation is
// not in any trace: neither model has an event for the end of an attribute
// change, so no fault build can make validation reject it; the unit test
// above is what catches it.)
TEST_F(DirCacheFSTest, TraceScenarioCopyFileRange) {
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "0123456789");
  WriteFile(Path("dst"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  ASSERT_OK_AND_ASSIGN(InodeId dst, Id("dst"));

  StartTrace();  // and the files' (formal/reval.tla)
  auto [in, in_fh] = Open(src, O_RDONLY);
  auto [out, out_fh] = Open(dst, O_WRONLY);
  ASSERT_EQ(in.error, 0);
  ASSERT_EQ(out.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, dst, out_fh, 100), 10);
  EXPECT_EQ(Release(dst, out_fh).error, 0);
  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// What lseek(2) answers on the native `fd`: the offset, or the errno negated.
int64_t NativeLseek(const FileDescriptor &fd, off_t offset, int whence) {
  absl::StatusOr<off_t> result = BackingLseek(fd, offset, whence);
  if (!result.ok()) return -StatusToErrno(result.status());
  return *result;
}

// chosen: a file of this size, with a block of data at each end and a hole
// between, as a copy by data ranges walks it.
constexpr off_t kLseekSize = 1 << 20;
constexpr off_t kLseekBlock = 4096;

// Makes the file `path`: kLseekSize long, a block of data at each end.
void MakeSparseFile(const std::string &path) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(path, O_RDWR | O_CREAT | O_EXCL, 0644));
  ASSERT_THAT(BackingFtruncate(fd, kLseekSize), IsOk());
  std::string block(kLseekBlock, 'x');
  ASSERT_THAT(BackingPwrite(fd, block.data(), block.size(), 0).status(),
              IsOk());
  ASSERT_THAT(
      BackingPwrite(fd, block.data(), block.size(), kLseekSize - kLseekBlock)
          .status(),
      IsOk());
}

// lseek's SEEK_DATA and SEEK_HOLE on an open file that dcfs passes through
// (read-only here: the harness grants no passthrough, so a writable open is
// the declined case, LseekOfAWritableFileWithoutPassthroughAnswersAsTheKernel)
// are the backing filesystem's answers, from every kind of offset: in data,
// in the hole, in the last data, at the end. The kernel answers them itself,
// as a file with no holes, when the daemon has no lseek operation
// (fs/fuse/file.c: fuse_lseek). Each answer, ENXIO past the last data
// included, is compared with the backing's, which depends on the disk's
// extents.
TEST_F(DirCacheFSTest, LseekSeeksDataAndHolesAsTheBackingDoes) {
  MakeSparseFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor native,
                       syscalls::open(Path("f"), O_RDONLY));

  int64_t hole = NativeLseek(native, 0, SEEK_HOLE);
  ASSERT_GT(hole, 0) << "the test's disk keeps no holes";
  ASSERT_LT(hole, kLseekSize) << "the test's disk keeps no holes";
  for (off_t offset : {off_t{0}, off_t{1}, hole, kLseekSize / 2,
                       kLseekSize - kLseekBlock, kLseekSize - 1, kLseekSize}) {
    for (int whence : {SEEK_DATA, SEEK_HOLE}) {
      EXPECT_EQ(Lseek(f, fh, offset, whence),
                NativeLseek(native, offset, whence))
          << (whence == SEEK_DATA ? "SEEK_DATA" : "SEEK_HOLE") << " at "
          << offset;
    }
  }
  // From inside the hole: the next data, and the same offset.
  EXPECT_GT(Lseek(f, fh, kLseekSize / 2, SEEK_DATA), kLseekSize / 2);
  EXPECT_EQ(Lseek(f, fh, kLseekSize / 2, SEEK_HOLE), kLseekSize / 2);
  // Past the end, and not a whence the kernel sends.
  EXPECT_EQ(Lseek(f, fh, kLseekSize + 1, SEEK_HOLE), -ENXIO);
  EXPECT_EQ(Lseek(f, fh, 0, 12345), -EINVAL);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A file removed while it is open is seeked as before: its shared backing fd
// outlives the name, and answers as a native descriptor opened before the
// unlink does.
TEST_F(DirCacheFSTest, LseekOfAnOpenFileRemovedSeeksAsBefore) {
  MakeSparseFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor native,
                       syscalls::open(Path("f"), O_RDONLY));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  for (off_t offset :
       {off_t{0}, kLseekSize / 2, kLseekSize - kLseekBlock, kLseekSize}) {
    for (int whence : {SEEK_DATA, SEEK_HOLE}) {
      EXPECT_EQ(Lseek(f, fh, offset, whence),
                NativeLseek(native, offset, whence))
          << (whence == SEEK_DATA ? "SEEK_DATA" : "SEEK_HOLE") << " at "
          << offset;
    }
  }
  EXPECT_EQ(Release(f, fh).error, 0);
}

// Without passthrough a writable open's stores can sit in the kernel's page
// cache (a MAP_SHARED mapping reaches the backing only at writeback), so the
// backing's holes are not the file's: lseek is answered as the kernel does
// without the operation, from the size alone (fs/fuse/file.c: fuse_lseek's
// fallback, generic_file_llseek): the offset itself for SEEK_DATA, the size
// for SEEK_HOLE, ENXIO at and past the size. The harness grants no
// passthrough, so every open of it is this case.
TEST_F(DirCacheFSTest,
       LseekOfAWritableFileWithoutPassthroughAnswersAsTheKernel) {
  MakeSparseFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  for (off_t offset : {off_t{0}, off_t{1}, kLseekSize / 2, kLseekSize - 1}) {
    EXPECT_EQ(Lseek(f, fh, offset, SEEK_DATA), offset) << "SEEK_DATA";
    EXPECT_EQ(Lseek(f, fh, offset, SEEK_HOLE), kLseekSize) << "SEEK_HOLE";
  }
  for (off_t offset : {kLseekSize, kLseekSize + 1}) {
    EXPECT_EQ(Lseek(f, fh, offset, SEEK_DATA), -ENXIO) << offset;
    EXPECT_EQ(Lseek(f, fh, offset, SEEK_HOLE), -ENXIO) << offset;
  }
  EXPECT_EQ(Lseek(f, fh, -1, SEEK_DATA), -EINVAL);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A fallocate's phase 3, like a copy_file_range's, reads the attributes in
// flight, then Ends (see CopyFileRangeReadsItsAttributesInFlightThenEnds).
TEST_F(DirCacheFSTest, FallocateReadsItsAttributesInFlightThenEnds) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());

  struct fuse_fallocate_in falloc = {};
  falloc.fh = fh;
  falloc.length = 4096;
  std::string body;
  AppendBytes(body, falloc);
  // Phase 1 and the backing fallocate make no statx: the first is phase 3's.
  std::optional<size_t> in_flight;
  StatxHook() = [&] { in_flight = ctx_.fills.inflight.size(); };
  EXPECT_EQ(Send(FUSE_FALLOCATE, static_cast<uint64_t>(f), body).error, 0);
  ASSERT_TRUE(in_flight.has_value()) << "the hook did not run";
  EXPECT_EQ(*in_flight, 1u) << "the fallocate's mutation was not in flight "
                               "when its phase 3 read the attributes";
  EXPECT_THAT(ctx_.fills.inflight, IsEmpty()) << "the fallocate did not End";
  EXPECT_EQ(in_flight_at_reply_, 0u) << "the fallocate replied before its End";
  EXPECT_EQ(Release(f, fh).error, 0);
}

// The thread's supplementary groups.
std::vector<gid_t> ThreadGroups() {
  std::vector<gid_t> groups(64);
  absl::StatusOr<int> n =
      syscalls::getgroups(static_cast<int>(groups.size()), groups.data());
  CHECK_OK(n);
  groups.resize(static_cast<size_t>(*n));
  return groups;
}

// Makes `groups` the supplementary groups of this thread, which
// FuseRequest::Caller reads for every forged request (they carry the
// harness's own pid), until the returned cleanup runs. With {1000}, a
// caller forged as 1000:1000 is outside group 0, the test files' group.
[[nodiscard]] auto WithThreadGroups(const std::vector<gid_t> &groups) {
  std::vector<gid_t> saved = ThreadGroups();
  CHECK_OK(syscalls::setgroups(groups));
  return absl::Cleanup([saved = std::move(saved)] {
    EXPECT_THAT(syscalls::setgroups(saved), IsOk());
  });
}

// The fallocate itself removes no privileges, from root, a group member or a
// caller outside the file's group alike: it runs
// with CAP_FSETID. A caller without CAP_FSETID has the kernel send the
// SETATTR that sets nothing first (file_modified, fs/fuse/file.c:2881
// (Linux v7.3-rc7)), which removes them
// (EmptySetattrOfAFileOpenForWritingDropsSetuidAndSetgidAsAWrite); with no
// SETATTR before it, as here, the caller holds CAP_FSETID or the file
// carries nothing to remove.
TEST_F(DirCacheFSTest, FallocateRemovesNoPrivilegesItself) {
  auto restore_groups = WithThreadGroups({1000});

  WriteFile(Path("f_root"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f_root"), 02666, 0), IsOk());
  WriteFile(Path("f_grp"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f_grp"), 02666, 0), IsOk());
  WriteFile(Path("f_out"), "data");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("f_out"), 02666, 0), IsOk());

  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f_root, Id("f_root"));
  ASSERT_OK_AND_ASSIGN(InodeId f_grp, Id("f_grp"));
  ASSERT_OK_AND_ASSIGN(InodeId f_out, Id("f_out"));

  // Root control: root keeps CAP_FSETID, so setgid is kept.
  {
    auto [open, fh] = Open(f_root, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    EXPECT_EQ(Fallocate(f_root, fh, 0, 0, 4096, /*uid=*/0, /*gid=*/0).error, 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("f_root")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(f_root);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(f_root, fh).error, 0);
  }

  // Group-member control: caller is in the file's group (gid 0), so setgid is
  // kept.
  {
    auto [open, fh] = Open(f_grp, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    EXPECT_EQ(Fallocate(f_grp, fh, 0, 0, 4096, /*uid=*/1000, /*gid=*/0).error,
              0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("f_grp")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(f_grp);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(f_grp, fh).error, 0);
  }

  // Outside the group: kept too.
  {
    auto [open, fh] = Open(f_out, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    EXPECT_EQ(
        Fallocate(f_out, fh, 0, 0, 4096, /*uid=*/1000, /*gid=*/1000).error, 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("f_out")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(f_out);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(f_out, fh).error, 0);
  }
}

// As FallocateRemovesNoPrivilegesItself, for the destination of a
// copy_file_range (file_modified, fs/fuse/file.c:2975 (Linux v7.3-rc7)).
TEST_F(DirCacheFSTest, CopyFileRangeRemovesNoPrivilegesItself) {
  auto restore_groups = WithThreadGroups({1000});

  WriteFile(Path("src"), "source data");
  WriteFile(Path("dst_root"), "destination");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("dst_root"), 02666, 0),
              IsOk());
  WriteFile(Path("dst_grp"), "destination");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("dst_grp"), 02666, 0), IsOk());
  WriteFile(Path("dst_out"), "destination");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("dst_out"), 02666, 0), IsOk());

  Start();
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  ASSERT_OK_AND_ASSIGN(InodeId dst_root, Id("dst_root"));
  ASSERT_OK_AND_ASSIGN(InodeId dst_grp, Id("dst_grp"));
  ASSERT_OK_AND_ASSIGN(InodeId dst_out, Id("dst_out"));

  auto [in_open, in_fh] = Open(src, O_RDONLY);
  ASSERT_EQ(in_open.error, 0);

  // Root control: root keeps CAP_FSETID, so setgid is kept.
  {
    auto [out_open, out_fh] = Open(dst_root, O_WRONLY);
    ASSERT_EQ(out_open.error, 0);
    EXPECT_GT(
        CopyFileRange(src, in_fh, dst_root, out_fh, 1, /*uid=*/0, /*gid=*/0),
        0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("dst_root")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(dst_root);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(dst_root, out_fh).error, 0);
  }

  // Group-member control: caller is in the file's group (gid 0), so setgid is
  // kept.
  {
    auto [out_open, out_fh] = Open(dst_grp, O_WRONLY);
    ASSERT_EQ(out_open.error, 0);
    EXPECT_GT(
        CopyFileRange(src, in_fh, dst_grp, out_fh, 1, /*uid=*/1000, /*gid=*/0),
        0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("dst_grp")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(dst_grp);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(dst_grp, out_fh).error, 0);
  }

  // Outside the group: kept too.
  {
    auto [out_open, out_fh] = Open(dst_out, O_WRONLY);
    ASSERT_EQ(out_open.error, 0);
    EXPECT_GT(CopyFileRange(src, in_fh, dst_out, out_fh, 1, /*uid=*/1000,
                            /*gid=*/1000),
              0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path("dst_out")));
    EXPECT_EQ(st.st_mode & 07777, 02666u);
    auto [ga, attr] = Getattr(dst_out);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, 02666u);
    EXPECT_EQ(Release(dst_out, out_fh).error, 0);
  }

  EXPECT_EQ(Release(src, in_fh).error, 0);
}

// A version 2 file capability (struct vfs_cap_data, little-endian:
// VFS_CAP_REVISION_2, then CAP_NET_RAW permitted), as setcap writes it.
constexpr uint8_t kFileCapability[] = {0, 0, 0, 2, 0, 0x20, 0, 0, 0, 0,
                                       0, 0, 0, 0, 0, 0,    0, 0, 0, 0};

// A SETATTR that sets nothing on a file open for writing is a write's removal
// of setuid and setgid, applied by the rule of a writer without CAP_FSETID,
// from a non-owner and from uid 0 too; after a REMOVEXATTR of
// security.capability ("capability" cases) the bits stay where /proc vouches
// for CAP_FSETID (docs/design.md, "Caller credentials", "Setuid and setgid on
// writes").
TEST_F(DirCacheFSTest,
       EmptySetattrOfAFileOpenForWritingDropsSetuidAndSetgidAsAWrite) {
  struct Case {
    std::string name;
    mode_t mode;
    uid_t uid;
    gid_t gid;
    std::vector<gid_t> groups;
    mode_t want;
    // The request comes from a thread without CAP_FSETID, at fsuid `uid`, so
    // that /proc vouches for its absence.
    bool without_cap_fsetid = false;
    // The file carries security.capability, which a REMOVEXATTR from the
    // same caller takes away first.
    bool capability = false;
  };
  Case cases[] = {
      {.name = "outside",
       .mode = 02666,
       .uid = 1000,
       .gid = 1000,
       .groups = {1000},
       .want = 0666},
      {.name = "member",
       .mode = 02666,
       .uid = 1000,
       .gid = 0,
       .groups = {1000},
       .want = 02666},
      {.name = "supplementary",
       .mode = 02666,
       .uid = 1000,
       .gid = 1000,
       .groups = {1000, 0},
       .want = 02666},
      {.name = "root",
       .mode = 02666,
       .uid = 0,
       .gid = 1000,
       .groups = {1000},
       .want = 0666},
      {.name = "root_gx",
       .mode = 02676,
       .uid = 0,
       .gid = 1000,
       .groups = {1000},
       .want = 0676},
      {.name = "member_gx",
       .mode = 02676,
       .uid = 1000,
       .gid = 0,
       .groups = {1000},
       .want = 0676},
      {.name = "outside_suid",
       .mode = 04666,
       .uid = 1000,
       .gid = 1000,
       .groups = {1000},
       .want = 0666},
      {.name = "member_suid",
       .mode = 04666,
       .uid = 1000,
       .gid = 0,
       .groups = {1000},
       .want = 0666},
      {.name = "root_suid",
       .mode = 04666,
       .uid = 0,
       .gid = 1000,
       .groups = {1000},
       .want = 0666},
      {.name = "outside_suid_sgid",
       .mode = 06666,
       .uid = 1000,
       .gid = 1000,
       .groups = {1000},
       .want = 0666},
      {.name = "member_suid_sgid",
       .mode = 06666,
       .uid = 1000,
       .gid = 0,
       .groups = {1000},
       .want = 02666},
      {.name = "member_suid_sgid_gx",
       .mode = 06676,
       .uid = 1000,
       .gid = 0,
       .groups = {1000},
       .want = 0676},
      {.name = "root_suid_sgid_gx",
       .mode = 06676,
       .uid = 0,
       .gid = 1000,
       .groups = {1000},
       .want = 0676},
      {.name = "root_without_cap_fsetid",
       .mode = 06666,
       .uid = 0,
       .gid = 1000,
       .groups = {1000},
       .want = 0666,
       .without_cap_fsetid = true},
      {.name = "root_capability",
       .mode = 02666,
       .uid = 0,
       .gid = 1000,
       .groups = {1000},
       .want = 02666,
       .capability = true},
      {.name = "root_suid_capability",
       .mode = 04666,
       .uid = 0,
       .gid = 1000,
       .groups = {1000},
       .want = 04666,
       .capability = true},
      {.name = "root_suid_sgid_gx_capability",
       .mode = 06676,
       .uid = 0,
       .gid = 1000,
       .groups = {1000},
       .want = 06676,
       .capability = true},
      {.name = "outside_suid_capability",
       .mode = 04666,
       .uid = 1000,
       .gid = 1000,
       .groups = {1000},
       .want = 0666,
       .capability = true},
      {.name = "without_cap_fsetid_capability",
       .mode = 04666,
       .uid = 1000,
       .gid = 1000,
       .groups = {1000},
       .want = 0666,
       .without_cap_fsetid = true,
       .capability = true},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), c.mode, 0));
    if (c.capability) {
      CHECK_OK(BackingSetxattr(Path(c.name), "security.capability",
                               kFileCapability, 0));
    }
  }
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    auto [open, fh] = Open(f, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    {
      auto restore_groups = WithThreadGroups(c.groups);
      // Started here, the thread has this thread's groups.
      std::optional<ThreadAtFsuid> thread;
      if (c.without_cap_fsetid) {
        request_pid_ = thread.emplace(c.uid, CapFsetid::kDropped).tid();
      }
      if (c.capability) {
        EXPECT_EQ(Removexattr(f, "security.capability", c.uid, c.gid).error, 0);
      }
      EXPECT_EQ(SetNothing(f, c.uid, c.gid).error, 0);
      request_pid_.reset();
    }
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & 07777, c.want);
    auto [ga, attr] = Getattr(f);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, c.want);
    EXPECT_EQ(Release(f, fh).error, 0);
  }
}

// Step 17.2b: with no writable open the same SETATTR is the caller's
// chown(path, -1, -1), which the backing filesystem refuses a non-owner
// outside a setgid file's group (it would clear the bit, a mode change only
// the owner may make; a read-only open changes nothing) and lets the owner
// make, clearing the bit.
TEST_F(DirCacheFSTest, EmptySetattrOfAFileNotOpenForWritingIsTheCallersChown) {
  auto restore_groups = WithThreadGroups({1000});
  WriteFile(Path("others"), "data");
  CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path("others"), 02666, 0));
  WriteFile(Path("own"), "data");
  CHECK_OK(BackingFchownat(DirFd::Cwd(), Path("own"), 1000, 0, 0));
  CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path("own"), 02666, 0));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId others, Id("others"));
  ASSERT_OK_AND_ASSIGN(InodeId own, Id("own"));

  auto [open, fh] = Open(others, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  EXPECT_EQ(SetNothing(others, 1000, 1000).error, -EPERM);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("others")));
  EXPECT_EQ(st.st_mode & 07777, 02666u);
  auto [ga, attr] = Getattr(others);
  ASSERT_EQ(ga.error, 0);
  EXPECT_EQ(attr.mode & 07777, 02666u);
  EXPECT_EQ(Release(others, fh).error, 0);

  EXPECT_EQ(SetNothing(own, 1000, 1000).error, 0);
  ASSERT_OK_AND_ASSIGN(st, BackingFstatat(DirFd::Cwd(), Path("own")));
  EXPECT_EQ(st.st_mode & 07777, 0666u);
}

// A chown, of the owner or group or of neither (chown(path, -1, -1)), keeps
// setgid on a file without group execute whose group its caller is outside
// exactly where the caller holds CAP_FSETID, whatever its uid, as natively
// (fs/attr.c:setattr_should_drop_sgid (Linux v7.3-rc7)): root without
// it loses the bit (F1047), and a non-root holder's chown(path, -1, -1) of
// root's file succeeds and keeps it (F1048), where the backing filesystem,
// deciding by the capabilities of the fsuid, would keep it for root and
// refuse the non-root holder with EPERM. A holder still may not clear setuid
// from another's file (that needs CAP_FOWNER).
TEST_F(DirCacheFSTest, AChownKeepsSetgidExactlyWhereTheCallerHoldsCapFsetid) {
  // Read and write for all, no execute.
  constexpr mode_t kRw =
      S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH;
  // A caller other than root, and a group outside the files' (root's, 0):
  // the gid most requests carry for their caller, and the supplementary group
  // of the test's thread (WithThreadGroups below), which each ThreadAtFsuid
  // started from it inherits. chosen: kThreadFsuid's id.
  constexpr uid_t kUser = kThreadFsuid;
  constexpr gid_t kGroup = kThreadFsuid;
  enum class Thread { kThisProcess, kWithoutCapFsetid, kWithCapFsetid };
  struct Case {
    std::string name;
    mode_t mode;
    // The ids the request carries for its caller.
    uid_t caller_uid;
    gid_t caller_gid;
    // FATTR_GID to chown the file to its own group, 0 for chown(path, -1,
    // -1).
    uint32_t valid;
    // Where the request comes from: this process (root, every capability), or
    // a thread at fsuid `caller_uid`, so that /proc vouches for it, that lacks
    // or holds CAP_FSETID.
    Thread thread;
    int error;
    mode_t want;
  };
  Case cases[] = {
      {.name = "root",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kThisProcess,
       .error = 0,
       .want = S_ISGID | kRw},
      {.name = "root_gid",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = FATTR_GID,
       .thread = Thread::kThisProcess,
       .error = 0,
       .want = S_ISGID | kRw},
      {.name = "root_without_cap_fsetid",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kWithoutCapFsetid,
       .error = 0,
       .want = kRw},
      {.name = "root_without_cap_fsetid_gid",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = FATTR_GID,
       .thread = Thread::kWithoutCapFsetid,
       .error = 0,
       .want = kRw},
      {.name = "root_without_cap_fsetid_member",
       .mode = S_ISGID | kRw,
       .caller_uid = 0,
       .caller_gid = 0,
       .valid = 0,
       .thread = Thread::kWithoutCapFsetid,
       .error = 0,
       .want = S_ISGID | kRw},
      {.name = "root_gx",
       .mode = S_ISGID | kRw | S_IXGRP,
       .caller_uid = 0,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kThisProcess,
       .error = 0,
       .want = kRw | S_IXGRP},
      {.name = "outside_with_cap_fsetid",
       .mode = S_ISGID | kRw,
       .caller_uid = kUser,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kWithCapFsetid,
       .error = 0,
       .want = S_ISGID | kRw},
      {.name = "outside_without_cap_fsetid",
       .mode = S_ISGID | kRw,
       .caller_uid = kUser,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kWithoutCapFsetid,
       .error = -EPERM,
       .want = S_ISGID | kRw},
      {.name = "outside_with_cap_fsetid_suid",
       .mode = S_ISUID | S_ISGID | kRw,
       .caller_uid = kUser,
       .caller_gid = kGroup,
       .valid = 0,
       .thread = Thread::kWithCapFsetid,
       .error = -EPERM,
       .want = S_ISUID | S_ISGID | kRw},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), c.mode, 0));
  }
  auto restore_groups = WithThreadGroups({kGroup});
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    // Started here, a thread has this thread's groups.
    std::optional<ThreadAtFsuid> thread;
    if (c.thread == Thread::kWithoutCapFsetid) {
      request_pid_ = thread.emplace(c.caller_uid, CapFsetid::kDropped).tid();
    } else if (c.thread == Thread::kWithCapFsetid) {
      request_pid_ = thread.emplace(c.caller_uid, CapFsetid::kRaised).tid();
    }
    struct fuse_setattr_in in = {};
    // The kernel sends a chown of the owner or group with FATTR_KILL_SUIDGID
    // (fs/fuse/dir.c:fuse_do_setattr (Linux v7.3-rc7)).
    in.valid = c.valid == 0 ? 0 : c.valid | FATTR_KILL_SUIDGID;
    in.gid = 0;
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(f), body, c.caller_uid,
                   c.caller_gid)
                  .error,
              c.error);
    request_pid_.reset();
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & ALLPERMS, c.want);
    auto [ga, attr] = Getattr(f);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & ALLPERMS, c.want);
  }
}

// What a SETATTR's valid word makes a chown(path, -1, -1) of: FATTR_CTIME
// alone, which cannot be set (an empty word is the case
// "root_without_cap_fsetid" of the test above, so not repeated here). A valid
// bit libfuse
// passes on that names no change dcfs makes (libfuse 3.18.2's
// lib/fuse_lowlevel.c:_do_setattr lets bit 12, FUSE_SET_ATTR_KILL_SGID,
// through into to_set) still makes the request one that sets something, so
// no chown runs: root without CAP_FSETID keeps setgid, which the chown
// would clear (the case "root_without_cap_fsetid" above).
TEST_F(DirCacheFSTest, OnlyANoChangeSetattrRunsTheChown) {
  constexpr mode_t kRw =
      S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH;
  constexpr gid_t kGroup = kThreadFsuid;
  constexpr int kKillSgidBitNumber = 12;
  constexpr uint32_t kKillSgidBit = uint32_t{1} << kKillSgidBitNumber;
  struct Case {
    std::string name;
    uint32_t valid;
    mode_t want;
  };
  Case cases[] = {
      {.name = "ctime_alone", .valid = FATTR_CTIME, .want = kRw},
      {.name = "unnamed_bit", .valid = kKillSgidBit, .want = S_ISGID | kRw},
      {.name = "unnamed_bit_and_ctime",
       .valid = kKillSgidBit | FATTR_CTIME,
       .want = S_ISGID | kRw},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), S_ISGID | kRw, 0));
  }
  auto restore_groups = WithThreadGroups({kGroup});
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    ThreadAtFsuid thread(0, CapFsetid::kDropped);
    request_pid_ = thread.tid();
    struct fuse_setattr_in in = {};
    in.valid = c.valid;
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(
        Send(FUSE_SETATTR, static_cast<uint64_t>(f), body, 0, kGroup).error, 0);
    request_pid_.reset();
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & ALLPERMS, c.want);
  }
}

// The times and the handle of a SETATTR reach the backing as the request
// carries them: "now" for ATIME_NOW and MTIME_NOW, and over an explicit time
// sent with it; an explicit time with its nanoseconds; and a FATTR_FH handle
// that names nothing, which a SETATTR does not consult.
TEST_F(DirCacheFSTest, ASetattrsTimesAndHandleReachTheBackingAsSent) {
  constexpr uint64_t kLongAgo = 100000;
  constexpr uint32_t kNanoseconds = 123456789;
  constexpr uint64_t kExplicitAtime = 200000;
  constexpr uint64_t kExplicitMtime = 300000;
  // A time sent with a *_NOW bit, which wins.
  constexpr uint64_t kOverriddenTime = 12345;
  constexpr uint32_t kOverriddenNanoseconds = 5;
  constexpr uint64_t kUnknownHandle = 999;
  for (std::string_view name : {"atime_now", "mtime_now", "atime_now_wins",
                                "mtime_now_wins", "nanoseconds", "handle"}) {
    WriteFile(Path(name), "data");
    struct timespec long_ago[2] = {{.tv_sec = kLongAgo, .tv_nsec = 0},
                                   {.tv_sec = kLongAgo, .tv_nsec = 0}};
    CHECK_OK(BackingUtimensat(DirFd::Cwd(), Path(name), long_ago, 0));
  }
  Start();
  auto set = [&](std::string_view name, const struct fuse_setattr_in &in) {
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(name));
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(f), body).error, 0);
  };
  auto stat_of = [&](std::string_view name) {
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), Path(name));
    CHECK_OK(st.status());
    return *st;
  };
  set("atime_now", {.valid = FATTR_ATIME_NOW});
  EXPECT_GT(stat_of("atime_now").st_atim.tv_sec, int64_t{kLongAgo});
  EXPECT_EQ(stat_of("atime_now").st_mtim.tv_sec, int64_t{kLongAgo});
  set("mtime_now", {.valid = FATTR_MTIME_NOW});
  EXPECT_GT(stat_of("mtime_now").st_mtim.tv_sec, int64_t{kLongAgo});
  EXPECT_EQ(stat_of("mtime_now").st_atim.tv_sec, int64_t{kLongAgo});
  set("atime_now_wins", {.valid = FATTR_ATIME | FATTR_ATIME_NOW,
                         .atime = kOverriddenTime,
                         .atimensec = kOverriddenNanoseconds});
  EXPECT_GT(stat_of("atime_now_wins").st_atim.tv_sec, int64_t{kLongAgo});
  set("mtime_now_wins", {.valid = FATTR_MTIME | FATTR_MTIME_NOW,
                         .mtime = kOverriddenTime,
                         .mtimensec = kOverriddenNanoseconds});
  EXPECT_GT(stat_of("mtime_now_wins").st_mtim.tv_sec, int64_t{kLongAgo});
  set("nanoseconds", {.valid = FATTR_ATIME | FATTR_MTIME,
                      .atime = kExplicitAtime,
                      .mtime = kExplicitMtime,
                      .atimensec = kNanoseconds - 1,
                      .mtimensec = kNanoseconds});
  struct stat timed = stat_of("nanoseconds");
  EXPECT_EQ(timed.st_atim.tv_sec, int64_t{kExplicitAtime});
  EXPECT_EQ(timed.st_atim.tv_nsec, int64_t{kNanoseconds - 1});
  EXPECT_EQ(timed.st_mtim.tv_sec, int64_t{kExplicitMtime});
  EXPECT_EQ(timed.st_mtim.tv_nsec, int64_t{kNanoseconds});
  set("handle",
      {.valid = FATTR_SIZE | FATTR_FH, .fh = kUnknownHandle, .size = 1});
  EXPECT_EQ(stat_of("handle").st_size, 1);
}

// A MKNOD's device number and type, a SYMLINK's target (a long one, and a
// name of multi-byte characters), a SETXATTR's value with a NUL inside, and a
// STATFS of a directory that is neither the root nor a stub, reach the backing
// as the request carries them.
TEST_F(DirCacheFSTest, MknodSymlinkSetxattrAndStatfsCarryTheirArguments) {
  constexpr unsigned kMajor = 3;
  constexpr unsigned kMinor = 9;
  constexpr size_t kLongTarget = 200;
  constexpr unsigned kMinorBits = 8;  // The kernel's new_encode_dev.
  constexpr size_t kValueSize = 3;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));

  struct fuse_mknod_in node = {};
  node.mode = S_IFCHR | S_IRUSR | S_IWUSR;
  node.rdev = (kMajor << kMinorBits) | kMinor;
  std::string node_body;
  AppendBytes(node_body, node);
  node_body += NameBody("dev");
  ASSERT_EQ(Send(FUSE_MKNOD, static_cast<uint64_t>(d), node_body).error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat made,
                       BackingFstatat(DirFd::Cwd(), Path("d/dev")));
  EXPECT_TRUE(S_ISCHR(made.st_mode));
  EXPECT_EQ(made.st_rdev, makedev(kMajor, kMinor));

  std::string target(kLongTarget, 'x');
  std::string name = "l\xc3\xafnk-\xe2\x82\xac";
  ASSERT_EQ(Send(FUSE_SYMLINK, static_cast<uint64_t>(d),
                 NameBody(name) + NameBody(target))
                .error,
            0);
  std::string read_back(kLongTarget + 1, '\0');
  ASSERT_OK_AND_ASSIGN(size_t length,
                       BackingReadlinkat(DirFd::Cwd(), Path("d/" + name),
                                         read_back.data(), read_back.size()));
  EXPECT_EQ(read_back.substr(0, length), target);

  std::string value("a\0b", kValueSize);
  ASSERT_EQ(Setxattr(f, "user.nul", value).error, 0);
  char buf[kValueSize + 1] = {};
  ASSERT_THAT(BackingGetxattr(Path("f"), "user.nul", buf, sizeof(buf)),
              IsOkAndHolds(value.size()));
  EXPECT_EQ(std::string(buf, value.size()), value);

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root_fd,
      BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct statfs backing, BackingFstatfs(root_fd));
  Reply stats = Send(FUSE_STATFS, static_cast<uint64_t>(d), "");
  ASSERT_EQ(stats.error, 0);
  struct fuse_statfs_out out{};
  ASSERT_GE(stats.payload.size(), sizeof(out));
  std::memcpy(&out, stats.payload.data(), sizeof(out));
  EXPECT_EQ(out.st.bsize, static_cast<uint32_t>(backing.f_bsize));
  EXPECT_EQ(out.st.blocks, static_cast<uint64_t>(backing.f_blocks));
  EXPECT_EQ(out.st.namelen, static_cast<uint32_t>(backing.f_namelen));
}

// Only a REMOVEXATTR of security.capability right before it, while the file
// is open for writing, makes a SETATTR that sets nothing the
// write's removal of a writer that may hold CAP_FSETID. After a REMOVEXATTR
// of another name, or one that failed, or one made before the file was
// open for writing (with no open, or a read-only one), or one another
// SETATTR came after, or one made by an earlier writable open, root's
// SETATTR clears setuid as any writer's without CAP_FSETID does.
TEST_F(DirCacheFSTest, OnlyTheCapabilityRemovalRightBeforeTheSetattrCounts) {
  const std::string_view names[] = {"another_name", "failed",
                                    "before_open",  "read_only_open",
                                    "consumed",     "earlier_open"};
  for (std::string_view name : names) {
    WriteFile(Path(name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(name), 04666, 0));
    if (name == "failed") continue;
    CHECK_OK(
        BackingSetxattr(Path(name), "security.capability", kFileCapability, 0));
  }
  const uint8_t v[] = {'v'};
  CHECK_OK(BackingSetxattr(Path("another_name"), "user.x", v, 0));
  Start();
  auto id_of = [&](std::string_view name) {
    absl::StatusOr<InodeId> id = Id(name);
    CHECK_OK(id.status());
    return *id;
  };
  // Root's SETATTR that sets nothing on `name`, open for writing: setuid
  // goes.
  auto expect_cleared = [&](std::string_view name) {
    SCOPED_TRACE(name);
    EXPECT_EQ(SetNothing(id_of(name), 0, 0).error, 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(name)));
    EXPECT_EQ(st.st_mode & 07777, 0666u);
  };

  const InodeId another_name = id_of("another_name");
  auto [another_open, another_fh] = Open(another_name, O_WRONLY);
  ASSERT_EQ(another_open.error, 0);
  EXPECT_EQ(Removexattr(another_name, "user.x").error, 0);
  expect_cleared("another_name");

  const InodeId failed = id_of("failed");
  auto [failed_open, failed_fh] = Open(failed, O_WRONLY);
  ASSERT_EQ(failed_open.error, 0);
  EXPECT_EQ(Removexattr(failed, "security.capability").error, -ENODATA);
  expect_cleared("failed");

  const InodeId before_open = id_of("before_open");
  EXPECT_EQ(Removexattr(before_open, "security.capability").error, 0);
  auto [before_open_open, before_open_fh] = Open(before_open, O_WRONLY);
  ASSERT_EQ(before_open_open.error, 0);
  expect_cleared("before_open");

  const InodeId read_only = id_of("read_only_open");
  auto [read_only_open, read_only_fh] = Open(read_only, O_RDONLY);
  ASSERT_EQ(read_only_open.error, 0);
  EXPECT_EQ(Removexattr(read_only, "security.capability").error, 0);
  auto [read_only_w, read_only_w_fh] = Open(read_only, O_WRONLY);
  ASSERT_EQ(read_only_w.error, 0);
  expect_cleared("read_only_open");

  const InodeId consumed = id_of("consumed");
  auto [consumed_open, consumed_fh] = Open(consumed, O_WRONLY);
  ASSERT_EQ(consumed_open.error, 0);
  EXPECT_EQ(Removexattr(consumed, "security.capability").error, 0);
  struct fuse_setattr_in truncate = {};
  truncate.valid = FATTR_SIZE;
  truncate.size = 2;
  std::string body;
  AppendBytes(body, truncate);
  EXPECT_EQ(Send(FUSE_SETATTR, static_cast<uint64_t>(consumed), body).error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat truncated,
                       BackingFstatat(DirFd::Cwd(), Path("consumed")));
  EXPECT_EQ(truncated.st_size, 2);
  EXPECT_EQ(truncated.st_mode & 07777, 04666u);
  expect_cleared("consumed");

  // A read-only open keeps the inode's shared descriptor (and its
  // BackingFile) from the first writable open to the second.
  const InodeId earlier = id_of("earlier_open");
  auto [earlier_ro, earlier_ro_fh] = Open(earlier, O_RDONLY);
  ASSERT_EQ(earlier_ro.error, 0);
  auto [earlier_w, earlier_w_fh] = Open(earlier, O_WRONLY);
  ASSERT_EQ(earlier_w.error, 0);
  EXPECT_EQ(Removexattr(earlier, "security.capability").error, 0);
  EXPECT_EQ(Release(earlier, earlier_w_fh).error, 0);
  auto [earlier_w2, earlier_w2_fh] = Open(earlier, O_WRONLY);
  ASSERT_EQ(earlier_w2.error, 0);
  expect_cleared("earlier_open");

  for (auto [id, fh] :
       {std::pair{another_name, another_fh}, std::pair{failed, failed_fh},
        std::pair{before_open, before_open_fh},
        std::pair{read_only, read_only_fh},
        std::pair{read_only, read_only_w_fh}, std::pair{consumed, consumed_fh},
        std::pair{earlier, earlier_ro_fh}, std::pair{earlier, earlier_w2_fh}}) {
    EXPECT_EQ(Release(id, fh).error, 0);
  }
}

// The same for a file unlinked while open for writing, which dcfs serves
// through the descriptor its record holds: root's write of it,
// carrying security.capability, keeps setuid; root's next SETATTR that
// sets nothing, with no removal right before it, clears setuid.
TEST_F(DirCacheFSTest,
       AnUnlinkedFileKeepsTheBitsOnlyAfterTheCapabilityRemoval) {
  WriteFile(Path("f"), "data");
  CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path("f"), 04666, 0));
  CHECK_OK(
      BackingSetxattr(Path("f"), "security.capability", kFileCapability, 0));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_WRONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);

  EXPECT_EQ(Removexattr(f, "security.capability").error, 0);
  EXPECT_EQ(SetNothing(f, 0, 0).error, 0);
  auto [kept, kept_attr] = Getattr(f);
  ASSERT_EQ(kept.error, 0);
  EXPECT_EQ(kept_attr.mode & 07777, 04666u);

  EXPECT_EQ(SetNothing(f, 0, 0).error, 0);
  auto [cleared, cleared_attr] = Getattr(f);
  ASSERT_EQ(cleared.error, 0);
  EXPECT_EQ(cleared_attr.mode & 07777, 0666u);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A truncate arrives as a SETATTR of the size, never with a mode, and with
// FATTR_KILL_SUIDGID exactly when the caller lacks CAP_FSETID in the init
// user namespace (fuse_do_setattr's !capable(CAP_FSETID),
// fs/fuse/dir.c:2241-2243 (Linux v7.3-rc7)). The flag decides, whatever the
// uid: with it, a caller outside the group loses both bits and a group member
// setuid alone, as root without CAP_FSETID does (though /proc, this process's,
// shows it); without it, root and a non-root caller holding CAP_FSETID keep
// both.
TEST_F(DirCacheFSTest, TruncateRemovesPrivilegesByTheKernelsFlag) {
  struct Case {
    std::string name;
    uid_t uid;
    gid_t gid;
    uint32_t kill;
    mode_t want;
  };
  Case cases[] = {
      {.name = "outside",
       .uid = 1000,
       .gid = 1000,
       .kill = FATTR_KILL_SUIDGID,
       .want = 0666},
      {.name = "member",
       .uid = 1000,
       .gid = 0,
       .kill = FATTR_KILL_SUIDGID,
       .want = 02666},
      {.name = "root", .uid = 0, .gid = 1000, .kill = 0, .want = 06666},
      {.name = "root_without_cap_fsetid",
       .uid = 0,
       .gid = 1000,
       .kill = FATTR_KILL_SUIDGID,
       .want = 0666},
      {.name = "outside_with_cap_fsetid",
       .uid = 1000,
       .gid = 1000,
       .kill = 0,
       .want = 06666},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), 06666, 0));
  }
  auto restore_groups = WithThreadGroups({1000});
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE | c.kill;
    in.size = 2;
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(
        Send(FUSE_SETATTR, static_cast<uint64_t>(f), body, c.uid, c.gid).error,
        0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & 07777, c.want);
    EXPECT_EQ(st.st_size, 2);
    auto [ga, attr] = Getattr(f);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, c.want);
  }

  // A mode alone is applied as asked, setting setgid again.
  ASSERT_OK_AND_ASSIGN(InodeId outside, Id("outside"));
  EXPECT_EQ(Chmod(outside, S_IFREG | 02666).error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("outside")));
  EXPECT_EQ(st.st_mode & 07777, 02666u);
}

// Every truncate by a caller without CAP_FSETID carries FATTR_KILL_SUIDGID,
// whatever the file's mode (fs/fuse/dir.c:2241-2243). On a file with neither
// setuid nor setgid it costs nothing over the same truncate without it, from
// root or anyone else: no reopen and fchmod, and no access ACL to read back (a
// chmod that changes only setuid and setgid leaves the ACL as it was,
// fs/posix_acl.c:516-559 (Linux v7.3-rc7), so the clear's is no side effect
// to read back).
TEST_F(DirCacheFSTest, TruncateKillCostsAFileWithoutSetidBitsNothing) {
  const uid_t uids[] = {0, 1000};
  for (uid_t uid : uids) {
    for (std::string_view flag : {"kill", "plain"}) {
      std::string name = absl::StrCat(flag, uid);
      WriteFile(Path(name), "data");
      CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(name), 0666, 0));
    }
  }
  auto restore_groups = WithThreadGroups({1000});
  Start();
  // The costs of a truncate of `name` from `uid`:1000 whose valid has
  // `flags`.
  auto costs_of_truncate = [&](const std::string &name, uid_t uid,
                               uint32_t flags) {
    absl::StatusOr<InodeId> f = Id(name);
    CHECK_OK(f.status());
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE | flags;
    in.size = 2;
    std::string body;
    AppendBytes(body, in);
    counter_.Reset();
    EXPECT_EQ(
        Send(FUSE_SETATTR, static_cast<uint64_t>(*f), body, uid, 1000).error,
        0);
    return counter_.counts();
  };
  for (uid_t uid : uids) {
    SCOPED_TRACE(uid);
    const CostCounter::Counts with =
        costs_of_truncate(absl::StrCat("kill", uid), uid, FATTR_KILL_SUIDGID);
    const CostCounter::Counts without =
        costs_of_truncate(absl::StrCat("plain", uid), uid, 0);
    EXPECT_EQ(with.backing_calls, without.backing_calls);
    EXPECT_EQ(with.steps, without.steps);
  }
}

// A truncate's ftruncate runs as the caller with CAP_FSETID raised again
// from the daemon's permitted set. A daemon thread that dropped it there
// since startup (which refuses a daemon without it) fails the truncate with
// capset's EPERM, and the file is as it was.
TEST_F(DirCacheFSTest, ATruncateFailsWhereTheDaemonLacksCapFsetid) {
  WriteFile(Path("f"), "data");
  auto restore_groups = WithThreadGroups({1000});
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  std::thread([&] {
    ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets sets, syscalls::capget());
    sets.effective = Without(sets.effective, CAP_FSETID);
    sets.permitted = Without(sets.permitted, CAP_FSETID);
    ASSERT_THAT(syscalls::capset(sets), IsOk());
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE;
    in.size = 2;
    std::string body;
    AppendBytes(body, in);
    EXPECT_EQ(
        Send(FUSE_SETATTR, static_cast<uint64_t>(f), body, 1000, 1000).error,
        -EPERM);
  }).join();
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), Path("f")));
  EXPECT_EQ(st.st_size, 4);
}

// A write that does not go through passthrough comes after the kernel's own
// removal, as a passthrough write does: fuse_cache_write_iter
// calls kiocb_modified (fs/fuse/file.c:1518 (Linux v7.3-rc7)), which sends
// the SETATTR that sets nothing for a writer without CAP_FSETID. So the
// write itself, run with CAP_FSETID, removes nothing, whoever sends it, and
// whether or not it carries FUSE_WRITE_KILL_SUIDGID (which the pinned
// libfuse 3.18.2 does not hand over). The path that does not go through
// passthrough stays for a backing the kernel refuses it for (ELOOP).
TEST_F(DirCacheFSTest, FallbackWriteRemovesNoPrivilegesItself) {
  struct Case {
    std::string name;
    uid_t uid;
    gid_t gid;
    uint32_t kill;
    mode_t want;
  };
  Case cases[] = {
      {.name = "outside",
       .uid = 1000,
       .gid = 1000,
       .kill = FUSE_WRITE_KILL_SUIDGID,
       .want = 06666},
      {.name = "member",
       .uid = 1000,
       .gid = 0,
       .kill = FUSE_WRITE_KILL_SUIDGID,
       .want = 06666},
      {.name = "outside_with_cap_fsetid",
       .uid = 1000,
       .gid = 1000,
       .kill = 0,
       .want = 06666},
      {.name = "root", .uid = 0, .gid = 1000, .kill = 0, .want = 06666},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), 06666, 0));
  }
  auto restore_groups = WithThreadGroups({1000});
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    auto [open, fh] = Open(f, O_WRONLY);
    ASSERT_EQ(open.error, 0);
    EXPECT_EQ(Write(f, fh, "x", 0, c.uid, c.gid, c.kill).error, 0);
    EXPECT_EQ(Release(f, fh).error, 0);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & 07777, c.want);
    auto [ga, attr] = Getattr(f);
    ASSERT_EQ(ga.error, 0);
    EXPECT_EQ(attr.mode & 07777, c.want);
  }
}

// Every file gets passthrough, whatever its mode, from an open, a create or
// an O_TMPFILE: the kernel's SETATTR before a passthrough write
// removes setuid and setgid (EmptySetattrOfAFileOpenForWriting...), so no
// mode needs dcfs's own write path.
TEST_F(DirCacheFSTest, PassthroughForEveryMode) {
  struct Case {
    std::string name;
    mode_t mode;
  };
  Case cases[] = {
      {.name = "suid_sgid", .mode = 06666},
      {.name = "suid_sgid_gx", .mode = 06676},
      {.name = "sgid", .mode = 02666},
      {.name = "suid", .mode = 04666},
      {.name = "plain", .mode = 0666},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), c.mode, 0));
  }
  Start();
  Passthrough().enabled = true;
  auto backing_id_of = [](const Reply &reply) {
    struct fuse_open_out out{};
    EXPECT_GE(reply.payload.size(), sizeof(out));
    std::memcpy(&out, reply.payload.data(), sizeof(out));
    return out.backing_id;
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    auto [ro, ro_fh] = Open(f, O_RDONLY);
    auto [rw, rw_fh] = Open(f, O_WRONLY);
    ASSERT_EQ(ro.error, 0);
    ASSERT_EQ(rw.error, 0);
    EXPECT_GT(backing_id_of(ro), 0);
    EXPECT_EQ(backing_id_of(rw), backing_id_of(ro));
    EXPECT_EQ(Release(f, ro_fh).error, 0);
    EXPECT_EQ(Release(f, rw_fh).error, 0);
  }

  Created created = Create(kRootInode, "new", O_RDWR, 06666);
  ASSERT_EQ(created.reply.error, 0);
  EXPECT_GT(created.backing_id, 0);
  EXPECT_EQ(Release(created.id, created.fh).error, 0);

  Created tmpfile = Tmpfile(kRootInode, O_RDWR, 06666);
  ASSERT_EQ(tmpfile.reply.error, 0);
  EXPECT_GT(tmpfile.backing_id, 0);
  EXPECT_EQ(Release(tmpfile.id, tmpfile.fh).error, 0);
}

// A FUSE_MKDIR body for a 0755 directory `name`.
std::string MkdirBody(std::string_view name) {
  struct fuse_mkdir_in in = {};
  in.mode = 0755;
  std::string body;
  AppendBytes(body, in);
  body.append(name);
  body.push_back('\0');
  return body;
}

// Step 25.9b: the credential switch's setgroups fails (EPERM, as in a user
// namespace whose setgroups is denied). The request fails with it before any
// syscall as the caller, the thread is root again (fsgid, set before the
// groups, too), and the process goes on: the next switch works.
TEST_F(DirCacheFSTest, SwitchWhoseSetgroupsFailsFailsTheRequestAsRoot) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("pub"), 0777), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("pub"), 0777, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId pub, Id("pub"));
  std::vector<gid_t> groups = ThreadGroups();

  Setgroups() = {.fail_at = 1, .err = EPERM};
  Reply refused = Send(FUSE_MKDIR, pub, MkdirBody("d"), 1000, 1000);
  Setgroups() = {};
  EXPECT_EQ(refused.error, -EPERM);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("pub/d")).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(syscalls::fsuid(), 0u);
  EXPECT_EQ(syscalls::fsgid(), 0u);
  EXPECT_EQ(ThreadGroups(), groups);

  EXPECT_EQ(Send(FUSE_MKDIR, pub, MkdirBody("d"), 1000, 1000).error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), Path("pub/d")));
  EXPECT_EQ(st.st_uid, 1000u);
}

// A switch's restore that cannot put root's credentials back ends the
// process at once ("the calling thread itself is now poison because it's
// running as the wrong user, and must not touch the backing again": russ,
// 2026-12-17), which backing_fault_test checks for its exit status, its log
// line and its static destructors. Here the daemon, serving a MKDIR of a
// caller other than root in a forked child, loses its restore: the child
// exits with kMountExitFailure at once, serving nothing more, and the next
// start, in the test's process, finds the cache as a crash leaves it: the
// clean-shutdown flag unset and the MKDIR's parent dirty, which it recovers.
// Its own target (dir_cache_fs_failed_restore_test).
class FailedRestoreTest : public DirCacheFSTest {
 protected:
  // Without DCFS_FAILED_RESTORE the setfsuid and setfsgid wrappers' counters
  // are optional (kRestoreWrapperScope), so a test that never fires them
  // would pass: these tests run only where they are required.
  void SetUp() override {
#ifndef DCFS_FAILED_RESTORE
    FAIL() << "FailedRestoreTest needs DCFS_FAILED_RESTORE (the local_defines "
              "of //dcfs:dir_cache_fs_failed_restore_test), which makes the "
              "setfsuid and setfsgid counters required; this binary has not "
              "got it";
#endif
    DirCacheFSTest::SetUp();
  }

  // The caller of the request whose restore fails: not root.
  static constexpr uid_t kCallerUid = 1000;
  static constexpr gid_t kCallerGid = 1000;

  // Runs the daemon in a forked child, which serves a MKDIR by kCallerUid and
  // kCallerGid whose restore `fail_restore` arms to fail, and must exit with
  // kMountExitFailure inside it. Then this process plays the next start over
  // the same cache.
  void RunUntilItExitsThenRestart(absl::FunctionRef<void()> fail_restore) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("pub"), 0777), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("pub"), 0777, 0), IsOk());
    ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
    if (child == 0) {
      Serve(fail_restore);
      // Not reached: the restore's failure ended the process.
      syscalls::_exit(kServedOn);
    }
    int wait_status = -1;
    ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOkAndHolds(child));
    ASSERT_TRUE(WIFEXITED(wait_status)) << wait_status;
    EXPECT_EQ(WEXITSTATUS(wait_status), kMountExitFailure);
    RestartOverTheDeadCache();
  }

 private:
  // The exit status of a child that went on serving.
  static constexpr int kServedOn = 42;

  // The exit status of a child whose restore failed but whose flush found no
  // log line saying so: not kMountExitFailure, so the parent can tell the
  // exit it expects from any other (an ASan report exits 1).
  static constexpr int kNoRestoreLogLine = 44;

  // Sees the log line that says why the process ends, and ends the process
  // with kNoRestoreLogLine at the flush that follows if it never came.
  class RestoreLogSeen final : public absl::LogSink {
   public:
    RestoreLogSeen() { absl::AddLogSink(this); }
    RestoreLogSeen(const RestoreLogSeen &) = delete;
    RestoreLogSeen &operator=(const RestoreLogSeen &) = delete;
    RestoreLogSeen(RestoreLogSeen &&) = delete;
    RestoreLogSeen &operator=(RestoreLogSeen &&) = delete;
    ~RestoreLogSeen() override { absl::RemoveLogSink(this); }
    void Send(const absl::LogEntry &entry) override {
      if (absl::StrContains(entry.text_message(),
                            "cannot restore root's filesystem credentials")) {
        seen_ = true;
      }
    }
    void Flush() override {
      if (!seen_) syscalls::_exit(kNoRestoreLogLine);
    }

   private:
    bool seen_ = false;
  };

  void Serve(absl::FunctionRef<void()> fail_restore) {
    RestoreLogSeen log_seen;
    Start();
    ASSERT_OK_AND_ASSIGN(InodeId pub, Id("pub"));
    ASSERT_THAT(List(pub, false), IsOk());
    ASSERT_THAT(SetCleanShutdown(db_, false), IsOk());  // A running daemon.
    QueueRequest(FUSE_MKDIR, pub, MkdirBody("d"), kCallerUid, kCallerGid);
    QueueDeviceGone();
    SessionLoop &loop = LoopFor(se_);
    fail_restore();
    loop.Run().IgnoreError();
  }

  // This process as the next start over the cache the child left.
  void RestartOverTheDeadCache() {
    ASSERT_NO_FATAL_FAILURE(OpenCache());
    ASSERT_OK_AND_ASSIGN(LookupResult pub,
                         CachedLookup(ctx_, kRootInode, "pub"));
    ASSERT_EQ(pub.kind, LookupResult::Kind::kFound);
    EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
    EXPECT_THAT(Dirty(), Contains(pub.id));
    EXPECT_THAT(ChildrenComplete(ctx_, pub.id), IsOkAndHolds(true));

    // The next start recovers it: pub's listing is forgotten (at the
    // probe's end), and read again at once, from the backing (Startup's
    // re-read).
    ListedAtTheProbesEnd at_probe(pub.id);
    observers_->Add(&at_probe);
    ASSERT_THAT(Restart("boot"), IsOk());
    observers_->Remove(&at_probe);
    EXPECT_THAT(at_probe.listed, ::testing::Optional(false));
    EXPECT_THAT(ChildrenComplete(ctx_, pub.id), IsOkAndHolds(true));
  }
};

// setgroups ENOMEM: the kernel could not allocate the list. The mkdirat's
// switch is the first setgroups, its restore the second.
TEST_F(FailedRestoreTest, AFailedSetgroupsRestoreEndsTheProcess) {
  RunUntilItExitsThenRestart(
      [] { Setgroups() = {.fail_at = 2, .err = ENOMEM}; });
}

// setfsuid(0) does not take; the thread stays at the caller's fsuid. The
// mkdirat's switch is the first setfsuid, its restore the second.
TEST_F(FailedRestoreTest, AFailedSetfsuidRestoreEndsTheProcess) {
  RunUntilItExitsThenRestart([] { Setfsuid() = {.fail_at = 2, .err = EPERM}; });
}

// setfsgid(0) does not take; the thread stays at the caller's fsgid. The
// mkdirat's switch is the first setfsgid, its restore the second.
TEST_F(FailedRestoreTest, AFailedSetfsgidRestoreEndsTheProcess) {
  RunUntilItExitsThenRestart([] { Setfsgid() = {.fail_at = 2, .err = EPERM}; });
}

// A RELEASE says whether the open it ends could write (the lifetime model's
// argument of kReleased): 1 for a writable open, 0 for a read-only one, both
// when other opens remain and when it is the file's last.
TEST_F(DirCacheFSTest, ReleaseReportsWhetherTheOpenCouldWrite) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  auto [rw, rw_fh] = Open(f, O_RDWR);
  auto [last, last_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(last.error, 0);

  LifetimeSteps steps;
  ctx_.events = &steps;
  EXPECT_EQ(Release(f, ro_fh).error, 0);    // others remain
  EXPECT_EQ(Release(f, rw_fh).error, 0);    // others remain
  EXPECT_EQ(Release(f, last_fh).error, 0);  // the last, read-only
  auto [again, again_fh] = Open(f, O_RDWR);
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(Release(f, again_fh).error, 0);  // the last, writable
  ctx_.events = &NoProtocolEvents();
  std::vector<uint64_t> released;
  for (const auto &[step, arg] : steps.steps) {
    if (step == LifetimeStep::kReleased) released.push_back(arg);
  }
  EXPECT_THAT(released, ElementsAre(0u, 1u, 0u, 1u));
}

// --- 8.2c: survivors of the second mutation sweep ------------------------

// A setattr's phase 3, like a copy_file_range's, reads the attributes in
// flight, then Ends. Every statx of the request records what is in flight:
// phase 3's, the request's last, finds the setattr's own mutation.
TEST_F(DirCacheFSTest, SetattrReadsItsAttributesInFlightThenEnds) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  std::vector<size_t> in_flight;
  auto observe = std::make_shared<absl::AnyInvocable<void()>>();
  *observe = [&, observe] {
    in_flight.push_back(ctx_.fills.inflight.size());
    StatxHook() = [observe] { (*observe)(); };
  };
  StatxHook() = [observe] { (*observe)(); };
  EXPECT_EQ(Chmod(f, S_IFREG | 0600).error, 0);
  ASSERT_FALSE(in_flight.empty()) << "the hook did not run";
  EXPECT_EQ(in_flight.back(), 1u) << "the setattr's mutation was not in "
                                     "flight when its phase 3 read the "
                                     "attributes";
  EXPECT_THAT(ctx_.fills.inflight, IsEmpty()) << "the setattr did not End";
  EXPECT_EQ(in_flight_at_reply_, 0u) << "the setattr replied before its End";
}

// Counts one kind of ProtocolEvents::BackingCall.
class CountBackingCalls final : public ProtocolEvents {
 public:
  explicit CountBackingCalls(std::string_view what) : what_(what) {}
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*site*/) override {
    if (what == what_) ++count;
  }
  int count = 0;

 private:
  std::string what_;
};

// The statx calls of a request, by whether a mutation was in flight (the
// request's own: the fixture runs one at a time); with `fail_at`, the
// in-flight one of that number fails with EIO. Installed as StatxHook
// until destroyed.
class InFlightStatx {
 public:
  InFlightStatx(const Context &ctx, int fail_at)
      : ctx_(ctx), fail_at_(fail_at) {
    Install();
  }
  ~InFlightStatx() { StatxHook() = {}; }
  InFlightStatx(const InFlightStatx &) = delete;
  InFlightStatx &operator=(const InFlightStatx &) = delete;
  InFlightStatx(InFlightStatx &&) = delete;
  InFlightStatx &operator=(InFlightStatx &&) = delete;

  int in_flight() const { return in_flight_; }
  // The calls made with none in flight after the failed one.
  int after_failure() const { return after_failure_; }

 private:
  void Install() {
    StatxHook() = [this] { Observe(); };
  }
  void Observe() {
    if (ctx_.fills.inflight.empty()) {
      if (failed_) ++after_failure_;
    } else if (++in_flight_ == fail_at_) {
      StatxFailure() = EIO;
      failed_ = true;
    }
    Install();
  }

  const Context &ctx_;
  const int fail_at_;
  int in_flight_ = 0;
  int after_failure_ = 0;
  bool failed_ = false;
};

// A truncate of a file open for writing whose security.capability is held
// absent: phase 1 keeps the absent record and forgets nothing, so phase 3
// has nothing to record (AttrChangePhase3's quiet branch, no transaction,
// no xattr read back) and only reads the attributes, for the reply. If that
// read fails, the reply comes from a fresh read after the mutation's End
// (EntryAfterPhase2's fallback), and the mutation has Ended
// (formal/dcfs.tla's GuardsBalanced).
TEST_F(DirCacheFSTest, AQuietPhase3WhoseStatxFailsRepliesFromAFreshRead) {
  WriteFile(Path("f"), "data");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
  auto set_size = [&](uint64_t size) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE;
    in.size = size;
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
    struct fuse_attr_out out{};
    if (reply.error == 0 && reply.payload.size() >= sizeof(out)) {
      std::memcpy(&out, reply.payload.data(), sizeof(out));
    }
    return std::make_pair(reply, out.attr);
  };
  // The statx calls a truncate makes with its mutation in flight: phase
  // 3's is the last of them.
  int in_flight_calls = 0;
  {
    InFlightStatx counted(ctx_, /*fail_at=*/0);
    ASSERT_EQ(set_size(2).first.error, 0);
    in_flight_calls = counted.in_flight();
  }
  ASSERT_GT(in_flight_calls, 0);

  InFlightStatx failing(ctx_, in_flight_calls);
  // The xattr reads of phase 3 (ReadPhase3Xattr): none, as phase
  // 1 forgot nothing, which is what sends phase 3 down the quiet branch.
  CountBackingCalls xattr_reads("XattrOf");
  observers_->Add(&xattr_reads);
  auto [reply, attr] = set_size(1);
  observers_->Remove(&xattr_reads);
  EXPECT_EQ(xattr_reads.count, 0) << "phase 3 read an xattr back";
  EXPECT_THAT(GetXattr(ctx_, f, "security.capability"),
              StatusIs(absl::StatusCode::kNotFound))
      << "the absent capability was not kept";
  EXPECT_EQ(reply.error, 0);
  EXPECT_EQ(failing.in_flight(), in_flight_calls);
  EXPECT_GT(failing.after_failure(), 0)
      << "the reply did not read the attributes afresh";
  EXPECT_EQ(attr.size, 1u);
  EXPECT_THAT(ctx_.fills.inflight, IsEmpty()) << "the truncate did not End";
  EXPECT_EQ(in_flight_at_reply_, 0u) << "the truncate replied before its End";
  EXPECT_EQ(Release(f, fh).error, 0);
}

// The FORGET reconciliation of a written file whose attributes it would
// record unchanged is quiet and marks nothing dirty: the compare
// reads the cached times, CachedAttr::times.
TEST_F(DirCacheFSTest, AnUnchangedWrittenFilesLastForgetMarksNothingDirty) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(SyncBacking(ctx_), IsOk());
  WarningCapture capture;
  Forget(f, 1);
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
  EXPECT_THAT(Dirty(), Not(Contains(f)));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
}

// The reconciliation at a written file's last FORGET reports nothing when it
// goes well, and nothing when the row is already gone (invalidated meanwhile).
TEST_F(DirCacheFSTest, ForgetReconciliationsAreQuiet) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  InodeId ids[2];
  for (int i = 0; i < 2; ++i) {
    auto [lookup, entry] = Lookup(kRootInode, i == 0 ? "f" : "g");
    ASSERT_EQ(lookup.error, 0);
    ids[i] = static_cast<InodeId>(entry.nodeid);
    auto [open, fh] = Open(ids[i], O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(ids[i], fh).error, 0);
  }
  ASSERT_THAT(SyncBacking(ctx_), IsOk());

  // f's attributes changed behind the mapping: reconciled and recorded.
  AppendToFile(Path("f"), "stored");
  {
    WarningCapture capture;
    Forget(ids[0], 1);
    EXPECT_THAT(capture.lines, testing::IsEmpty())
        << absl::StrJoin(capture.lines, "\n");
  }
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, ids[0]));
  EXPECT_EQ(attr.st.st_size, 6);

  // g's row went: "gone already", not worth a warning.
  ASSERT_THAT(DeleteInode(ctx_, ids[1]), IsOk());
  {
    WarningCapture capture;
    Forget(ids[1], 1);
    EXPECT_THAT(capture.lines, testing::IsEmpty())
        << absl::StrJoin(capture.lines, "\n");
  }
}

// The open's reply carries the passthrough backing id the kernel granted
// (libfuse's fuse_reply_open), none when it refused; a second open of the
// file shares it and the last release closes it, once.
TEST_F(DirCacheFSTest, OpenRepliesWithTheGrantedBackingIdAndReleaseClosesIt) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto backing_id_of = [](const Reply &reply) {
    struct fuse_open_out out{};
    EXPECT_GE(reply.payload.size(), sizeof(out));
    std::memcpy(&out, reply.payload.data(), sizeof(out));
    return out.backing_id;
  };

  // Refused (the harness's own libfuse call fails): the fallback, no id.
  auto [refused, refused_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(refused.error, 0);
  EXPECT_EQ(backing_id_of(refused), 0);
  ASSERT_EQ(Release(f, refused_fh).error, 0);

  Passthrough().enabled = true;
  auto [first, first_fh] = Open(f, O_RDONLY);
  auto [second, second_fh] = Open(f, O_RDWR);
  ASSERT_EQ(first.error, 0);
  ASSERT_EQ(second.error, 0);
  const int id = backing_id_of(first);
  EXPECT_GT(id, 0);
  EXPECT_EQ(backing_id_of(second), id);  // The shared one.
  ASSERT_EQ(Release(f, first_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, testing::IsEmpty());
  ASSERT_EQ(Release(f, second_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(id));
}

// An out-of-band change (unsupported: docs/design.md, "Out-of-band change
// detection"; row F3013): a hard link made behind dcfs to a file an open
// holds. In-band a CREATE never names an existing object (Create's comment
// cites the kernel). A CREATE without O_EXCL of the link's name warns once
// and joins the open as an OPEN does, leaving it intact: one shared backing
// file counting both opens, with the one passthrough registration, which
// the reply carries and the last release, not the first, closes. The
// release of the open that made the shared file comes first, and the
// create's open still writes through it.
TEST_F(DirCacheFSTest, AnOutOfBandLinksCreateJoinsTheOpenFile) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  auto [reader, reader_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(reader.error, 0);
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  ASSERT_EQ(Passthrough().asked, 1);
  int registered = Passthrough().next_id - 1;

  Created created;
  {
    WarningCapture capture;
    created = Create(kRootInode, "g", O_RDWR | O_CREAT);
    EXPECT_THAT(capture.lines,
                Contains(HasSubstr(absl::StrCat(
                             "inode ", f,
                             ": out-of-band change on the backing filesystem "
                             "(unsupported): the created name g in directory "
                             "1 is a link, made behind dcfs, to a file dcfs "
                             "has open; joining its opens")))
                    .Times(1));
  }
  ASSERT_EQ(created.reply.error, 0);
  EXPECT_EQ(created.id, f);
  EXPECT_EQ(created.backing_id, registered);
  EXPECT_EQ(Passthrough().asked, 1) << "no registration of its own";
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(2, 1));

  ASSERT_EQ(Release(f, reader_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, IsEmpty());
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(1, 1));
  EXPECT_EQ(Write(f, created.fh, "x", 0).error, 0);
  ASSERT_EQ(Release(f, created.fh).error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(registered));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_EQ(ReadWholeFile(Path("f")), "x");
}

// ... and joins it as a writable OPEN does when the shared backing file
// is read-only (an append-only file, which dcfs's O_RDWR open of it may
// not write: MakeBackingFile's fallback): a descriptor of the create's
// mode (O_APPEND) becomes the inode's write descriptor, through which dcfs
// serves the writes the kernel does not pass through (here every one: no
// passthrough). If that descriptor cannot be had (its reopen fails), the
// create fails after its record (EEXIST, CreatedButNotCompleted) having
// counted nothing, and the other open goes on.
TEST_F(DirCacheFSTest, AnOutOfBandLinksCreateWritesAnAppendOnlyOpenFile) {
  WriteFile(Path("f"));
  // Before the flag: the kernel refuses a link of an append-only file
  // (fs/namei.c:vfs_link, Linux v7.3-rc7).
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  int append_only = flags | FS_APPEND_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &append_only), IsOk());
  // The test directory's removal needs the flag gone.
  absl::Cleanup unflag = [&] {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  };
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [reader, reader_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(reader.error, 0);

  WriteReopenFailure() = EMFILE;
  EXPECT_EQ(Create(kRootInode, "g", O_WRONLY | O_APPEND | O_CREAT).reply.error,
            -EEXIST);
  EXPECT_EQ(WriteReopenFailure(), 0) << "the reopen was tried";
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(1, 0));
  EXPECT_FALSE(ctx_.open_for_write->contains(f));

  Created created = Create(kRootInode, "g", O_WRONLY | O_APPEND | O_CREAT);
  ASSERT_EQ(created.reply.error, 0);
  EXPECT_EQ(Write(f, created.fh, "x", 0).error, 0);
  EXPECT_EQ(Release(f, created.fh).error, 0);
  EXPECT_EQ(Release(f, reader_fh).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("f")), "x");
}

// The same out-of-band link's CREATE failing after it recorded the object
// (here a writable one whose phase 1, BeginWriting, the cache refuses: the
// reply is EEXIST) gives back only what it took: the other open keeps its
// shared backing file, its passthrough registration, its hold and the
// hold's held_inodes row, and its release ends them.
TEST_F(DirCacheFSTest, AnOutOfBandLinksFailedCreateLeavesTheOpenFile) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  auto [reader, reader_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(reader.error, 0);
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  int registered = Passthrough().next_id - 1;
  // BeginWriting is the only writer of an unknown xattr row here.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_unknown BEFORE INSERT ON "
                       "xattrs WHEN NEW.state = 'unknown' "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());

  EXPECT_EQ(Create(kRootInode, "g", O_RDWR | O_CREAT).reply.error, -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_unknown"), IsOk());
  EXPECT_EQ(Passthrough().asked, 1) << "no registration of its own";
  EXPECT_THAT(Passthrough().closed, IsEmpty());
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(1, 0));
  EXPECT_TRUE(ctx_.open_files->contains(f)) << "the reader's hold";
  EXPECT_FALSE(ctx_.open_for_write->contains(f));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));

  EXPECT_EQ(Release(f, reader_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(registered));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A writable OPEN whose phase 1 fails (WritableOpenWhosePhase1FailsIsUndone)
// gives back its hold with no read of its held_inodes row
// (GiveBackFailedOpen's HoldRow::kNotWritten: a writable open writes none,
// and its phase 1 rolled back). Here the table is away from the cold open
// on, so phase 1 fails, and a read of the row would fail too and keep the
// hold, with no open, as a failed last release's record does.
TEST_F(DirCacheFSTest, WritableOpenWhosePhase1FailsReadsNoHeldRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  // The table's absence fails the request end's checks too: recorded.
  checker_->RecordViolations(true);
  OpenByHandleHook() = [&] {
    ASSERT_THAT(db_.Exec("ALTER TABLE held_inodes RENAME TO held_aside"),
                IsOk());
  };
  {
    WarningCapture capture;
    EXPECT_NE(Open(f, O_RDWR).first.error, 0);
    EXPECT_THAT(capture.lines,
                Not(Contains(HasSubstr("could not end the hold of inode"))));
  }
  ASSERT_THAT(db_.Exec("ALTER TABLE held_aside RENAME TO held_inodes"), IsOk());
  EXPECT_FALSE(ctx_.open_files->contains(f)) << "the hold it took is gone";
  auto [again, again_fh] = Open(f, O_RDWR);
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(Release(f, again_fh).error, 0);
  EXPECT_FALSE(ctx_.open_files->contains(f));
}

// The lines DirCacheFS logs about passthrough while it lives, at any severity.
class PassthroughLog : public absl::LogSink {
 public:
  PassthroughLog() { absl::AddLogSink(this); }
  PassthroughLog(const PassthroughLog &) = delete;
  PassthroughLog &operator=(const PassthroughLog &) = delete;
  PassthroughLog(PassthroughLog &&) = delete;
  PassthroughLog &operator=(PassthroughLog &&) = delete;
  ~PassthroughLog() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (absl::StrContains(entry.text_message(), "passthrough")) {
      lines.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
};

// A connection the kernel left passthrough off for refuses its first backing
// registration with EPERM (fs/fuse/backing.c:fuse_backing_open, Linux
// v7.3-rc7, for a daemon that holds CAP_SYS_ADMIN): dcfs says so once and
// asks no more, whatever the file, and every open is served by dcfs.
TEST_F(DirCacheFSTest, PassthroughOffIsLoggedOnceAndNotAskedForAgain) {
  for (std::string_view name : {"f", "g", "h"}) WriteFile(Path(name));
  Start();
  Passthrough().enabled = true;
  Passthrough().refuse_errno = EPERM;
  PassthroughLog log;
  for (std::string_view name : {"f", "g", "h"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(InodeId id, Id(name));
    auto [open, fh] = Open(id, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    struct fuse_open_out out{};
    ASSERT_GE(open.payload.size(), sizeof(out));
    std::memcpy(&out, open.payload.data(), sizeof(out));
    EXPECT_EQ(out.backing_id, 0);
    EXPECT_EQ(Release(id, fh).error, 0);
  }
  // chosen: an ordinary file's mode.
  constexpr mode_t kNewFileMode = 0644;
  Created created = Create(kRootInode, "new", O_RDWR, kNewFileMode);
  ASSERT_EQ(created.reply.error, 0);
  EXPECT_EQ(created.backing_id, 0);
  EXPECT_EQ(Release(created.id, created.fh).error, 0);
  EXPECT_EQ(Passthrough().asked, 1);
  EXPECT_THAT(log.lines, ElementsAre(HasSubstr("the kernel left FUSE "
                                               "passthrough off for this "
                                               "connection")));
}

// A backing file the kernel refuses alone (ELOOP: its filesystem is stacked
// at or above the declared depth) is served by dcfs; the next file is still
// asked for, and the refusal is logged once, not per file.
TEST_F(DirCacheFSTest, ATooDeepBackingFileIsRefusedPerFileAndLoggedOnce) {
  for (std::string_view name : {"f", "g", "h"}) WriteFile(Path(name));
  Start();
  Passthrough().enabled = true;
  Passthrough().refuse_errno = ELOOP;
  PassthroughLog log;
  auto backing_id_of_open = [&](std::string_view name) {
    absl::StatusOr<InodeId> id = Id(name);
    EXPECT_THAT(id, IsOk());
    auto [open, fh] = Open(*id, O_RDONLY);
    EXPECT_EQ(open.error, 0);
    struct fuse_open_out out{};
    EXPECT_GE(open.payload.size(), sizeof(out));
    std::memcpy(&out, open.payload.data(), sizeof(out));
    EXPECT_EQ(Release(*id, fh).error, 0);
    return out.backing_id;
  };
  EXPECT_EQ(backing_id_of_open("f"), 0);
  EXPECT_EQ(backing_id_of_open("g"), 0);
  Passthrough().refuse_errno = 0;
  EXPECT_GT(backing_id_of_open("h"), 0);
  EXPECT_EQ(Passthrough().asked, 3);
  EXPECT_THAT(log.lines,
              ElementsAre(HasSubstr("the kernel refused passthrough for a "
                                    "backing file stacked too deep")));
}

// A passthrough id that cannot be closed at the last release is reported;
// one that closes is not.
TEST_F(DirCacheFSTest, ReleaseReportsAFailedPassthroughClose) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  for (bool fails : {false, true}) {
    Passthrough().close_fails = fails;
    auto [open, fh] = Open(f, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    WarningCapture capture;
    EXPECT_EQ(Release(f, fh).error, 0);
    if (fails) {
      EXPECT_THAT(capture.lines,
                  ElementsAre(HasSubstr("Release: closing "
                                        "passthrough backing id")));
    } else {
      EXPECT_THAT(capture.lines, testing::IsEmpty())
          << absl::StrJoin(capture.lines, "\n");
    }
  }
}

// The last writable release reads the attributes from the shared fd and
// records nothing; a failure of that read is logged and skips none of the
// release's teardown (the 2a4f672 regression: a failure returned before
// the refs dropped leaked the fd and the passthrough registration). Its
// statx is the release's first.
TEST_F(DirCacheFSTest, AFailedReadAtTheLastWritableReleaseLeaksNothing) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  struct fuse_open_out out{};
  ASSERT_GE(open.payload.size(), sizeof(out));
  std::memcpy(&out, open.payload.data(), sizeof(out));
  ASSERT_GT(out.backing_id, 0);
  ASSERT_TRUE(Book()->SharedFileOf(f).has_value());
  WarningCapture capture;
  StatxFailure() = EIO;

  EXPECT_EQ(Release(f, fh).error, 0);

  EXPECT_THAT(capture.lines,
              Contains(HasSubstr(absl::StrCat(
                  "Release: could not read the attributes of inode ", f))));
  EXPECT_THAT(Passthrough().closed, ElementsAre(out.backing_id));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_FALSE(Book()->SharedFileOf(f).has_value())
      << "the shared backing fd is torn down";
  EXPECT_EQ(Getattr(f).first.error, 0);
}

// An open that fails after the passthrough id was granted gives it back (a
// cold open: nothing else uses it) and keeps it when the failing open is
// one of several (a shared one: an earlier open still depends on it, and on
// the BackingFile).
TEST_F(DirCacheFSTest, FailedOpensGiveBackThePassthroughIdOnlyWhenTheyOwnIt) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  OutOfBand(f);

  // Cold: the shared fd falls back to read-only, the writable check fails
  // (EPERM), and the id granted for it is closed again.
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  EXPECT_THAT(Passthrough().closed, ElementsAre(100));
  EXPECT_FALSE(fs_->HasOpenFiles(f));

  // Shared: a read-only open is outstanding; a failing writable one leaves
  // its id and its BackingFile alone.
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  EXPECT_THAT(Passthrough().closed, ElementsAre(100));  // Still just the first.
  EXPECT_TRUE(fs_->HasOpenFiles(f));
  EXPECT_EQ(Release(f, ro_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(100, 101));
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
}

// A failing open whose passthrough id cannot be given back logs that once,
// at ERROR, and still answers with the open's own error: the close is an
// undo, not the open's outcome. (The ReopenToWrite failure of a cold
// writable open on an immutable file, as above.)
TEST_F(DirCacheFSTest, AnOpensUndoThatCannotCloseItsIdLogsAndKeepsTheError) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  Passthrough().close_fails = true;
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  OutOfBand(f);
  WarningCapture capture;

  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);

  EXPECT_THAT(Passthrough().closed, ElementsAre(100));
  EXPECT_THAT(capture.errors,
              ElementsAre(HasSubstr("closing passthrough backing id 100")));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
}

// A writable open whose phase 1 fails gives its passthrough id back too.
TEST_F(DirCacheFSTest, WritableOpenWhosePhase1FailsClosesItsPassthroughId) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  OpenByHandleHook() = [&] {
    ASSERT_THAT(db_.Exec("PRAGMA query_only = 1"), IsOk());
  };
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 0"), IsOk());
  EXPECT_NE(open.error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(100));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
}

// A setxattr the backing filesystem accepts is recorded in the cache as
// stored, right away, with the attributes refreshed for its ctime: no
// backing read is needed to answer for it.
TEST_F(DirCacheFSTest, SetxattrRecordsWhatTheBackingFilesystemStored) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f));
  ASSERT_TRUE(before.valid);
  ASSERT_EQ(Setxattr(f, "user.k", "v").error, 0);
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(testing::Optional(std::string("v"))));
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, f));
  EXPECT_TRUE(after.valid);
  EXPECT_THAT(Dirty(), Contains(f));  // Until a sync point covers it.
}

// A getxattr of a value the cache does not know reads it whole (one sizing,
// one read), records it, and answers the client from the cache with the size
// the client offered: the length for size 0, ERANGE for room too small, as
// natively. A second request does not reach the backing.
TEST_F(DirCacheFSTest, GetxattrOfAnUnknownValueFillsTheCacheAndAnswersFromIt) {
  WriteFile(Path("f"));
  uint8_t v[] = {'v', 'w'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(ForgetXattr(ctx_, f, "user.k"), IsOk());

  Calls() = XattrCalls();
  EXPECT_EQ(Getxattr(f, "user.k", 1).error, -ERANGE);
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u, 2u));
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(::testing::Optional(std::string("vw"))));
  Calls() = XattrCalls();
  EXPECT_EQ(XattrSizeIn(Getxattr(f, "user.k")), 2u);
  EXPECT_EQ(Getxattr(f, "user.k", 2).payload, "vw");
  EXPECT_THAT(Calls().getxattr, ::testing::IsEmpty());
}

// A refresh that races a writer (the value grew between its sizing and its
// read: ERANGE) leaves the name unknown and passes the client's own request
// through to the backing once, with the client's size; the answer is the
// backing's, as the same two calls on the backing itself give.
TEST_F(DirCacheFSTest, GetxattrWhoseRefreshRacesPassesTheClientThrough) {
  WriteFile(Path("f"));
  WriteFile(Path("native"));
  uint8_t small[] = {'v'};
  uint8_t grown[] = {'v', 'v'};
  for (const char *file : {"f", "native"}) {
    ASSERT_THAT(BackingSetxattr(Path(file), "user.k", small, 0), IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(ForgetXattr(ctx_, f, "user.k"), IsOk());
  GetxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.k", grown, 0), IsOk());
  };

  Calls() = XattrCalls();
  EXPECT_EQ(Getxattr(f, "user.k", 1).error, -ERANGE);
  EXPECT_FALSE(GetxattrSizedHook()) << "the hook did not run";
  // The refresh's sizing and read, then the client's request once.
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u, 1u, 1u));
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(::testing::Eq(std::nullopt)));

  // The backing alone, the same sequence.
  std::string native = Path("native");
  ASSERT_THAT(BackingGetxattr(native, "user.k", nullptr, 0), IsOkAndHolds(1u));
  ASSERT_THAT(BackingSetxattr(native, "user.k", grown, 0), IsOk());
  char buf[1];
  EXPECT_EQ(StatusToErrno(BackingGetxattr(native, "user.k", buf, 1).status()),
            ERANGE);
}

// A listxattr of a set the cache does not know reads it whole, records it,
// and answers from the cache with the client's size; a second request does
// not reach the backing.
TEST_F(DirCacheFSTest, ListxattrOfAnUnknownSetFillsTheCacheAndAnswersFromIt) {
  WriteFile(Path("f"));
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", v, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());

  Calls() = XattrCalls();
  std::string_view names("user.a\0", sizeof("user.a"));
  EXPECT_EQ(Listxattr(f, names.size() - 1).error, -ERANGE);
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, names.size()));
  EXPECT_THAT(ListXattrs(ctx_, f),
              IsOkAndHolds(::testing::Optional(ElementsAre("user.a"))));
  Calls() = XattrCalls();
  EXPECT_EQ(XattrSizeIn(Listxattr(f)), names.size());
  Reply list = Listxattr(f, names.size());
  EXPECT_EQ(list.error, 0);
  EXPECT_EQ(list.payload, names);
  EXPECT_THAT(Calls().listxattr, ::testing::IsEmpty());
  EXPECT_THAT(Calls().getxattr, ::testing::IsEmpty());
}

// As above, for the list: a name added between the refresh's sizing and its
// read is ERANGE to the refresh, which leaves the set unknown and passes the
// client's request through once, with its size.
TEST_F(DirCacheFSTest, ListxattrWhoseRefreshRacesPassesTheClientThrough) {
  WriteFile(Path("f"));
  WriteFile(Path("native"));
  uint8_t v[] = {'v'};
  for (const char *file : {"f", "native"}) {
    ASSERT_THAT(BackingSetxattr(Path(file), "user.a", v, 0), IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  ListxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.b", v, 0), IsOk());
  };

  Calls() = XattrCalls();
  size_t size = sizeof("user.a");
  EXPECT_EQ(Listxattr(f, size).error, -ERANGE);
  EXPECT_FALSE(ListxattrSizedHook()) << "the hook did not run";
  // The refresh's sizing and read, then the client's request once.
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, size, size));
  EXPECT_THAT(Calls().getxattr, ::testing::IsEmpty());
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(::testing::Eq(std::nullopt)));

  // The backing alone, the same sequence.
  std::string native = Path("native");
  ASSERT_THAT(BackingListxattr(native, nullptr, 0), IsOkAndHolds(size));
  ASSERT_THAT(BackingSetxattr(native, "user.b", v, 0), IsOk());
  absl::FixedArray<char> buf(size);
  EXPECT_EQ(StatusToErrno(BackingListxattr(native, buf.data(), size).status()),
            ERANGE);
}

// A removed object's xattrs are read through its descriptor with the
// client's size too, one call each.
TEST_F(DirCacheFSTest, ARemovedObjectsXattrsAreReadWithTheClientsSize) {
  WriteFile(Path("f"));
  uint8_t v[] = {'v', 'w'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", v, 0), IsOk());
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);

  Calls() = XattrCalls();
  EXPECT_EQ(XattrSizeIn(Getxattr(f, "user.k")), 2u);
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u));
  EXPECT_EQ(Getxattr(f, "user.k", 1).error, -ERANGE);
  EXPECT_EQ(Getxattr(f, "user.k", 2).payload, "vw");
  EXPECT_EQ(Getxattr(f, "user.absent", 2).error, -ENODATA);

  Calls() = XattrCalls();
  constexpr size_t kListBytes = sizeof("user.k");  // The name and its NUL.
  EXPECT_EQ(XattrSizeIn(Listxattr(f)), kListBytes);
  EXPECT_EQ(Listxattr(f, kListBytes - 1).error, -ERANGE);
  EXPECT_EQ(Listxattr(f, kListBytes).payload,
            std::string_view("user.k\0", kListBytes));
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, kListBytes - 1, kListBytes));
  EXPECT_THAT(Calls().getxattr, ::testing::IsEmpty());
}

// A caller without CAP_SYS_ADMIN (uid 1000 from this process, whose /proc
// vouches for none) is listed what ext4 lists it: no trusted.* names
// (fs/ext4/xattr_trusted.c:ext4_xattr_trusted_list (Linux v7.3-rc7)). The
// cached set answers both callers with no backing call, the caller's without
// the trusted.* names in the list or its size; so after a refresh. The row's
// type decides: btrfs's leaves them in, an unknown one sends the caller's
// request to the backing as the caller. A removed object is listed by the
// backing, as the caller.
TEST_F(DirCacheFSTest, ACachedListingLeavesOutTrustedNamesAsTheBackingDoes) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  uint8_t v[] = {'v'};
  for (std::string_view file : {"f", "g"}) {
    ASSERT_THAT(BackingSetxattr(Path(file), "user.a", v, 0), IsOk());
    ASSERT_THAT(BackingSetxattr(Path(file), "trusted.a", v, 0), IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  constexpr uid_t kCaller = 1000;
  constexpr size_t kBoth = sizeof("trusted.a") + sizeof("user.a");
  constexpr size_t kUser = sizeof("user.a");
  // The cache knows the set (the lookup read it).
  ASSERT_THAT(
      ListXattrs(ctx_, f),
      IsOkAndHolds(::testing::Optional(ElementsAre("trusted.a", "user.a"))));

  Calls() = XattrCalls();
  EXPECT_EQ(XattrSizeIn(Listxattr(f)), kBoth);
  EXPECT_EQ(Listxattr(f, kBoth).payload,
            std::string_view("trusted.a\0user.a\0", kBoth));
  EXPECT_EQ(XattrSizeIn(Listxattr(f, 0, kCaller)), kUser);
  EXPECT_EQ(Listxattr(f, kUser - 1, kCaller).error, -ERANGE);
  EXPECT_EQ(Listxattr(f, kUser, kCaller).payload,
            std::string_view("user.a\0", kUser));
  EXPECT_THAT(Calls().listxattr, IsEmpty());

  // Unknown: the refresh (its sizing and read, as root), then the cache.
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  Calls() = XattrCalls();
  EXPECT_EQ(XattrSizeIn(Listxattr(f, 0, kCaller)), kUser);
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, kBoth));
  EXPECT_THAT(
      ListXattrs(ctx_, f),
      IsOkAndHolds(::testing::Optional(ElementsAre("trusted.a", "user.a"))));

  // A type that lists trusted.* to anyone: the cache's whole set.
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE filesystems SET fstype = ",
                                    BTRFS_SUPER_MAGIC)),
              IsOk());
  Calls() = XattrCalls();
  EXPECT_EQ(XattrSizeIn(Listxattr(f, 0, kCaller)), kBoth);
  EXPECT_THAT(Calls().listxattr, IsEmpty());
  // A type dcfs does not know: the backing's answer to the caller.
  ASSERT_THAT(db_.Exec("UPDATE filesystems SET fstype = 0"), IsOk());
  EXPECT_EQ(XattrSizeIn(Listxattr(f, 0, kCaller)), kUser);
  EXPECT_EQ(Listxattr(f, kUser - 1, kCaller).error, -ERANGE);
  EXPECT_EQ(XattrSizeIn(Listxattr(f)), kBoth);
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, kUser - 1));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE filesystems SET fstype = ",
                                    EXT4_SUPER_MAGIC)),
              IsOk());

  // Removed: through its descriptor, as the caller.
  auto [lookup, entry] = Lookup(kRootInode, "g");
  ASSERT_EQ(lookup.error, 0);
  InodeId g = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(Unlink(kRootInode, "g").error, 0);
  Calls() = XattrCalls();
  EXPECT_EQ(XattrSizeIn(Listxattr(g, 0, kCaller)), kUser);
  EXPECT_EQ(XattrSizeIn(Listxattr(g)), kBoth);
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, 0u));
}

// A lookup reads the new object's xattrs whole to record them. A writer that
// grows a value between its sizing and its read makes that read ERANGE, which
// a lookup does not answer on the backing: the lookup succeeds and the
// object's xattrs stay unknown, for a client's own request to resolve.
TEST_F(DirCacheFSTest, ALookupWhoseValueGrowsWhileItIsReadLeavesXattrsUnknown) {
  WriteFile(Path("f"));
  uint8_t small[] = {'v'};
  uint8_t grown[] = {'v', 'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", small, 0), IsOk());
  Start();
  GetxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.k", grown, 0), IsOk());
  };
  Calls() = XattrCalls();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  EXPECT_EQ(lookup.error, 0);
  EXPECT_FALSE(GetxattrSizedHook()) << "the hook did not run";
  // One sizing and one read, the last of them ERANGE: no second sizing.
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u, 1u));
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(XattrSizeIn(Getxattr(f, "user.k")), 2u);
}

// As above, for the list: a name added between the sizing and the read.
TEST_F(DirCacheFSTest, ALookupWhoseListGrowsWhileItIsReadLeavesXattrsUnknown) {
  WriteFile(Path("f"));
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", v, 0), IsOk());
  Start();
  ListxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.b", v, 0), IsOk());
  };
  Calls() = XattrCalls();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  EXPECT_EQ(lookup.error, 0);
  EXPECT_FALSE(ListxattrSizedHook()) << "the hook did not run";
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, sizeof("user.a")));
  InodeId f = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(XattrSizeIn(Listxattr(f)), 2 * sizeof("user.a"));
}

// The names of a listxattr answer, whatever order the backing keeps them in.
std::vector<std::string> XattrNamesIn(std::string_view list) {
  std::vector<std::string> names;
  for (std::string_view name : absl::StrSplit(list, '\0')) {
    if (!name.empty()) names.emplace_back(name);
  }
  return names;
}

// A buffer far bigger than any xattr of these tests, for a client that "asks
// again" after a race, or asks big enough in the first place.
constexpr size_t kRoomyXattrBuffer = 64;

// A client whose buffer fits the value that a writer made of it after the
// refresh's sizing gets the value: its own size reaches the backing, not the
// sizing the refresh saw (1), as natively, where a program that offers a big
// enough buffer reads it whatever it was at the sizing.
TEST_F(DirCacheFSTest, GetxattrWhoseRefreshRacesFitsABigEnoughBuffer) {
  WriteFile(Path("f"));
  uint8_t small[] = {'v'};
  uint8_t grown[] = {'v', 'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", small, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(ForgetXattr(ctx_, f, "user.k"), IsOk());
  GetxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.k", grown, 0), IsOk());
  };

  Calls() = XattrCalls();
  Reply reply = Getxattr(f, "user.k", kRoomyXattrBuffer);
  EXPECT_FALSE(GetxattrSizedHook()) << "the hook did not run";
  EXPECT_EQ(reply.error, 0);
  EXPECT_EQ(reply.payload, "vv");
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u, 1u, kRoomyXattrBuffer));
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A client that only asks for the length gets the length the backing has
// after the race, from its own sizing.
TEST_F(DirCacheFSTest, GetxattrWhoseRefreshRacesAnswersALengthRequest) {
  WriteFile(Path("f"));
  uint8_t small[] = {'v'};
  uint8_t grown[] = {'v', 'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", small, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(ForgetXattr(ctx_, f, "user.k"), IsOk());
  GetxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.k", grown, 0), IsOk());
  };

  Calls() = XattrCalls();
  Reply reply = Getxattr(f, "user.k");
  EXPECT_FALSE(GetxattrSizedHook()) << "the hook did not run";
  EXPECT_EQ(XattrSizeIn(reply), sizeof(grown));
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u, 1u, 0u));
}

// As for the value: a big enough buffer gets the whole list after the race.
TEST_F(DirCacheFSTest, ListxattrWhoseRefreshRacesFitsABigEnoughBuffer) {
  WriteFile(Path("f"));
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", v, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  ListxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.b", v, 0), IsOk());
  };

  Calls() = XattrCalls();
  Reply reply = Listxattr(f, kRoomyXattrBuffer);
  EXPECT_FALSE(ListxattrSizedHook()) << "the hook did not run";
  EXPECT_EQ(reply.error, 0);
  EXPECT_THAT(XattrNamesIn(reply.payload),
              UnorderedElementsAre("user.a", "user.b"));
  EXPECT_THAT(Calls().listxattr,
              ElementsAre(0u, sizeof("user.a"), kRoomyXattrBuffer));
  EXPECT_THAT(ListXattrs(ctx_, f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// And a request for the length gets the length of both names.
TEST_F(DirCacheFSTest, ListxattrWhoseRefreshRacesAnswersALengthRequest) {
  WriteFile(Path("f"));
  uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.a", v, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_THAT(MarkXattrsUnknown(ctx_, f), IsOk());
  ListxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.b", v, 0), IsOk());
  };

  Calls() = XattrCalls();
  Reply reply = Listxattr(f);
  EXPECT_FALSE(ListxattrSizedHook()) << "the hook did not run";
  EXPECT_EQ(XattrSizeIn(reply), 2 * sizeof("user.a"));
  EXPECT_THAT(Calls().listxattr, ElementsAre(0u, sizeof("user.a"), 0u));
}

// Linking a closed O_TMPFILE file back into a name (LinkRemoved) reads its
// xattrs whole to record them (RecordRelinked). A value that grows between
// the sizing and the read makes that ERANGE, which a link does not answer on
// the backing: the link succeeds and the xattrs stay unknown until a client's
// own request resolves them.
TEST_F(DirCacheFSTest, ALinkWhoseValueGrowsWhileItIsReadLeavesXattrsUnknown) {
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(tmp.reply.error, 0);
  ASSERT_EQ(Setxattr(tmp.id, "user.k", "v").error, 0);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);  // Closed, no name: retired.
  // The file has no name: the test reaches it by the descriptor DirCacheFS
  // holds on it (a link in /proc/self/fd to "/#<inode> (deleted)": the
  // source's clone, in no mount table, shows from its own root,
  // fs/d_path.c:__prepend_path, Linux v6.18).
  std::string held;
  absl::StatusOr<std::vector<std::string>> fds = ListDirectory("/proc/self/fd");
  ASSERT_THAT(fds, IsOk());
  for (const std::string &fd : *fds) {
    char link[PATH_MAX];
    absl::StatusOr<size_t> length = BackingReadlinkat(
        DirFd::Cwd(), absl::StrCat("/proc/self/fd/", fd), link, sizeof(link));
    if (!length.ok()) continue;  // The listing's own descriptor is gone.
    std::string_view target(link, *length);
    if (absl::StartsWith(target, "/#") &&
        absl::EndsWith(target, " (deleted)")) {
      held = absl::StrCat("/proc/self/fd/", fd);
    }
  }
  ASSERT_FALSE(held.empty()) << "no descriptor on the removed file";
  uint8_t grown[] = {'v', 'v'};
  GetxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(held, "user.k", grown, 0), IsOk());
  };

  Calls() = XattrCalls();
  EXPECT_EQ(Link(tmp.id, kRootInode, "g").error, 0);
  EXPECT_FALSE(GetxattrSizedHook()) << "the hook did not run";
  // One sizing and one read, the last of them ERANGE: no second sizing.
  EXPECT_THAT(Calls().getxattr, ElementsAre(0u, 1u));
  EXPECT_THAT(GetXattr(ctx_, tmp.id, "user.k"),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(ListXattrs(ctx_, tmp.id),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  Reply value = Getxattr(tmp.id, "user.k", kRoomyXattrBuffer);
  EXPECT_EQ(value.error, 0);
  EXPECT_EQ(value.payload, "vv");
}

// A create can carry an xattr: a file made in a directory with a default ACL
// has the access ACL that gives it (system.posix_acl_access). A name added
// between the sizing and the read of its list makes the read ERANGE, which a
// create does not answer on the backing: the create succeeds and the new
// file's xattrs stay unknown (RecordNewChild).
TEST_F(DirCacheFSTest, ACreateWhoseInheritedXattrsGrowLeavesThemUnknown) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  // POSIX ACL xattr, version 2: (tag, perm, id) entries of u16, u16, u32.
  // ACL_USER_OBJ, ACL_USER (uid 0), ACL_GROUP_OBJ, ACL_MASK, ACL_OTHER: the
  // named user makes it more than the mode, so a file made here inherits it.
  constexpr uint8_t kUndefinedId = 0xff;  // ACL_UNDEFINED_ID, all four bytes.
  constexpr uint8_t kReadWriteExecute = 7;
  constexpr size_t kIdBytes = 4;
  std::vector<uint8_t> acl = {2, 0, 0, 0};
  auto entry = [&acl](int tag, uint8_t id_byte) {
    acl.insert(acl.end(), {static_cast<uint8_t>(tag), 0, kReadWriteExecute, 0});
    acl.insert(acl.end(), kIdBytes, id_byte);
  };
  entry(ACL_USER_OBJ, kUndefinedId);
  entry(ACL_USER, 0);
  entry(ACL_GROUP_OBJ, kUndefinedId);
  entry(ACL_MASK, kUndefinedId);
  entry(ACL_OTHER, kUndefinedId);
  ASSERT_THAT(BackingSetxattr(Path("d"), "system.posix_acl_default", acl, 0),
              IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  uint8_t v[] = {'v'};
  ListxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("d/new"), "user.b", v, 0), IsOk());
  };

  Calls() = XattrCalls();
  Created created = Create(d, "new", O_RDWR | O_CREAT | O_EXCL);
  EXPECT_EQ(created.reply.error, 0);
  EXPECT_FALSE(ListxattrSizedHook()) << "the hook did not run";
  // One sizing, and one read of the inherited name: ERANGE once the hook ran.
  EXPECT_THAT(Calls().listxattr,
              ElementsAre(0u, sizeof("system.posix_acl_access")));
  EXPECT_THAT(ListXattrs(ctx_, created.id),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_THAT(XattrNamesIn(Listxattr(created.id, kRoomyXattrBuffer).payload),
              UnorderedElementsAre("system.posix_acl_access", "user.b"));
}

// A setxattr reads the value back to record what the backing stored. A
// writer that grows it between the read-back's sizing and its read makes the
// read-back ERANGE; the setxattr itself succeeded, so it is answered OK and
// the name stays unknown, as for any read-back that fails.
TEST_F(DirCacheFSTest, SetxattrWhoseReadBackGrowsLeavesTheNameUnknown) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  uint8_t grown[] = {'v', 'v', 'v'};
  GetxattrSizedHook() = [&] {
    EXPECT_THAT(BackingSetxattr(Path("f"), "user.k", grown, 0), IsOk());
  };
  EXPECT_EQ(Setxattr(f, "user.k", "v").error, 0);
  EXPECT_FALSE(GetxattrSizedHook()) << "the hook did not run";
  EXPECT_THAT(GetXattr(ctx_, f, "user.k"),
              IsOkAndHolds(::testing::Eq(std::nullopt)));
  EXPECT_EQ(XattrSizeIn(Getxattr(f, "user.k")), 3u);
}

// The backstop under the hooks: a backing syscall made where no hook was
// called (here StatFd, a descriptor-only helper whose callers
// call the hook) while a transaction is open still aborts, at the wrapped
// libc call (see __wrap_statx at the top of this file).
TEST_F(DirCacheFSDeathTest, UnhookedBackingSyscallInATransaction) {
  Start();
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), source_, O_PATH));
  EXPECT_DEATH(
      {
        ASSERT_THAT(ctx_.db.Transaction(
                        [&]() -> absl::Status { return StatFd(fd).status(); }),
                    IsOk());
      },
      "invariant violated: no-transaction-at-backing-call "
      "\\(the harness's "
      "backstop\\): statx while a transaction is open");
}

// --- Cancellation (Phase 22; docs/design.md, "Cancellation") -------------
//
// An interrupted request stops at an interruption point
// (dcfs/interruption_point.h) just before a backing syscall and replies
// EINTR, leaving the cache as the tri-state rule wants: nothing recorded it
// did not finish, a mutation's phase-1 records unknown and dirty, every guard
// released, no transaction open (formal/dcfs.tla's Interrupt,
// GuardsBalanced).

// The harness's interruption source: the request being served is
// interrupted from the `at`-th interruption point on (0: never), counting
// from when the test set it.
class FakeInterrupts final : public Interrupts {
 public:
  bool Interrupted() override {
    ++checkpoints;
    return at != 0 && checkpoints >= at;
  }
  int at = 0;
  int checkpoints = 0;
};

// Counts the probes (name_to_handle_at) from now on.
std::shared_ptr<int> CountProbes() {
  auto count = std::make_shared<int>(0);
  auto arm = std::make_shared<absl::AnyInvocable<void()>>();
  *arm = [count, arm] {
    NameToHandleHook() = [count, arm] {
      ++*count;
      (*arm)();
    };
  };
  (*arm)();
  return count;
}

// Interrupted on arrival (its first interruption point): a lookup that needs a
// population replies EINTR without touching the backing filesystem, and
// the next one, not interrupted, is served.
TEST_F(DirCacheFSTest, InterruptedLookupRepliesEintrWithoutTheBacking) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  std::shared_ptr<int> probes = CountProbes();
  int opens = 0;
  OpenByHandleHook() = [&] { ++opens; };
  EXPECT_EQ(Lookup(d, "f").first.error, -EINTR);
  EXPECT_EQ(*probes, 0);
  EXPECT_EQ(opens, 0);
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_FALSE(ctx_.db.InTransaction());
  interrupts.at = 0;
  EXPECT_EQ(Lookup(d, "f").first.error, 0);
  ctx_.interrupts = &NoInterrupts();
}

// A population interrupted between its probe batches stops: nothing of it
// is recorded (the directory stays incomplete), no guard or transaction is
// left, and the next listing populates it whole.
TEST_F(DirCacheFSTest, InterruptedPopulationRecordsNothing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  constexpr int kNames = 200;
  for (int i = 0; i < kNames; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  // (Not traced: the trace spec's initial states range over every subset
  // of the names, 2^200 here; InterruptedPopulationIsTraced is.)
  // Its first interruption points pass (the population's, its two
  // getdents64 calls', its first probe batch's): probes run, then the
  // interrupt is seen.
  interrupts.at = 5;
  std::shared_ptr<int> probes = CountProbes();
  EXPECT_EQ(ErrnoOf(List(d, false).status()), EINTR);
  EXPECT_GT(*probes, 0);
  EXPECT_LT(*probes, kNames);
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_EQ(Cached(d, "f0").first, LookupResult::Kind::kUnknown);
  EXPECT_TRUE(ctx_.fills.inflight.empty());
  EXPECT_FALSE(ctx_.db.InTransaction());
  interrupts.at = 0;
  absl::StatusOr<std::vector<std::string>> names = List(d, false);
  ASSERT_THAT(names, IsOk());
  EXPECT_EQ(names->size(), static_cast<size_t>(kNames + 2));
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(true));
  ctx_.interrupts = &NoInterrupts();
}

// The same at the population's first probe batch, traced (three names:
// the trace's "interrupt" line goes where the population started).
TEST_F(DirCacheFSTest, InterruptedPopulationIsTraced) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (const char *name : {"a", "b", "c"}) {
    WriteFile(Path(absl::StrCat("d/", name)));
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  EXPECT_EQ(ErrnoOf(List(d, false).status()), EINTR);
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  interrupts.at = 0;
  EXPECT_THAT(List(d, false), IsOkAndHolds(::testing::SizeIs(5)));
  ctx_.interrupts = &NoInterrupts();
}

// A name long enough (about 45 bytes) that 1,200 of them take more than
// one getdents64 buffer of 64 KiB.
std::string LongName(int i) { return absl::StrCat(std::string(40, 'n'), i); }

// A SETATTR of a removed object reads the object's ids from its kept
// descriptor first (for the caller's namespaced CAP_FSETID): StatFd, before
// SetAttrFd, which has its own read. The one failed read is the SETATTR's
// error, and nothing is changed.
TEST_F(DirCacheFSTest,
       SetattrOfARemovedFileFailsWhenItsDescriptorCannotBeRead) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_OK_AND_ASSIGN(struct stat before, BackingFstat(held_fd));

  CountBackingCalls stat_fd("StatFd");
  CountBackingCalls set_attr_fd("SetAttrFd");
  observers_->Add(&stat_fd);
  observers_->Add(&set_attr_fd);
  StatxFailure() = EIO;
  EXPECT_EQ(Chmod(f, S_IFREG | 0600).error, -EIO);
  observers_->Remove(&set_attr_fd);
  observers_->Remove(&stat_fd);
  EXPECT_EQ(stat_fd.count, 1);
  EXPECT_EQ(set_attr_fd.count, 0) << "the failure came before SetAttrFd";
  ASSERT_OK_AND_ASSIGN(struct stat after, BackingFstat(held_fd));
  EXPECT_EQ(after.st_mode, before.st_mode);
}

// A SETXATTR of a removed object reads the object's ids only for the access
// ACL, whose set decides setgid by them: any other name makes no StatFd.
TEST_F(DirCacheFSTest, SetxattrOfARemovedFileReadsItsIdsOnlyForTheAccessAcl) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ASSERT_OK_AND_ASSIGN(FileDescriptor held_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_PATH));
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);

  CountBackingCalls stat_fd("StatFd");
  observers_->Add(&stat_fd);
  EXPECT_EQ(Setxattr(f, "user.k", "v").error, 0);
  observers_->Remove(&stat_fd);
  EXPECT_EQ(stat_fd.count, 0);
}

// A readdir's population has the lookup's interruption point before its
// reads. Interrupted there, a readdir of an uncached empty directory (whose
// population has no probe batch) replies EINTR without opening it.
TEST_F(DirCacheFSTest, ReaddirOfAnUncachedEmptyDirectoryIsInterruptible) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  CountBackingCalls opens("open_by_handle_at");
  observers_->Add(&opens);
  EXPECT_EQ(ErrnoOf(List(d, false).status()), EINTR);
  observers_->Remove(&opens);
  EXPECT_EQ(opens.count, 0);
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  interrupts.at = 0;
  EXPECT_THAT(List(d, false), IsOkAndHolds(::testing::SizeIs(2)));
  ctx_.interrupts = &NoInterrupts();
}

// An interruption point before each getdents64 of a listing.
// A directory whose names take more than one getdents64 buffer (64 KiB),
// interrupted at its third interruption point (after the population's
// first, and the first getdents64's): EINTR after one getdents64, before
// any probe, nothing recorded.
TEST_F(DirCacheFSTest, ListingIsInterruptedBetweenItsReads) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  // Of about 45 bytes each, about 77 KiB of dirents, which ext4 hands out
  // in 64 KiB getdents64 buffers: two with names, then the end.
  constexpr int kNames = 1200;
  for (int i = 0; i < kNames; ++i) {
    WriteFile(Path(absl::StrCat("d/", LongName(i))));
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 3;
  std::shared_ptr<int> probes = CountProbes();
  CountBackingCalls listing_reads("getdents64");
  observers_->Add(&listing_reads);
  EXPECT_EQ(ErrnoOf(List(d, false).status()), EINTR);
  EXPECT_EQ(listing_reads.count, 1);
  EXPECT_EQ(*probes, 0);
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_FALSE(ctx_.db.InTransaction());
  // Not interrupted, the same listing takes three (the last finds the
  // end).
  interrupts.at = 0;
  listing_reads.count = 0;
  EXPECT_THAT(List(d, false), IsOk());
  EXPECT_EQ(listing_reads.count, 3);
  observers_->Remove(&listing_reads);
  ctx_.interrupts = &NoInterrupts();
}

// A GETATTR whose attributes must be refreshed has an
// interruption point before the refresh (formal/dcfs.tla's Interrupt at
// GA_stat): interrupted, it replies EINTR without opening the object, and
// the attributes stay unknown.
TEST_F(DirCacheFSTest, GetattrIsInterruptedBeforeItsRefresh) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  // An attribute change interrupted before its syscall: d's attributes
  // unknown.
  ASSERT_EQ(Chmod(d, S_IFDIR | 0700).error, -EINTR);
  StartTrace();
  interrupts.checkpoints = 0;
  CountBackingCalls opens("open_by_handle_at");
  observers_->Add(&opens);
  EXPECT_EQ(Getattr(d).first.error, -EINTR);
  observers_->Remove(&opens);
  EXPECT_EQ(opens.count, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, d));
  EXPECT_FALSE(attr.valid);
  interrupts.at = 0;
  EXPECT_EQ(Getattr(d).first.error, 0);
  ctx_.interrupts = &NoInterrupts();
}

// A READDIR stopped by an interruption point after it built some entries
// replies those, a short listing; here ParentOf's, before it asks the backing
// filesystem for "..", after ".". (docs/style.md 1.12)
TEST_F(DirCacheFSTest, ReaddirInterruptedAtItsParentRepliesTheEntriesBefore) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  // A rename of d interrupted before its syscall: d's own dentry unknown,
  // so ParentOf must read the backing filesystem.
  ASSERT_EQ(Rename(kRootInode, "d", kRootInode, "e").error, -EINTR);
  StartTrace();
  interrupts.checkpoints = 0;
  EXPECT_THAT(List(d, false), IsOkAndHolds(::testing::ElementsAre(".")));
  interrupts.at = 0;
  EXPECT_THAT(List(d, false),
              IsOkAndHolds(::testing::ElementsAre(".", "..", "f")));
  ctx_.interrupts = &NoInterrupts();
}

// A READDIRPLUS refreshes its first entry whatever comes (the kernel's
// getdents checks for a signal only once it has an entry: fs/readdir.c:366,
// filldir64), and has an interruption point before each later entry's
// refresh: interrupted there, it replies the entries before, a short
// listing.
TEST_F(DirCacheFSTest, ReaddirplusRefreshesItsFirstEntryAndStopsAtALaterOne) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  // Attribute changes interrupted before their syscalls: d's and f's
  // attributes unknown.
  ASSERT_EQ(Chmod(d, S_IFDIR | 0700).error, -EINTR);
  interrupts.checkpoints = 0;
  ASSERT_EQ(Chmod(f, S_IFREG | 0600).error, -EINTR);
  StartTrace();
  interrupts.checkpoints = 0;
  EXPECT_THAT(List(d, true), IsOkAndHolds(::testing::ElementsAre(".", "..")));
  ASSERT_OK_AND_ASSIGN(CachedAttr d_attr, GetAttr(ctx_, d));
  EXPECT_TRUE(d_attr.valid);
  ASSERT_OK_AND_ASSIGN(CachedAttr f_attr, GetAttr(ctx_, f));
  EXPECT_FALSE(f_attr.valid);
  interrupts.at = 0;
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(::testing::ElementsAre(".", "..", "f")));
  ctx_.interrupts = &NoInterrupts();
}

// A listing resumed at "..", interrupted from the start: ".." first,
// though ParentOf must ask the backing filesystem for it; then a READDIR
// has nothing more to read, and a READDIRPLUS stops before f's refresh.
TEST_F(DirCacheFSTest, ListingFromDotDotBuildsItsFirstEntry) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  // A rename of d and an attribute change of f interrupted before their
  // syscalls: d's own dentry and f's attributes unknown.
  ASSERT_EQ(Rename(kRootInode, "d", kRootInode, "e").error, -EINTR);
  interrupts.checkpoints = 0;
  ASSERT_EQ(Chmod(f, S_IFREG | 0600).error, -EINTR);
  interrupts.checkpoints = 0;
  EXPECT_THAT(List(d, false, /*offset=*/1),
              IsOkAndHolds(::testing::ElementsAre("..", "f")));
  interrupts.checkpoints = 0;
  EXPECT_THAT(List(d, true, /*offset=*/1),
              IsOkAndHolds(::testing::ElementsAre("..")));
  ctx_.interrupts = &NoInterrupts();
}

// A listing's first entry whose refresh fails with EINTR of its own (a
// backing syscall's, not an interruption point's) replies the error, not
// an empty listing, which would end the directory.
TEST_F(DirCacheFSTest, ReaddirplusWhoseFirstRefreshFailsRepliesTheError) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_THAT(List(d, false), IsOk());
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  // d's attributes unknown.
  ASSERT_EQ(Chmod(d, S_IFDIR | 0700).error, -EINTR);
  ctx_.interrupts = &NoInterrupts();
  OpenByHandleFailures() = {EINTR};
  EXPECT_EQ(ErrnoOf(List(d, true).status()), EINTR);
}

// A GETATTR of a file dcfs holds open answers from a held fill, a statx
// of the descriptor (formal/dcfs.tla's FG_stat), with an interruption
// point before it: interrupted there, EINTR and no statx.
TEST_F(DirCacheFSTest, GetattrOfAnOpenFileIsInterruptedBeforeItsHeldFill) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  CountBackingCalls held_fills("statx");
  observers_->Add(&held_fills);
  EXPECT_EQ(Getattr(f).first.error, -EINTR);
  EXPECT_EQ(held_fills.count, 0);
  interrupts.at = 0;
  EXPECT_EQ(Getattr(f).first.error, 0);
  EXPECT_EQ(held_fills.count, 1);
  observers_->Remove(&held_fills);
  ctx_.interrupts = &NoInterrupts();
  EXPECT_EQ(Release(f, fh).error, 0);
}

// The other requests whose refresh of a directory's attributes
// is their own work have an interruption point before it: an OPENDIR and a
// LOOKUP of "." (the model's getattr, GA_stat), and a LOOKUP of ".." (from
// a directory, and from a boundary stub).
TEST_F(DirCacheFSTest, RefreshesOfDotAndDotDotAreInterruptible) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/e"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeSubvolume("d/mp");
  ASSERT_OK_AND_ASSIGN(InodeId e, Id("e", d));
  auto [mp, mp_entry] = Lookup(d, "mp");
  ASSERT_EQ(mp.error, 0);
  InodeId stub = static_cast<InodeId>(mp_entry.nodeid);
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  CountBackingCalls opens("open_by_handle_at");
  observers_->Add(&opens);
  std::vector<std::pair<std::string, absl::AnyInvocable<int()>>> requests;
  requests.emplace_back("opendir", [&] { return Opendir(d).error; });
  requests.emplace_back("lookup of .",
                        [&] { return Lookup(d, ".").first.error; });
  requests.emplace_back("lookup of ..",
                        [&] { return Lookup(e, "..").first.error; });
  requests.emplace_back("lookup of .. from a stub",
                        [&] { return Lookup(stub, "..").first.error; });
  for (auto &[what, request] : requests) {
    // An attribute change interrupted before its syscall: d's attributes
    // unknown, for the request to refresh.
    interrupts.checkpoints = 0;
    ASSERT_EQ(Chmod(d, S_IFDIR | 0700).error, -EINTR);
    interrupts.checkpoints = 0;
    opens.count = 0;
    EXPECT_EQ(request(), -EINTR) << what;
    EXPECT_EQ(opens.count, 0) << what;
  }
  observers_->Remove(&opens);
  interrupts.at = 0;
  EXPECT_EQ(Lookup(d, ".").first.error, 0);
  ctx_.interrupts = &NoInterrupts();
}

// A mutation interrupted before its backing syscall replies EINTR: the
// backing filesystem is untouched, the names phase 1 made unknown stay
// unknown and dirty, and the mutation's guard is released.
TEST_F(DirCacheFSTest, MutationInterruptedBeforeItsSyscallLeavesItUnknown) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());  // f cached, no lookup.
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  EXPECT_EQ(Unlink(kRootInode, "f").error, -EINTR);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("f")), IsOk());
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
  EXPECT_THAT(Dirty(), Contains(kRootInode));
  EXPECT_TRUE(ctx_.fills.inflight.empty());
  interrupts.checkpoints = 0;
  EXPECT_EQ(Mkdir(kRootInode, "d").first.error, -EINTR);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d")).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Cached(kRootInode, "d").first, LookupResult::Kind::kUnknown);
  EXPECT_TRUE(ctx_.fills.inflight.empty());
  EXPECT_FALSE(ctx_.db.InTransaction());
  interrupts.at = 0;
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  ctx_.interrupts = &NoInterrupts();
}

// Interrupted once its syscall has run (here: during its phase 3), a
// mutation completes and replies success: the change exists.
TEST_F(DirCacheFSTest, MutationInterruptedAfterItsSyscallCompletes) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());  // f cached, no lookup.
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  // The first open by handle comes after the interruption point: the backing
  // unlink's or phase 3's.
  OpenByHandleHook() = [&] { interrupts.at = 1; };
  EXPECT_EQ(Unlink(kRootInode, "f").error, 0);
  EXPECT_NE(interrupts.at, 0) << "the hook did not run";
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("f")).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kNegative);
  ctx_.interrupts = &NoInterrupts();
}

// An unlink interrupted at the interruption point before its syscall,
// traced (as MutationInterruptedBeforeItsSyscallLeavesItUnknown, without its
// expectations: //dcfs:trace_fault_interruption_point_ignored_test runs it
// with a caller that ignores the interruption point's EINTR, step 22.5).
TEST_F(DirCacheFSTest, TraceScenarioInterruptedUnlink) {
  WriteFile(Path("f"));
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());  // f cached, no lookup.
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  Unlink(kRootInode, "f");
  ctx_.interrupts = &NoInterrupts();
}

// A readdir of an uncached directory interrupted at its population's first
// interruption point, traced (as InterruptedPopulationIsTraced, without its
// expectations: a fault test runs it with a caller that ignores the
// interruption point's EINTR, //dcfs:trace_fault_interruption_point_ignored_
// population_test).
TEST_F(DirCacheFSTest, TraceScenarioInterruptedListing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/a"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 1;
  List(d, false).status().IgnoreError();
  ctx_.interrupts = &NoInterrupts();
}

// End to end: the kernel's FUSE_INTERRUPT for the request being served,
// read from the device by SessionLoop at an interruption point (as the
// daemon's loop does), stops a population.
TEST_F(DirCacheFSTest, ForgedFuseInterruptStopsAPopulation) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < 200; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  SessionLoop &loop = LoopFor(se_);
  ctx_.interrupts = &loop;
  // (Not traced, as InterruptedPopulationRecordsNothing.)
  // The readdir about to be sent is next_unique_; its caller is
  // interrupted during the first probe.
  const uint64_t readdir = NextUnique();
  NameToHandleHook() = [&] { QueueInterrupt(readdir); };
  EXPECT_EQ(ErrnoOf(List(d, false).status()), EINTR);
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_TRUE(KernelReadsEmpty());
  // Not interrupted: served.
  EXPECT_THAT(List(d, false), IsOk());
  ctx_.interrupts = &NoInterrupts();
}

// default_permissions is required (README, "Flags"): a DirCacheFS whose
// mount options lack it refuses the mount, naming the option, and the loop
// ends with -EPROTO as for any refused INIT.
TEST_F(DirCacheFSTest, MountWithoutDefaultPermissionsIsRefused) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS::Options options = options_;
  options.mount_options = {"allow_other", "suid"};
  DirCacheFS other(ctx, options);
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  QueueInit();
  {
    EXPECT_EQ(ErrnoOf(LoopFor(se).Run()), EPROTO);
  }
  EndSession(se);
  EXPECT_THAT(capture.lines, Contains(HasSubstr("default_permissions")))
      << absl::StrJoin(capture.lines, "\n");
}

// A DirCacheFS made without mount options (a caller that forgot them) is
// refused like one whose options lack default_permissions: a missing value
// fails closed.
TEST_F(DirCacheFSTest, DefaultOptionsAreRefused) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS other(ctx, DirCacheFS::Options{});
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  QueueInit();
  {
    EXPECT_EQ(ErrnoOf(LoopFor(se).Run()), EPROTO);
  }
  EndSession(se);
}

// A kernel that does not offer FUSE_DONT_MASK (or FUSE_POSIX_ACL)
// would check permissions differently from the backing filesystem: Init()
// fails, naming it, and the INIT is refused.
TEST_F(DirCacheFSTest, InitWithoutDontMaskIsRefused) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS other(ctx, options_);
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  QueueInit(FUSE_POSIX_ACL);
  {
    EXPECT_EQ(ErrnoOf(LoopFor(se).Run()), EPROTO);
  }
  EndSession(se);
  EXPECT_THAT(capture.lines, Contains(AllOf(HasSubstr("FAILED_PRECONDITION"),
                                            HasSubstr("FUSE_DONT_MASK"))))
      << absl::StrJoin(capture.lines, "\n");
}

// A kernel that does not offer FUSE_HANDLE_KILLPRIV_V2 (protocol 7.33,
// Linux 5.11, older than every kernel dcfs supports) would
// remove setuid and setgid by its own pre-6.2 rule, which dcfs no longer
// works around: Init() fails, naming it, and the INIT is refused.
TEST_F(DirCacheFSTest, InitWithoutHandleKillprivV2IsRefused) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS other(ctx, options_);
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  QueueInit(FUSE_POSIX_ACL | FUSE_DONT_MASK);
  {
    EXPECT_EQ(ErrnoOf(LoopFor(se).Run()), EPROTO);
  }
  EndSession(se);
  EXPECT_THAT(capture.lines,
              Contains(AllOf(HasSubstr("FAILED_PRECONDITION"),
                             HasSubstr("FUSE_HANDLE_KILLPRIV_V2"))))
      << absl::StrJoin(capture.lines, "\n");
}

// The body of an INIT of protocol `major`.`minor` offering what
// DirCacheFS::Init requires.
std::string InitBody(uint32_t major, uint32_t minor) {
  struct fuse_init_in in = {};
  in.major = major;
  in.minor = minor;
  in.flags = FUSE_POSIX_ACL | FUSE_DONT_MASK | FUSE_HANDLE_KILLPRIV_V2;
  std::string body;
  AppendBytes(body, in);
  return body;
}

// The oldest kernel dcfs serves is Linux 6.12, protocol 7.41
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 3): the
// decoder assumes its layout, so an older kernel's INIT is refused with
// EPROTO and an ERROR naming the minimum, not served.
TEST_F(DirCacheFSTest, AnInitBelowMinor41IsRefusedWithEproto) {
  Start();
  MountFds mounts;
  Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
  DirCacheFS other(ctx, options_);
  TestSession *se = NewSession(&other);
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  // chosen: Linux 6.11's minor, the newest refused.
  constexpr uint32_t kMinor611 = 40;
  EXPECT_EQ(
      SendOn(se, FUSE_INIT, 0, InitBody(FUSE_KERNEL_VERSION, kMinor611)).error,
      -EPROTO);
  EndSession(se);
  EXPECT_THAT(capture.lines,
              Contains(AllOf(HasSubstr("7.40"), HasSubstr("Linux 6.12"))))
      << absl::StrJoin(capture.lines, "\n");
}

// Protocol 7 is the only major there is (include/uapi/linux/fuse.h,
// FUSE_KERNEL_VERSION, Linux v7.3-rc7): an INIT of any other is refused
// with EPROTO. libfuse answered a higher one with its own version, for a
// kernel that would then send a second INIT (lib/fuse_lowlevel.c:_do_init,
// libfuse 3.18.2); no kernel dcfs serves does. The session still awaits an
// INIT: a DESTROY is answered EIO, and neither it nor the session's end
// runs Destroy.
TEST_F(DirCacheFSTest, AnInitOfAnotherMajorIsRefusedWithEproto) {
  Start();
  for (uint32_t major : {FUSE_KERNEL_VERSION - 1, FUSE_KERNEL_VERSION + 1}) {
    SCOPED_TRACE(major);
    MountFds mounts;
    DestroyCounter counter;
    Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
    ctx.events = &counter;
    DirCacheFS other(ctx, options_);
    TestSession *se = NewSession(&other);
    ASSERT_NE(se, nullptr);
    EXPECT_EQ(
        SendOn(se, FUSE_INIT, 0, InitBody(major, FUSE_KERNEL_MINOR_VERSION))
            .error,
        -EPROTO);
    EXPECT_EQ(SendOn(se, FUSE_DESTROY, 0, "").error, -EIO);
    EndSession(se);
    EXPECT_EQ(counter.destroying, 0);
  }
}

// The INIT reply to each tested kernel's recorded offer is dcfs's
// encoding of its choice (fuse_init_policy.h), byte for byte, for the stack
// depth DirCacheFS declares, with dcfs's protocol minor
// (kFuseProtocolMinor).
TEST_F(DirCacheFSTest, TheInitReplyIsTheEncodedChoiceForEachRecordedOffer) {
  Start();
  // A depth known exactly is declared as it is, 0 included (a backing
  // directly on a disk: ext4, xfs); one not known exactly as at least one
  // layer, libfuse's FUSE_BACKING_STACKED_OVER, or more if more is known.
  struct Depth {
    StackDepth backing;
    uint32_t declared = 0;
  };
  for (const InitCase &c : InitCases()) {
    for (const Depth &depth :
         {Depth{.backing = {.at_least =
                                static_cast<int>(c.max_backing_stack_depth),
                            .exact = true},
                .declared = c.max_backing_stack_depth},
          Depth{.backing = {.at_least = 0, .exact = true}, .declared = 0},
          Depth{.backing = {.at_least = 0, .exact = false}, .declared = 1},
          Depth{.backing = {.at_least = 2, .exact = false}, .declared = 2}}) {
      SCOPED_TRACE(absl::StrCat(c.name, " ", depth.backing));
      MountFds mounts;
      Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
      DirCacheFS::Options options = options_;
      options.backing_stack_depth = depth.backing;
      DirCacheFS other(ctx, options);
      TestSession *se = NewSession(&other);
      ASSERT_NE(se, nullptr);
      InitOffer offer = {.major = kFuseProtocolMajor,
                         .minor = c.minor,
                         .max_readahead = c.max_readahead,
                         .flags = c.flags};
      ASSERT_OK_AND_ASSIGN(
          InitChoice choice,
          ChooseInit(offer, depth.declared, syscalls::page_size()));
      WireBytes<kFuseInitOutSize> expected =
          EncodeInit(choice.grants, choice.limits);
      struct fuse_init_in in = {};
      in.major = kFuseProtocolMajor;
      in.minor = c.minor;
      in.max_readahead = c.max_readahead;
      in.flags = static_cast<uint32_t>(c.flags);
      // flags2 is the upper half of the 64-bit flags.
      constexpr int kFlags2Shift = 32;
      in.flags2 = static_cast<uint32_t>(c.flags >> kFlags2Shift);
      std::string body;
      AppendBytes(body, in);
      Reply reply = SendOn(se, FUSE_INIT, 0, body);
      EXPECT_EQ(reply.error, 0);
      EXPECT_EQ(absl::BytesToHexString(reply.payload),
                absl::BytesToHexString(
                    std::string_view(expected.data(), expected.size())));
      EndSession(se);
    }
  }
}

// main.cc gives the DirCacheFS its FUSE device (set_device) before the loop
// serves: an open or a tmpfile, which may register a backing file on it,
// served without one fails its RET_CHECK (a failed invariant, answered as
// any internal error is: ELIBBAD, StatusToErrno) and asks the kernel
// nothing.
TEST_F(DirCacheFSTest, AnOpenOrTmpfileWithNoDeviceFailsItsRetCheck) {
  WriteFile(Path("f"));
  Start();
  Passthrough().enabled = true;
  // A start after a stop (Start(true)), but the session's device is never
  // given to the DirCacheFS.
  EndSession(se_);
  fs_ = std::make_unique<DirCacheFS>(ctx_, options_);
  se_ = AddSession(Dispatch(fs_.get()));
  ASSERT_NE(se_, nullptr);
  ASSERT_EQ(Send(FUSE_INIT, 0, init_body_).error, 0);
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  int internal = -StatusToErrno(absl::InternalError("RET_CHECK"));
  EXPECT_EQ(Open(f, O_RDONLY).first.error, internal);
  EXPECT_EQ(Tmpfile(kRootInode, O_RDWR).reply.error, internal);
  EXPECT_EQ(Passthrough().asked, 0);
}

// FORGET and BATCH_FORGET reply with fuse_reply_none, once: nothing is
// written to the device, and nothing is logged.
TEST_F(DirCacheFSTest, ForgetRepliesOnceAndLogsNothing) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  auto [lf, ef] = Lookup(kRootInode, "f");
  auto [lg, eg] = Lookup(kRootInode, "g");
  ASSERT_EQ(lf.error, 0);
  ASSERT_EQ(lg.error, 0);
  WarningCapture capture;
  const uint64_t forget = NextUnique();
  Forget(static_cast<InodeId>(ef.nodeid), 1);
  const uint64_t batch = NextUnique();
  BatchForget({{static_cast<InodeId>(eg.nodeid), 1}});
  EXPECT_EQ(TakeReply(forget).error, -EIO) << "a reply was written";
  EXPECT_EQ(TakeReply(batch).error, -EIO) << "a reply was written";
  EXPECT_THAT(capture.lines, ::testing::IsEmpty());
}

// FuseRequest on live requests: a session of the test's own handlers, each
// wrapping its request in a FuseRequest.
struct LiveReplies {
  absl::Status first;
  absl::Status second;
  DirCacheFS *absl_nullable fs = nullptr;
};
LiveReplies &Live() {
  static LiveReplies live;
  return live;
}

// The test's own handlers: a GETATTR replies twice, a STATFS first calls
// ReplyFailure with an OK status, and a FORGET and a BATCH_FORGET reply
// before handing the request to DirCacheFS.
class LiveHandler final : public RequestHandler {
 public:
  void Serve(const DecodedRequest &request, ReplySink &sink) override {
    FuseRequest fr(sink, request);
    auto node = static_cast<InodeId>(request.header.nodeid);
    if (std::holds_alternative<GetattrRequest>(request.body)) {
      Live().first = fr.ReplyErrno(ENOENT);
      Live().second = fr.ReplyErrno(0);
    } else if (std::holds_alternative<StatfsRequest>(request.body)) {
      Live().first = fr.ReplyFailure(absl::OkStatus());
      Live().second = fr.ReplyErrno(EPERM);
    } else if (const auto *forget = std::get_if<ForgetRequest>(&request.body)) {
      fr.ReplyNone();
      Live().fs->Forget(fr, node, forget->nlookup);
    } else if (const auto *batch =
                   std::get_if<BatchForgetRequest>(&request.body)) {
      fr.ReplyNone();
      Live().fs->ForgetMulti(fr, batch->forgets);
    } else {
      ADD_FAILURE() << "opcode " << request.header.opcode
                    << " sent to the live session";
      fr.ReplyErrno(ENOSYS).IgnoreError();
    }
  }
  // The live session's INIT and end are DirCacheFS's, as the daemon's.
  absl::StatusOr<InitChoice> Init(const InitOffer &offer) override {
    return Live().fs->Init(offer);
  }
  void Destroy() override { FuseDispatch(*Live().fs).Destroy(); }
};

class FuseRequestLiveTest : public DirCacheFSTest {
 protected:
  // A session served by LiveHandler; it has seen FUSE_INIT.
  TestSession *LiveSession() {
    Live().fs = fs_.get();
    TestSession *se = NewSession(fs_.get(), &live_);
    if (se == nullptr) return nullptr;
    QueueInit();
    QueueDeviceGone();
    // INIT served, then the device's end; the tests go on sending on it
    // (SendOn).
    EXPECT_THAT(LoopFor(se).Run(), IsOk());
    return se;
  }

 private:
  LiveHandler live_;
};

// A request replied to twice: the first reply goes to the kernel, the second
// is refused (Internal) instead of reaching libfuse with a freed request.
TEST_F(FuseRequestLiveTest, ReplyOnASpentRequestFailsRatherThanCrashing) {
  Start();
  TestSession *se = LiveSession();
  ASSERT_NE(se, nullptr);
  struct fuse_getattr_in in = {};
  std::string body;
  AppendBytes(body, in);
  EXPECT_EQ(SendOn(se, FUSE_GETATTR, kRootInode, body).error, -ENOENT);
  EXPECT_THAT(Live().first, IsOk());
  EXPECT_EQ(Live().second.code(), absl::StatusCode::kInternal);
  EndSession(se);
}

// ReplyFailure with an OK status is refused without consuming the request,
// which a later reply still answers.
TEST_F(FuseRequestLiveTest, ReplyFailureRejectsAnOkStatus) {
  Start();
  TestSession *se = LiveSession();
  ASSERT_NE(se, nullptr);
  EXPECT_EQ(SendOn(se, FUSE_STATFS, kRootInode, "").error, -EPERM);
  EXPECT_EQ(Live().first.code(), absl::StatusCode::kInternal);
  EXPECT_THAT(Live().second, IsOk());
  EndSession(se);
}

// A FORGET handed a request already replied to (a bug in its caller): the
// single-reply invariant keeps a second fuse_reply_none from libfuse's freed
// request, and DirCacheFS, which has no reply to carry the failure in, logs
// it once. The same for BATCH_FORGET.
TEST_F(FuseRequestLiveTest, ForgetOfASpentRequestLogsOnce) {
  WriteFile(Path("f"));
  Start();
  auto [looked_up, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(looked_up.error, 0);
  auto [again, entry_again] = Lookup(kRootInode, "f");
  ASSERT_EQ(again.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  TestSession *se = LiveSession();
  ASSERT_NE(se, nullptr);
  WarningCapture capture;
  ForgetOn(se, f, 1);
  BatchForgetOn(se, {{f, 1}});
  EXPECT_THAT(capture.lines, ElementsAre(HasSubstr("already replied"),
                                         HasSubstr("already replied")))
      << absl::StrJoin(capture.lines, "\n");
  EndSession(se);
}

// The kernel sends ACCESS only when default_permissions is not in effect
// (fuse_permission, fs/fuse/dir.c). dcfs checks no permissions itself, so
// one arriving is denied, loudly: ENOSYS would make the kernel allow every
// later access(2) without asking (fc->no_access).
TEST_F(DirCacheFSTest, AccessFailsClosed) {
  Start();
  WarningCapture capture;
  struct fuse_access_in in = {};
  in.mask = R_OK;
  std::string body;
  AppendBytes(body, in);
  EXPECT_EQ(Send(FUSE_ACCESS, kRootInode, body).error, -EACCES);
  EXPECT_THAT(capture.lines,
              Contains(HasSubstr(
                  "ACCESS received: default_permissions is not in effect")))
      << absl::StrJoin(capture.lines, "\n");
}

// Interrupted at a failed mutation's re-resolve (after its syscall, whose
// error it would reply): the request stops there with EINTR. A rename does
// not re-resolve its second name then.
TEST_F(DirCacheFSTest, InterruptedReresolveStopsAFailedRename) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("a"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("b"), 0755), IsOk());
  WriteFile(Path("b/x"));
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  // The first interruption point (before renameat2) passes; renameat2 fails
  // (ENOTEMPTY); the re-resolve of "a" is interrupted.
  interrupts.at = 2;
  EXPECT_EQ(Rename(kRootInode, "a", kRootInode, "b").error, -EINTR);
  EXPECT_EQ(interrupts.checkpoints, 2);
  EXPECT_EQ(Cached(kRootInode, "b").first, LookupResult::Kind::kUnknown);
  EXPECT_TRUE(ctx_.fills.inflight.empty());
  EXPECT_FALSE(ctx_.db.InTransaction());
  ctx_.interrupts = &NoInterrupts();
}

// The same for a mkdir whose syscall fails (EEXIST, a step the model has),
// traced: the re-resolve's interrupt is the model's Interrupt at its probe.
TEST_F(DirCacheFSTest, InterruptedReresolveIsTraced) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("a"), 0755), IsOk());
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  StartTrace();
  interrupts.at = 2;
  EXPECT_EQ(Mkdir(kRootInode, "a").first.error, -EINTR);
  EXPECT_EQ(Cached(kRootInode, "a").first, LookupResult::Kind::kUnknown);
  EXPECT_TRUE(ctx_.fills.inflight.empty());
  ctx_.interrupts = &NoInterrupts();
}

// What an interruption point drains besides the interrupt: the first other
// message ends the drain (one read ahead, the rest left to the kernel) and is
// served after the interrupted request (SessionLoop::Run).
TEST_F(DirCacheFSTest, DrainedRequestIsServedAfterTheInterruptedOne) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  for (int i = 0; i < 40; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  SessionLoop &loop = LoopFor(se_);
  ctx_.interrupts = &loop;
  UniqueRecorder recorder;
  observers_->Add(&recorder);
  const uint64_t readdir = NextUnique();
  struct fuse_getattr_in getattr_in = {};
  std::string getattr_body;
  AppendBytes(getattr_body, getattr_in);
  uint64_t first = 0, second = 0;
  NameToHandleHook() = [&] {
    QueueInterrupt(readdir);
    first = QueueRequest(FUSE_GETATTR, kRootInode, getattr_body);
    second = QueueRequest(FUSE_GETATTR, static_cast<uint64_t>(d), getattr_body);
  };
  // The readdir is the outer request, served under its unique (SessionLoop
  // publishes it), which the serve's end takes back.
  EXPECT_EQ(ErrnoOf(List(d, false).status()), EINTR);
  EXPECT_THAT(recorder.begun, ::testing::Contains(readdir));
  EXPECT_EQ(ctx_.request_unique, 0);
  // The interrupt and the first GETATTR were read; the second was not.
  EXPECT_EQ(KernelReadsLeft(), 1u);
  EXPECT_EQ(TakeReply(first).error, -EIO);  // not served yet
  QueueDeviceGone();
  // The loop serves the queued GETATTR, then reads the next one, then the
  // device's end.
  EXPECT_THAT(loop.Run(), IsOk());
  EXPECT_EQ(TakeReply(first).error, 0);
  EXPECT_EQ(TakeReply(second).error, 0);
  // Each queued request began under its own unique, and none is left over.
  EXPECT_THAT(recorder.begun, ::testing::IsSupersetOf({first, second}));
  EXPECT_EQ(ctx_.request_unique, 0);
  observers_->Remove(&recorder);
  ctx_.interrupts = &NoInterrupts();
}

// Every interruption point before a backing syscall (AGENTS.md: each has a
// cancellation test): interrupted at its first interruption point, the
// request replies EINTR, the backing file is unchanged, no mutation is in
// flight, no transaction is open, and what phase 1 made unknown stays unknown
// and dirty.
struct CheckpointCase {
  std::string name;
  // Sends the request (handles opened before are in `fh`); its reply.
  Reply (*send)(DirCacheFSTest &, InodeId f, uint64_t fh, uint64_t fh2);
  bool needs_open = false;    // f open O_RDWR (fh), g O_RDWR (fh2)
  bool attrs_unknown = true;  // f's attributes unknown and f dirty after
};

class CheckpointTest : public DirCacheFSTest,
                       public ::testing::WithParamInterface<CheckpointCase> {
 public:
  using DirCacheFSTest::Chmod;
  using DirCacheFSTest::CopyFileRange;
  using DirCacheFSTest::Fsyncdir;
  using DirCacheFSTest::Ioctl;
  using DirCacheFSTest::Link;
  using DirCacheFSTest::Open;
  using DirCacheFSTest::Rename;
  using DirCacheFSTest::Send;
  using DirCacheFSTest::Setxattr;
};

std::string FuseBody(const auto &in, std::string_view tail = "") {
  std::string body(reinterpret_cast<const char *>(&in), sizeof(in));
  body.append(tail);
  return body;
}

const CheckpointCase kCheckpointCases[] = {
    {.name = "rename",
     .send =
         [](DirCacheFSTest &t, InodeId, uint64_t, uint64_t) {
           return static_cast<CheckpointTest &>(t).Rename(kRootInode, "f",
                                                          kRootInode, "h");
         },
     .attrs_unknown = false},
    {.name = "link",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
           return static_cast<CheckpointTest &>(t).Link(f, kRootInode, "l");
         }},
    {.name = "setattr",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
           return static_cast<CheckpointTest &>(t).Chmod(f, S_IFREG | 0600);
         }},
    {.name = "setxattr",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
           return static_cast<CheckpointTest &>(t).Setxattr(f, "user.new", "v");
         }},
    {.name = "removexattr",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
           std::string name = "user.old";
           name.push_back('\0');
           return static_cast<CheckpointTest &>(t).Send(
               FUSE_REMOVEXATTR, static_cast<uint64_t>(f), name);
         }},
    {.name = "write",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t fh, uint64_t) {
           struct fuse_write_in in = {};
           in.fh = fh;
           in.size = 1;
           return static_cast<CheckpointTest &>(t).Send(
               FUSE_WRITE, static_cast<uint64_t>(f), FuseBody(in, "x"));
         },
     .needs_open = true},
    {.name = "fallocate",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t fh, uint64_t) {
           struct fuse_fallocate_in in = {};
           in.fh = fh;
           in.length = 1 << 20;
           return static_cast<CheckpointTest &>(t).Send(
               FUSE_FALLOCATE, static_cast<uint64_t>(f), FuseBody(in));
         },
     .needs_open = true},
    {.name = "copy_file_range",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t fh, uint64_t fh2) {
           struct fuse_copy_file_range_in in = {};
           in.fh_in = fh2;
           in.nodeid_out = static_cast<uint64_t>(f);
           in.fh_out = fh;
           in.len = 5;
           in.off_out = 5;
           return static_cast<CheckpointTest &>(t).Send(
               FUSE_COPY_FILE_RANGE, static_cast<uint64_t>(f), FuseBody(in));
         },
     .needs_open = true},
    {.name = "ioctl",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t fh, uint64_t) {
           const int flags = FS_NODUMP_FL;
           return static_cast<CheckpointTest &>(t).Ioctl(
               f, FS_IOC_SETFLAGS,
               std::string_view(reinterpret_cast<const char *>(&flags),
                                sizeof(flags)),
               0);
         },
     .needs_open = true},
    {.name = "cold_open",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t, uint64_t) {
           return static_cast<CheckpointTest &>(t).Open(f, O_RDWR).first;
         },
     .attrs_unknown = false},
    {.name = "fsync",
     .send =
         [](DirCacheFSTest &t, InodeId f, uint64_t fh, uint64_t) {
           struct fuse_fsync_in in = {};
           in.fh = fh;
           return static_cast<CheckpointTest &>(t).Send(
               FUSE_FSYNC, static_cast<uint64_t>(f), FuseBody(in));
         },
     .needs_open = true},
    {.name = "fsyncdir",
     .send =
         [](DirCacheFSTest &t, InodeId, uint64_t, uint64_t) {
           return static_cast<CheckpointTest &>(t).Fsyncdir(kRootInode);
         },
     .attrs_unknown = false},
};

TEST_P(CheckpointTest, InterruptedAtItsFirstCheckpoint) {
  const CheckpointCase &c = GetParam();
  WriteFile(Path("f"));
  AppendToFile(Path("f"), "hello");
  WriteFile(Path("g"));
  AppendToFile(Path("g"), "world");
  const uint8_t v[] = {'v'};
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.old", v, 0), IsOk());
  Start();
  ASSERT_THAT(List(kRootInode, false), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  uint64_t fh = 0, fh2 = 0;
  if (c.needs_open) {
    auto [open, h] = Open(f, O_RDWR);
    ASSERT_EQ(open.error, 0);
    fh = h;
    auto [open2, h2] = Open(g, O_RDWR);
    ASSERT_EQ(open2.error, 0);
    fh2 = h2;
  }
  ASSERT_THAT(SyncBacking(ctx_), IsOk());  // A sync point: all clean.
  ASSERT_OK_AND_ASSIGN(struct stat before,
                       BackingFstatat(DirFd::Cwd(), Path("f")));
  FakeInterrupts interrupts;
  ctx_.interrupts = &interrupts;
  interrupts.at = 1;
  EXPECT_EQ(c.send(*this, f, fh, fh2).error, -EINTR);
  EXPECT_EQ(interrupts.checkpoints, 1);
  ctx_.interrupts = &NoInterrupts();

  // The backing file is as it was.
  ASSERT_OK_AND_ASSIGN(struct stat after,
                       BackingFstatat(DirFd::Cwd(), Path("f")));
  EXPECT_EQ(after.st_size, before.st_size);
  EXPECT_EQ(after.st_mode, before.st_mode);
  EXPECT_EQ(after.st_nlink, before.st_nlink);
  EXPECT_EQ(ReadWholeFile(Path("f")), "hello");
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("h")).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("l")).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  // Nothing in flight, no transaction open.
  EXPECT_TRUE(ctx_.fills.inflight.empty());
  EXPECT_FALSE(ctx_.db.InTransaction());
  // Phase 1's records stay unknown and dirty.
  if (c.attrs_unknown) {
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
    EXPECT_FALSE(attr.valid);
    EXPECT_THAT(Dirty(), Contains(f));
  }
  if (c.name == "rename") {
    EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
    EXPECT_EQ(Cached(kRootInode, "h").first, LookupResult::Kind::kUnknown);
    EXPECT_THAT(Dirty(), Contains(kRootInode));
  }
  if (c.name == "link") {
    EXPECT_EQ(Cached(kRootInode, "l").first, LookupResult::Kind::kUnknown);
  }
  if (c.name == "cold_open") EXPECT_FALSE(fs_->HasOpenFiles(f));
}

INSTANTIATE_TEST_SUITE_P(
    EveryCheckpoint, CheckpointTest, ::testing::ValuesIn(kCheckpointCases),
    [](const ::testing::TestParamInfo<CheckpointCase> &info) {
      return info.param.name;
    });

// --- The interrupt sweep -----------------------------------------------------
//
// The code's form of formal/dcfs.tla's InterruptBound, swept: each
// scenario's request, on a fresh tree and cache, is interrupted from each
// of its backing calls on (the interrupt made pending at its k-th
// ProtocolEvents::BackingCall hook, or before the first), and must reply
// EINTR or its usual answer (a listing perhaps short: docs/style.md 1.12)
// after at most its run of backing calls. The call the interrupt arrives at
// is not counted (a model step is atomic: an arrival comes before or after
// it). The rest are, by class: a listing's getdents64 calls (none may
// follow: an interruption point is before each), its probes (at most 15:
// an interruption point before each batch of 16, backing.cc's
// PopulateDirectory), and every other call (at most the case's `run`).

// The sweep's interruption source: pending once the counter says so.
class SweepInterrupts final : public Interrupts {
 public:
  bool Interrupted() override { return pending; }
  bool pending = false;
};

// Records a request's backing call hooks; makes the interrupt pending at the
// `at`-th (0-based) and keeps the hooks after it.
class BackingCallSweep final : public ProtocolEvents {
 public:
  void BackingCall(Context & /*ctx*/, std::string_view what,
                   absl::SourceLocation /*site*/) override {
    if (!armed) return;
    every.emplace_back(what);
    if (calls == at) {
      interrupts.pending = true;
    } else if (interrupts.pending) {
      after.emplace_back(what);
    }
    ++calls;
  }
  bool armed = false;
  int at = -1;
  int calls = 0;
  std::vector<std::string> every;
  std::vector<std::string> after;
  SweepInterrupts interrupts;
};

// One fresh fixture per run of a scenario.
class InterruptRun : public DirCacheFSTest {
 public:
  void Begin(std::string_view scenario) {
    SetUp();
    MakeTree(scenario);
    Start();
    Prepare(scenario);
    ctx_.interrupts = &sweep_.interrupts;
    observers_->Add(&sweep_);
  }

  void End() {
    observers_->Remove(&sweep_);
    ctx_.interrupts = &NoInterrupts();
    TearDown();
  }

  // After the whiteout rename of "f" to "g": the old name is unknown, as
  // phase 3 left it, and "g" is the object "f" was.
  void ExpectOldNameUnknownAndNewNameTheSource() {
    EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kUnknown);
    EXPECT_THAT(Id("g"), IsOkAndHolds(f_));
  }

  // What a request did: its backing calls, those after the interrupt, and
  // the errno it replied (0: success).
  struct Outcome {
    std::vector<std::string> every;
    std::vector<std::string> after;
    int error = 0;
  };

  // Runs the scenario's request with the interrupt pending from its `at`-th
  // backing call on (-1: from the start, as for one interrupted before its
  // dispatch; nullopt: never).
  Outcome Run(std::string_view scenario, std::optional<int> at) {
    sweep_.at = at.value_or(-2);
    sweep_.interrupts.pending = at == -1;
    sweep_.armed = true;
    int error = Request(scenario);
    sweep_.armed = false;
    return {.every = sweep_.every, .after = sweep_.after, .error = error};
  }

 private:
  static constexpr int kLargeNames = 1200;

  void MakeTree(std::string_view scenario) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
    if (scenario == "readdir_empty") return;
    if (scenario == "readdir_large") {
      for (int i = 0; i < kLargeNames; ++i) {
        WriteFile(Path(absl::StrCat("d/", LongName(i))));
      }
      return;
    }
    // Two probe batches.
    for (int i = 0; i < 20; ++i) WriteFile(Path(absl::StrCat("d/f", i)));
    WriteFile(Path("f"));
  }

  // A request of the setup, interrupted at its first interruption point:
  // what its phase 1 made unknown stays unknown.
  void InterruptedSetup(absl::AnyInvocable<void()> request) {
    SweepInterrupts setup;
    setup.pending = true;
    ctx_.interrupts = &setup;
    request();
    ctx_.interrupts = &NoInterrupts();
  }

  void Prepare(std::string_view scenario) {
    ASSERT_THAT(List(kRootInode, false), IsOk());
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    if (scenario == "lookup" || scenario.starts_with("readdir_")) {
      return;  // d itself uncached
    }
    ASSERT_OK_AND_ASSIGN(f_, Id("f"));
    if (scenario == "lookup_refresh" || scenario.starts_with("readdirplus")) {
      ASSERT_THAT(List(d_, false), IsOk());
      ASSERT_OK_AND_ASSIGN(InodeId f0, Id("f0", d_));
      // An entry's attributes unknown, and for a readdirplus "."'s too:
      // refreshed by the request.
      InterruptedSetup([&] { Chmod(f0, S_IFREG | 0600); });
      if (scenario != "lookup_refresh") {
        InterruptedSetup([&] { Chmod(d_, S_IFDIR | 0700); });
      }
    }
    if (scenario == "readdirplus_parent") {
      // d's own dentry unknown: ".." is asked of the backing filesystem.
      InterruptedSetup([&] { Rename(kRootInode, "d", kRootInode, "d2"); });
    }
    if (scenario == "getattr") {
      InterruptedSetup([&] { Chmod(f_, S_IFREG | 0600); });
    }
    if (scenario == "opendir") {
      InterruptedSetup([&] { Chmod(d_, S_IFDIR | 0700); });
    }
    if (scenario == "write" || scenario == "release" ||
        scenario == "getattr_held") {
      auto [open, fh] = Open(f_, scenario == "write" ? O_RDWR : O_RDONLY);
      ASSERT_EQ(open.error, 0);
      fh_ = fh;
    }
  }

  // The scenario's request; the errno it replied (0: success).
  int Request(std::string_view scenario) {
    if (scenario.starts_with("lookup")) return -Lookup(d_, "f0").first.error;
    if (scenario.starts_with("readdir_")) {
      return ErrnoOf(List(d_, false).status());
    }
    if (scenario.starts_with("readdirplus")) {
      return ErrnoOf(List(d_, true).status());
    }
    if (scenario.starts_with("getattr")) return -Getattr(f_).first.error;
    if (scenario == "opendir") return -Opendir(d_).error;
    if (scenario == "create") return -Mkdir(kRootInode, "new").first.error;
    if (scenario == "create_file") {
      return -Create(kRootInode, "new", O_CREAT | O_RDWR).reply.error;
    }
    if (scenario == "write") return -Write(f_, fh_, "x", 0).error;
    if (scenario == "release") return -Release(f_, fh_).error;
    if (scenario == "unlink") return -Unlink(kRootInode, "f").error;
    if (scenario == "rename") {
      return -Rename(kRootInode, "f", kRootInode, "g").error;
    }
    if (scenario == "rename_whiteout") {
      return -Rename2(kRootInode, "f", kRootInode, "g", RENAME_WHITEOUT).error;
    }
    if (scenario == "setattr") return -Chmod(f_, S_IFREG | 0600).error;
    return -Fsyncdir(kRootInode).error;  // "fsyncdir"
  }

  void TestBody() override {}

  BackingCallSweep sweep_;
  InodeId d_ = 0;
  InodeId f_ = 0;
  uint64_t fh_ = 0;
};

struct InterruptCase {
  std::string scenario;
  // Its backing call hooks after an interrupt, besides a listing's
  // getdents64 calls and probes: the longest stretch of them with no
  // interruption point before one, less the one the interrupt arrives at.
  int run = 0;
  // Sweep only the first this many backing calls (-1: all).
  int max_at = -1;
};

// The runs, in hooks (an OpenNode is three: open_by_handle_at, its identity
// statx and ReadGeneration; a refresh is an OpenNode and a statx): the code's
// form of the model's Run(kind). 0: a population (the rest of its OpenNode
// and statx), a getattr, an opendir, a held getattr (the rest of a refresh
// or held fill) and a write. 1: an fsyncdir (the fsync after its open), a
// readdirplus (its first entry's refresh), a release (its held fill) and a
// mutation past its syscall (the opens before it, the syscall, the refreshes
// after). A lookup's reply entry may take a whole refresh: it cannot reply
// short (formal/README.md).
const InterruptCase kInterruptCases[] = {
    {.scenario = "lookup", .run = 3},
    {.scenario = "lookup_refresh", .run = 4},
    {.scenario = "readdir_uncached", .run = 3},
    {.scenario = "readdir_empty", .run = 3},
    // Its listing's first calls only: the probes after are as above.
    {.scenario = "readdir_large", .run = 3, .max_at = 8},
    {.scenario = "readdirplus", .run = 4},
    {.scenario = "readdirplus_parent", .run = 4},
    {.scenario = "getattr", .run = 3},
    {.scenario = "getattr_held", .run = 0},
    {.scenario = "opendir", .run = 3},
    {.scenario = "create", .run = 4},
    {.scenario = "create_file", .run = 8},
    {.scenario = "unlink", .run = 4},
    {.scenario = "rename", .run = 8},
    {.scenario = "rename_whiteout", .run = 8},
    {.scenario = "setattr", .run = 11},
    {.scenario = "write", .run = 0},
    {.scenario = "release", .run = 1},
    {.scenario = "fsyncdir", .run = 1},
};

// What `c`'s request did after an interrupt that arrived at its `at`-th
// backing call (-1: before the first), and whether that is within its run.
struct SweepRun {
  std::string what;
  size_t after = 0;
  bool within = true;
};
SweepRun RunInterrupted(const InterruptCase &c, int at, int total) {
  InterruptRun run;
  run.Begin(c.scenario);
  InterruptRun::Outcome outcome = run.Run(c.scenario, at);
  run.End();
  const std::vector<std::string> &after = outcome.after;
  int64_t getdents = absl::c_count(after, "getdents64");
  int64_t probes = absl::c_count(after, "ProbeChild");
  int64_t other = static_cast<int64_t>(after.size()) - getdents - probes;
  return {
      .what = absl::StrCat(
          c.scenario, " interrupted ",
          at == -1 ? "before its first backing call"
                   : absl::StrCat("at backing call ", at),
          " of ", total, ", replied ",
          outcome.error == 0 ? "OK" : ErrnoToErrorName(outcome.error),
          ", then: ", absl::StrJoin(after, "; ")),
      .after = after.size(),
      .within =
          getdents == 0 && std::cmp_less(probes, kProbesPerInterruptionPoint) &&
          other <= c.run && (outcome.error == 0 || outcome.error == EINTR),
  };
}

TEST(InterruptSweepTest, BackingCallsAfterAnInterruptStayWithinTheRun) {
  std::vector<std::string> findings;
  for (const InterruptCase &c : kInterruptCases) {
    std::vector<std::string> every;
    {
      InterruptRun run;
      run.Begin(c.scenario);
      every = run.Run(c.scenario, std::nullopt).every;
      run.End();
    }
    int total = static_cast<int>(every.size());
    int n = c.max_at < 0 ? total : std::min(total, c.max_at);
    SweepRun worst;
    for (int at = -1; at < n; ++at) {
      SweepRun r = RunInterrupted(c, at, total);
      if (!r.within) findings.push_back(r.what);
      if (r.after >= worst.after) worst = std::move(r);
    }
    // For the log: the request's calls, and its longest run after an
    // interrupt.
    std::cout << "INTERRUPT-SWEEP " << c.scenario << ": " << total
              << " backing calls ("
              << absl::StrJoin(absl::MakeConstSpan(every).first(
                                   std::min<size_t>(every.size(), 12)),
                               "; ")
              << (total > 12 ? "; ..." : "")
              << "); the longest run after an interrupt: " << worst.what
              << '\n';
  }
  EXPECT_THAT(findings, ::testing::IsEmpty());
}

// A whiteout rename interrupted at its syscall (the interrupt pending from
// the renameat2 call on): the rename happened, so it replies 0 (never EINTR);
// the old name is unknown and the new name is the source.
TEST(InterruptSweepTest, AWhiteoutRenameInterruptedAtItsSyscallStillReplies0) {
  constexpr std::string_view kScenario = "rename_whiteout";
  std::vector<std::string> every;
  {
    InterruptRun run;
    run.Begin(kScenario);
    every = run.Run(kScenario, std::nullopt).every;
    run.End();
  }
  auto syscall = absl::c_find(every, "renameat2");
  ASSERT_NE(syscall, every.end());

  InterruptRun run;
  run.Begin(kScenario);
  InterruptRun::Outcome outcome =
      run.Run(kScenario, static_cast<int>(syscall - every.begin()));
  EXPECT_EQ(outcome.error, 0);
  run.ExpectOldNameUnknownAndNewNameTheSource();
  run.End();
}

// --- The fault sweep (step 26.6) ---------------------------------------------
//
// Short workloads, one per operation type, each run once recording the
// backing call sites it reaches (a site: a ProtocolEvents::BackingCall
// hook's location and the k-th wrapped libc call after it, see FaultSweep);
// then, for each site, the workload again on a fresh tree and cache with
// that site's first call failed: with EIO, and with every errno the code
// branches on for that call (ErrnosFor). After each run: the invariant
// checks over everything (CheckAll, the status API), then a recovery (an
// unclean Startup on the same database, as after a crash right then) and
// the checks again. Bounded by call site, never "every N-th call of a long
// workload". A violation is a finding: the test fails, naming it.

// One fresh fixture per sweep run: its own source tree, cache database,
// DirCacheFS and checker (in record mode: a violation is collected, not
// fatal).
class FaultIteration : public DirCacheFSTest {
 public:
  void TestBody() override {}

  void Begin() {
    SetUp();
    MakeTree();
    Start();
    checker_->RecordViolations(true);
    checker_->ObserveBackingCalls(SweepAtHook);
  }

  void End() {
    checker_->ObserveBackingCalls({});
    TearDown();
  }

  // For the self-check: the in-memory flag says the dirty set is empty.
  void BreakDirtyAny() { ctx_.dirty.any = false; }

  // What every workload starts from.
  void MakeTree() {
    for (const char *f : {"f1", "f2", "f3"}) {
      WriteFile(Path(f));
      AppendToFile(Path(f), "contents");
    }
    for (const char *d : {"d", "e1", "e2"}) {
      ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(d), 0755), IsOk());
    }
    WriteFile(Path("d/g1"));
    WriteFile(Path("d/g2"));
    const std::string value = "v";
    ASSERT_THAT(
        BackingSetxattr(
            Path("f1"), "user.k",
            std::span<const uint8_t>(
                reinterpret_cast<const uint8_t *>(value.data()), value.size()),
            0),
        IsOk());
    ASSERT_THAT(BackingSymlinkat("f1", DirFd::Cwd(), Path("s")), IsOk());
  }

  InodeId L(InodeId parent, std::string_view name) {
    auto [reply, entry] = Lookup(parent, name);
    return reply.error == 0 ? static_cast<InodeId>(entry.nodeid) : 0;
  }

  Reply Simple(uint32_t opcode, InodeId id, std::string_view name) {
    std::string body(name);
    body.push_back('\0');
    return Send(opcode, static_cast<uint64_t>(id), body);
  }

  Reply Setattr(InodeId id, uint32_t valid, uint64_t size) {
    struct fuse_setattr_in in = {};
    in.valid = valid;
    in.size = size;
    in.atime = 1000;
    in.mtime = 2000;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body);
  }

  Reply Releasedir(InodeId id) {
    struct fuse_release_in in = {};
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_RELEASEDIR, static_cast<uint64_t>(id), body);
  }

  void OpenRelease(InodeId id, int flags) {
    if (id == 0) return;
    auto [open, fh] = Open(id, flags);
    if (open.error == 0) Release(id, fh);
  }

  // The workloads: about ten requests each, ignoring their replies (a
  // failed request is the point; what it leaves behind is what is checked).
  void Run(std::string_view workload) {
    if (workload == "lookup") {
      for (const char *n : {"f1", "f2", "f3", "d", "s", "missing"}) {
        L(kRootInode, n);
      }
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        L(d, "g1");
        L(d, "missing");
      }
      if (InodeId f = L(kRootInode, "f1"); f != 0) Getattr(f);
    } else if (workload == "create") {
      for (const char *n : {"c1", "c2", "c3"}) {
        Created c = Create(kRootInode, n, O_RDWR);
        if (c.reply.error == 0) Release(c.id, c.fh);
      }
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        Created c = Create(d, "c4", O_WRONLY);
        if (c.reply.error == 0) Release(c.id, c.fh);
      }
      Create(kRootInode, "f1", O_RDWR | O_EXCL);  // EEXIST
    } else if (workload == "write") {
      if (InodeId f = L(kRootInode, "f1"); f != 0) {
        auto [open, fh] = Open(f, O_RDWR);
        if (open.error == 0) {
          Write(f, fh, "abc", 0);
          Write(f, fh, "defgh", 3);
          Fsync(f, fh);
          Release(f, fh);
        }
        OpenRelease(f, O_RDONLY);
        Getattr(f);
      }
    } else if (workload == "unlink") {
      L(kRootInode, "f1");
      L(kRootInode, "f2");
      Unlink(kRootInode, "f1");
      Unlink(kRootInode, "f2");
      Unlink(kRootInode, "missing");
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        L(d, "g1");
        Unlink(d, "g1");
        Unlink(d, "g2");
      }
    } else if (workload == "rename") {
      InodeId d = L(kRootInode, "d");
      L(kRootInode, "f1");
      Rename(kRootInode, "f1", kRootInode, "r1");
      Rename(kRootInode, "f2", kRootInode, "f3");  // over an existing file
      if (d != 0) {
        Rename(kRootInode, "f3", d, "g1");
        Rename(d, "g2", kRootInode, "r2");
      }
      Rename(kRootInode, "missing", kRootInode, "r3");
    } else if (workload == "mkdir") {
      Mkdir(kRootInode, "m1");
      Mkdir(kRootInode, "m2");
      Mkdir(kRootInode, "d");  // EEXIST
      if (InodeId d = L(kRootInode, "d"); d != 0) Mkdir(d, "m3");
      if (InodeId m = L(kRootInode, "m1"); m != 0) Mkdir(m, "m4");
    } else if (workload == "rmdir") {
      L(kRootInode, "e1");
      Simple(FUSE_RMDIR, kRootInode, "e1");
      Simple(FUSE_RMDIR, kRootInode, "e2");
      Simple(FUSE_RMDIR, kRootInode, "d");  // ENOTEMPTY
      Simple(FUSE_RMDIR, kRootInode, "missing");
      Simple(FUSE_RMDIR, kRootInode, "f1");  // ENOTDIR
    } else if (workload == "setattr") {
      if (InodeId f = L(kRootInode, "f1"); f != 0) {
        Chmod(f, 0600);
        Setattr(f, FATTR_SIZE, 2);
        Setattr(f, FATTR_ATIME | FATTR_MTIME, 0);
        Getattr(f);
      }
      if (InodeId d = L(kRootInode, "d"); d != 0) Chmod(d, 0700);
      if (InodeId s = L(kRootInode, "s"); s != 0) {
        Setattr(s, FATTR_ATIME | FATTR_MTIME, 0);
      }
    } else if (workload == "xattr") {
      if (InodeId f = L(kRootInode, "f1"); f != 0) {
        Setxattr(f, "user.a", "1");
        Getxattr(f, "user.a");
        Getxattr(f, "user.k");
        Getxattr(f, "user.missing");
        Listxattr(f);
        Simple(FUSE_REMOVEXATTR, f, "user.a");
        Simple(FUSE_REMOVEXATTR, f, "user.missing");
      }
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        Setxattr(d, "user.b", "2");
        Listxattr(d);
      }
    } else if (workload == "readdir") {
      Opendir(kRootInode);
      (void)List(kRootInode, true);
      (void)List(kRootInode, false);
      Releasedir(kRootInode);
      if (InodeId d = L(kRootInode, "d"); d != 0) {
        Opendir(d);
        (void)List(d, true);
        Releasedir(d);
      }
    } else if (workload == "open-release") {
      InodeId f = L(kRootInode, "f1");
      OpenRelease(f, O_RDONLY);
      OpenRelease(f, O_RDWR);
      OpenRelease(f, O_WRONLY | O_TRUNC);
      OpenRelease(L(kRootInode, "f2"), O_RDWR | O_APPEND);
      OpenRelease(L(kRootInode, "d"), O_RDONLY | O_DIRECTORY);
    } else if (workload == "forget") {
      InodeId f1 = L(kRootInode, "f1");
      L(kRootInode, "f1");
      InodeId f2 = L(kRootInode, "f2");
      InodeId d = L(kRootInode, "d");
      InodeId f3 = L(kRootInode, "f3");
      OpenRelease(f3, O_RDWR);  // written: its last FORGET reconciles it
      if (f1 != 0) Forget(f1, 2);
      std::vector<std::pair<InodeId, uint64_t>> batch;
      for (InodeId id : {f2, d}) {
        if (id != 0) batch.emplace_back(id, 1);
      }
      if (!batch.empty()) BatchForget(batch);
      if (f3 != 0) Forget(f3, 1);
    }
  }

  // The invariants now, then after an unclean start on the same database
  // (Startup in a new Context: the process died right here). Every
  // violation, as found.
  std::vector<std::string> CheckAndRecover() {
    std::vector<std::string> found;
    if (absl::Status s = checker_->CheckAll(ctx_, Book()); !s.ok()) {
      found.push_back(absl::StrCat("after the workload: ", s));
    }
    MountFds mounts;
    Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
    ctx.events = observers_.get();
    absl::StatusOr<FileDescriptor> source = OpenSource();
    absl::Status started =
        !source.ok() ? source.status()
        : SetCleanShutdown(db_, false).ok()
            ? Startup(ctx, *std::move(source), "boot", kMountId)
            : absl::InternalError("SetCleanShutdown");
    if (!started.ok()) {
      found.push_back(absl::StrCat("recovery failed: ", started.ToString()));
    } else if (absl::Status s = checker_->CheckAll(ctx, nullptr); !s.ok()) {
      found.push_back(absl::StrCat("after recovery: ", s));
    }
    for (const std::string &v : checker_->violations()) {
      found.push_back(absl::StrCat("hook: ", v));
    }
    // From here on ctx_ is the dead process's memory (see Restart).
    observers_->Remove(checker_.get());
    return found;
  }
};

// `err`'s name, for a finding.
std::string ErrnoName(int err) { return ErrnoToErrorName(err); }

// The errnos to fail `call` with: EIO, and those the code branches on for
// it (backing.cc, dir_cache_fs.cc, device_id.cc): ENOENT (a probe's
// openat: the name vanished), EACCES (MakeBackingFile's read-only
// fallback), ESTALE and EPERM (OpenNode's open_by_handle_at), ENODATA,
// EOPNOTSUPP and ERANGE (the xattr reads and their retry). EEXIST, ENOSPC
// and ENAMETOOLONG have no branch: EIO stands for them.
std::vector<int> ErrnosFor(std::string_view call) {
  if (call == "openat") return {EIO, ENOENT, EACCES};
  if (call == "open_by_handle_at") return {EIO, ESTALE, EPERM};
  if (call == "getxattr" || call == "listxattr" || call == "fgetxattr" ||
      call == "flistxattr") {
    return {EIO, ENODATA, EOPNOTSUPP, ERANGE};
  }
  return {EIO};
}

constexpr const char *kWorkloads[] = {
    "lookup", "create",  "write", "unlink",  "rename",       "mkdir",
    "rmdir",  "setattr", "xattr", "readdir", "open-release", "forget"};

struct SweepResult {
  int hooks = 0;  // hook locations reached
  int calls = 0;  // new sites failed
  int iterations = 0;
  std::vector<std::string> silent;  // hooks with no wrapped call after them
  std::vector<std::string> findings;
};

// Records `workload`'s sites, then fails each in turn that is not in
// `done` (a site an earlier workload already failed: bounded by call
// site, each is failed once), adding it. `breaker` (the self-check) runs
// after each faulted workload; at most `max_iterations` if not -1.
SweepResult SweepWorkload(
    std::string_view workload, absl::flat_hash_set<std::string> &done,
    absl::AnyInvocable<void(FaultIteration &)> breaker = {},
    int max_iterations = -1) {
  SweepResult result;
  FaultSweep &f = Sweep();
  f = FaultSweep();
  {
    FaultIteration it;
    it.Begin();
    f.recording = true;
    it.Run(workload);
    f.recording = false;
    f.at.clear();
    for (const std::string &v : it.CheckAndRecover()) {
      result.findings.push_back(absl::StrCat(workload, " (no fault): ", v));
    }
    it.End();
  }
  const std::vector<FaultSweep::Site> sites = f.sites;
  result.hooks = static_cast<int>(f.hooks.size());
  for (const std::string &hook : f.hooks) {
    bool calls = false;
    for (const FaultSweep::Site &site : sites) {
      calls = calls || site.hook == hook;
    }
    if (!calls && done.insert(hook).second) result.silent.push_back(hook);
  }
  for (const FaultSweep::Site &site : sites) {
    if (result.iterations == max_iterations) break;
    const std::string key =
        absl::StrCat(site.hook, " ", site.call, " #", site.j);
    if (!done.insert(key).second) continue;
    ++result.calls;
    for (int err : ErrnosFor(site.call)) {
      f = FaultSweep();
      FaultIteration it;
      it.Begin();  // (Start's own backing calls are not the workload's.)
      f.target = site;
      f.err = err;
      it.Run(workload);
      const std::string fired = f.fired;
      f = FaultSweep();  // Nothing fails during the checks and recovery.
      if (breaker) breaker(it);
      const std::string what =
          absl::StrCat(workload, ": ", key, " failed with ", ErrnoName(err));
      if (fired.empty()) {
        result.findings.push_back(absl::StrCat(what, ": never reached"));
      }
      for (const std::string &v : it.CheckAndRecover()) {
        result.findings.push_back(absl::StrCat(what, ": ", v));
      }
      it.End();
      ++result.iterations;
    }
  }
  return result;
}

// The clock, for the sweep's report of its own timing. Read through the
// wrapper: the raw-syscall rule refuses absl::Now in tests.
absl::Time ClockNow() {
  const absl::StatusOr<struct timespec> now =
      syscalls::clock_gettime(CLOCK_MONOTONIC);
  CHECK_OK(now) << "clock_gettime(CLOCK_MONOTONIC)";
  return absl::TimeFromTimespec(*now);
}

TEST(FaultSitesTest, EveryBackingCallSiteFailedOnce) {
  const absl::Time start = ClockNow();
  SweepResult all;
  absl::flat_hash_set<std::string> done;
  for (const char *workload : kWorkloads) {
    const absl::Time began = ClockNow();
    SweepResult r = SweepWorkload(workload, done);
    std::cout << "FAULT-SWEEP " << workload << ": " << r.hooks
              << " hooks reached, " << r.calls << " new sites, " << r.iterations
              << " iterations, "
              << absl::ToInt64Milliseconds(ClockNow() - began) << " ms" << '\n';
    all.hooks += r.hooks;
    all.calls += r.calls;
    all.iterations += r.iterations;
    all.silent.insert(all.silent.end(), r.silent.begin(), r.silent.end());
    all.findings.insert(all.findings.end(), r.findings.begin(),
                        r.findings.end());
  }
  std::cout << "FAULT-SWEEP total: " << all.calls << " sites, "
            << all.iterations << " iterations, "
            << absl::ToInt64Milliseconds(ClockNow() - start)
            << " ms; hooks with no wrapped call after them (not failed): "
            << absl::StrJoin(all.silent, " ") << '\n';
  EXPECT_GT(all.calls, 0);
  EXPECT_THAT(all.findings, ::testing::IsEmpty());
}

// The sweep's self-check: an iteration that breaks an invariant is
// reported, naming the site it failed.
TEST(FaultSitesTest, SweepReportsABrokenInvariant) {
  absl::flat_hash_set<std::string> done;
  SweepResult r = SweepWorkload(
      "mkdir", done,
      [](FaultIteration &it) {
        // A phase 1 left its dirty row; the in-memory flag says none.
        it.BreakDirtyAny();
      },
      /*max_iterations=*/3);
  ASSERT_GT(r.iterations, 0);
  EXPECT_THAT(
      r.findings,
      Contains(::testing::HasSubstr("dirty-set: Context::dirty.any is false")));
}

// --- CacheDisagreements (dcfs/testonly/cache_vs_backing.h) ----------------
//
// The crash sweep's comparison of the cache with the backing filesystem:
// each kind of disagreement it reports, made by changing the backing
// behind dcfs's back or a row of the cache, and a cache that agrees.

class CacheDisagreementsTest : public DirCacheFSTest {
 protected:
  // f (a file with user.k), g (a file), d and e (empty directories), s (a
  // symlink to f), all cached: the root and d listed whole with their
  // attributes, user.k's value and f's xattr set, g's user.gone (an absent
  // row: set and removed through dcfs), e's "x" (an absent dentry in a
  // directory not listed whole), s's target.
  void Populate() {
    WriteFile(Path("f"), "contents");
    WriteFile(Path("g"));
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), kDirMode), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("e"), kDirMode), IsOk());
    ASSERT_THAT(BackingSymlinkat("f", DirFd::Cwd(), Path("s")), IsOk());
    ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", Bytes("v"), 0), IsOk());
    Start();
    ASSERT_THAT(List(kRootInode, true), IsOk());
    ASSERT_OK_AND_ASSIGN(f_, Id("f"));
    ASSERT_OK_AND_ASSIGN(g_, Id("g"));
    ASSERT_OK_AND_ASSIGN(d_, Id("d"));
    ASSERT_OK_AND_ASSIGN(s_, Id("s"));
    ASSERT_OK_AND_ASSIGN(e_, Id("e"));
    ASSERT_THAT(List(d_, true), IsOk());
    // An absent row, made by hand: a lookup in a small directory lists it
    // whole, and a complete listing keeps no absent rows.
    Sql(
        absl::StrCat("UPDATE directories SET children_complete = 0 WHERE "
                     "inode = ",
                     e_));
    Sql(absl::StrCat("INSERT INTO dentries (parent, name, state) VALUES (", e_,
                     ", CAST('x' AS BLOB), 'absent')"));
    ASSERT_EQ(Getxattr(f_, "user.k").error, 0);
    ASSERT_EQ(Listxattr(f_).error, 0);
    ASSERT_EQ(Setxattr(g_, "user.gone", "1").error, 0);
    ASSERT_EQ(Removexattr(g_, "user.gone").error, 0);
    ASSERT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(s_), "").error, 0);
  }

  std::vector<std::string> Found() {
    absl::StatusOr<std::vector<std::string>> found = CacheDisagreements(ctx_);
    EXPECT_THAT(found, IsOk());
    return found.ok() ? *found : std::vector<std::string>{};
  }

  static std::span<const uint8_t> Bytes(std::string_view s) {
    return {reinterpret_cast<const uint8_t *>(s.data()), s.size()};
  }

  void Sql(std::string_view sql) { ASSERT_THAT(db_.Exec(sql), IsOk()); }

  static constexpr mode_t kDirMode = 0755;
  InodeId f_ = 0;
  InodeId g_ = 0;
  InodeId d_ = 0;
  InodeId s_ = 0;
  InodeId e_ = 0;
};

TEST_F(CacheDisagreementsTest, ACacheThatAgreesReportsNothing) {
  Populate();
  EXPECT_THAT(Found(), ::testing::IsEmpty());
}

TEST_F(CacheDisagreementsTest, ValidAttributesOfAGoneObject) {
  Populate();
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("g"), 0), IsOk());
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("row ", g_,
                                              ": valid attributes of an object "
                                              "that is gone"))));
}

TEST_F(CacheDisagreementsTest, AHandleThatReachesAnotherInode) {
  Populate();
  Sql(
      absl::StrCat("UPDATE inodes SET backing_ino = backing_ino + 1000 "
                   "WHERE id = ",
                   f_));
  EXPECT_THAT(Found(), Contains(HasSubstr(absl::StrCat(
                           "row ", f_, ": its handle reaches inode"))));
}

// Each attribute the comparison reads, changed in the row and put back.
TEST_F(CacheDisagreementsTest, EachAttributeThatDiffers) {
  Populate();
  struct Case {
    std::string_view field;
    std::string_view change;
    std::string_view back;
  };
  for (const Case &c : std::vector<Case>{
           {.field = " mode ",
            .change = "mode = mode + 1",
            .back = "mode = mode - 1"},
           {.field = " nlink ",
            .change = "nlink = nlink + 1",
            .back = "nlink = nlink - 1"},
           {.field = " uid ",
            .change = "uid = uid + 1",
            .back = "uid = uid - 1"},
           {.field = " gid ",
            .change = "gid = gid + 1",
            .back = "gid = gid - 1"},
           {.field = " rdev ",
            .change = "rdev = rdev + 1",
            .back = "rdev = rdev - 1"},
           {.field = " size ",
            .change = "size = size + 1",
            .back = "size = size - 1"},
           {.field = " mtime ",
            .change = "mtime_s = mtime_s + 1",
            .back = "mtime_s = mtime_s - 1"},
           {.field = " ctime ",
            .change = "ctime_s = ctime_s + 1",
            .back = "ctime_s = ctime_s - 1"},
       }) {
    SCOPED_TRACE(c.field);
    std::string where = absl::StrCat(" WHERE id = ", f_);
    Sql(absl::StrCat("UPDATE inodes SET ", c.change, where));
    EXPECT_THAT(Found(), Contains(AllOf(HasSubstr(absl::StrCat("row ", f_,
                                                               ": valid "
                                                               "attributes")),
                                        HasSubstr(c.field))));
    Sql(absl::StrCat("UPDATE inodes SET ", c.back, where));
  }
  EXPECT_THAT(Found(), ::testing::IsEmpty()) << "every change put back";
}

// Valid attributes with no times: the row cannot say the object's.
TEST_F(CacheDisagreementsTest, ValidAttributesWithNoTimes) {
  Populate();
  Sql(
      absl::StrCat("UPDATE inodes SET atime_s = NULL, atime_ns = NULL, "
                   "mtime_s = NULL, mtime_ns = NULL, ctime_s = NULL, "
                   "ctime_ns = NULL WHERE id = ",
                   f_));
  EXPECT_THAT(Found(), Contains(HasSubstr(" times none/some")));
  // Not current any more, so that TearDown's checks of the row hold.
  Sql(absl::StrCat("UPDATE inodes SET attrs_valid = 0 WHERE id = ", f_));
}

TEST_F(CacheDisagreementsTest, APresentNameTheDirectoryDoesNotHold) {
  Populate();
  ASSERT_THAT(
      BackingRenameat2(DirFd::Cwd(), Path("g"), DirFd::Cwd(), Path("d/g"), 0),
      IsOk());
  EXPECT_THAT(Found(), Contains(HasSubstr(absl::StrCat(
                           "dentry 1/\"g\": present (row ", g_,
                           "), but the directory does not hold it"))));
}

TEST_F(CacheDisagreementsTest, AnAbsentNameTheDirectoryHolds) {
  Populate();
  WriteFile(Path("e/x"));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("dentry ", e_,
                                              "/\"x\": absent, but the "
                                              "directory holds it"))));
}

// f and g swap names behind dcfs: each name holds the other's object.
TEST_F(CacheDisagreementsTest, ANameThatHoldsAnotherObject) {
  Populate();
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"),
                               RENAME_EXCHANGE),
              IsOk());
  EXPECT_THAT(Found(), Contains(HasSubstr(absl::StrCat(
                           "dentry 1/\"f\": names row ", f_, " (inode"))));
}

// g's object goes and a new file takes its name: the dentry names a row
// whose object is gone, whatever inode number the new file got.
TEST_F(CacheDisagreementsTest, ANameWhoseRowsObjectIsGone) {
  Populate();
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("g"), 0), IsOk());
  WriteFile(Path("g"));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("dentry 1/\"g\": names row ", g_,
                                              ", whose object is gone"))));
}

TEST_F(CacheDisagreementsTest, NamesInADirectoryThatIsGone) {
  Populate();
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("d"), AT_REMOVEDIR), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("e"), AT_REMOVEDIR), IsOk());
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("dentry ", e_,
                                              "/\"x\" (absent): its directory "
                                              "is gone"))));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("directory ", d_,
                                              ": a complete listing of a "
                                              "directory that is gone"))));
}

TEST_F(CacheDisagreementsTest, ACompleteListingThatMissesAName) {
  Populate();
  WriteFile(Path("new"));
  EXPECT_THAT(Found(), Contains(HasSubstr("directory 1: complete, but "
                                          "\"new\" on the backing")));
}

TEST_F(CacheDisagreementsTest, AnXattrValueThatDiffers) {
  Populate();
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.k", Bytes("w2"), 0), IsOk());
  EXPECT_THAT(Found(), Contains(HasSubstr(absl::StrCat(
                           "xattr ", f_,
                           "/\"user.k\": present (1 bytes), "
                           "the object's value differs (2 bytes)"))));
}

TEST_F(CacheDisagreementsTest, APresentXattrTheObjectLacks) {
  Populate();
  ASSERT_THAT(BackingRemovexattr(Path("f"), "user.k"), IsOk());
  EXPECT_THAT(
      Found(),
      Contains(HasSubstr(absl::StrCat("xattr ", f_,
                                      "/\"user.k\": present, the object "
                                      "has none"))));
}

TEST_F(CacheDisagreementsTest, AnAbsentXattrTheObjectHas) {
  Populate();
  ASSERT_THAT(BackingSetxattr(Path("g"), "user.gone", Bytes("1"), 0), IsOk());
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("xattr ", g_,
                                              "/\"user.gone\": absent, the "
                                              "object has it"))));
}

TEST_F(CacheDisagreementsTest, ACompleteXattrSetThatMissesAName) {
  Populate();
  ASSERT_THAT(BackingSetxattr(Path("f"), "user.extra", Bytes("1"), 0), IsOk());
  EXPECT_THAT(
      Found(),
      Contains(HasSubstr(absl::StrCat("row ", f_,
                                      ": xattrs complete, but the object's "
                                      "\"user.extra\""))));
}

// A symlink's cached xattrs are compared too, read as dcfs reads them
// (through the symlink's own O_PATH descriptor): a row the object lacks.
TEST_F(CacheDisagreementsTest, AStaleXattrRowOfASymlink) {
  Populate();
  Sql(absl::StrCat("INSERT INTO xattrs (inode, name, state, value) VALUES (",
                   s_,
                   ", CAST('trusted.x' AS BLOB), 'present', CAST('v' AS "
                   "BLOB))"));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("xattr ", s_,
                                              "/\"trusted.x\": present, the "
                                              "object has none"))));
}

TEST_F(CacheDisagreementsTest, ASymlinkTargetThatDiffers) {
  Populate();
  Sql(
      absl::StrCat("UPDATE symlinks SET target = CAST('g' AS BLOB) WHERE "
                   "inode = ",
                   s_));
  EXPECT_THAT(Found(),
              Contains(HasSubstr(absl::StrCat("symlink ", s_,
                                              ": target \"g\", the object's "
                                              "\"f\""))));
}

// --- The crash sweep ------------------------------------------------------
//
// A daemon crash loses the process's memory and nothing else: the cache
// keeps every committed transaction (the next opener rolls back one left
// open) and the backing filesystem every syscall made. The sweep crashes
// right before each transaction begins (ProtocolEvents::SqliteTransaction)
// and each BackingCall site, and once after the workload. A site may make
// several durable syscalls after its one BackingCall (SetAttrFd: ftruncate,
// fchownat, chmod, utimensat; WriteFile: a loop of pwrite); a crash between
// those is not covered (row F185).

// The sweep's state: the points a recording run reached, in order; in a
// crashed child, the point to die at. A workload is deterministic (the same
// tree, requests and code), so the n-th point recorded is the crashed run's.
struct CrashSweep {
  bool recording = false;
  std::vector<std::string> points;
  // Recording: the SQL of each write stepped outside any transaction.
  std::vector<std::string> autocommit_writes;
  int target = -1;
  // The recording run's labels: each point up to `target` must be its.
  std::span<const std::string> expected;
  int seen = 0;
  // The crashed child's end of the channel it names a wrong point on.
  const FileDescriptor *report = nullptr;
};

CrashSweep &Crashes() {
  static auto *sweep = new CrashSweep();
  return *sweep;
}

// The exit statuses of a crashed run's child: none is ASan's (1), a
// failed gtest's or a signal's (128 and up).
constexpr int kCrashedAtPoint = 70;
constexpr int kWorkloadEnded = 71;
constexpr int kChildSetupFailed = 72;
constexpr int kWrongPoint = 73;       // its label is not the recorded one
constexpr int kChildTestFailed = 74;  // a gtest assertion failed before it

// The crashed child's end, at its point or after its workload: a failed
// assertion first, as its own status (the parent cannot see the child's
// gtest results).
[[noreturn]] void EndCrashedChild(int status) {
  syscalls::_exit(::testing::Test::HasFailure() ? kChildTestFailed : status);
}

// What a point past the recording run's last stands for in a report.
constexpr std::string_view kNoRecordedPoint =
    "(none: past the recorded points)";

// A crash point: recorded, or, in a crashed child, the process's end if it
// is the one: _exit, as SIGKILL ends a daemon (no destructor runs, nothing
// more is written). Every point up to it is compared with the recorded
// run's: one whose label differs is a run that took another path, which
// the child names (index and label) to the parent and ends with its own
// status, so that no crash is checked at the wrong boundary.
void CrashPoint(std::string_view label) {
  CrashSweep &c = Crashes();
  if (c.recording) {
    c.points.emplace_back(label);
    return;
  }
  int index = c.seen++;
  // Past the recorded points a run has taken another path too.
  std::string_view want = std::cmp_less(index, c.expected.size())
                              ? std::string_view(c.expected[index])
                              : std::string_view(kNoRecordedPoint);
  if (label != want) {
    if (c.report != nullptr) {
      std::string named = absl::StrCat(index, "\t", label);
      BackingWrite(*c.report, named.data(), named.size()).IgnoreError();
    }
    syscalls::_exit(kWrongPoint);
  }
  if (index == c.target) EndCrashedChild(kCrashedAtPoint);
}

// Recording: whether `sql`, about to be stepped on the harness's database,
// writes while no transaction is open. Such a write commits by itself,
// with no crash point before its commit (SqliteTransaction is the BEGIN's).
// Not counted: a BEGIN, which opens the transaction (SQLite calls BEGIN
// IMMEDIATE a write: sqlite3_stmt_readonly), and the invariant checker's
// own statements (marked "/*invariant-checker*/"), which are not dcfs's.
void CheckAutocommitWrite(std::string_view sql) {
  ::sqlite3 *db = HarnessDb();
  if (db == nullptr || sqlite3_get_autocommit(db) == 0) return;
  if (absl::StartsWith(sql, "BEGIN") ||
      absl::StartsWith(sql, "/*invariant-checker*/")) {
    return;
  }
  for (sqlite3_stmt *stmt = sqlite3_next_stmt(db, nullptr); stmt != nullptr;
       stmt = sqlite3_next_stmt(db, stmt)) {
    if (sql == sqlite3_sql(stmt) && sqlite3_stmt_readonly(stmt) == 0) {
      Crashes().autocommit_writes.emplace_back(sql);
      return;
    }
  }
}

class CrashPoints final : public ProtocolEvents {
 public:
  void BackingCall(Context &, std::string_view what,
                   absl::SourceLocation site) override {
    CrashPoint(absl::StrCat("before ", what, " (", site.file_name(), ":",
                            site.line(), ")"));
  }
  void SqliteTransaction(bool durable) override {
    CrashPoint(durable ? "before a durable transaction"
                       : "before a transaction");
  }
  void SqliteStep(std::string_view sql) override {
    if (Crashes().recording) CheckAutocommitWrite(sql);
  }
};

// Every run of the sweep starts with this boot id: its crashes are the
// daemon's, not the machine's (StartRun: "the daemon died; same boot").
constexpr std::string_view kCrashBoot = "boot";

// The mode a traced crash's chmod gives a directory.
constexpr mode_t kOwnerOnly = 0700;

// The workload whose crash points are a recovering start's own (after a
// daemon that mutated and died): the start is crashed at each of them.
constexpr std::string_view kCrashedStart = "crashed-start";

// What a crashed child's unexpected exit status `code` says, the recording
// run's labels `expected`; `channel` holds the index and label of the
// point where it left them, if it named one.
std::string ChildEnd(int code, std::span<const std::string> expected,
                     const FileDescriptor &channel) {
  switch (code) {
    case kWorkloadEnded:
      return "the crash point was never reached";
    case kChildTestFailed:
      return "a test assertion failed in the child (its log says which)";
    case kChildSetupFailed:
      return "the child could not start";
    case kWrongPoint: {
      std::string reached;
      // chosen: a label's length many times over; the loop reads to EOF.
      constexpr size_t kLabelBytes = 512;
      std::array<char, kLabelBytes> buf{};
      while (true) {
        absl::StatusOr<size_t> n = BackingRead(channel, buf.data(), buf.size());
        if (!n.ok() || *n == 0) break;
        reached.append(buf.data(), *n);
      }
      // "index<TAB>label", as CrashPoint names it.
      std::pair<std::string_view, std::string_view> named =
          absl::StrSplit(reached, absl::MaxSplits('\t', 1));
      size_t index = 0;
      std::string_view recorded = kNoRecordedPoint;
      if (absl::SimpleAtoi(named.first, &index) && index < expected.size()) {
        recorded = expected[index];
      }
      return absl::StrCat("the run took another path at point #", named.first,
                          ": recorded \"", recorded, "\", reached \"",
                          named.second, "\"");
    }
    default:
      return absl::StrCat("the child exited ", code);
  }
}

// The interior fields of a SETATTR: size, owner, group, mode and both
// times, which SetAttrFd makes in turn after its one BackingCall.
constexpr uint32_t kSetattrAll =
    FATTR_SIZE | FATTR_UID | FATTR_GID | FATTR_MODE | FATTR_ATIME | FATTR_MTIME;
// The owner and group a chown workload gives a file.
constexpr uint32_t kOtherOwner = 1000;

// One run of the sweep: the recording run in this process, or a crashed
// child and the start after it here. The fork comes before the child's
// Start, while this process has one thread.
class CrashIteration : public FaultIteration {
 public:
  // This process's part before the fork: the fixture and the tree.
  void Prepare() {
    SetUp();
    MakeTree();
  }

  void Finish() { TearDown(); }

  // The setattr workload's requests, each of which must succeed (the
  // attributes self-check's fault must leave phase 1 able to begin).
  void ExpectSetattrRepliesSucceed() {
    Prepare();
    Start();
    InodeId f = L(kRootInode, "f1");
    ASSERT_NE(f, 0);
    EXPECT_EQ(Chmod(f, kOwnerOnly).error, 0);
    EXPECT_EQ(Setattr(f, FATTR_SIZE, 2).error, 0);
    EXPECT_EQ(Setattr(f, FATTR_ATIME | FATTR_MTIME, 0).error, 0);
    InodeId d = L(kRootInode, "d");
    ASSERT_NE(d, 0);
    EXPECT_EQ(Chmod(d, kOwnerOnly).error, 0);
    Finish();
  }

  // The points `workload` reaches, in order, from a run in this process,
  // and the writes it steps outside any transaction.
  struct Recorded {
    std::vector<std::string> points;
    std::vector<std::string> autocommit_writes;
  };
  Recorded Record(std::string_view workload) {
    Crashes() = CrashSweep{.recording = true};
    Prepare();
    if (StartWatched(workload, /*traced=*/false)) RunCrashWorkload(workload);
    // Before TearDown's own DESTROY, which is no workload's.
    if (observers_ != nullptr) observers_->Remove(&points_);
    Recorded recorded{
        .points = std::move(Crashes().points),
        .autocommit_writes = std::move(Crashes().autocommit_writes)};
    Crashes() = CrashSweep();
    TearDown();
    return recorded;
  }

  // The child: serves `workload` and dies at point `target`, whose
  // recorded label is `expected`, or ends after the workload if it has
  // fewer points; a wrong point's label goes to `report`.
  [[noreturn]] void CrashChild(std::string_view workload, int target,
                               std::span<const std::string> expected,
                               bool traced, const FileDescriptor &report) {
    Crashes() =
        CrashSweep{.target = target, .expected = expected, .report = &report};
    if (!StartWatched(workload, traced)) syscalls::_exit(kChildSetupFailed);
    RunCrashWorkload(workload);
    EndCrashedChild(kWorkloadEnded);
  }

  // The start after the child died, as main.cc's after a crash (Startup,
  // the same boot), over the cache it left (`breaker`, if given, changes
  // that cache first: the self-check); then what is wrong: the invariant
  // checker over everything, and every current record against the backing.
  std::vector<std::string> RecoverAndCheck(
      bool traced, absl::AnyInvocable<void(sqlite3::Connection &)> &breaker) {
    OpenCache();
    if (HasFatalFailure()) return {"the cache did not open"};
    checker_->RecordViolations(true);
    if (breaker) breaker(db_);
    // A new process knows nothing of the last one's traces: its run lines
    // go to every directory (TraceRecorder::RunStarting).
    if (traced && !Trace(/*begin=*/false)) return {"fflush(stdout) failed"};
    std::vector<std::string> found;
    MountFds mounts;
    Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
    ctx.events = observers_.get();
    absl::StatusOr<FileDescriptor> source = OpenSource();
    absl::Status started =
        source.ok() ? Startup(ctx, *std::move(source), kCrashBoot, kMountId)
                    : source.status();
    if (!started.ok()) {
      found.push_back(absl::StrCat("recovery failed: ", started.ToString()));
    } else {
      Check(ctx, found);
    }
    for (const std::string &v : checker_->violations()) {
      found.push_back(absl::StrCat("hook: ", v));
    }
    return found;
  }

 private:
  // Starts as main.cc does (StartRun leaves the clean flag 0 and records
  // the boot), then watches the crash points; with `traced`, records the
  // directories' traces as the daemon's recorder does (main_recorder.cc).
  // The crashed-start workload watches the start itself instead.
  bool StartWatched(std::string_view workload, bool traced) {
    if (workload == kCrashedStart) return StartAfterACrashWatched();
    Start();
    if (HasFatalFailure() || !StartRun(ctx_, kCrashBoot, kMountId).ok()) {
      return false;
    }
    if (traced && !Trace(/*begin=*/true)) return false;
    observers_->Add(&points_);
    return true;
  }

  // Installs the recorder of the test's trace, as StartTrace names it;
  // `begin` begins every directory's trace. False if stdout's buffer could
  // not be written first.
  bool Trace(bool begin) {
    if (std::fflush(stdout) != 0) return false;
    const ::testing::TestInfo *info =
        ::testing::UnitTest::GetInstance()->current_test_info();
    recorder_ = std::make_unique<TraceRecorder>(
        stdout_fd_.get(),
        absl::StrCat(info->test_suite_name(), ".", info->name()));
    observers_->Add(recorder_.get());
    if (begin) recorder_->BeginAll(ctx_);
    return true;
  }

  void Check(Context &ctx, std::vector<std::string> &found) {
    if (absl::Status s = checker_->CheckAll(ctx, nullptr); !s.ok()) {
      found.push_back(absl::StrCat("after recovery: ", s.ToString()));
    }
    absl::StatusOr<std::vector<std::string>> wrong = CacheDisagreements(ctx);
    if (!wrong.ok()) {
      found.push_back(absl::StrCat("comparing with the backing failed: ",
                                   wrong.status().ToString()));
      return;
    }
    for (const std::string &w : *wrong) {
      found.push_back(absl::StrCat("the cache is wrong: ", w));
    }
  }

  // FaultIteration's workloads, and a mutation of each kind the harness
  // can drive that they leave out, and the traced crashes' one-mutation
  // workloads.
  void RunCrashWorkload(std::string_view workload) {
    using Workload = void (CrashIteration::*)();
    static const auto *const kWorkloads =
        new absl::flat_hash_map<std::string_view, Workload>{
            {"mknod-symlink", &CrashIteration::MknodSymlink},
            {"link", &CrashIteration::Links},
            {"exchange", &CrashIteration::Exchange},
            {"ioctl-flags", &CrashIteration::IoctlFlags},
            {"tmpfile", &CrashIteration::Tmpfiles},
            {"written-forget", &CrashIteration::WrittenForget},
            {"relink", &CrashIteration::Relink},
            {"sync", &CrashIteration::SyncWithAMkdir},
            {"shutdown", &CrashIteration::Shutdown},
            {"one-create", &CrashIteration::OneCreate},
            {"one-mkdir", &CrashIteration::OneMkdir},
            {"one-unlink", &CrashIteration::OneUnlink},
            {"one-rename", &CrashIteration::OneRename},
            {"one-chmod", &CrashIteration::OneChmod},
            {"one-setxattr", &CrashIteration::OneSetxattr},
            {kCrashedStart, &CrashIteration::Nothing},
            {"fallocate", &CrashIteration::FallocateFile},
            {"copy-file-range", &CrashIteration::CopyRange},
            {"chown", &CrashIteration::Chown},
            {"setattr-all", &CrashIteration::SetattrAll},
            {"rename-dirs", &CrashIteration::RenameDirs},
            {"readlink", &CrashIteration::ReadLink},
            {"unlinked-open", &CrashIteration::UnlinkedOpen},
            {"write-no-release", &CrashIteration::WriteNoRelease},
            {"fails-in-child", &CrashIteration::FailsInTheChild},
            {"autocommit-write", &CrashIteration::AutocommitWrite},
        };
    if (auto it = kWorkloads->find(workload); it != kWorkloads->end()) {
      (this->*(it->second))();
    } else {
      Run(workload);
    }
  }

  void MknodSymlink() {
    Send(FUSE_MKNOD, kRootInode, MknodBody("n1"));
    Send(FUSE_SYMLINK, kRootInode, NameBody("l1") + NameBody("f1"));
    if (InodeId d = L(kRootInode, "d"); d != 0) {
      Send(FUSE_SYMLINK, d, NameBody("l2") + NameBody("../f2"));
    }
  }

  void Links() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    Link(f, kRootInode, "h1");
    if (InodeId d = L(kRootInode, "d"); d != 0) Link(f, d, "h2");
    Link(f, kRootInode, "f2");  // EEXIST
  }

  // RENAME_EXCHANGE in one directory and across two, RENAME_NOREPLACE onto
  // no name and onto one (EEXIST).
  void Exchange() {
    L(kRootInode, "f1");
    L(kRootInode, "f2");
    Rename2(kRootInode, "f1", kRootInode, "f2", RENAME_EXCHANGE);
    if (InodeId d = L(kRootInode, "d"); d != 0) {
      L(d, "g1");
      Rename2(kRootInode, "f3", d, "g1", RENAME_EXCHANGE);
      Rename2(d, "g2", kRootInode, "x1", RENAME_NOREPLACE);
    }
    Rename2(kRootInode, "f1", kRootInode, "f2", RENAME_NOREPLACE);
  }

  // FS_IOC_SETFLAGS sets a file's noatime flag and takes it off again.
  void IoctlFlags() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    auto [open, fh] = Open(f, O_RDONLY);
    if (open.error != 0) return;
    Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
    int flags = 0;
    if (get.error == 0 &&
        get.payload.size() >= sizeof(fuse_ioctl_out) + sizeof(flags)) {
      std::memcpy(&flags, get.payload.data() + sizeof(fuse_ioctl_out),
                  sizeof(flags));
      for (int set : {flags | FS_NOATIME_FL, flags}) {
        Ioctl(f, FS_IOC_SETFLAGS,
              std::string(reinterpret_cast<const char *>(&set), sizeof(set)),
              0);
      }
    }
    Release(f, fh);
  }

  // A tmpfile written and linked into a name, and one released unnamed.
  void Tmpfiles() {
    Created linked = Tmpfile(kRootInode, O_RDWR);
    if (linked.reply.error == 0) {
      Write(linked.id, linked.fh, "tmp", 0);
      Link(linked.id, kRootInode, "t1");
      Release(linked.id, linked.fh);
    }
    Created unnamed = Tmpfile(kRootInode, O_RDWR);
    if (unnamed.reply.error == 0) Release(unnamed.id, unnamed.fh);
  }

  // A write, its FLUSH and RELEASE, then the FORGETs, the last of which
  // reconciles the written file's attributes.
  void WrittenForget() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    L(kRootInode, "f1");
    auto [open, fh] = Open(f, O_RDWR);
    if (open.error == 0) {
      Write(f, fh, "written", 0);
      Flush(f, fh);
      Release(f, fh);
    }
    Forget(f, 1);
    Getattr(f);
    Forget(f, 1);
  }

  // The relink of a removed object whose record fails (row F1632), and the
  // LOOKUP that gives its nodeid its row back.
  void Relink() {
    Created tmp = Tmpfile(kRootInode, O_RDWR);
    if (tmp.reply.error != 0) return;
    Release(tmp.id, tmp.fh);  // closed with no name: retired
    StatxFailure() = EIO;     // the link's record fails
    Link(tmp.id, kRootInode, "t");
    // The lookup gives the row back: a written file's, unknown
    // (formal/kcache.tla's RelinkKeepsUnknown).
    if (L(kRootInode, "t") == tmp.id) {
      absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, tmp.id);
      EXPECT_TRUE(attr.ok() && !attr->valid) << "a relinked object's row";
    }
  }

  // A sync point with a mkdir between its snapshot and its clear (the
  // dirty table's seq clock), and the next sync point.
  void SyncWithAMkdir() {
    Mkdir(kRootInode, "m1");
    SyncfsHook() = [this] {
      SyncfsHook() = {};
      Mkdir(kRootInode, "m2");
    };
    SyncBacking(ctx_).IgnoreError();
    SyncBacking(ctx_).IgnoreError();
  }

  // Mutations, then DESTROY and FinishRun's steps.
  void Shutdown() {
    Mkdir(kRootInode, "m1");
    L(kRootInode, "f2");
    Unlink(kRootInode, "f2");
    Send(FUSE_DESTROY, 0, "");
    FinishRun(ctx_).IgnoreError();
  }

  void OneCreate() {
    Created c = Create(kRootInode, "c1", O_RDWR);
    if (c.reply.error == 0) Release(c.id, c.fh);
  }
  void OneMkdir() { Mkdir(kRootInode, "m1"); }
  void OneUnlink() {
    L(kRootInode, "f1");
    Unlink(kRootInode, "f1");
  }
  void OneRename() {
    L(kRootInode, "f1");
    Rename(kRootInode, "f1", kRootInode, "r1");
  }
  void OneChmod() {
    if (InodeId d = L(kRootInode, "d"); d != 0) Chmod(d, kOwnerOnly);
  }
  void OneSetxattr() {
    if (InodeId d = L(kRootInode, "d"); d != 0) Setxattr(d, "user.b", "2");
  }

  // The crashed start's points are its start's (StartAfterACrashWatched).
  void Nothing() {}

  // FALLOCATE that grows a file and one that keeps its size.
  void FallocateFile() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    auto [open, fh] = Open(f, O_RDWR);
    if (open.error != 0) return;
    Fallocate(f, fh, 0, 0, kBlock);
    Fallocate(f, fh, FALLOC_FL_KEEP_SIZE, kBlock, kBlock);
    Release(f, fh);
  }

  // COPY_FILE_RANGE from f1 into f2.
  void CopyRange() {
    InodeId in = L(kRootInode, "f1");
    InodeId out = L(kRootInode, "f2");
    if (in == 0 || out == 0) return;
    auto [opened_in, fh_in] = Open(in, O_RDONLY);
    auto [opened_out, fh_out] = Open(out, O_WRONLY);
    if (opened_in.error == 0 && opened_out.error == 0) {
      CopyFileRange(in, fh_in, out, fh_out, kCopyBytes);
    }
    if (opened_in.error == 0) Release(in, fh_in);
    if (opened_out.error == 0) Release(out, fh_out);
  }

  Reply SetattrWith(InodeId id, const struct fuse_setattr_in &in) {
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(id), body);
  }

  // A file's and a directory's owner and group changed.
  void Chown() {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_UID | FATTR_GID;
    in.uid = kOtherOwner;
    in.gid = kOtherOwner;
    if (InodeId f = L(kRootInode, "f1"); f != 0) SetattrWith(f, in);
    if (InodeId d = L(kRootInode, "d"); d != 0) SetattrWith(d, in);
  }

  // One SETATTR of every field SetAttrFd sets: its syscalls come after one
  // crash point (the comment at the top of the sweep).
  void SetattrAll() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    struct fuse_setattr_in in = {};
    in.valid = kSetattrAll;
    in.size = 2;
    in.uid = kOtherOwner;
    in.gid = kOtherOwner;
    in.mode = S_IFREG | kOwnerOnly;
    in.atime = kSomeTime;
    in.mtime = kSomeTime;
    SetattrWith(f, in);
    Getattr(f);
  }

  // A directory moved to another parent (its ".." and both parents' link
  // counts change), then another moved over it, empty, from the root.
  void RenameDirs() {
    InodeId d = L(kRootInode, "d");
    InodeId e1 = L(kRootInode, "e1");
    L(kRootInode, "e2");
    if (d == 0 || e1 == 0) return;
    Getattr(d);
    Rename(kRootInode, "e1", d, "moved");
    L(e1, "..");
    Getattr(kRootInode);
    Getattr(d);
    Rename(kRootInode, "e2", d, "moved");  // over the empty directory
  }

  // READLINK fills the symlink's target.
  void ReadLink() {
    InodeId link = L(kRootInode, "s");
    if (link == 0) return;
    Send(FUSE_READLINK, static_cast<uint64_t>(link), "");
    Send(FUSE_READLINK, static_cast<uint64_t>(link), "");
  }

  // An open file's name unlinked, then GETATTR and a write through its
  // nodeid (the removed record's path).
  void UnlinkedOpen() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    auto [open, fh] = Open(f, O_RDWR);
    if (open.error != 0) return;
    Unlink(kRootInode, "f1");
    Getattr(f);
    Write(f, fh, "x", 0);
    Getattr(f);
    Release(f, fh);
  }

  // For the plumbing's tests: an assertion that fails in a crashed child
  // (never in the recording run), then lookups.
  void FailsInTheChild() {
    if (!Crashes().recording) ADD_FAILURE() << "a failure the parent reports";
    Run("lookup");
  }

  // For the plumbing's tests: an UPDATE stepped with no transaction open.
  void AutocommitWrite() {
    absl::StatusOr<sqlite3::Statement *> stmt = db_.Prepared(
        "UPDATE inodes SET attrs_valid = attrs_valid WHERE id = 1");
    ASSERT_THAT(stmt, IsOk());
    EXPECT_THAT((*stmt)->ExecuteOnce(), IsOk());
  }

  // A write with no RELEASE: the crash after the workload comes before it.
  void WriteNoRelease() {
    InodeId f = L(kRootInode, "f1");
    if (f == 0) return;
    auto [open, fh] = Open(f, O_RDWR);
    if (open.error == 0) Write(f, fh, "abc", 0);
  }

  // The crashed-start workload's start: a daemon that mutated and died (a
  // forked grandchild: its crash after its workload), then the start over
  // its cache, watched, so that the crash points are the start's own.
  bool StartAfterACrashWatched() {
    std::cout.flush();
    if (std::fflush(nullptr) != 0) return false;
    absl::StatusOr<pid_t> crashed = syscalls::fork();
    if (!crashed.ok()) {
      LOG(ERROR) << "forking the daemon that crashes: " << crashed.status();
      return false;
    }
    if (*crashed == 0) {
      Start();
      if (HasFatalFailure() || !StartRun(ctx_, kCrashBoot, kMountId).ok()) {
        syscalls::_exit(kChildSetupFailed);
      }
      for (std::string_view workload :
           {"unlink", "mkdir", "setattr", "xattr", "forget"}) {
        Run(workload);
      }
      EndCrashedChild(kWorkloadEnded);
    }
    int status = -1;
    absl::StatusOr<pid_t> waited = syscalls::waitpid(*crashed, &status, 0);
    if (!waited.ok()) {
      LOG(ERROR) << "the crashed daemon's waitpid: " << waited.status();
      return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != kWorkloadEnded) {
      return false;
    }
    OpenCache();
    if (HasFatalFailure()) return false;
    observers_->Add(&points_);
    MountFds mounts;
    Context ctx{.db = db_, .mounts = mounts, .rng = bitgen_};
    ctx.events = observers_.get();
    absl::StatusOr<FileDescriptor> source = OpenSource();
    return source.ok() &&
           Startup(ctx, *std::move(source), kCrashBoot, kMountId).ok();
  }

  // A block of a file, the bytes a copy moves, a time to set.
  static constexpr off_t kBlock = 4096;
  static constexpr uint64_t kCopyBytes = 4;
  static constexpr uint64_t kSomeTime = 1000;

  CrashPoints points_;
};

// One crash: `workload` in a child that dies at point `target` of the
// recording run's `expected` (or ends, if `target` is past them), then the
// start after it.
std::vector<std::string> CrashOnce(
    std::string_view workload, std::span<const std::string> expected,
    int target, bool traced,
    absl::AnyInvocable<void(sqlite3::Connection &)> breaker = {}) {
  bool at_end = std::cmp_equal(target, expected.size());
  CrashIteration it;
  it.Prepare();
  // The child names a wrong point's label on this channel.
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> channel =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  if (!channel.ok()) {
    return {absl::StrCat("socketpair: ", channel.status().ToString())};
  }
  std::cout.flush();
  // So that the child writes none of this process's buffered output.
  if (std::fflush(nullptr) != 0) return {"fflush failed"};
  absl::StatusOr<pid_t> child = syscalls::fork();
  if (!child.ok()) return {absl::StrCat("fork: ", child.status().ToString())};
  if (*child == 0) {
    it.CrashChild(workload, target, expected, traced, channel->second);
  }
  channel->second = FileDescriptor();  // so that the read below ends
  std::vector<std::string> found;
  int status = -1;
  absl::StatusOr<pid_t> waited = syscalls::waitpid(*child, &status, 0);
  if (!waited.ok()) {
    found.push_back(absl::StrCat("waitpid: ", waited.status().ToString()));
  } else if (!WIFEXITED(status)) {
    found.push_back(absl::StrCat("the child died by signal ", WTERMSIG(status),
                                 " before its crash point"));
  } else if (int code = WEXITSTATUS(status);
             code != (at_end ? kWorkloadEnded : kCrashedAtPoint)) {
    found.push_back(ChildEnd(code, expected, channel->first));
  }
  std::vector<std::string> recovered = it.RecoverAndCheck(traced, breaker);
  found.insert(found.end(), recovered.begin(), recovered.end());
  it.Finish();
  return found;
}

struct CrashResult {
  int points = 0;
  std::vector<std::string> findings;
};

// A crash at each point `workload` reaches, and one after it. `breaker`
// (the self-check) changes the cache each crash left, before the start. A
// write the recording run stepped outside any transaction is a finding too.
CrashResult SweepCrashes(
    std::string_view workload,
    absl::FunctionRef<void(sqlite3::Connection &)> breaker =
        [](sqlite3::Connection &) {}) {
  CrashIteration::Recorded recorded = CrashIteration().Record(workload);
  const std::vector<std::string> &points = recorded.points;
  CrashResult result{.points = static_cast<int>(points.size())};
  for (const std::string &sql : recorded.autocommit_writes) {
    result.findings.push_back(
        absl::StrCat(workload, ": a write outside any transaction: ", sql));
  }
  for (int target = 0; target <= result.points; ++target) {
    std::string where = target == result.points
                            ? std::string("after the workload")
                            : absl::StrCat("#", target, " ", points[target]);
    for (const std::string &f :
         CrashOnce(workload, points, target, /*traced=*/false,
                   [&](sqlite3::Connection &db) { breaker(db); })) {
      result.findings.push_back(
          absl::StrCat(workload, ": crash ", where, ": ", f));
    }
  }
  return result;
}

// The sweep of one workload: no finding.
void ExpectCrashesRecover(std::string_view workload) {
  CrashResult r = SweepCrashes(workload);
  std::cout << "CRASH-SWEEP " << workload << ": " << r.points << " points, "
            << r.points + 1 << " crashes\n";
  EXPECT_GT(r.points, 0);
  EXPECT_THAT(r.findings, ::testing::IsEmpty());
}

// One test per workload: the target's shards divide them.
TEST(CrashSitesTest, Lookup) { ExpectCrashesRecover("lookup"); }
TEST(CrashSitesTest, Create) { ExpectCrashesRecover("create"); }
TEST(CrashSitesTest, Write) { ExpectCrashesRecover("write"); }
TEST(CrashSitesTest, Unlink) { ExpectCrashesRecover("unlink"); }
TEST(CrashSitesTest, Rename) { ExpectCrashesRecover("rename"); }
TEST(CrashSitesTest, Mkdir) { ExpectCrashesRecover("mkdir"); }
TEST(CrashSitesTest, Rmdir) { ExpectCrashesRecover("rmdir"); }
TEST(CrashSitesTest, Setattr) { ExpectCrashesRecover("setattr"); }
TEST(CrashSitesTest, Xattr) { ExpectCrashesRecover("xattr"); }
TEST(CrashSitesTest, Readdir) { ExpectCrashesRecover("readdir"); }
TEST(CrashSitesTest, OpenRelease) { ExpectCrashesRecover("open-release"); }
TEST(CrashSitesTest, Forget) { ExpectCrashesRecover("forget"); }
TEST(CrashSitesTest, MknodSymlink) { ExpectCrashesRecover("mknod-symlink"); }
TEST(CrashSitesTest, Link) { ExpectCrashesRecover("link"); }
TEST(CrashSitesTest, Exchange) { ExpectCrashesRecover("exchange"); }
TEST(CrashSitesTest, IoctlFlags) { ExpectCrashesRecover("ioctl-flags"); }
TEST(CrashSitesTest, Tmpfile) { ExpectCrashesRecover("tmpfile"); }
TEST(CrashSitesTest, WrittenForget) { ExpectCrashesRecover("written-forget"); }
TEST(CrashSitesTest, Relink) { ExpectCrashesRecover("relink"); }
TEST(CrashSitesTest, Sync) { ExpectCrashesRecover("sync"); }
TEST(CrashSitesTest, Shutdown) { ExpectCrashesRecover("shutdown"); }
TEST(CrashSitesTest, CrashedStart) { ExpectCrashesRecover(kCrashedStart); }
TEST(CrashSitesTest, Fallocate) { ExpectCrashesRecover("fallocate"); }
TEST(CrashSitesTest, CopyFileRange) { ExpectCrashesRecover("copy-file-range"); }
TEST(CrashSitesTest, Chown) { ExpectCrashesRecover("chown"); }
TEST(CrashSitesTest, SetattrAll) { ExpectCrashesRecover("setattr-all"); }
TEST(CrashSitesTest, RenameDirs) { ExpectCrashesRecover("rename-dirs"); }
TEST(CrashSitesTest, Readlink) { ExpectCrashesRecover("readlink"); }
TEST(CrashSitesTest, UnlinkedOpen) { ExpectCrashesRecover("unlinked-open"); }
TEST(CrashSitesTest, WriteNoRelease) {
  ExpectCrashesRecover("write-no-release");
}

// The self-checks, each in a build whose phase 1 leaves out a mark
// (skip_mark_unknown.cc: names; skip_mark_attrs_unknown.cc: attributes).
// A phase 1 that marks is all a daemon crash needs, so a recovery that
// forgets nothing passes the plain build (a test below shows it).
// Without the mark only RecoverDirty forgets what the crash left wrong (the
// row is dirty since phase 1): the sweep must pass while recovery works and
// report the crash once the start's dirty table is emptied, which equals a
// recovery that forgets nothing (every kSqlRecover* selects from it).
void ExpectARecoveryThatForgetsNothingReported(std::string_view workload,
                                               std::string_view wrong) {
  CrashResult recovered = SweepCrashes(workload);
  ASSERT_GT(recovered.points, 0);
  EXPECT_THAT(recovered.findings, ::testing::IsEmpty())
      << "the recovery forgets what phase 1 did not mark";

  CrashResult forgetting = SweepCrashes(workload, [](sqlite3::Connection &db) {
    EXPECT_THAT(db.Exec("DELETE FROM dirty"), IsOk());
  });
  EXPECT_THAT(forgetting.findings,
              Contains(AllOf(HasSubstr("crash #"), HasSubstr(wrong))));
}

// //dcfs:dir_cache_fs_crash_sites_fault_test: an unlink's name.
TEST(CrashSitesTest, SweepReportsARecoveryThatForgetsNothing) {
  ExpectARecoveryThatForgetsNothingReported(
      "unlink", "the cache is wrong: dentry 1/\"f1\": present");
}

// //dcfs:dir_cache_fs_crash_sites_attrs_fault_test: a SETATTR's attributes.
TEST(CrashSitesTest, SweepReportsARecoveryThatForgetsNothingOfAnAttribute) {
  // The fault skips the mark, not the request: the SETATTRs still happen.
  CrashIteration().ExpectSetattrRepliesSucceed();
  ExpectARecoveryThatForgetsNothingReported(
      "setattr", "valid attributes the object does not have");
}

// Why the self-checks need fault builds: in the plain build, a phase 1's
// marks alone keep a daemon crash from leaving anything wrong, so a
// recovery that forgets nothing (the start's dirty table emptied) still
// leaves the unlink sweep without a finding.
TEST(CrashSitesTest, ARecoveryThatForgetsNothingIsNotWrongAfterADaemonCrash) {
  CrashResult forgetting = SweepCrashes("unlink", [](sqlite3::Connection &db) {
    EXPECT_THAT(db.Exec("DELETE FROM dirty"), IsOk());
  });
  ASSERT_GT(forgetting.points, 0);
  EXPECT_THAT(forgetting.findings, ::testing::IsEmpty());
}

// The sweep's plumbing: a child given a label its run does not reach at
// an index reports the index and both labels.
TEST(CrashSitesTest, ARunThatTakesAnotherPathIsReportedWithBothLabels) {
  std::vector<std::string> points = CrashIteration().Record("lookup").points;
  ASSERT_GT(points.size(), 3u);
  std::vector<std::string> wrong = points;
  wrong[1] = "a label no run reaches";
  EXPECT_THAT(
      CrashOnce("lookup", wrong, 3, /*traced=*/false),
      Contains(AllOf(HasSubstr("another path at point #1"),
                     HasSubstr("recorded \"a label no run reaches\""),
                     HasSubstr(absl::StrCat("reached \"", points[1], "\"")))));
}

// The sweep's plumbing: a gtest assertion that fails in the child before
// its crash point is reported, though only the child's gtest saw it.
TEST(CrashSitesTest, AChildsFailedAssertionIsReported) {
  std::vector<std::string> points =
      CrashIteration().Record("fails-in-child").points;
  ASSERT_GT(points.size(), 1u);
  EXPECT_THAT(CrashOnce("fails-in-child", points, 1, /*traced=*/false),
              Contains(HasSubstr("a test assertion failed in the child")));
}

// The sweep's plumbing: a write stepped with no transaction open is
// reported by the recording run.
TEST(CrashSitesTest, AWriteOutsideATransactionIsReported) {
  EXPECT_THAT(
      CrashIteration().Record("autocommit-write").autocommit_writes,
      Contains(HasSubstr("UPDATE inodes SET attrs_valid = attrs_valid")));
}

// One crash per mutation kind formal/Trace.tla follows (a create, an
// unlink, a rename in one directory, an attribute change), right after its
// syscall and before its phase 3 commits (the first transaction point
// after the syscall's), recorded as the daemon's recorder records:
// //dcfs:dir_cache_fs_trace_c_test validates the trace through the crash
// and the recovery against the model. The recovery is checked here too.
void ExpectTracedCrashRecovers(std::string_view workload,
                               std::string_view syscall) {
  std::vector<std::string> points = CrashIteration().Record(workload).points;
  std::string before = absl::StrCat("before ", syscall, " ");
  auto call = absl::c_find_if(points, [&](const std::string &p) {
    return absl::StartsWith(p, before);
  });
  auto phase3 = std::find_if(call, points.end(), [](const std::string &p) {
    return absl::StrContains(p, "transaction");
  });
  ASSERT_NE(phase3, points.end()) << "no transaction after " << syscall
                                  << " in " << absl::StrJoin(points, "; ");
  EXPECT_THAT(
      CrashOnce(workload, points, static_cast<int>(phase3 - points.begin()),
                /*traced=*/true),
      ::testing::IsEmpty());
}

TEST(CrashTraceTest, CreateCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-create", "openat");
}
TEST(CrashTraceTest, MkdirCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-mkdir", "mkdirat");
}
TEST(CrashTraceTest, UnlinkCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-unlink", "unlinkat");
}
TEST(CrashTraceTest, RenameCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-rename", "renameat2");
}
TEST(CrashTraceTest, ChmodCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-chmod", "SetAttrFd");
}
TEST(CrashTraceTest, SetxattrCrashedBeforeItsPhase3) {
  ExpectTracedCrashRecovers("one-setxattr", "ApplyXattrOpOn");
}

// --- Slopes (step 26.4b)
// -------------------------------------------------------
//
// Every operation class, N times in one directory at N = 100 and 1000: the
// SQLite steps, transactions, durable transactions (each a WAL fsync:
// Durability::kSync) and backing syscalls (the wrapped libc calls) of the N
// operations are bounded by a * N + b, a and b today's numbers; a cost that
// grows with the directory, or per operation, exceeds them at N = 1000.

struct Slope {
  int64_t steps = 0;
  int64_t transactions = 0;
  int64_t durable = 0;  // WAL fsyncs
  int64_t backing = 0;  // backing syscalls
};

class SlopeRun : public DirCacheFSTest {
 public:
  void TestBody() override {}

  // `extra`, if given, runs after each operation (the self-check's added
  // cost). `op` with the suffix "-sub" is that operation in a subdirectory
  // of the root rather than in the root itself: the root is reached
  // through its mount descriptor, every other directory by its handle.
  Slope Measure(std::string_view op, int n,
                absl::AnyInvocable<void(SlopeRun &)> extra = {}) {
    SetUp();
    constexpr std::string_view kSub = "-sub";
    bool in_sub = op.ends_with(kSub);
    if (in_sub) op.remove_suffix(kSub.size());
    std::string prefix = in_sub ? "sub/" : "";
    if (in_sub) {
      EXPECT_THAT(BackingMkdirat(DirFd::Cwd(), Path("sub"), 0755), IsOk());
    }
    const bool existing = op != "create" && op != "mkdir" && op != "release";
    if (existing) {
      for (int i = 0; i < n; ++i) {
        WriteFile(Path(absl::StrCat(prefix, "f", i)));
      }
    }
    Start();
    absl::StatusOr<InodeId> sub =
        in_sub ? Id("sub") : absl::StatusOr<InodeId>(kRootInode);
    EXPECT_THAT(sub, IsOk());
    InodeId parent = sub.value_or(kRootInode);
    std::vector<InodeId> ids;
    std::vector<uint64_t> handles;
    if (existing && op != "cold-lookup") {
      for (int i = 0; i < n; ++i) {
        auto [lookup, entry] = Lookup(parent, absl::StrCat("f", i));
        ids.push_back(static_cast<InodeId>(entry.nodeid));
      }
    }
    if (op == "release") {
      for (int i = 0; i < n; ++i) {
        Created c = Create(parent, absl::StrCat("f", i), O_WRONLY);
        EXPECT_EQ(c.reply.error, 0) << i;
        ids.push_back(c.id);
        handles.push_back(c.fh);
      }
    }
    counter_.Reset();
    WrappedCalls() = 0;
    for (int i = 0; i < n; ++i) {
      const std::string name = absl::StrCat("f", i);
      if (op == "create") {
        Created c = Create(parent, name, O_WRONLY);
        EXPECT_EQ(c.reply.error, 0) << name;
        Release(c.id, c.fh);
      } else if (op == "mkdir") {
        EXPECT_EQ(Mkdir(parent, name).first.error, 0) << name;
      } else if (op == "unlink") {
        EXPECT_EQ(Unlink(parent, name).error, 0) << name;
      } else if (op == "rename") {
        EXPECT_EQ(Rename(parent, name, parent, absl::StrCat("r", i)).error, 0)
            << name;
      } else if (op == "cold-lookup" || op == "warm-lookup") {
        EXPECT_EQ(Lookup(parent, name).first.error, 0) << name;
      } else if (op == "getattr") {
        EXPECT_EQ(Getattr(ids[i]).first.error, 0) << name;
      } else if (op == "release") {
        EXPECT_EQ(Release(ids[i], handles[i]).error, 0) << name;
      } else if (op == "setattr") {
        auto [lookup, entry] = Lookup(parent, name);
        EXPECT_EQ(Chmod(static_cast<InodeId>(entry.nodeid), 0600).error, 0)
            << name;
      }
      if (extra) extra(*this);
    }
    const CostCounter::Counts &c = counter_.counts();
    const Slope slope{.steps = c.steps,
                      .transactions = c.transactions,
                      .durable = c.durable_transactions,
                      .backing = WrappedCalls()};
    TearDown();
    std::cout << "SLOPE " << op << (in_sub ? "-sub" : "") << " n=" << n
              << " steps=" << slope.steps
              << " transactions=" << slope.transactions
              << " durable=" << slope.durable << " backing=" << slope.backing
              << '\n';
    return slope;
  }

  // Two more statement steps: a row and the end (the self-check's
  // regression).
  void ExtraStep() { ASSERT_THAT(db_.Exec("SELECT 1"), IsOk()); }
};

// The bounds: a per operation and b per run, for steps, transactions, WAL
// fsyncs and backing syscalls; today's numbers exactly (the counts are
// deterministic). Raising one is a deliberate edit whose commit says why.
// The transactions per operation are not given here but read from
// dcfs/transaction_counts.txt (transaction_cases), which TransactionCountTest
// pins per request: one number, in one place.
//
// The fsyncs: an unlink, a rename and a setattr each cost one WAL fsync,
// every time, in one directory: the phase 1 of an inode that is not yet
// durably dirty is durable, and each of those names a new one (an unlink or
// a rename, the object it removes or moves; a setattr, its inode). Only the
// directory's own dirty row is durable once per sync interval (mkdir: one
// fsync for N). Since step 23.11 a create (O_WRONLY, as creat(2) and every
// shell redirection open) is one too: its new row is born dirty (its
// phase 3 inserts the row and its mark in one transaction), so its
// writable open's phase 1 (BeginWriting) needs no fsync; before, each
// create cost one (100 creates: 101 WAL fsyncs, now 1). That phase 1 also
// skips its insert into the dirty table and the synced commit's two
// PRAGMA synchronous statements: 3 steps fewer per create (82 before).
// And the create's reply entry, a read of a file open for writing, records
// nothing (formal/dcfs_atime.tla, "Writable opens"): one transaction and
// 10 steps fewer per create (74 and 4 before).
//
// The "-sub" rows are the same operations in a subdirectory of the root,
// whose row is reached by its handle (the root through its mount
// descriptor): most of a real tree's operations. "release", "warm-lookup"
// and "getattr" pin the requests the cache answers, or settles, with the
// fewest statements: one statement for a getattr, two for a cached lookup.
// A request reads a row once and passes it on: the source device is read
// once per run (Context::source_device), a row's attributes and handle in
// one statement (GetAttrAndHandle), and a create's parent device is
// not read again after the create (RecordNewChild).
//
// The steps of a cold lookup's listing: one more per listing since step
// 23.11 (b 16 to 17), the read of the directory's mutation mark that
// decides whether the rows it inserts are born dirty (once per transaction,
// at its first insert); under a clean directory (as here) nothing else.
// And one fewer again (b 16) since the root's source device is read once
// at startup, not by each open of the root.
//
// Row F1513, a mutation's phase 3 in one transaction: its records one
// transaction's statements, their BEGIN and COMMIT once, and each record a
// savepoint of its own only where its cache function already was one:
// create 76 to 74, mkdir 46 to 44, rename 55 to 51, setattr 32 to 30 (and
// the same in a subdirectory); unlink stays 35.
//
// Row F1630 (unknown on read): a writable open's phase 1 (BeginWrites)
// forgets the copy a read-only hold keeps in the file's held_inodes row,
// one UPDATE more (formal/dcfs_atime.tla, FOpenW): create 57 to 58, and
// 58 to 59 in a subdirectory. The last writer's release ends its hold
// (DirCacheFS::ReconcileHold), reading whether it has a held_inodes row:
// one SELECT more per release, so release 7 to 8, create 58 to 59 and 59
// to 60.
struct SlopeBound {
  const char *op;
  int64_t steps_a, steps_b;
  // The transactions per operation are the counts file's, summed over these
  // cases ('+' between them; none: 0): what one operation of this class
  // sends (TransactionCountTest pins each).
  std::string_view transaction_cases;
  int64_t transactions_b;
  int64_t durable_a, durable_b;
  int64_t backing_a, backing_b;
};
constexpr SlopeBound kSlopeBounds[] = {
    {.op = "create",
     .steps_a = 59,
     .steps_b = 3,
     .transaction_cases = "create+release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 14,
     .backing_b = 64},
    {.op = "mkdir",
     .steps_a = 44,
     .steps_b = 3,
     .transaction_cases = "mkdir",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 8,
     .backing_b = 0},
    {.op = "unlink",
     .steps_a = 35,
     .steps_b = 0,
     .transaction_cases = "unlink",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 8,
     .backing_b = 0},
    {.op = "rename",
     .steps_a = 51,
     .steps_b = 0,
     .transaction_cases = "rename",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 9,
     .backing_b = 0},
    {.op = "cold-lookup",
     .steps_a = 20,
     .steps_b = 16,
     .transaction_cases = "",
     .transactions_b = 1,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 5,
     .backing_b = 2},
    {.op = "setattr",
     .steps_a = 30,
     .steps_b = 0,
     .transaction_cases = "lookup-warm+setattr-mode",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 13,
     .backing_b = 0},
    {.op = "create-sub",
     .steps_a = 60,
     .steps_b = 3,
     .transaction_cases = "create+release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 16,
     .backing_b = 64},
    {.op = "mkdir-sub",
     .steps_a = 45,
     .steps_b = 3,
     .transaction_cases = "mkdir",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 1,
     .backing_a = 10,
     .backing_b = 0},
    {.op = "unlink-sub",
     .steps_a = 37,
     .steps_b = 0,
     .transaction_cases = "unlink",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 12,
     .backing_b = 0},
    {.op = "rename-sub",
     .steps_a = 54,
     .steps_b = 0,
     .transaction_cases = "rename",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 15,
     .backing_b = 0},
    {.op = "setattr-sub",
     .steps_a = 30,
     .steps_b = 0,
     .transaction_cases = "lookup-warm+setattr-mode",
     .transactions_b = 0,
     .durable_a = 1,
     .durable_b = 0,
     .backing_a = 13,
     .backing_b = 0},
    {.op = "release",
     .steps_a = 8,
     .steps_b = 0,
     .transaction_cases = "release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 2,
     .backing_b = 64},
    {.op = "release-sub",
     .steps_a = 8,
     .steps_b = 0,
     .transaction_cases = "release-after-writing",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 2,
     .backing_b = 64},
    {.op = "warm-lookup",
     .steps_a = 2,
     .steps_b = 0,
     .transaction_cases = "lookup-warm",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 0,
     .backing_b = 0},
    {.op = "getattr",
     .steps_a = 1,
     .steps_b = 0,
     .transaction_cases = "getattr",
     .transactions_b = 0,
     .durable_a = 0,
     .durable_b = 0,
     .backing_a = 0,
     .backing_b = 0},
};

absl::StatusOr<
    absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>>>
ReadTransactionCounts();

// The transactions one operation of `bound`'s class begins: the counts
// file's, summed over bound.transaction_cases (an unknown case is a
// failure).
int64_t TransactionsPerOperation(const SlopeBound &bound) {
  absl::StatusOr<
      absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>>>
      counts = ReadTransactionCounts();
  if (!counts.ok()) {
    ADD_FAILURE() << "transaction_counts.txt: " << counts.status();
    return 0;
  }
  int64_t sum = 0;
  for (std::string_view name :
       absl::StrSplit(bound.transaction_cases, '+', absl::SkipEmpty())) {
    auto it = counts->find(name);
    if (it == counts->end()) {
      ADD_FAILURE() << bound.op << ": no case " << name
                    << " in transaction_counts.txt";
      continue;
    }
    sum += it->second.first;
  }
  return sum;
}

// Whether `s`, `bound.op` at N = `n`, is within its bounds (each count
// failing is reported).
bool WithinBounds(const SlopeBound &bound, int64_t n, const Slope &s) {
  bool within = true;
  auto check = [&](const char *what, int64_t count, int64_t a, int64_t b) {
    if (count <= a * n + b) return;
    within = false;
    ADD_FAILURE() << bound.op << " n=" << n << ": " << what << " " << count
                  << " > " << a << " * n + " << b;
  };
  check("steps", s.steps, bound.steps_a, bound.steps_b);
  check("transactions", s.transactions, TransactionsPerOperation(bound),
        bound.transactions_b);
  check("WAL fsyncs", s.durable, bound.durable_a, bound.durable_b);
  check("backing syscalls", s.backing, bound.backing_a, bound.backing_b);
  return within;
}

// One case per operation class, so that the target's shards run the
// classes side by side: each class costs tens of seconds in an emulated
// guest, and all fifteen in one case took ten minutes.
class SlopeClassTest : public testing::TestWithParam<SlopeBound> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SlopeClassTest, IsBoundedByANPlusB) {
  const SlopeBound &bound = GetParam();
  for (int64_t n : {100, 1000}) {
    SlopeRun run;
    WithinBounds(bound, n, run.Measure(bound.op, static_cast<int>(n)));
  }
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Classes, SlopeClassTest,
                         testing::ValuesIn(kSlopeBounds),
                         [](const testing::TestParamInfo<SlopeBound> &info) {
                           std::string name(info.param.op);
                           absl::c_replace(name, '-', '_');
                           return name;
                         });

// The bounds' self-check: two more statement steps per create (a
// regression's cost) is caught.
TEST(SlopeTest, AnExtraCostPerOperationIsCaught) {
  SlopeRun run;
  const Slope s =
      run.Measure("create", 100, [](SlopeRun &r) { r.ExtraStep(); });
  bool within = true;
  EXPECT_NONFATAL_FAILURE(within = WithinBounds(kSlopeBounds[0], 100, s),
                          "create n=100: steps 6103 > 59 * n + 3");
  EXPECT_FALSE(within);
}

// --- Transactions per request -------------------------------------------
//
// The ratchet russ asked for (2026-12-13: "make sure there's a ratchet that
// prevents more transactions being added"): every request dcfs serves (a
// type of fuse_wire's RequestBody), in each case that takes a path of its
// own, begins exactly the transactions and makes exactly the
// commits dcfs/transaction_counts.txt gives the case. Its transactions are
// the outermost sqlite3::Connection::Transaction calls (CostCounter's
// count), each a BEGIN IMMEDIATE and a COMMIT or ROLLBACK. Its commits are
// those of every write transaction, counted through sqlite3_commit_hook,
// which SQLite calls at each (sqlite3.c:vdbeCommit, SQLite 3.53.4): a BEGIN
// IMMEDIATE's, and a write statement's run outside any transaction, which
// commits on its own and which the first count does not see. The numbers
// live in that file, not here, so that the weakens check can take a
// commit that raises one or drops a case for a weakened test
// (tools/weakens_lists.cc:CountFindings); lowering one is free. Each case runs
// in a fresh fixture, and only its last request is counted.

// What one case measured.
struct MeasuredCount {
  int64_t transactions = 0;
  int64_t commits = 0;
  int measured = 0;  // how many times the case called Measured: once
};

class TransactionRun;

// A case: its line in dcfs/transaction_counts.txt, the request it measures
// (its type's index in RequestBody), and what it does.
struct TransactionCase {
  std::string_view name;
  size_t request;
  void (*run)(TransactionRun &r);
};

class TransactionRun : public DirCacheFSTest {
 public:
  // `c` in a fresh fixture: its setup, then its measured request.
  MeasuredCount Count(const TransactionCase &c) {
    SetUp();
    count_ = {};
    c.run(*this);
    TearDown();
    return count_;
  }

  // Every case, in the order of the groups below.
  static std::span<const TransactionCase> Cases();

 private:
  static std::span<const TransactionCase> AttributeAndLifetimeCases();
  static std::span<const TransactionCase> NameCases();
  static std::span<const TransactionCase> OpenFileCases();
  static std::span<const TransactionCase> XattrIoctlAndCreateCases();

  void TestBody() override {}

  // Runs `request` with the counters zeroed, keeps what it cost, and
  // returns what it returns.
  template <typename Request>
  auto Measured(Request request) {
    counter_.Reset();
    commits_ = 0;
    sqlite3_commit_hook(
        HarnessDb(),
        [](void *commits) {
          ++*static_cast<int64_t *>(commits);
          return 0;  // the commit goes ahead
        },
        &commits_);
    absl::Cleanup measured = [this] {
      sqlite3_commit_hook(HarnessDb(), nullptr, nullptr);
      count_.transactions = counter_.counts().transactions;
      count_.commits = commits_;
      ++count_.measured;
    };
    return request();
  }

  // The nodeid a LOOKUP of `name` in `parent` gives, as the kernel takes it
  // before any request on the object.
  InodeId Looked(InodeId parent, std::string_view name) {
    auto [reply, entry] = Lookup(parent, name);
    EXPECT_EQ(reply.error, 0) << name;
    return static_cast<InodeId>(entry.nodeid);
  }

  // `f` written through a writable open and released, then changed behind
  // dcfs's back (the stores of a shared mapping after the close): its last
  // FORGET, or the DESTROY, reconciles it (DirCacheFS::ReconcileWritten).
  void WrittenThenStored(InodeId f, const std::string &rel) {
    auto [open, fh] = Open(f, O_RDWR);
    EXPECT_EQ(open.error, 0);
    EXPECT_EQ(Release(f, fh).error, 0);
    AppendToFile(Path(rel), "stored");
  }

  // A SETATTR of `f`'s size to 0, as truncate(2) sends it.
  Reply Truncate(InodeId f) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
  }

  // A SETXATTR of `name` with XATTR_CREATE, which the backing refuses for a
  // name `f` has: phase 1 has made the name unknown, and it stays so.
  void FailedCreateOfXattr(InodeId f, std::string_view name) {
    struct fuse_setxattr_in in = {};
    in.size = 1;
    in.flags = XATTR_CREATE;
    std::string body(reinterpret_cast<const char *>(&in),
                     FUSE_COMPAT_SETXATTR_IN_SIZE);
    body.append(name);
    body.push_back('\0');
    body.append("1");
    EXPECT_EQ(Send(FUSE_SETXATTR, static_cast<uint64_t>(f), body).error,
              -EEXIST);
  }

  // A READ of the open `fh` of `f`.
  Reply ReadOf(InodeId f, uint64_t fh) {
    // chosen: more than any case's file holds.
    constexpr uint32_t kReadSize = 4096;
    struct fuse_read_in in = {};
    in.fh = fh;
    in.size = kReadSize;
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_READ, static_cast<uint64_t>(f), body);
  }

  // Gives the backing file at `rel` the xattr user.a, behind dcfs's back.
  void XattrOnBacking(const std::string &rel) {
    uint8_t value[] = {'1'};
    ASSERT_THAT(BackingSetxattr(Path(rel), "user.a", value, 0), IsOk());
  }

  // A RELEASEDIR of a handle OPENDIR gave (dcfs keeps none: 0).
  Reply Releasedir(InodeId d) {
    struct fuse_release_in in = {};
    std::string body;
    AppendBytes(body, in);
    return Send(FUSE_RELEASEDIR, static_cast<uint64_t>(d), body);
  }

  // The ioctl `get`'s answer about `f`, as the bytes `set` takes back.
  std::string Got(InodeId f, unsigned int get, size_t size) {
    Reply reply = Ioctl(f, get, "", static_cast<uint32_t>(size));
    EXPECT_EQ(reply.error, 0);
    return reply.payload.size() < sizeof(struct fuse_ioctl_out)
               ? std::string(size, '\0')
               : reply.payload.substr(sizeof(struct fuse_ioctl_out));
  }

  MeasuredCount count_;
  int64_t commits_ = 0;  // what the commit hook counts
};

// The requests that change no name: the start and end of a session, lookups,
// forgets, getattr, setattr and readlink.
std::span<const TransactionCase> TransactionRun::AttributeAndLifetimeCases() {
  static const TransactionCase kCases[] = {
      {.name = "init",
       .request = RequestIndex<InitRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             // A second session's, served by a DirCacheFS of its own over the
             // same cache: Start's INIT comes with the start's transactions.
             MountFds mounts;
             Context ctx{.db = r.db_, .mounts = mounts, .rng = r.bitgen_};
             DirCacheFS other(ctx, r.options_);
             TestSession *se = r.NewSession(&other);
             ASSERT_NE(se, nullptr);
             struct fuse_init_in in = {};
             in.major = FUSE_KERNEL_VERSION;
             in.minor = FUSE_KERNEL_MINOR_VERSION;
             // What DirCacheFS::Init requires.
             in.flags =
                 FUSE_POSIX_ACL | FUSE_DONT_MASK | FUSE_HANDLE_KILLPRIV_V2;
             std::string body;
             AppendBytes(body, in);
             r.Measured(
                 [&] { EXPECT_EQ(r.SendOn(se, FUSE_INIT, 0, body).error, 0); });
             EndSession(se);
           }},
      {.name = "destroy",
       .request = RequestIndex<DestroyRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured(
                 [&] { EXPECT_EQ(r.Send(FUSE_DESTROY, 0, "").error, 0); });
           }},
      {.name = "destroy-reconciles-written",
       .request = RequestIndex<DestroyRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.WrittenThenStored(r.Looked(kRootInode, "f"), "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Send(FUSE_DESTROY, 0, "").error, 0); });
           }},
      {.name = "lookup-cold",
       .request = RequestIndex<LookupRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Measured([&] { r.Looked(kRootInode, "f"); });
           }},
      {.name = "lookup-warm",
       .request = RequestIndex<LookupRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] { r.Looked(kRootInode, "f"); });
           }},
      {.name = "forget",
       .request = RequestIndex<ForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { r.Forget(f, 1); });
           }},
      {.name = "forget-reconciles-written",
       .request = RequestIndex<ForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.WrittenThenStored(f, "f");
             r.Measured([&] { r.Forget(f, 1); });
           }},
      {.name = "batch-forget",
       .request = RequestIndex<BatchForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { r.BatchForget({{f, 1}}); });
           }},
      {.name = "batch-forget-reconciles-written",
       .request = RequestIndex<BatchForgetRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.WrittenThenStored(f, "f");
             r.Measured([&] { r.BatchForget({{f, 1}}); });
           }},
      {.name = "getattr",
       .request = RequestIndex<GetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Getattr(f).first.error, 0); });
           }},
      {.name = "getattr-open-for-writing",
       .request = RequestIndex<GetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Getattr(f).first.error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "setattr-mode",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Chmod(f, 0600).error, 0); });
           }},
      {.name = "setattr-size",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Truncate(f).error, 0); });
           }},
      {.name = "setattr-atime",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] {
               EXPECT_EQ(r.SetAtime(f, absl::FromUnixSeconds(1000000)).error,
                         0);
             });
           }},
      {.name = "readlink-cold",
       .request = RequestIndex<ReadlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), r.Path("s")),
                         IsOk());
             r.Start();
             InodeId s = r.Looked(kRootInode, "s");
             r.Measured([&] {
               EXPECT_EQ(
                   r.Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error,
                   0);
             });
           }},
      {.name = "readlink-cached",
       .request = RequestIndex<ReadlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), r.Path("s")),
                         IsOk());
             r.Start();
             InodeId s = r.Looked(kRootInode, "s");
             EXPECT_EQ(
                 r.Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error, 0);
             r.Measured([&] {
               EXPECT_EQ(
                   r.Send(FUSE_READLINK, static_cast<uint64_t>(s), "").error,
                   0);
             });
           }},
  };
  return kCases;
}

// The requests that change a name.
std::span<const TransactionCase> TransactionRun::NameCases() {
  static const TransactionCase kCases[] = {
      {.name = "mknod",
       .request = RequestIndex<MknodRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_MKNOD, kRootInode, MknodBody("p")).error,
                         0);
             });
           }},
      {.name = "mkdir",
       .request = RequestIndex<MkdirRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured(
                 [&] { EXPECT_EQ(r.Mkdir(kRootInode, "d").first.error, 0); });
           }},
      {.name = "unlink",
       .request = RequestIndex<UnlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0); });
           }},
      {.name = "unlink-open",
       .request = RequestIndex<UnlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "unlink-with-another-link",
       .request = RequestIndex<UnlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             ASSERT_THAT(BackingLinkat(DirFd::Cwd(), r.Path("f"), DirFd::Cwd(),
                                       r.Path("g"), 0),
                         IsOk());
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0); });
           }},
      {.name = "rmdir",
       .request = RequestIndex<RmdirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             r.Looked(kRootInode, "d");
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_RMDIR, kRootInode, NameBody("d")).error,
                         0);
             });
           }},
      {.name = "symlink",
       .request = RequestIndex<SymlinkRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_SYMLINK, kRootInode,
                                NameBody("s") + NameBody("target"))
                             .error,
                         0);
             });
           }},
      {.name = "rename",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] {
               EXPECT_EQ(r.Rename(kRootInode, "f", kRootInode, "g").error, 0);
             });
           }},
      {.name = "rename-over-a-file",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             WriteFile(r.Path("g"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Looked(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(r.Rename(kRootInode, "f", kRootInode, "g").error, 0);
             });
           }},
      {.name = "rename-into-another-directory",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             r.Looked(kRootInode, "f");
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured([&] {
               EXPECT_EQ(r.Rename(kRootInode, "f", d, "f").error, 0);
             });
           }},
      {.name = "rename-exchange",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             WriteFile(r.Path("g"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Looked(kRootInode, "g");
             r.Measured([&] {
               EXPECT_EQ(
                   r.Rename2(kRootInode, "f", kRootInode, "g", RENAME_EXCHANGE)
                       .error,
                   0);
             });
           }},
      {.name = "rename-whiteout",
       .request = RequestIndex<RenameRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             r.Looked(kRootInode, "f");
             r.Measured([&] {
               EXPECT_EQ(
                   r.Rename2(kRootInode, "f", kRootInode, "g", RENAME_WHITEOUT)
                       .error,
                   0);
             });
           }},
      {.name = "link",
       .request = RequestIndex<LinkRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Link(f, kRootInode, "g").error, 0); });
           }},
      {.name = "link-of-an-unnamed-tmpfile",
       .request = RequestIndex<LinkRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             Created tmp = r.Tmpfile(kRootInode, O_RDWR);
             EXPECT_EQ(tmp.reply.error, 0);
             r.Measured(
                 [&] { EXPECT_EQ(r.Link(tmp.id, kRootInode, "g").error, 0); });
             EXPECT_EQ(r.Release(tmp.id, tmp.fh).error, 0);
           }},
  };
  return kCases;
}

// The requests on open files and directories.
std::span<const TransactionCase> TransactionRun::OpenFileCases() {
  static const TransactionCase kCases[] = {
      {.name = "open-for-reading",
       .request = RequestIndex<OpenRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Measured([&] { return r.Open(f, O_RDONLY); });
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "open-for-writing",
       .request = RequestIndex<OpenRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Measured([&] { return r.Open(f, O_WRONLY); });
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "read",
       .request = RequestIndex<ReadRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.ReadOf(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "write",
       .request = RequestIndex<WriteRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "flush-after-reading",
       .request = RequestIndex<FlushRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.ReadOf(f, fh).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Flush(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "flush-after-writing",
       .request = RequestIndex<FlushRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Flush(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "release-after-reading",
       .request = RequestIndex<ReleaseRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.ReadOf(f, fh).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Release(f, fh).error, 0); });
           }},
      {.name = "release-after-writing",
       .request = RequestIndex<ReleaseRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Release(f, fh).error, 0); });
           }},
      {.name = "release-of-an-unlinked-file",
       .request = RequestIndex<ReleaseRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Unlink(kRootInode, "f").error, 0);
             r.Measured([&] { EXPECT_EQ(r.Release(f, fh).error, 0); });
           }},
      {.name = "fsync",
       .request = RequestIndex<FsyncRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Write(f, fh, "data", 0).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Fsync(f, fh).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "opendir",
       .request = RequestIndex<OpendirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured([&] { EXPECT_EQ(r.Opendir(d).error, 0); });
           }},
      {.name = "readdir-cold",
       .request = RequestIndex<ReaddirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured(
                 [&] { EXPECT_THAT(r.List(d, /*plus=*/false), IsOk()); });
           }},
      {.name = "readdir-warm",
       .request = RequestIndex<ReaddirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             EXPECT_THAT(r.List(d, /*plus=*/false), IsOk());
             r.Measured(
                 [&] { EXPECT_THAT(r.List(d, /*plus=*/false), IsOk()); });
           }},
      {.name = "readdirplus-cold",
       .request = RequestIndex<ReaddirplusRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             r.Measured([&] { EXPECT_THAT(r.List(d, /*plus=*/true), IsOk()); });
           }},
      {.name = "readdirplus-warm",
       .request = RequestIndex<ReaddirplusRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             WriteFile(r.Path("d/f"));
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             EXPECT_THAT(r.List(d, /*plus=*/true), IsOk());
             r.Measured([&] { EXPECT_THAT(r.List(d, /*plus=*/true), IsOk()); });
           }},
      {.name = "releasedir",
       .request = RequestIndex<ReleasedirRequest>(),
       .run =
           [](TransactionRun &r) {
             ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), r.Path("d"), 0755),
                         IsOk());
             r.Start();
             InodeId d = r.Looked(kRootInode, "d");
             EXPECT_EQ(r.Opendir(d).error, 0);
             r.Measured([&] { EXPECT_EQ(r.Releasedir(d).error, 0); });
           }},
      {.name = "fsyncdir",
       .request = RequestIndex<FsyncdirRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             EXPECT_EQ(r.Mkdir(kRootInode, "d").first.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Fsyncdir(kRootInode).error, 0); });
           }},
      {.name = "statfs",
       .request = RequestIndex<StatfsRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_STATFS, kRootInode, "").error, 0);
             });
           }},
  };
  return kCases;
}

// Xattrs, ioctls, access, and the creates that open.
std::span<const TransactionCase> TransactionRun::XattrIoctlAndCreateCases() {
  static const TransactionCase kCases[] = {
      {.name = "setxattr",
       .request = RequestIndex<SetxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Setxattr(f, "user.a", "1").error, 0); });
           }},
      {.name = "getxattr",
       .request = RequestIndex<GetxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Getxattr(f, "user.a").error, 0); });
           }},
      {.name = "getxattr-unknown",
       .request = RequestIndex<GetxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.FailedCreateOfXattr(f, "user.a");
             r.Measured([&] { EXPECT_EQ(r.Getxattr(f, "user.a").error, 0); });
           }},
      {.name = "listxattr",
       .request = RequestIndex<ListxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { EXPECT_EQ(r.Listxattr(f).error, 0); });
           }},
      {.name = "listxattr-unknown",
       .request = RequestIndex<ListxattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.FailedCreateOfXattr(f, "user.a");
             r.Measured([&] { EXPECT_EQ(r.Listxattr(f).error, 0); });
           }},
      {.name = "removexattr",
       .request = RequestIndex<RemovexattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.XattrOnBacking("f");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured(
                 [&] { EXPECT_EQ(r.Removexattr(f, "user.a").error, 0); });
           }},
      {.name = "access",
       .request = RequestIndex<AccessRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             struct fuse_access_in in = {};
             in.mask = R_OK;
             std::string body;
             AppendBytes(body, in);
             r.Measured([&] {
               EXPECT_EQ(r.Send(FUSE_ACCESS, kRootInode, body).error, -EACCES);
             });
           }},
      {.name = "create",
       .request = RequestIndex<CreateRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             Created c = r.Measured(
                 [&] { return r.Create(kRootInode, "f", O_WRONLY); });
             EXPECT_EQ(c.reply.error, 0);
             EXPECT_EQ(r.Release(c.id, c.fh).error, 0);
           }},
      {.name = "fallocate",
       .request = RequestIndex<FallocateRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured(
                 [&] { EXPECT_EQ(r.Fallocate(f, fh, 0, 0, 4096).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "copy-file-range",
       .request = RequestIndex<CopyFileRangeRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             WriteFile(r.Path("g"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             InodeId g = r.Looked(kRootInode, "g");
             auto [in, in_fh] = r.Open(f, O_RDONLY);
             auto [out, out_fh] = r.Open(g, O_RDWR);
             EXPECT_EQ(in.error, 0);
             EXPECT_EQ(out.error, 0);
             r.Measured([&] {
               EXPECT_EQ(r.CopyFileRange(f, in_fh, g, out_fh, 4), 4);
             });
             EXPECT_EQ(r.Release(f, in_fh).error, 0);
             EXPECT_EQ(r.Release(g, out_fh).error, 0);
           }},
      // A file open for writing whose security.capability the cache holds
      // absent (the kernel's GETXATTR before a write fills it): a change
      // that can only remove it neither forgets it nor reads it back, and
      // the attributes phase 3 would store stay unknown while the file is
      // open for writing, so phase 3 records nothing (DirCacheFS::
      // AttrChangePhase3; formal/dcfs_atime.tla, "The capability xattr").
      {.name = "fallocate-capability-absent",
       .request = RequestIndex<FallocateRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Getxattr(f, "security.capability").error, -ENODATA);
             r.Measured(
                 [&] { EXPECT_EQ(r.Fallocate(f, fh, 0, 0, 4096).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "copy-file-range-capability-absent",
       .request = RequestIndex<CopyFileRangeRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             WriteFile(r.Path("g"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             InodeId g = r.Looked(kRootInode, "g");
             auto [in, in_fh] = r.Open(f, O_RDONLY);
             auto [out, out_fh] = r.Open(g, O_RDWR);
             EXPECT_EQ(in.error, 0);
             EXPECT_EQ(out.error, 0);
             EXPECT_EQ(r.Getxattr(g, "security.capability").error, -ENODATA);
             r.Measured([&] {
               EXPECT_EQ(r.CopyFileRange(f, in_fh, g, out_fh, 4), 4);
             });
             EXPECT_EQ(r.Release(f, in_fh).error, 0);
             EXPECT_EQ(r.Release(g, out_fh).error, 0);
           }},
      {.name = "setattr-size-open-for-writing",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             EXPECT_EQ(r.Getxattr(f, "security.capability").error, -ENODATA);
             r.Measured([&] { EXPECT_EQ(r.Truncate(f).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      // A change of times alone has no side-effect xattr.
      {.name = "setattr-atime-open-for-writing",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] {
               EXPECT_EQ(r.SetAtime(f, absl::FromUnixSeconds(1000000)).error,
                         0);
             });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      // A chmod rewrites the access ACL (a change of any value, not only a
      // removal), which phase 3 reads back and records.
      {.name = "setattr-mode-open-for-writing",
       .request = RequestIndex<SetattrRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDWR);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Chmod(f, 0600).error, 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "lseek",
       .request = RequestIndex<LseekRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"), "data");
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             auto [open, fh] = r.Open(f, O_RDONLY);
             EXPECT_EQ(open.error, 0);
             r.Measured([&] { EXPECT_EQ(r.Lseek(f, fh, 0, SEEK_DATA), 0); });
             EXPECT_EQ(r.Release(f, fh).error, 0);
           }},
      {.name = "ioctl-reading-the-object",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             r.Measured([&] { r.Got(f, FS_IOC_GETFLAGS, sizeof(int)); });
           }},
      {.name = "ioctl-setflags",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             std::string flags = r.Got(f, FS_IOC_GETFLAGS, sizeof(int));
             r.Measured([&] {
               EXPECT_EQ(r.Ioctl(f, FS_IOC_SETFLAGS, flags, 0).error, 0);
             });
           }},
      {.name = "ioctl-fssetxattr",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             WriteFile(r.Path("f"));
             r.Start();
             InodeId f = r.Looked(kRootInode, "f");
             std::string fsx =
                 r.Got(f, FS_IOC_FSGETXATTR, sizeof(struct fsxattr));
             r.Measured([&] {
               EXPECT_EQ(r.Ioctl(f, FS_IOC_FSSETXATTR, fsx, 0).error, 0);
             });
           }},
      {.name = "ioctl-addressing-the-filesystem",
       .request = RequestIndex<FuseIoctlRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             r.Measured(
                 [&] { r.Got(kRootInode, FS_IOC_GETFSLABEL, FSLABEL_MAX); });
           }},
      {.name = "tmpfile",
       .request = RequestIndex<TmpfileRequest>(),
       .run =
           [](TransactionRun &r) {
             r.Start();
             Created tmp =
                 r.Measured([&] { return r.Tmpfile(kRootInode, O_RDWR); });
             EXPECT_EQ(tmp.reply.error, 0);
             EXPECT_EQ(r.Release(tmp.id, tmp.fh).error, 0);
           }},
  };
  return kCases;
}

std::span<const TransactionCase> TransactionRun::Cases() {
  static absl::NoDestructor<std::vector<TransactionCase>> all([] {
    std::vector<TransactionCase> cases;
    for (auto group : {AttributeAndLifetimeCases(), NameCases(),
                       OpenFileCases(), XattrIoctlAndCreateCases()}) {
      cases.insert(cases.end(), group.begin(), group.end());
    }
    return cases;
  }());
  return *all;
}

// dcfs/transaction_counts.txt (a data file of the test, in the guest's
// /test/data/), as case -> {transactions, commits}; '#' starts a comment
// line. An error names the line that is not `case transactions commits`
// or names a case twice (the weakens check reads the same form:
// tools/weakens_lists.cc:TransactionEntry).
absl::StatusOr<
    absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>>>
ReadTransactionCounts() {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString("/test/data/transaction_counts.txt"));
  constexpr size_t kWords = 3;  // the case and its two counts
  absl::btree_map<std::string, std::pair<int64_t, int64_t>, std::less<>> counts;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) continue;
    std::vector<std::string_view> words = absl::StrSplit(line, ' ');
    std::pair<int64_t, int64_t> count;
    if (words.size() != kWords || !absl::SimpleAtoi(words[1], &count.first) ||
        !absl::SimpleAtoi(words[2], &count.second) ||
        !counts.emplace(words[0], count).second) {
      return InvalidArgumentErrorBuilder()
             << "transaction_counts.txt: `" << line
             << "` is not `case transactions commits`, or a case named twice";
    }
  }
  return counts;
}

TEST(TransactionCountTest, EachRequestBeginsTheTransactionsItsCaseCounts) {
  ASSERT_OK_AND_ASSIGN(auto counts, ReadTransactionCounts());
  absl::btree_set<std::string_view> names;
  for (const TransactionCase &c : TransactionRun::Cases()) {
    EXPECT_TRUE(names.insert(c.name).second) << c.name << " twice";
    TransactionRun run;
    MeasuredCount count = run.Count(c);
    EXPECT_EQ(count.measured, 1) << c.name;
    auto pinned = counts.find(c.name);
    if (pinned == counts.end()) {
      ADD_FAILURE() << c.name << " " << count.transactions << " "
                    << count.commits
                    << ": a case without counts in transaction_counts.txt";
      continue;
    }
    EXPECT_EQ(count.transactions, pinned->second.first)
        << c.name << " transactions";
    EXPECT_EQ(count.commits, pinned->second.second) << c.name << " commits";
  }
  for (const auto &[name, count] : counts) {
    EXPECT_TRUE(names.contains(name))
        << name << ": counted in transaction_counts.txt, but no case";
  }
}

// Every request dcfs serves has a case, so that a request type added to
// fuse_wire's RequestBody without a count fails here: every type but
// INTERRUPT, which reaches no operation (SessionLoop's interruption points
// read it), and the opcodes dcfs answers ENOSYS (UnsupportedRequest).
TEST(TransactionCountTest, EveryRequestDcfsServesHasACase) {
  absl::btree_set<size_t> cased;
  for (const TransactionCase &c : TransactionRun::Cases()) {
    cased.insert(c.request);
  }
  for (size_t index = 0; index < std::variant_size_v<RequestBody>; ++index) {
    if (index == RequestIndex<InterruptRequest>() ||
        index == RequestIndex<UnsupportedRequest>()) {
      EXPECT_FALSE(cased.contains(index)) << "request type " << index;
      continue;
    }
    EXPECT_TRUE(cased.contains(index))
        << "request type " << index << " of RequestBody has no case in "
        << "TransactionRun::Cases";
  }
}

// Without passthrough for a file (the harness's passthrough_open fails:
// ENOTTY), the kernel sends READ and dcfs serves it from the backing file.
TEST_F(DirCacheFSTest, ReadWithoutPassthroughReadsTheBackingFile) {
  WriteFile(Path("f"));
  AppendToFile(Path("f"), "hello world");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  struct fuse_open_out out{};
  ASSERT_GE(open.payload.size(), sizeof(out));
  std::memcpy(&out, open.payload.data(), sizeof(out));
  EXPECT_EQ(out.backing_id, 0);
  auto fuse_read = [&](uint64_t offset, uint32_t size) {
    struct fuse_read_in in = {};
    in.fh = fh;
    in.offset = offset;
    in.size = size;
    return Send(FUSE_READ, static_cast<uint64_t>(f), FuseBody(in));
  };
  Reply middle = fuse_read(6, 5);
  EXPECT_EQ(middle.error, 0);
  EXPECT_EQ(middle.payload, "world");
  Reply whole = fuse_read(0, 4096);
  EXPECT_EQ(whole.error, 0);
  EXPECT_EQ(whole.payload, "hello world");
  Reply past_end = fuse_read(100, 10);
  EXPECT_EQ(past_end.error, 0);
  EXPECT_EQ(past_end.payload, "");
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A declined READ or WRITE whose flags carry O_DIRECT goes through a
// descriptor of the open's own, reopened from the shared one with the
// request's access mode (DirCacheFS::IoFd), and that reopen is an open
// the backing may refuse: here, of a file made immutable after its
// writable open, with EPERM. Natively the descriptor opened before the
// flag reads on after an F_SETFL O_DIRECT. This pins a difference that
// docs/plan/notes/per-open-flags.md records ("Left as they were"), not a
// goal.
TEST_F(DirCacheFSTest, ADirectReadOrWriteWhoseReopenTheBackingRefusesFails) {
  constexpr std::string_view kData = "hello world";
  WriteFile(Path("f"), kData);
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor native,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDWR));
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(native, &flags), IsOk());
  int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(native, &immutable), IsOk());
  OutOfBand(f);
  absl::Cleanup mutable_again = [&] {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(native, &flags), IsOk());
    OutOfBand(f);
  };

  // The backing's own answer.
  ASSERT_OK_AND_ASSIGN(int native_flags, syscalls::fcntl<F_GETFL>(native));
  EXPECT_THAT(syscalls::fcntl<F_SETFL>(native, native_flags | O_DIRECT),
              IsOk());
  // chosen: a page, the most any block device asks of a direct buffer's
  // address (block/blk-settings.c:blk_validate_limits, Linux v7.3-rc7).
  constexpr size_t kAlignment = 4096;
  std::unique_ptr<char[], decltype(&std::free)> buf(
      static_cast<char *>(std::aligned_alloc(kAlignment, kAlignment)),
      &std::free);
  EXPECT_THAT(BackingPread(native, buf.get(), kAlignment, 0),
              IsOkAndHolds(kData.size()));

  auto fuse_read = [&](int request_flags) {
    struct fuse_read_in in = {};
    in.fh = fh;
    in.offset = 0;
    in.size = kAlignment;
    in.flags = static_cast<uint32_t>(request_flags);
    return Send(FUSE_READ, static_cast<uint64_t>(f), FuseBody(in));
  };
  Reply buffered = fuse_read(O_RDWR);
  EXPECT_EQ(buffered.error, 0);
  EXPECT_EQ(buffered.payload, kData);
  EXPECT_EQ(fuse_read(O_RDWR | O_DIRECT).error, -EPERM);
  // A WRITE's reopen is refused the same way.
  struct fuse_write_in write_in = {};
  write_in.fh = fh;
  write_in.offset = 0;
  write_in.size = static_cast<uint32_t>(kData.size());
  write_in.flags = O_RDWR | O_DIRECT;
  std::string write_body;
  AppendBytes(write_body, write_in);
  write_body.append(kData);
  EXPECT_EQ(Send(FUSE_WRITE, static_cast<uint64_t>(f), write_body).error,
            -EPERM);
  std::move(mutable_again).Invoke();
  EXPECT_EQ(Release(f, fh).error, 0);
}

#ifdef DCFS_INSTRUCTION_COUNTS

// --- The pinned instruction counts of dcfs's operations (row F1640) ----------
//
// InstructionCountsTest runs this binary again under callgrind
// (InstructionCountsChildTest), which drives 100 of each hot operation and
// dumps its counters after each, and holds each operation's instructions to
// dcfs/instruction_counts.txt (dcfs/testonly/instruction_pins.h). What is
// counted is what the request loop ran for the requests (dcfs, SQLite, Abseil
// and libc), not the test's own code that builds them. The guest's clock, its
// disk, the child's environment and the source directory's name are fixed, so
// the counts of one binary are the same in every run.

// The operations, in the order of the pins file.
constexpr std::array<std::string_view, 9> kCountedOperations = {
    "lookup",     "getattr", "create", "write4k", "fsync",
    "readdir100", "rename",  "unlink", "release"};

constexpr std::string_view kPinsPath = "/test/data/instruction_counts.txt";

// The pins file's header: the ratchet's marker for //tools:grows_tool (a pin
// that rises needs a `Grows:` trailer; one that falls does not) and the rows.
constexpr std::string_view kPinsHeader =
    "# The instructions dcfs runs for 100 of each operation: the calls of the\n"
    "# request loop with their callees, less the test's own hooks, under\n"
    "# callgrind in a UML guest (dcfs/testonly/instruction_pins.h; the\n"
    "# `-c opt` build). The test fails when one is more than\n"
    "# kInstructionPolicyPercent above or below its pin. The `fn/` rows are\n"
    "# the 20 functions with the most instructions of their own, to say\n"
    "# what moved. Rewrite with the command the failure prints.\n"
    "# shrink-only: count prefix=op/\n"
    "# op/NAME COUNT, fn/NAME<TAB>COUNT<TAB>FUNCTION\n";

// The test's own code, by the prefixes of its demangled names: what may run
// inside the request loop is the hooks the production code calls (the reply
// capture, the backstop and the counter of the wrapped calls) and the
// trampolines of the wrapped calls (-Wl,--wrap). Anything else of the test's
// that the loop reaches fails the test by name.
constexpr std::array<std::string_view, 9> kTestOnly = {
    "__wrap_",
    "testing::",
    "dcfs::(anonymous namespace)::DirCacheFSTest",
    "dcfs::(anonymous namespace)::InstructionCounts",
    "dcfs::(anonymous namespace)::NoTransactionAt",
    "dcfs::InvariantChecker",
    "dcfs::WrapperCalls",
    "dcfs::CostCounter",
    "dcfs::TraceRecorder"};
constexpr std::array<std::string_view, 1> kTrampolines = {"__wrap_"};
constexpr std::array<std::string_view, 3> kHooks = {
    "dcfs::(anonymous namespace)::DirCacheFSTest::CaptureSink::Write(",
    "dcfs::(anonymous namespace)::NoTransactionAt(",
    "dcfs::WrapperCalls::Fired("};

// The CPU valgrind gives the program (it answers cpuid itself, the same on
// every host that has AVX2), which glibc picks its string functions by: the
// pins were measured on it.
constexpr std::string_view kSyntheticCpu =
    "Intel(R) Core(TM) i7-4910MQ CPU @ 2.90GHz leaf1=306c3,7ffafbff,bfebfbff "
    "leaf7=427aa,0,0";

// The first number of the dumps of the operations the child asks for: callgrind
// names the dump at the end of the program `cg.1` and these `cg.1.1`, ...
constexpr std::string_view kDumpName = "/cg.1.";
constexpr std::string_view kLoopEntry = "dcfs::SessionLoop::ServeMessage(";

CountedCode CountedTestCode() {
  return CountedCode{.loop_entry = kLoopEntry,
                     .test_only = kTestOnly,
                     .trampolines = kTrampolines,
                     .hooks = kHooks};
}

class InstructionCountsChildTest : public DirCacheFSTest {
 protected:
  void SetUp() override {
    DirCacheFSTest::SetUp();
    // A fixed name: the fixture's own is random, and a name is in rows.
    std::string_view random_source = source_;
    source_ = absl::StrCat(random_source.substr(0, random_source.rfind('/')),
                           "/dcfs_counted");
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), source_, 0700), IsOk());
  }

  // What follows Begin, up to End, is one operation's dump, named for it.
  static void Begin() { CALLGRIND_ZERO_STATS; }
  static void End(std::string_view operation) {
    std::string name(operation);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast): the macro's own.
    CALLGRIND_DUMP_STATS_AT(name.c_str());
  }

  void Workload() {
    constexpr int kN = 100;
    ASSERT_EQ(SyntheticCpu(), kSyntheticCpu)
        << "valgrind gave this program another CPU than the one the pins were "
           "measured on (a host without AVX2?): glibc picks other string "
           "functions, and every count moves";
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("many"), 0755), IsOk());
    for (int i = 0; i < kN; ++i) {
      WriteFile(Path(absl::StrFormat("many/m%03d", i)));
      WriteFile(Path(absl::StrFormat("src%03d", i)));
    }
    Start();
    // No invariant checker, as in the daemon: its hooks would cost more than
    // dcfs does. (What the test still runs inside the loop is not counted:
    // kHooks.)
    Observe(ctx_, &NoProtocolEvents());
    observers_->Remove(checker_.get());
    checker_.reset();
    HarnessDb() = nullptr;
    ASSERT_OK_AND_ASSIGN(InodeId many, Id("many"));
    ASSERT_GT(List(many, false)->size(), 0u);  // the directory is warm
    std::vector<InodeId> ids(kN);
    Begin();
    for (int i = 0; i < kN; ++i) {
      auto [reply, entry] = Lookup(kRootInode, absl::StrFormat("src%03d", i));
      ASSERT_EQ(reply.error, 0);
      ids[i] = static_cast<InodeId>(entry.nodeid);
    }
    End("lookup");
    Begin();
    for (int i = 0; i < kN; ++i) ASSERT_EQ(Getattr(ids[i]).first.error, 0);
    End("getattr");
    std::vector<Created> created(kN);
    Begin();
    for (int i = 0; i < kN; ++i) {
      created[i] = Create(kRootInode, absl::StrFormat("new%03d", i), O_RDWR);
      ASSERT_EQ(created[i].reply.error, 0);
    }
    End("create");
    std::string data(kFourKiB, 'x');
    Begin();
    for (int i = 0; i < kN; ++i) {
      ASSERT_EQ(Write(created[i].id, created[i].fh, data, 0).error, 0);
    }
    End("write4k");
    Begin();
    for (int i = 0; i < kN; ++i) {
      ASSERT_EQ(Fsync(created[i].id, created[i].fh).error, 0);
    }
    End("fsync");
    Begin();
    for (int i = 0; i < kN; ++i) ASSERT_GT(List(many, false)->size(), 0u);
    End("readdir100");
    Begin();
    for (int i = 0; i < kN; ++i) {
      ASSERT_EQ(Rename(kRootInode, absl::StrFormat("src%03d", i), kRootInode,
                       absl::StrFormat("ren%03d", i))
                    .error,
                0);
    }
    End("rename");
    Begin();
    for (int i = 0; i < kN; ++i) {
      ASSERT_EQ(Unlink(kRootInode, absl::StrFormat("ren%03d", i)).error, 0);
    }
    End("unlink");
    Begin();
    for (int i = 0; i < kN; ++i) {
      ASSERT_EQ(Release(created[i].id, created[i].fh).error, 0);
    }
    End("release");
  }

  // The size of a write of the workload: a page.
  static constexpr size_t kFourKiB = 4096;
};

// The child: the workload, run under callgrind by InstructionCountsTest.
TEST_F(InstructionCountsChildTest, Workload) { Workload(); }

class InstructionCountsTest : public DirCacheFSTest {
 protected:
  // The dumps callgrind wrote in `directory`, by operation.
  static absl::StatusOr<absl::btree_map<std::string, OperationProfile>>
  ReadDumps(const std::string &directory) {
    absl::btree_map<std::string, OperationProfile> measured;
    for (size_t number = 1; number <= kCountedOperations.size(); ++number) {
      ASSIGN_OR_RETURN(
          FileDescriptor fd,
          BackingOpenat(DirFd::Cwd(),
                        absl::StrCat(directory, kDumpName, number), O_RDONLY));
      ASSIGN_OR_RETURN(std::string dump, ReadAllFromBacking(fd));
      ASSIGN_OR_RETURN(OperationProfile profile,
                       ParseCallgrindDump(dump, CountedTestCode()));
      measured[profile.name] = std::move(profile);
    }
    return measured;
  }
};

TEST_F(InstructionCountsTest, EveryOperationIsWithinOnePercentOfItsPin) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor pins_fd,
      BackingOpenat(DirFd::Cwd(), std::string(kPinsPath), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string pins_text, ReadAllFromBacking(pins_fd));
  ASSERT_OK_AND_ASSIGN(auto pins, ParsePins(pins_text));

  // This binary, as it was started, under callgrind: the same binary, with no
  // randomized addresses and an environment of its own, whose temporary
  // directory is below the fixture's.
  ASSERT_OK_AND_ASSIGN(std::string program,
                       syscalls::readlink("/proc/self/exe"));
  std::string child_tmp = Path("child");
  std::string dumps = Path("callgrind");
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), child_tmp, 0700), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), dumps, 0700), IsOk());
  std::vector<std::string> argv = {
      "/test/data/valgrind.bin",
      "--tool=callgrind",
      absl::StrCat("--callgrind-out-file=", dumps, "/cg.%n"),
      "--compress-strings=no",
      "--compress-pos=no",
      program,
      "--gtest_filter=InstructionCountsChildTest.Workload",
      "--dcfs_wrappers=off"};
  std::vector<std::pair<std::string, std::string>> environment = {
      {"VALGRIND_LIB", "/test/data"},
      {"TEST_TMPDIR", child_tmp},
      {"PATH", "/bin:/usr/bin"}};
  ASSERT_OK_AND_ASSIGN(uint64_t persona, Personality(kPersonalityQuery));
  ASSERT_THAT(Personality(persona | ADDR_NO_RANDOMIZE), IsOk());
  absl::StatusOr<ProgramRun> run = RunProgram(
      argv[0], argv, Capture::kOutput,
      ProgramSetting{.environment = environment, .replace_environment = true});
  ASSERT_THAT(Personality(persona), IsOk());
  ASSERT_OK_AND_ASSIGN(ProgramRun child, std::move(run));
  ASSERT_TRUE(WIFEXITED(child.wait_status) &&
              WEXITSTATUS(child.wait_status) == 0)
      << "the counted run failed:\n"
      << child.output;

  absl::StatusOr<absl::btree_map<std::string, OperationProfile>> measured =
      ReadDumps(dumps);
  ASSERT_TRUE(measured.ok()) << measured.status() << "\nthe counted run said:\n"
                             << child.output;
  for (const auto &[name, profile] : *measured) {
    std::cerr << "INSTRUCTIONS " << name << " " << profile.served
              << " (the test's own code in the loop: " << profile.test_code
              << ")\n";
    EXPECT_THAT(profile.unexpected, IsEmpty())
        << name << ": test code runs inside the request loop and is neither a "
        << "known hook nor a trampoline (kHooks), so its instructions would "
        << "be counted as dcfs's";
  }
  std::vector<std::string> failures = ComparePins(pins, *measured);
  if (failures.empty()) return;
  std::string report = absl::StrCat("instruction counts moved more than ",
                                    kInstructionPolicyPercent,
                                    "% from dcfs/instruction_counts.txt:\n");
  for (const std::string &failure : failures) {
    absl::StrAppend(&report, failure, "\n");
  }
  absl::StrAppend(
      &report,
      "To rewrite the pins once the change is explained, in the lane's root:\n"
      "  python3 -I tools/agents/bazel_gate.py bazel test --config=remote "
      "--test_output=all //dcfs:instruction_counts_test_uml 2>&1 | tr -d "
      "'\\r' | sed -n '/^PINS-BEGIN$/,/^PINS-END$/{//!p}' > "
      "/tmp/instruction_counts.txt.$$ && test -s "
      "/tmp/instruction_counts.txt.$$ && mv "
      "/tmp/instruction_counts.txt.$$ dcfs/instruction_counts.txt\n"
      "A pin that rises needs a `Grows: dcfs/instruction_counts.txt REASON` "
      "line in the commit message (//tools:grows_tool).\n"
      "PINS-BEGIN\n",
      RenderPins(kPinsHeader, kCountedOperations, *measured), "PINS-END\n");
  ADD_FAILURE() << report;
}

#endif  // DCFS_INSTRUCTION_COUNTS

}  // namespace
}  // namespace dcfs
