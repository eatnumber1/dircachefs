// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the tests of DirCacheFS make the kernel and the file systems answer:
// each function here gives what a call that is wrapped at link time does next
// (dcfs/BUILD.bazel, DIR_CACHE_FS_TEST_WRAPS). They hold for the whole process,
// and DirCacheFSTest::TearDown puts them back.
#ifndef DCFS_TESTONLY_FS_FAULTS_H_
#define DCFS_TESTONLY_FS_FAULTS_H_

#include <fcntl.h>
#include <linux/btrfs.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/types/source_location.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/backing_filesystem.h"
#include "dcfs/subvolume.h"
#include "sqlite3.h"

namespace dcfs {

// Where __wrap_close appends the backing inode of each descriptor it closes,
// while a CloseRecorder lives (null: nothing is recorded).
std::vector<ino_t> *&ClosedInodes();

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
std::deque<int> &OpenByHandleFailures();

// The errno every open_by_handle_at that asks to write fails with (0: none).
int &OpenByHandleToWriteFailure();

// The hook the next open_by_handle_at runs (once).
absl::AnyInvocable<void()> &OpenByHandleHook();

// The hook the next name_to_handle_at runs (once).
absl::AnyInvocable<void()> &NameToHandleHook();

// F1442: while nonzero, every process_vm_readv(2) fails with this errno
// (ENOSYS: a kernel without CONFIG_CROSS_MEMORY_ATTACH; EPERM: a security
// module refusing dcfs's ptrace access).
int &ProcessVmReadvErrno();

// While nonzero, every inotify_init1(2) fails with this errno (EMFILE: the
// per-user instance limit, fs.inotify.max_user_instances, reached).
int &InotifyInitErrno();

// The hook the next syncfs runs (once).
absl::AnyInvocable<void()> &SyncfsHook();

// How many bytes less than the kernel wrote every getdents64 of the backing
// answers, so that its last record runs past the end, which no kernel's does.
size_t &ShortGetdents();

// A part of a word, or a whole one: the records are whole numbers of words.
inline constexpr std::array<size_t, 2> kShortBy = {1, sizeof(uint64_t)};

// Fails each getdents64 of the backing with EIO: every one, or those after a
// directory's first, whose block can be read; or with EINTR, as a network file
// system may.
enum class UnreadableNames { kNone, kAll, kAfterTheFirst, kInterrupted };

UnreadableNames &NamesUnreadable();

// While positive, each getdents64 of the backing answers again what the first
// one did, and takes one off: a directory of as many entries as a test needs.
int &GetdentsRepeats();

// The inode whose every fsync fails with EIO (0: none): the cache
// database's WAL (WalInode), for a durable point that fails, or its main
// file (DbInode), for a checkpoint that fails (SQLite's unix VFS syncs with
// fsync).
ino_t &FsyncFailsFor();

// ... or with this errno.
int &FsyncErrno();

// Whether only its next fsync does, as the kernel tells one descriptor once of
// data that it could not write.
bool &FsyncFailsOnce();

// The inodes every pread of fails with EIO (empty: none): the cache
// database and its WAL, for a cache filesystem that refuses reads (SQLite's
// unix VFS reads with pread).
absl::flat_hash_set<ino_t> &PreadFailsFor();

// The errno that getxattr fails with of each name here, a stand-in for a source
// whose handler or disk answers so.
absl::flat_hash_map<std::string, int> &GetxattrFailures();

// The errno the next name_to_handle_at fails with, once (0: none).
int &NameToHandleFailure();

// While set, the type that every fstatfs reports.
std::optional<int64_t> &FakeFilesystemType();

// How the next calls of renameat2 and linkat go, in order, whichever is called.
enum class NameChange : uint8_t {
  kDone,
  kRefused,        // EIO, and not done
  kDoneButFailed,  // EIO, though it is done
  kExists,         // EEXIST, and not done
};

std::deque<NameChange> &NameChanges();

// As NameChanges, of unlinkat and mkdirat.
std::deque<NameChange> &OtherChanges();

// While set, every fstatvfs reports the filesystem read-only (ST_RDONLY):
// a backing filesystem that went read-only by itself after an error.
bool &StatvfsReadOnly();

// While nonzero, every fstatvfs fails with this errno.
int &StatvfsFailure();

// The hook the next statx runs (once).
absl::AnyInvocable<void()> &StatxHook();

// The inode numbers whose statx says automount point.
absl::flat_hash_set<ino_t> &FakeAutomounts();

// The directories, by device and inode number, whose every statx reports a
// device of their own, as a btrfs subvolume root's does: a boundary on any
// backing filesystem. Each has its tree id, which BTRFS_IOC_GET_SUBVOL_INFO
// on it answers, with FakeUuid of it. A mount below the source is none: the
// tests read the source through a clone of its mount, which has no mounts
// below it (CloneSource).
absl::flat_hash_map<std::pair<dev_t, ino_t>, uint64_t> &FakeSubvolumes();

// The uuid of fake subvolume `tree`: its tree id, little-endian, twice.
SubvolumeUuid FakeUuid(uint64_t tree);

// The hooks the next getxattr and listxattr that ask only for the size
// (value or list null, size 0) run after the real call, once: a writer that
// changes the xattr between a sizing and the read that follows it.
absl::AnyInvocable<void()> &GetxattrSizedHook();

absl::AnyInvocable<void()> &ListxattrSizedHook();

// The `size` argument of every getxattr and listxattr call made, in order:
// 0 is a sizing, anything else a read into a buffer of that many bytes.
struct XattrCalls {
  std::vector<size_t> getxattr;
  std::vector<size_t> listxattr;
};

XattrCalls &Calls();

// While `recording`, the backing inode of every descriptor fsync and
// fdatasync are called on, in order (the cache database's WAL included:
// a test picks its own file's inode out).
struct SyncCalls {
  bool recording = false;
  std::vector<ino_t> fsync;
  std::vector<ino_t> fdatasync;
};

SyncCalls &Syncs();

// A fake kernel passthrough (the harness's session has no FUSE device, so
// FUSE_DEV_IOC_BACKING_OPEN on it fails with ENOTTY and every open is a
// fallback open): while `enabled`, a registration is counted in `asked` and
// granted the next backing id, or refused with `refuse_errno` when that is
// set, and a close is recorded, failing with EBADF if `close_fails`.
struct FakePassthrough {
  static constexpr int kFirstBackingId = 100;
  bool enabled = false;
  bool close_fails = false;
  int refuse_errno = 0;
  int asked = 0;
  int next_id = kFirstBackingId;
  std::vector<int> closed;
};

FakePassthrough &Passthrough();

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
  std::optional<std::string> answer = std::nullopt;
  int calls = 0;
  uid_t fsuid = 0;
  bool cap_sys_admin = false;
  bool cap_sys_resource = false;
  struct stat object = {};
  std::string in = {};
  // Whether the argument was a null pointer (F1442: a shutdown whose flag
  // the caller's memory did not give), whose bytes are then not read.
  bool arg_null = false;
};

FsIoctlProbe &FsIoctl();

// While enabled, BTRFS_IOC_START_SYNC and BTRFS_IOC_WAIT_SYNC succeed, as they
// do on btrfs, but the `fail_at`-th of the two, counted from 1 (0: none),
// which fails as one does over a btrfs that has failed.
struct FakeBtrfsSync {
  bool enabled = false;
  int fail_at = 0;
  int calls = 0;
  bool Answers(uint64_t request) const {
    return enabled &&
           (request == BTRFS_IOC_START_SYNC || request == BTRFS_IOC_WAIT_SYNC);
  }
  int Call() { return ++calls == fail_at ? EROFS : 0; }
};

FakeBtrfsSync &BtrfsSync();

// Inode numbers every statx reports differently while set: a backing inode
// number (the key) is reported as another (the value). For backing inode
// numbers no supported filesystem hands out (>= 2^63).
absl::btree_map<uint64_t, uint64_t> &FakeInodeNumbers();

// While a member is set, every statx result reports that time as no time (a
// nanosecond field of a second or more), as a file system can hold one (the
// kernel copies it into statx unchecked). A FUSE backing never hands one
// on: the kernel's FUSE client clamps it (design.md, runtime invariant
// checks), so only this fake makes one here.
struct FakeNotATime {
  bool atime = false;
  bool mtime = false;
  bool ctime = false;
  // The change time in second 0, as FAT makes its root's up.
  bool ctime_in_second_0 = false;
};

FakeNotATime &NotATime();

// One second in nanoseconds: the first nanosecond field that is no time.
inline constexpr int64_t kNanosPerSecond = 1'000'000'000;

// If nonzero, the next listxattr fails with this errno (once).
int &ListxattrFailure();

// As ListxattrFailure, for close, and the fcntl(F_GETFL) of the descriptor of
// the last close it failed.
int &CloseFailure();

int &FailedClosesFlags();

// As ListxattrFailure, for statx.
int &StatxFailure();

// The same for syncfs.
int &SyncfsFailure();

// Every openat of this name fails with EIO (none: of no name).
std::string_view &OpenatFailsOf();

// If nonzero, the next O_PATH reopen of a descriptor (ReopenFd's openat of
// /proc/self/fd/N) fails with this errno (once).
int &PathReopenFailure();

// Set, the next open of "." (OpenRoot's, through the mount's descriptor)
// fails with it, once.
int &RootOpenFailure();

// If nonzero, the next reopen of a descriptor for reading (ReadGeneration's)
// fails with this errno (once).
int &ReadReopenFailure();

// If nonzero, the next reopen of a descriptor that may write (ReopenFd's
// openat of /proc/self/fd/N with O_WRONLY or O_RDWR) fails with this errno
// (once).
int &WriteReopenFailure();

// The hook the next reopen of a descriptor that may write runs (once), given
// the flags it asks with.
absl::AnyInvocable<void(int flags)> &WriteReopenHook();

// What a getxattr of system.nfs4_acl answers, as on an NFS client; ext4's own
// answer if none is set. The next ones fail with Nfs4AclFailures' errnos.
std::optional<std::string> &FakeNfs4Acl();

std::deque<int> &Nfs4AclFailures();

// The harness's cache database while a test runs (Start to TearDown), for
// NoTransactionAt.
::sqlite3 *&HarnessDb();

// The fault sweep's state (FaultSitesTest). A backing call site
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
    size_t path = 0;  // PathHere, if by_path

    friend bool operator==(const Site &, const Site &) = default;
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
  // Each step of a statement of dcfs's is a call too, and a site is a hook, a
  // call and the calls of functions that lead there, not a place in an order:
  // a helper's call fails once for each path to it.
  bool by_path = false;
  // The frames below the workload's, which are not of a path: the recording and
  // the replay are called from two places.
  int frames_below = 0;
};

FaultSweep &Sweep();

// The checker's observer of every backing call's hook.
void SweepAtHook(absl::SourceLocation where);

// What a site's call begins with that is a step of a statement.
inline constexpr std::string_view kStepOf = "sqlite3_step ";

// How many wrapped libc calls (the backing filesystem's, see
// NoTransactionAt) were made: the slope tests' backing syscalls.
int64_t &WrappedCalls();

inline constexpr int kMaxFrames = 64;  // chosen: more than any path has

// In every wrapped libc call: the errno to fail it with, or 0.
int InjectedFault(std::string_view call);

// A wrap fails with the sweep's errno when it says so: sets errno
// and returns true, and the wrap returns -1.
bool FailWith(int error);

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

CredentialFault &Setgroups();

CredentialFault &Setfsuid();

CredentialFault &Setfsgid();

// Whether every BackingWriteOut fails with EIO: the file's data could not be
// written, and this call was the one told.
bool &WriteOutFails();

// The BackingUnheardError call that fails with EIO, counted from here: a
// program's own write was told that its data could not be written. 0: none.
int &UnheardErrorAtCall();

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FS_FAULTS_H_
