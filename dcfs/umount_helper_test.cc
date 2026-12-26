// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lock file the daemon puts at its mount's device name for
// umount.fuse.dcfs to wait on, and the helper's wait for its flock. Waiting for
// a real daemon, and what the helper does around a real unmount, are
// test/qemu/guest/crashed_daemon_test.cc, test/qemu/guest/mount_dcfs.sh, the
// systemd guest and startup_window_test: they take a mount.
#include "dcfs/umount_helper.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/poll.h>
#include <sys/socket.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/syscalls_flock.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

// The errno the `g_renameat2_fail_at`th next BackingRenameat2 fails
// with (0: none).
int g_renameat2_error = 0;
int g_renameat2_fail_at = 0;

// Whether the `*fail_at`th call from now is to fail (counting down).
bool FailsNow(int &fail_at) {
  if (fail_at == 0) return false;
  return --fail_at == 0;
}

// The errno the next flock(2), the next BackingFstatat and the next
// BackingFstat fail with (0: none); each is cleared as it is used. The
// flock fails at the `g_flock_fail_at`th from now if that is set.
int g_flock_error = 0;
int g_flock_fail_at = 0;
// The operation the flock must be for to fail (0: any).
int g_flock_operation = 0;
int g_fstatat_error = 0;
int g_fstat_error = 0;

// Whether the next posix_spawn is to be of a program that is not there.
bool g_spawn_of_nothing = false;

// Run before each flock(2) that waits (LOCK_EX or LOCK_SH without LOCK_NB;
// nullptr: none): another daemon's start, shutdown or exit at the moment the
// code under test reaches the wait.
void (*g_before_blocking_flock)() = nullptr;

}  // namespace

namespace dcfs {

// BackingFstatat, by its mangled name (as dcfs/testonly/hold_hooks.cc
// wraps BackingRenameat2): the wrapped one, and the wrapper.
absl::StatusOr<struct stat>
RealFstatat(DirFd dirfd, std::string_view pathname, int flags) asm(
    "__real__ZN4dcfs14BackingFstatatENS_5DirFdENSt3__117basic_string_"
    "viewIcNS1_11char_traitsIcEEEEi");
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<struct stat>
WrapFstatat(DirFd dirfd, std::string_view pathname, int flags) asm(
    "__wrap__ZN4dcfs14BackingFstatatENS_5DirFdENSt3__117basic_string_"
    "viewIcNS1_11char_traitsIcEEEEi");
absl::StatusOr<struct stat> WrapFstatat(DirFd dirfd, std::string_view pathname,
                                        int flags) {
  if (int error = std::exchange(g_fstatat_error, 0); error != 0) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs14BackingFstatatENS_5DirFdENSt3__117basic_string_"
            "viewIcNS1_11char_traitsIcEEEEi"){WrapperScope::kScenario, ""};
    calls.Fired();
    return ErrnoToStatus(error, "fstatat (failed by the test)");
  }
  return RealFstatat(dirfd, pathname, flags);
}

// BackingFstat, likewise.
absl::StatusOr<struct stat> RealFstat(const FileDescriptor &fd) asm(
    "__real__ZN4dcfs12BackingFstatERKNS_14FileDescriptorE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &fd) asm(
    "__wrap__ZN4dcfs12BackingFstatERKNS_14FileDescriptorE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &fd) {
  if (int error = std::exchange(g_fstat_error, 0); error != 0) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs12BackingFstatERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return ErrnoToStatus(error, "fstat (failed by the test)");
  }
  return RealFstat(fd);
}
// BackingRenameat2, likewise: fails on demand.
absl::Status
RealRenameat2(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd, std::string_view newpath, unsigned int flags) asm(
    "__real__ZN4dcfs16BackingRenameat2ENS_5DirFdENSt3__117basic_string_"
    "viewIcNS1_11char_traitsIcEEEES0_S5_j");
absl::Status
WrapRenameat2(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd, std::string_view newpath, unsigned int flags) asm(
    "__wrap__ZN4dcfs16BackingRenameat2ENS_5DirFdENSt3__117basic_string_"
    "viewIcNS1_11char_traitsIcEEEES0_S5_j");
absl::Status WrapRenameat2(DirFd olddirfd, std::string_view oldpath,
                           DirFd newdirfd, std::string_view newpath,
                           unsigned int flags) {
  if (FailsNow(g_renameat2_fail_at)) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs16BackingRenameat2ENS_5DirFdENSt3__117basic_"
            "string_viewIcNS1_11char_traitsIcEEEES0_S5_j"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return ErrnoToStatus(std::exchange(g_renameat2_error, 0),
                         "renameat2 (failed by the test)");
  }
  return RealRenameat2(olddirfd, oldpath, newdirfd, newpath, flags);
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

extern "C" {
// The arguments of posix_spawn(3), typed as the pointers they are: the fake
// passes them on whole.
int __real_posix_spawn(void *absl_nullable pid, const void *absl_nonnull path,
                       const void *absl_nullable actions,
                       const void *absl_nullable attributes,
                       const void *absl_nullable argv,
                       const void *absl_nullable envp);
decltype(__real_posix_spawn) __wrap_posix_spawn;
// The program that was asked for, or, while g_spawn_of_nothing, one that is not
// there: the real posix_spawn then fails as it does for a missing umount.
int __wrap_posix_spawn(void *absl_nullable pid, const void *absl_nonnull path,
                       const void *absl_nullable actions,
                       const void *absl_nullable attributes,
                       const void *absl_nullable argv,
                       const void *absl_nullable envp) {
  if (!g_spawn_of_nothing) {
    return __real_posix_spawn(pid, path, actions, attributes, argv, envp);
  }
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "posix_spawn"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  g_spawn_of_nothing = false;
  constexpr std::string_view kNothing = "/no/such/umount";
  return __real_posix_spawn(pid, kNothing.data(), actions, attributes, argv,
                            envp);
}

int __real_flock(int fd, int operation);
// The prototype of the function the linker's --wrap calls instead.
decltype(__real_flock) __wrap_flock;
int __wrap_flock(int fd, int operation) {
  if (g_flock_error != 0 &&
      (g_flock_operation == 0 || g_flock_operation == operation) &&
      (g_flock_fail_at == 0 || FailsNow(g_flock_fail_at))) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "flock"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = std::exchange(g_flock_error, 0);
    return -1;
  }
  if ((operation == LOCK_EX || operation == LOCK_SH) &&
      g_before_blocking_flock != nullptr) {
    g_before_blocking_flock();
  }
  return __real_flock(fd, operation);
}
}

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

std::string LockDir(const std::string &name) {
  const char *tmp = std::getenv("TEST_TMPDIR");
  return absl::StrCat(tmp != nullptr ? tmp : "/tmp", "/", name);
}

// A mountinfo line for a dcfs mount at /m on device 0:`minor`.
std::string Info(int minor) {
  return absl::StrCat("40 26 0:", minor, " / /m rw - fuse.dcfs /dev/vdb rw\n");
}

// Counts the WARNING and ERROR lines logged while it lives.
class WarningCount : public absl::LogSink {
 public:
  WarningCount() { absl::AddLogSink(this); }
  WarningCount(const WarningCount &) = delete;
  WarningCount &operator=(const WarningCount &) = delete;
  WarningCount(WarningCount &&) = delete;
  WarningCount &operator=(WarningCount &&) = delete;
  ~WarningCount() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kWarning) ++count;
  }
  int count = 0;
};

// The text of the lines logged while it lives.
class LogText : public absl::LogSink {
 public:
  LogText() { absl::AddLogSink(this); }
  LogText(const LogText &) = delete;
  LogText &operator=(const LogText &) = delete;
  LogText(LogText &&) = delete;
  LogText &operator=(LogText &&) = delete;
  ~LogText() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    absl::StrAppend(&text, entry.text_message(), "\n");
  }
  std::string text;
};

TEST(CanonicalMountpointTest, ResolvesWhatIsThere) {
  EXPECT_THAT(CanonicalMountpoint("/proc/self/../self"),
              absl_testing::IsOkAndHolds(testing::StartsWith("/proc/")));
  EXPECT_THAT(CanonicalMountpoint("/no/such/dir"),
              StatusIs(absl::StatusCode::kNotFound));
}

// A file in the test's directory.
absl::StatusOr<std::string> MakeFile(const std::string &name) {
  std::string path = LockDir(name);
  RETURN_IF_ERROR(
      BackingOpenat(DirFd::kCwd, path, O_RDWR | O_CREAT, 0600).status());
  return path;
}

// The inode of the file at `path`.
absl::StatusOr<ino_t> InodeAt(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path));
  return st.st_ino;
}

// procfs's root, as the daemon holds it from startup.
absl::StatusOr<FileDescriptor> Proc() {
  return BackingOpenat(DirFd::kCwd, "/proc", O_PATH | O_DIRECTORY);
}

// The daemon's files for the mount `mountinfo` names at /m, in the lock
// directory `dir`, opened (and made) as the daemon's startup does:
// PrepareDaemonFiles, then PublishDaemonFiles.
absl::StatusOr<DaemonLock> Hold(std::string_view mountinfo,
                                const std::string &dir) {
  ASSIGN_OR_RETURN(FileDescriptor lock_dir, OpenDaemonLockDir(dir));
  ASSIGN_OR_RETURN(PendingDaemonFiles pending,
                   PrepareDaemonFiles(std::move(lock_dir)));
  return PublishDaemonFiles(std::move(pending), mountinfo, "/m");
}

// The names in `dir` that start with "pending-": none once a start has
// published its files or failed.
std::vector<std::string> PendingIn(const std::string &dir) {
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(dir);
  std::vector<std::string> pending;
  if (!names.ok()) {
    ADD_FAILURE() << names.status();
    return pending;
  }
  for (const std::string &name : *names) {
    if (absl::StartsWith(name, "pending-")) pending.push_back(name);
  }
  return pending;
}

// Whether a lock is held on the file at `path`: a LOCK_EX|LOCK_NB from a
// descriptor of its own is refused.
absl::StatusOr<bool> LockedAt(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  absl::Status locked = syscalls::flock(fd, LOCK_EX | LOCK_NB);
  if (locked.ok()) return false;
  if (StatusToErrno(locked) == EWOULDBLOCK) return true;
  return locked;
}

// The path of `lock`'s lock file, in `dir`.
std::string LockFileIn(const std::string &dir, const DaemonLock &lock) {
  return absl::StrCat(dir, "/", lock.lock_name);
}

TEST(OpenDaemonLockDirTest, MakesTheDirectoryOnceAndOpensIt) {
  std::string dir = LockDir("open_dir");
  ASSERT_THAT(OpenDaemonLockDir(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::kCwd, dir));
  EXPECT_EQ(st.st_mode & 07777, 0700);
  // There already: opened, as the next daemon's start does.
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, OpenDaemonLockDir(dir));
  ASSERT_OK_AND_ASSIGN(struct stat held, BackingFstat(again));
  EXPECT_EQ(held.st_ino, st.st_ino);
}

// What is not a directory, or cannot be made, stops the daemon's start.
TEST(OpenDaemonLockDirTest, ANonDirectoryOrAMissingParentIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string file, MakeFile("not_a_dir"));
  EXPECT_THAT(
      OpenDaemonLockDir(file),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("openat(")));
  EXPECT_THAT(OpenDaemonLockDir(LockDir("no_parent/dcfs")),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("creating ")));
}

TEST(ReadMountinfoAtTest, ReadsTheMountTableThroughProcfsRoot) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor proc, Proc());
  ASSERT_OK_AND_ASSIGN(std::string by_path, ReadMountinfo());
  // The root mount's line, which both reads have.
  EXPECT_THAT(ReadMountinfoAt(proc), IsOkAndHolds(HasSubstr(" / / ")));
  EXPECT_THAT(by_path, HasSubstr(" / / "));
}

// A mount table that opens and cannot be read is an error: here procfs's
// root is a directory of the test's whose self/mountinfo is a directory
// (read(2) fails with EISDIR).
TEST(ReadMountinfoAtTest, AMountTableThatCannotBeReadIsAnError) {
  constexpr mode_t kDirMode = 0700;
  std::string fake = LockDir("unreadable_proc");
  ASSERT_THAT(syscalls::mkdir(fake, kDirMode), IsOk());
  ASSERT_THAT(syscalls::mkdir(absl::StrCat(fake, "/self"), kDirMode), IsOk());
  ASSERT_THAT(syscalls::mkdir(absl::StrCat(fake, "/self/mountinfo"), kDirMode),
              IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor proc,
                       BackingOpenat(DirFd::kCwd, fake, O_PATH | O_DIRECTORY));
  EXPECT_EQ(StatusToErrno(ReadMountinfoAt(proc).status()), EISDIR);
}

TEST(DaemonFilesTest, TakesTheLockOfItsDeviceInTheDirectory) {
  std::string dir = LockDir("hold1");
  absl::StatusOr<DaemonLock> lock = Hold(Info(91), dir);
  ASSERT_THAT(lock, IsOk());
  EXPECT_EQ(lock->lock_name, "./0_91.lock");
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, LockFileIn(dir, *lock)), IsOk());
}

// After its mount the daemon reaches its lock directory by the descriptor its
// startup opened, never by the path: a directory renamed in between still
// gets its lock file, and loses it at shutdown.
TEST(DaemonFilesTest, ReachesTheDirectoryByTheDescriptorHeld) {
  std::string dir = LockDir("by_fd");
  std::string moved = LockDir("by_fd_moved");
  ASSERT_OK_AND_ASSIGN(FileDescriptor lock_dir, OpenDaemonLockDir(dir));
  ASSERT_THAT(syscalls::rename(dir, moved), IsOk());
  ASSERT_OK_AND_ASSIGN(PendingDaemonFiles pending,
                       PrepareDaemonFiles(std::move(lock_dir)));
  ASSERT_OK_AND_ASSIGN(DaemonLock lock,
                       PublishDaemonFiles(std::move(pending), Info(79), "/m"));
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, absl::StrCat(moved, "/0_79.lock")),
              IsOk());
  RemoveDaemonFiles(lock);
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, absl::StrCat(moved, "/0_79.lock")),
              StatusIs(absl::StatusCode::kNotFound));
}

// A lock directory `name` with a lock file a killed daemon of device 0:`minor`
// left (not locked).
absl::StatusOr<std::string> WithStaleLockFile(const std::string &name,
                                              int minor) {
  std::string dir = LockDir(name);
  RETURN_IF_ERROR(syscalls::mkdir(dir, 0700));
  RETURN_IF_ERROR(BackingOpenat(DirFd::kCwd,
                                DaemonLockPath(absl::StrCat("0:", minor), dir),
                                O_RDWR | O_CREAT, 0600)
                      .status());
  return dir;
}

// A lock the kernel refuses (flock(2) failing other than EWOULDBLOCK) stops
// the start before the mount; a look at a killed daemon's lock file, by its
// descriptor or by its name, that fails other than ENOENT, after it. Neither
// leaves a pending file, and the killed daemon's lock file stays: it is not
// this daemon's to remove.
TEST(DaemonFilesTest, ALockOrALookThatFailsIsAnError) {
  constexpr int kRefused = 73;
  constexpr int kUnlooked = 72;
  g_flock_error = ENOLCK;
  EXPECT_THAT(Hold(Info(kRefused), LockDir("refused")),
              StatusIs(testing::_, HasSubstr("locking /run/dcfs/pending-")));
  EXPECT_THAT(PendingIn(LockDir("refused")), IsEmpty());
  for (const auto &[name, error] :
       {std::pair<std::string, int *>{"unlooked", &g_fstatat_error},
        std::pair<std::string, int *>{"unstatted", &g_fstat_error}}) {
    ASSERT_OK_AND_ASSIGN(std::string dir, WithStaleLockFile(name, kUnlooked));
    *error = EIO;
    EXPECT_THAT(Hold(Info(kUnlooked), dir),
                StatusIs(testing::_, HasSubstr("(failed by the test)")))
        << name;
    EXPECT_THAT(PendingIn(dir), IsEmpty());
    EXPECT_THAT(BackingFstatat(DirFd::kCwd, DaemonLockPath("0:72", dir)),
                IsOk());
  }
}

// The device minors of the tests below that make a mountinfo line or a
// stale lock file; each test has its own.
constexpr int kOldRefused = 120;
constexpr int kOldDirectory = 121;
constexpr int kInTurn = 123;
// A lock file's mode, as the daemon makes it.
constexpr mode_t kLockFileMode = 0600;

// A refused lock of a killed daemon's lock file at the device's name
// (flock(2) failing other than EWOULDBLOCK, the start's second flock), and
// a file there that cannot be opened (a directory), stop the start with
// what they are; it leaves no pending file.
TEST(DaemonFilesTest, AnOldLockFileThatCannotBeLockedOrOpenedIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string dir,
                       WithStaleLockFile("old_refused", kOldRefused));
  g_flock_error = ENOLCK;
  g_flock_fail_at = 2;
  EXPECT_THAT(Hold(Info(kOldRefused), dir),
              StatusIs(testing::_, AllOf(HasSubstr("locking ./0_120.lock"),
                                         HasSubstr("No locks available"))));
  g_flock_error = 0;
  g_flock_fail_at = 0;
  EXPECT_THAT(PendingIn(dir), IsEmpty());
  std::string dir2 = LockDir("old_dir");
  ASSERT_THAT(syscalls::mkdir(dir2, 0700), IsOk());
  ASSERT_THAT(syscalls::mkdir(DaemonLockPath("0:121", dir2), 0700), IsOk());
  EXPECT_THAT(Hold(Info(kOldDirectory), dir2),
              StatusIs(testing::_, HasSubstr("opening ./0_121.lock")));
  EXPECT_THAT(PendingIn(dir2), IsEmpty());
}

// The lock file at the name, held by another daemon of the device number
// as its start reaches the wait, and replaced by that daemon's next file
// before it lets go; then that one removed as its daemon shuts down. The
// start waits for each in turn, says so once, and puts its own file there.
// The other daemon is this process's own descriptors, moved by
// g_before_blocking_flock at each of the start's waits.
FileDescriptor *absl_nullable g_held_first = nullptr;
FileDescriptor *absl_nullable g_held_next = nullptr;
std::string *absl_nullable g_held_dir = nullptr;
int g_waits = 0;

void AnotherDaemonMovesOn() {
  ++g_waits;
  const std::string &dir = *g_held_dir;
  if (g_waits == 1) {
    std::string next = absl::StrCat(dir, "/next.lock");
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::kCwd, next, O_RDWR | O_CREAT, kLockFileMode);
    if (!fd.ok() || !syscalls::flock(*fd, LOCK_EX | LOCK_NB).ok()) return;
    *g_held_next = *std::move(fd);
    EXPECT_THAT(syscalls::rename(next, DaemonLockPath("0:123", dir)), IsOk());
    EXPECT_THAT(g_held_first->Close(), IsOk());
  } else if (g_waits == 2) {
    EXPECT_THAT(syscalls::unlink(DaemonLockPath("0:123", dir)), IsOk());
    EXPECT_THAT(g_held_next->Close(), IsOk());
  }
}

TEST(DaemonFilesTest, WaitsForEachFileThatIsAtTheNameInTurn) {
  std::string dir = LockDir("in_turn");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor first,
                       BackingOpenat(DirFd::kCwd, DaemonLockPath("0:123", dir),
                                     O_RDWR | O_CREAT, 0600));
  ASSERT_THAT(syscalls::flock(first, LOCK_EX | LOCK_NB), IsOk());
  FileDescriptor next;
  g_held_first = &first;
  g_held_next = &next;
  g_held_dir = &dir;
  g_before_blocking_flock = &AnotherDaemonMovesOn;
  LogText log;
  absl::StatusOr<DaemonLock> lock = Hold(Info(kInTurn), dir);
  g_before_blocking_flock = nullptr;
  ASSERT_THAT(lock, IsOk());
  EXPECT_EQ(g_waits, 2);
  std::vector<std::string_view> said =
      absl::StrSplit(log.text, "still shutting down");
  EXPECT_EQ(said.size(), 2U) << log.text;
  // Its own, locked, though the other daemon's are closed.
  EXPECT_THAT(LockedAt(DaemonLockPath("0:123", dir)), IsOkAndHolds(true));
}

// Before the mount, the daemon's lock file is made under a name of its own and
// locked, empty, and it is the daemon's only file there: the helper waits for
// its flock alone (russ, 2026-12-12: "Change the main path to the simpler
// flock version"). Dropped (a start that failed before publishing it), it is
// removed.
TEST(PrepareDaemonFilesTest, MakesItsLockFileAloneUnderANameOfItsOwn) {
  std::string dir = LockDir("prepare1");
  ASSERT_OK_AND_ASSIGN(FileDescriptor lock_dir, OpenDaemonLockDir(dir));
  {
    ASSERT_OK_AND_ASSIGN(PendingDaemonFiles pending,
                         PrepareDaemonFiles(std::move(lock_dir)));
    // 128 random bits: a start never touches a file it did not make.
    EXPECT_THAT(pending.lock_name,
                testing::MatchesRegex("pending-[0-9a-f]{32}\\.lock"));
    std::string pending_lock = absl::StrCat(dir, "/", pending.lock_name);
    EXPECT_THAT(LockedAt(pending_lock), IsOkAndHolds(true));
    EXPECT_THAT(ReadFileToString(pending_lock), IsOkAndHolds(""));
    EXPECT_THAT(ListDirectory(dir),
                IsOkAndHolds(testing::ElementsAre(pending.lock_name)));
  }
  EXPECT_THAT(ListDirectory(dir), IsOkAndHolds(IsEmpty()));
}

// Pending files of another process (here named as a daemon of an earlier
// version, by its pid, named them) are never touched: the start's own name
// is its own.
TEST(PrepareDaemonFilesTest, LeavesAnotherProcesssPendingFiles) {
  std::string dir = LockDir("prepare2");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  pid_t pid = syscalls::getpid();
  ASSERT_THAT(
      BackingOpenat(DirFd::kCwd, absl::StrCat(dir, "/pending-", pid, ".lock"),
                    O_RDWR | O_CREAT, 0600),
      IsOk());
  ASSERT_THAT(Hold(Info(71), dir), IsOk());
  EXPECT_THAT(LockedAt(DaemonLockPath("0:71", dir)), IsOkAndHolds(true));
  EXPECT_THAT(PendingIn(dir), testing::UnorderedElementsAre(
                                  absl::StrCat("pending-", pid, ".lock")));
}

// After the mount the lock file is put at the device's name by a rename: it
// appears there already locked, the file the start made and locked before
// the mount, and no pending name is left.
TEST(PublishDaemonFilesTest, TheLockFileAppearsAtTheNameAlreadyLocked) {
  std::string dir = LockDir("publish1");
  ASSERT_OK_AND_ASSIGN(FileDescriptor lock_dir, OpenDaemonLockDir(dir));
  ASSERT_OK_AND_ASSIGN(PendingDaemonFiles pending,
                       PrepareDaemonFiles(std::move(lock_dir)));
  ASSERT_OK_AND_ASSIGN(struct stat made, BackingFstat(pending.lock));
  ASSERT_OK_AND_ASSIGN(DaemonLock lock,
                       PublishDaemonFiles(std::move(pending), Info(70), "/m"));
  EXPECT_THAT(InodeAt(LockFileIn(dir, lock)), IsOkAndHolds(made.st_ino));
  EXPECT_THAT(LockedAt(LockFileIn(dir, lock)), IsOkAndHolds(true));
  EXPECT_THAT(PendingIn(dir), IsEmpty());
}

// The lock file's rename that fails after the mount (BackingRenameat2
// failing: ENOMEM) ends the start, and no pending file is left. The file at
// the device's name stays: it is a killed daemon's, not this one's to
// remove, and the next start of the device number takes its lock.
TEST(PublishDaemonFilesTest, ARenameThatFailsLeavesOnlyWhatIsNotItsOwn) {
  constexpr int kMinor = 69;
  ASSERT_OK_AND_ASSIGN(std::string dir, WithStaleLockFile("publish2", kMinor));
  std::string stale = DaemonLockPath("0:69", dir);
  ASSERT_OK_AND_ASSIGN(ino_t inode, InodeAt(stale));
  g_renameat2_error = ENOMEM;
  g_renameat2_fail_at = 1;
  EXPECT_THAT(Hold(Info(kMinor), dir),
              StatusIs(testing::_, HasSubstr("renameat2")));
  EXPECT_THAT(InodeAt(stale), IsOkAndHolds(inode));
  EXPECT_THAT(LockedAt(stale), IsOkAndHolds(false));
  EXPECT_THAT(PendingIn(dir), IsEmpty());
}

// From the moment its lock file is at the device's name until the kernel
// tears the process down, a daemon holds that file's flock: no code of its
// own lets go of it, whatever it drops (PublishDaemonFiles leaks the
// descriptor). The helper's wait (a flock of that file) rests on it: the
// flock is free only once the daemon runs no more code (formal/instance.tla,
// MakerStopped and the known bug instance_release_lock_file_in_user_code).
// Here another open of the file at the name cannot take it, after the
// DaemonLock is gone and after the file's name is removed.
TEST(PublishDaemonFilesTest, NoCodeLetsGoOfTheLockFilesFlock) {
  std::string dir = LockDir("keeps_flock");
  std::string path = DaemonLockPath("0:130", dir);
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, [&] {
    absl::StatusOr<DaemonLock> lock = Hold(Info(130), dir);
    EXPECT_THAT(lock, IsOk());
    absl::StatusOr<FileDescriptor> opened =
        BackingOpenat(DirFd::kCwd, path, O_RDWR);
    if (lock.ok()) RemoveDaemonFiles(*lock);
    return opened;
  }());
  EXPECT_EQ(StatusToErrno(syscalls::flock(again, LOCK_EX | LOCK_NB)),
            EWOULDBLOCK);
}

// A rename that does not replace and finds a file at the device's name
// (EEXIST: another start of the device number put its own there first) looks
// at the name again: here nothing is there any more, and it puts its own.
TEST(PublishDaemonFilesTest, ANameFilledMeanwhileIsLookedAtAgain) {
  std::string dir = LockDir("publish3");
  g_renameat2_error = EEXIST;
  g_renameat2_fail_at = 1;
  ASSERT_THAT(Hold(Info(68), dir), IsOk());
  EXPECT_THAT(LockedAt(DaemonLockPath("0:68", dir)), IsOkAndHolds(true));
  EXPECT_THAT(PendingIn(dir), IsEmpty());
}

// A name leads to the file a descriptor is open on only while it is that file:
// not once the name is gone or leads to another one (the other file is made
// while the first is still open, so it cannot have the first's inode number).
TEST(PathStillNamesTest, OnlyWhileTheNameLeadsToTheFileHeld) {
  std::string dir = LockDir("names");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  std::string path = absl::StrCat(dir, "/file");
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       syscalls::open(path, O_RDWR | O_CREAT, 0600));
  EXPECT_THAT(PathStillNames(held, path), IsOkAndHolds(true));
  ASSERT_THAT(syscalls::unlink(path), IsOk());
  EXPECT_THAT(PathStillNames(held, path), IsOkAndHolds(false));
  ASSERT_OK_AND_ASSIGN(FileDescriptor other,
                       syscalls::open(path, O_RDWR | O_CREAT, 0600));
  EXPECT_THAT(PathStillNames(held, path), IsOkAndHolds(false));
  EXPECT_THAT(PathStillNames(other, path), IsOkAndHolds(true));
}

// Any other failure to look the name up is an error, not "gone".
TEST(PathStillNamesTest, ALookupThatFailsOtherwiseIsAnError) {
  std::string dir = LockDir("names_error");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  std::string file = absl::StrCat(dir, "/file");
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       syscalls::open(file, O_RDWR | O_CREAT, 0600));
  absl::StatusOr<bool> still = PathStillNames(held, absl::StrCat(file, "/x"));
  ASSERT_FALSE(still.ok());
  EXPECT_EQ(StatusToErrno(still.status()), ENOTDIR);
}

constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";

// fusectl, if the guest has not mounted it.
absl::Status MountFusectl() {
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  if (absl::StrContains(mountinfo, absl::StrCat(" ", kFusectl, " "))) {
    return absl::OkStatus();
  }
  return BackingMount("fusectl", kFusectl, "fusectl", 0, nullptr);
}

// What the helper must not read as "the daemon's mount is gone": fusectl
// detached while the helper looked. The name of fusectl's root then leads to
// an empty mount point, not to the root held. Mounted again, fusectl is the
// same filesystem while the descriptor held keeps it alive (it has one
// superblock, shared by its mounts), so the names are as they were.
TEST(PathStillNamesTest, FusectlThatWentAwayIsNotTheOneHeld) {
  ASSERT_THAT(MountFusectl(), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       syscalls::open(kFusectl, O_PATH | O_DIRECTORY));
  ASSERT_THAT(PathStillNames(root, kFusectl), IsOkAndHolds(true));
  // Lazily: the descriptor held keeps the mount busy.
  ASSERT_THAT(BackingUmount2(kFusectl, MNT_DETACH), IsOk());
  EXPECT_THAT(PathStillNames(root, kFusectl), IsOkAndHolds(false));
  ASSERT_THAT(BackingMount("fusectl", kFusectl, "fusectl", 0, nullptr), IsOk());
  EXPECT_THAT(PathStillNames(root, kFusectl), IsOkAndHolds(true));
}

// A mount the mount table does not show ends the start after the mount, and
// the pending file goes.
TEST(DaemonFilesTest, AMountThatIsNotThereIsAnInternalError) {
  EXPECT_THAT(Hold("26 1 8:1 / / rw - ext4 /dev/vda rw\n", LockDir("hold2")),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("/m")));
  EXPECT_THAT(PendingIn(LockDir("hold2")), IsEmpty());
}

// A lock directory in which the lock file cannot be made (one that is not
// writable: here, procfs's root) is an error, before the mount.
TEST(DaemonFilesTest, ADirectoryThatCannotBeUsedIsAnError) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor not_writable, Proc());
  EXPECT_THAT(PrepareDaemonFiles(std::move(not_writable)),
              testing::Not(IsOk()));
}

TEST(RemoveDaemonFilesTest, RemovesTheLockFile) {
  std::string dir = LockDir("remove1");
  absl::StatusOr<DaemonLock> lock = Hold(Info(89), dir);
  ASSERT_THAT(lock, IsOk());
  RemoveDaemonFiles(*lock);
  EXPECT_THAT(ListDirectory(dir), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, LockFileIn(dir, *lock)),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(RemoveDaemonFilesTest, ARemovalThatFailsOnlyWarns) {
  // Gone already: nothing to say.
  ASSERT_OK_AND_ASSIGN(FileDescriptor empty,
                       OpenDaemonLockDir(LockDir("never_there")));
  {
    WarningCount warnings;
    RemoveDaemonFiles({.device = "",
                       .dir = std::move(empty),
                       .lock_name = "never_there.lock"});
    EXPECT_EQ(warnings.count, 0);
  }
  // A directory cannot be unlinked: a warning, and the daemon goes on
  // shutting down.
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       BackingOpenat(DirFd::kCwd, "/", O_PATH));
  WarningCount warnings;
  RemoveDaemonFiles(
      {.device = "", .dir = std::move(root), .lock_name = "proc"});
  EXPECT_EQ(warnings.count, 1);
}

// A lock file at `path` that says `text`.
absl::Status WriteLockFile(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_TRUNC, 0600));
  return BackingWrite(fd, text.data(), text.size()).status();
}

// The helper opens the lock file at the device's name before its unmount:
// none there is nothing to wait on (INFO); one that cannot be opened (a lock
// directory that is a file) a WARNING.
TEST(LockFileToWaitForTest, TheFileAtTheNameOrWhyNone) {
  std::string dir = LockDir("lock_file1");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  {
    WarningCount warnings;
    EXPECT_FALSE(LockFileToWaitFor("0:133", dir).has_value());
    EXPECT_EQ(warnings.count, 0);
  }
  ASSERT_THAT(WriteLockFile(DaemonLockPath("0:133", dir), ""), IsOk());
  EXPECT_TRUE(LockFileToWaitFor("0:133", dir).has_value());
  ASSERT_OK_AND_ASSIGN(std::string file, MakeFile("lock_file1_file"));
  WarningCount warnings;
  EXPECT_FALSE(LockFileToWaitFor("0:133", file).has_value());
  EXPECT_EQ(warnings.count, 1);
}

// The holder of the lock file in WaitsUntilTheHolderExits, a child, and the
// pipe end on which it is told to exit; the hook writes the byte at the
// helper's wait, so the holder exits only once the helper is blocked.
FileDescriptor *absl_nullable g_tell_holder = nullptr;
int g_waits_on_holder = 0;

void TellTheHolderToExit() {
  ++g_waits_on_holder;
  char byte = 'x';
  EXPECT_THAT(BackingWrite(*g_tell_holder, &byte, 1), IsOk());
}

// In a forked child an EXPECT reaches nobody: a write or a read of the
// parent's socket that fails ends the child, and the parent finds the end of
// the stream where it waits for the byte.
void ChildSays(const FileDescriptor &to_parent, char byte) {
  if (!BackingWrite(to_parent, &byte, 1).ok()) syscalls::_exit(1);
}
void ChildAwaits(const FileDescriptor &from_parent) {
  char byte = 0;
  if (!BackingRead(from_parent, &byte, 1).ok()) syscalls::_exit(1);
}

// The helper's wait blocks on the lock file's flock while its maker (here a
// child) holds it, and returns once the kernel has torn the maker down: the
// child's last code has run by then (it never unlocks in its own code). No
// timer: the child is told to exit at the moment the wait begins.
TEST(WaitWhileMakerRunsTest, WaitsUntilTheHolderExits) {
  std::string dir = LockDir("maker_runs");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  std::string lock = DaemonLockPath("0:134", dir);
  ASSERT_THAT(WriteLockFile(lock, ""), IsOk());
  ASSERT_OK_AND_ASSIGN(auto to_holder,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(auto from_holder,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(pid_t holder, syscalls::fork());
  if (holder == 0) {
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::kCwd, lock, O_RDWR);
    char byte = fd.ok() && syscalls::flock(*fd, LOCK_EX).ok() ? 'h' : 'e';
    ChildSays(from_holder.second, byte);
    ChildAwaits(to_holder.second);
    // Its last code: said before the exit lets go of the flock.
    ChildSays(from_holder.second, 'd');
    syscalls::_exit(0);
  }
  char said = 0;
  ASSERT_THAT(BackingRead(from_holder.first, &said, 1), IsOk());
  ASSERT_EQ(said, 'h');
  std::optional<FileDescriptor> lock_file = LockFileToWaitFor("0:134", dir);
  if (!lock_file.has_value()) {
    FAIL() << "no lock file to wait on";
  }
  g_tell_holder = &to_holder.first;
  g_before_blocking_flock = &TellTheHolderToExit;
  absl::Status waited = WaitWhileMakerRuns("/m", *lock_file);
  g_before_blocking_flock = nullptr;
  EXPECT_THAT(waited, IsOk());
  EXPECT_EQ(g_waits_on_holder, 1);
  // The holder's last code ran before the wait returned: its byte is there
  // already (a poll that does not wait). Not that it is a zombie yet: the
  // kernel lets go of its files (exit_files) before it makes it one
  // (exit_notify), kernel/exit.c:do_exit (Linux v7.3-rc7).
  EXPECT_THAT(syscalls::poll(from_holder.first, POLLIN, 0),
              IsOkAndHolds(POLLIN));
  int status = -1;
  EXPECT_THAT(syscalls::waitpid(holder, &status, 0), IsOkAndHolds(holder));
}

// A wait that fails (a signal: EINTR) is an error, after the unmount: the
// helper does not say the unmount was clean.
TEST(WaitWhileMakerRunsTest, AFailedWaitIsAnError) {
  std::string dir = LockDir("maker_fails");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  ASSERT_THAT(WriteLockFile(DaemonLockPath("0:135", dir), ""), IsOk());
  std::optional<FileDescriptor> lock_file = LockFileToWaitFor("0:135", dir);
  if (!lock_file.has_value()) {
    FAIL() << "no lock file to wait on";
  }
  g_flock_error = EINTR;
  EXPECT_THAT(WaitWhileMakerRuns("/m", *lock_file),
              StatusIs(testing::_, HasSubstr("waiting for the daemon of")));
}

// An umount that cannot be started (not there, not executable) is an error
// that says what was run and why, with the errno: the helper's exit status is
// the one of any failed start (32), and umount printed nothing.
TEST(UmountAndWaitTest, AnUmountThatCannotBeStartedIsSaidWithItsErrno) {
  UmountArgs args;
  args.target = "/m";
  args.lazy = true;
  g_spawn_of_nothing = true;
  absl::Status done = UmountAndWait(args);
  g_spawn_of_nothing = false;
  EXPECT_THAT(done, StatusIs(testing::_, AllOf(HasSubstr("running /bin/umount"),
                                               HasSubstr("No such file"))));
  EXPECT_EQ(StatusToErrno(done), ENOENT);
  EXPECT_EQ(ExitStatusFor(done), 32);
}

// The unlock after the wait, which does not fail, is logged if it does, and
// the wait still ends well: the lock stays until the helper exits.
TEST(WaitWhileMakerRunsTest, AnUnlockThatFailsIsLoggedAndTheWaitEnds) {
  std::string dir = LockDir("unlock_fails");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  ASSERT_THAT(WriteLockFile(DaemonLockPath("0:136", dir), ""), IsOk());
  std::optional<FileDescriptor> lock_file = LockFileToWaitFor("0:136", dir);
  if (!lock_file.has_value()) {
    FAIL() << "no lock file to wait on";
  }
  LogText log;
  g_flock_error = ENOLCK;
  g_flock_operation = LOCK_UN;
  absl::Status waited = WaitWhileMakerRuns("/m", *lock_file);
  g_flock_error = 0;
  g_flock_operation = 0;
  EXPECT_THAT(waited, IsOk());
  EXPECT_THAT(log.text, AllOf(HasSubstr("stays locked until this helper exits"),
                              HasSubstr("No locks available")));
}

// A child that holds the lock of device 0:`minor` in `dir`, says so on
// `to_parent`, waits for a byte on `from_parent`, then (`unlink_it`) removes
// the file as a daemon does, and exits.
pid_t ForkHolder(const std::string &dir, int minor, bool unlink_it,
                 const FileDescriptor &to_parent,
                 const FileDescriptor &from_parent) {
  absl::StatusOr<pid_t> child = syscalls::fork();
  if (!child.ok()) return -1;
  if (*child != 0) return *child;
  std::string path = DaemonLockPath(absl::StrCat("0:", minor), dir);
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, path, O_RDWR | O_CREAT, 0600);
  if (!fd.ok() || !syscalls::flock(*fd, LOCK_EX).ok()) {
    ChildSays(to_parent, 'x');
    syscalls::_exit(1);
  }
  ChildSays(to_parent, 'h');
  ChildAwaits(from_parent);
  if (unlink_it && !BackingUnlinkat(DirFd::kCwd, path, 0).ok()) {
    syscalls::_exit(1);
  }
  syscalls::_exit(0);
}

// The daemon of a mount whose device an earlier daemon still holds waits for
// it (it is exiting: a live mount holds its device number): the answer is a
// lock, not a refusal.
// Says on `fd` ('w') when the daemon logs that it is waiting for the holder:
// the line is logged after the non-blocking attempt found the lock held and
// just before the blocking one, so it is the event for "has reached the wait".
class WaitingSink : public absl::LogSink {
 public:
  explicit WaitingSink(const FileDescriptor &fd) : fd_(fd) {}
  void Send(const absl::LogEntry &entry) override {
    if (absl::StrContains(entry.text_message(), "waiting for it to exit")) {
      ChildSays(fd_, 'w');
    }
  }

 private:
  const FileDescriptor &fd_;
};

void ExpectWaitsForTheHolder(int minor, bool holder_unlinks) {
  std::string dir = LockDir(absl::StrCat("wait", minor));
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, dir, 0700), IsOk());
  auto holder_pipe = syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  auto waiter_pipe = syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_THAT(holder_pipe, IsOk());
  ASSERT_THAT(waiter_pipe, IsOk());
  auto &[holder_parent, holder_child] = *holder_pipe;
  auto &[waiter_parent, waiter_child] = *waiter_pipe;
  // The holder holds the lock before the waiter starts.
  pid_t holder =
      ForkHolder(dir, minor, holder_unlinks, holder_child, holder_child);
  ASSERT_GT(holder, 0);
  char byte = 0;
  ASSERT_THAT(BackingRead(holder_parent, &byte, 1), IsOk());
  ASSERT_EQ(byte, 'h');
  absl::StatusOr<pid_t> waiter = syscalls::fork();
  ASSERT_THAT(waiter, IsOk());
  if (*waiter == 0) {
    WaitingSink sink(waiter_child);
    absl::AddLogSink(&sink);
    absl::StatusOr<DaemonLock> lock = Hold(Info(minor), dir);
    // The file it holds is the one at the path, whatever the holder did.
    char answer =
        lock.ok() && BackingFstatat(DirFd::kCwd, LockFileIn(dir, *lock)).ok()
            ? 'k'
            : 'e';
    ChildSays(waiter_child, answer);
    syscalls::_exit(0);
  }
  // The holder lets go only once the waiter has said it is waiting (it
  // would otherwise pass if the holder exited first, without the wait), and
  // exiting is what lets the waiter have the lock.
  ASSERT_THAT(BackingRead(waiter_parent, &byte, 1), IsOk());
  ASSERT_EQ(byte, 'w');
  byte = 'r';
  ASSERT_THAT(BackingWrite(holder_parent, &byte, 1), IsOk());
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(holder, &status, 0), IsOk());
  ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  ASSERT_THAT(BackingRead(waiter_parent, &byte, 1), IsOk());
  EXPECT_EQ(byte, 'k');
  ASSERT_THAT(syscalls::waitpid(*waiter, &status, 0), IsOk());
}

TEST(DaemonFilesTest, WaitsForADaemonThatIsStillShuttingDown) {
  ExpectWaitsForTheHolder(94, /*holder_unlinks=*/false);
}

// The holder removes the file before it exits: the waiter's lock, taken on the
// removed file's inode, is not at the path, so it takes the lock again on the
// file there.
TEST(DaemonFilesTest, WaitsAndThenLocksTheFileThatIsAtThePath) {
  ExpectWaitsForTheHolder(95, /*holder_unlinks=*/true);
}

// The daemon never unmounts itself (russ, 2026-12-11: "Yes, on a signal
// just leave a dead mount."). It says its mount is left for umount, at the
// severity it is given, when the mount is still the topmost at its mount
// point on its device; not when another is there, or none. What it returns
// says which: the daemon removes its lock file only once its mount is gone.
TEST(SayMountLeftTest, SaysSoOnlyWhileItsMountIsThere) {
  // The minor of the daemon's device, and another's.
  constexpr int kOwn = 77;
  constexpr int kOther = 76;
  for (absl::LogSeverity severity :
       {absl::LogSeverity::kInfo, absl::LogSeverity::kWarning,
        absl::LogSeverity::kError}) {
    WarningCount warnings;
    LogText log;
    EXPECT_TRUE(SayMountLeft(Info(kOwn), "/m", "0:77", severity));
    EXPECT_THAT(log.text, HasSubstr("/m is left for umount"));
    EXPECT_EQ(warnings.count, severity == absl::LogSeverity::kInfo ? 0 : 1);
  }
  LogText log;
  // Another device's mount there now; another mount stacked on it; none.
  EXPECT_FALSE(
      SayMountLeft(Info(kOther), "/m", "0:77", absl::LogSeverity::kWarning));
  EXPECT_FALSE(
      SayMountLeft(absl::StrCat(Info(kOwn), "41 40 0:5 / /m rw - tmpfs t rw\n"),
                   "/m", "0:77", absl::LogSeverity::kWarning));
  EXPECT_FALSE(SayMountLeft("26 1 8:1 / / rw - ext4 /dev/vda rw\n", "/m",
                            "0:77", absl::LogSeverity::kWarning));
  EXPECT_EQ(log.text, "");
}

}  // namespace
}  // namespace dcfs
