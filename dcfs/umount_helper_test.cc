// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lock file and the cache link the daemon makes for umount.fuse.dcfs to
// find what to wait on, and what the helper makes of the link. Waiting for a
// real daemon, and what the helper does around a real unmount, are
// test/qemu/guest/crashed_daemon_test.cc, test/qemu/guest/mount_dcfs.sh and the
// systemd guest: they take a mount.
#include "dcfs/umount_helper.h"

#include <fcntl.h>
#include <linux/limits.h>
#include <sys/file.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_door.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/proc_file.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

// The descriptor the next stat(2) closes first (nullptr: none). The
// instance lock's holder lets go there between the helper's Probe and its
// read of the holder: InstanceLock::Holder's first syscall is a stat.
dcfs::FileDescriptor *absl_nullable g_close_at_stat = nullptr;

// Whether stat(2) of a path under /proc/self/fd fails (procfs gone from the
// namespace).
bool g_fail_proc_fd_stat = false;

// Whether a cache link was in place when an owner link was last made
// (nullopt: none was made).
std::optional<bool> g_cache_link_at_owner_link;

// The errno the next flock(2), the next backing::Fstatat and the next
// backing::Fstat fail with (0: none); each is cleared as it is used.
int g_flock_error = 0;
int g_fstatat_error = 0;
int g_fstat_error = 0;

}  // namespace

namespace dcfs {

// backing::Fstatat, by its mangled name (as dcfs/testonly/hold_hooks.cc
// wraps backing::Renameat2): the wrapped one, and the wrapper.
absl::StatusOr<struct stat>
RealFstatat(DirFd dirfd, std::string_view pathname, int flags) asm(
    "__real__ZN4dcfs7backing7FstatatENS_5DirFdENSt3__117basic_string_"
    "viewIcNS2_11char_traitsIcEEEEi");
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<struct stat>
WrapFstatat(DirFd dirfd, std::string_view pathname, int flags) asm(
    "__wrap__ZN4dcfs7backing7FstatatENS_5DirFdENSt3__117basic_string_"
    "viewIcNS2_11char_traitsIcEEEEi");
absl::StatusOr<struct stat> WrapFstatat(DirFd dirfd, std::string_view pathname,
                                        int flags) {
  if (int error = std::exchange(g_fstatat_error, 0); error != 0) {
    return ErrnoToStatus(error, "fstatat (failed by the test)");
  }
  return RealFstatat(dirfd, pathname, flags);
}

// backing::Fstat, likewise.
absl::StatusOr<struct stat> RealFstat(const FileDescriptor &fd) asm(
    "__real__ZN4dcfs7backing5FstatERKNS_14FileDescriptorE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &fd) asm(
    "__wrap__ZN4dcfs7backing5FstatERKNS_14FileDescriptorE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &fd) {
  if (int error = std::exchange(g_fstat_error, 0); error != 0) {
    return ErrnoToStatus(error, "fstat (failed by the test)");
  }
  return RealFstat(fd);
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

extern "C" {
int __real_symlinkat(const char *target, int dirfd, const char *linkpath);
int __wrap_symlinkat(const char *target, int dirfd, const char *linkpath) {
  std::string_view link = linkpath;
  if (absl::ConsumeSuffix(&link, ".owner")) {
    g_cache_link_at_owner_link =
        dcfs::syscalls::readlink(
            absl::StrCat("/proc/self/fd/", dirfd, "/", link, ".cache"))
            .ok();
  }
  return __real_symlinkat(target, dirfd, linkpath);
}

int __real_flock(int fd, int operation);
int __wrap_flock(int fd, int operation) {
  if (int error = std::exchange(g_flock_error, 0); error != 0) {
    errno = error;
    return -1;
  }
  return __real_flock(fd, operation);
}

int __real_stat64(const char *path, struct stat64 *buf);
int __wrap_stat64(const char *path, struct stat64 *buf) {
  if (g_fail_proc_fd_stat && absl::StartsWith(path, "/proc/self/fd/")) {
    errno = EACCES;
    return -1;
  }
  if (g_close_at_stat != nullptr) {
    std::exchange(g_close_at_stat, nullptr)->Close().IgnoreError();
  }
  return __real_stat64(path, buf);
}
}

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;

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

TEST(CanonicalMountpointTest, ResolvesWhatIsThere) {
  EXPECT_THAT(CanonicalMountpoint("/proc/self/../self"),
              absl_testing::IsOkAndHolds(testing::StartsWith("/proc/")));
  EXPECT_THAT(CanonicalMountpoint("/no/such/dir"),
              StatusIs(absl::StatusCode::kNotFound));
}

// A cache database for the daemon's link: a file in the test's directory.
absl::StatusOr<std::string> MakeCache(const std::string &name) {
  std::string path = LockDir(name);
  RETURN_IF_ERROR(
      backing::Openat(DirFd::Cwd(), path, O_RDWR | O_CREAT, 0600).status());
  return path;
}

// The inode of the file at `path`.
absl::StatusOr<ino_t> InodeAt(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, backing::Fstatat(DirFd::Cwd(), path));
  return st.st_ino;
}

// The inode of the file the helper would wait on for the mount on device
// 0:`minor`, whose daemon's link is in `dir`; NotFound if none.
absl::StatusOr<ino_t> InodeTheHelperWaitsOn(int minor, const std::string &dir) {
  std::optional<FileDescriptor> cache =
      CacheToWaitFor(absl::StrCat("0:", minor), dir);
  if (!cache.has_value()) return absl::NotFoundError("nothing to wait on");
  ASSIGN_OR_RETURN(struct stat st, backing::Fstat(*cache));
  return st.st_ino;
}

// procfs's root, as the daemon holds it from startup.
absl::StatusOr<FileDescriptor> Proc() {
  return backing::Openat(DirFd::Cwd(), "/proc", O_PATH | O_DIRECTORY);
}

// HoldDaemonLock for the mount `mountinfo` names at /m, in the lock directory
// `dir`, opened (and made) as the daemon's startup does.
absl::StatusOr<DaemonLock> Hold(std::string_view mountinfo,
                                const std::string &cache,
                                const std::string &dir) {
  ASSIGN_OR_RETURN(FileDescriptor lock_dir, OpenDaemonLockDir(dir));
  ASSIGN_OR_RETURN(FileDescriptor proc, Proc());
  return HoldDaemonLock(std::move(lock_dir), proc, mountinfo, "/m", cache);
}

// The path of `lock`'s lock file, in `dir`.
std::string LockFileIn(const std::string &dir, const DaemonLock &lock) {
  return absl::StrCat(dir, "/", lock.lock_name);
}

TEST(OpenDaemonLockDirTest, MakesTheDirectoryOnceAndOpensIt) {
  std::string dir = LockDir("open_dir");
  ASSERT_THAT(OpenDaemonLockDir(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, backing::Fstatat(DirFd::Cwd(), dir));
  EXPECT_EQ(st.st_mode & 07777, 0700);
  // There already: opened, as the next daemon's start does.
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, OpenDaemonLockDir(dir));
  ASSERT_OK_AND_ASSIGN(struct stat held, backing::Fstat(again));
  EXPECT_EQ(held.st_ino, st.st_ino);
}

// What is not a directory, or cannot be made, stops the daemon's start.
TEST(OpenDaemonLockDirTest, ANonDirectoryOrAMissingParentIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string file, MakeCache("not_a_dir"));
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

TEST(HoldDaemonLockTest, TakesTheLockOfItsDeviceInTheDirectory) {
  std::string dir = LockDir("hold1");
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("hold1.db"));
  absl::StatusOr<DaemonLock> lock = Hold(Info(91), cache, dir);
  ASSERT_THAT(lock, IsOk());
  EXPECT_EQ(lock->lock_name, "./0_91.lock");
  EXPECT_THAT(backing::Fstatat(DirFd::Cwd(), LockFileIn(dir, *lock)), IsOk());
}

// After its mount the daemon reaches its lock directory by the descriptor its
// startup opened, never by the path: a directory renamed in between still
// gets its files, and loses them at shutdown.
TEST(HoldDaemonLockTest, ReachesTheDirectoryByTheDescriptorHeld) {
  std::string dir = LockDir("by_fd");
  std::string moved = LockDir("by_fd_moved");
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("by_fd.db"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor lock_dir, OpenDaemonLockDir(dir));
  ASSERT_THAT(syscalls::rename(dir, moved), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor proc, Proc());
  ASSERT_OK_AND_ASSIGN(
      DaemonLock lock,
      HoldDaemonLock(std::move(lock_dir), proc, Info(79), "/m", cache));
  EXPECT_THAT(backing::Fstatat(DirFd::Cwd(), absl::StrCat(moved, "/0_79.lock")),
              IsOk());
  ASSERT_OK_AND_ASSIGN(DaemonOwner owner, ReadDaemonOwner("0:79", moved));
  EXPECT_EQ(owner.pid, syscalls::getpid());
  ASSERT_OK_AND_ASSIGN(ino_t inode, InodeAt(cache));
  EXPECT_THAT(InodeTheHelperWaitsOn(79, moved), IsOkAndHolds(inode));
  RemoveDaemonFiles(lock);
  EXPECT_THAT(backing::Fstatat(DirFd::Cwd(), absl::StrCat(moved, "/0_79.lock")),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ReadDaemonOwner("0:79", moved),
              StatusIs(absl::StatusCode::kNotFound));
}

// The helper waits on the daemon's cache database, found through the link the
// daemon made: the file whose lock the next daemon of it takes.
TEST(HoldDaemonLockTest, LinksTheCacheDatabaseForTheHelper) {
  std::string dir = LockDir("link1");
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("link1.db"));
  ASSERT_THAT(Hold(Info(96), cache, dir), IsOk());
  ASSERT_OK_AND_ASSIGN(ino_t inode, InodeAt(cache));
  EXPECT_THAT(InodeTheHelperWaitsOn(96, dir), IsOkAndHolds(inode));
}

// A daemon that was killed left its link: the next daemon of the device number
// replaces it with its own.
TEST(HoldDaemonLockTest, ReplacesTheLinkAKilledDaemonLeft) {
  std::string dir = LockDir("link2");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string old_cache, MakeCache("link2_old.db"));
  ASSERT_THAT(syscalls::symlink(old_cache, DaemonCacheLinkPath("0:97", dir)),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("link2.db"));
  ASSERT_THAT(Hold(Info(97), cache, dir), IsOk());
  ASSERT_OK_AND_ASSIGN(ino_t inode, InodeAt(cache));
  EXPECT_THAT(InodeTheHelperWaitsOn(97, dir), IsOkAndHolds(inode));
}

// The killed daemon's cache link is gone before the owner link names the new
// daemon: a helper that reads the new owner never finds the old database
// beside it, which the new owner does not hold, and returns without waiting.
TEST(HoldDaemonLockTest, RemovesAKilledDaemonsCacheLinkBeforeTheOwnerLink) {
  std::string dir = LockDir("link4");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string old_cache, MakeCache("link4_old.db"));
  ASSERT_THAT(syscalls::symlink(old_cache, DaemonCacheLinkPath("0:85", dir)),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("link4.db"));
  ASSERT_THAT(Hold(Info(85), cache, dir), IsOk());
  EXPECT_EQ(g_cache_link_at_owner_link, std::optional<bool>(false));
}

// A link that cannot be made is an error, which stops the daemon's start: a
// directory where the link goes (it cannot be removed), or a cache path longer
// than a symbolic link can hold (PATH_MAX, symlink(2)'s ENAMETOOLONG). The
// daemon that failed holds no lock and leaves no lock file: the next daemon of
// the device number neither waits for it nor finds its file.
TEST(HoldDaemonLockTest, ALinkThatCannotBeMadeIsAnError) {
  std::string dir = LockDir("link3");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  ASSERT_THAT(syscalls::mkdir(DaemonCacheLinkPath("0:98", dir), 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("link3.db"));
  EXPECT_THAT(Hold(Info(98), cache, dir),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("replacing the cache link")));
  EXPECT_THAT(backing::Fstatat(DirFd::Cwd(), DaemonLockPath("0:98", dir)),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ReadDaemonOwner("0:98", dir),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(
      Hold(Info(99), absl::StrCat("/", std::string(PATH_MAX, 'c')), dir),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("symlinkat")));
  EXPECT_THAT(backing::Fstatat(DirFd::Cwd(), DaemonLockPath("0:99", dir)),
              StatusIs(absl::StatusCode::kNotFound));
}

// HoldDaemonLock of the mount on 0:`minor` in a fresh lock directory `name`,
// with `proc` as procfs's root.
absl::StatusOr<DaemonLock> HoldWithProc(int minor, const std::string &name,
                                        const FileDescriptor &proc) {
  ASSIGN_OR_RETURN(std::string cache, MakeCache(absl::StrCat(name, ".db")));
  ASSIGN_OR_RETURN(FileDescriptor lock_dir, OpenDaemonLockDir(LockDir(name)));
  return HoldDaemonLock(std::move(lock_dir), proc, Info(minor), "/m", cache);
}

// A start time that cannot be read through procfs's root stops the start,
// and leaves no lock file: here the root is a directory of the test's, whose
// <pid>/stat is missing, a directory (its read fails), or text with no start
// time.
TEST(HoldDaemonLockTest, AStartTimeThatCannotBeReadIsAnError) {
  constexpr int kMinor = 75;
  constexpr mode_t kMode = 0700;
  std::string fake = LockDir("fake_proc");
  ASSERT_THAT(syscalls::mkdir(fake, kMode), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor proc,
      backing::Openat(DirFd::Cwd(), fake, O_PATH | O_DIRECTORY));
  EXPECT_THAT(HoldWithProc(kMinor, "no_stat", proc),
              StatusIs(absl::StatusCode::kNotFound));
  std::string pid_dir = absl::StrCat(fake, "/", syscalls::getpid());
  ASSERT_THAT(syscalls::mkdir(pid_dir, kMode), IsOk());
  ASSERT_THAT(syscalls::mkdir(absl::StrCat(pid_dir, "/stat"), kMode), IsOk());
  EXPECT_THAT(HoldWithProc(kMinor, "stat_dir", proc), testing::Not(IsOk()));
  ASSERT_THAT(syscalls::rmdir(absl::StrCat(pid_dir, "/stat")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor stat,
      backing::Openat(DirFd::Cwd(), absl::StrCat(pid_dir, "/stat"),
                      O_WRONLY | O_CREAT, kMode));
  std::string no_start_time = "1 (x) S";
  ASSERT_THAT(backing::Write(stat, no_start_time.data(), no_start_time.size()),
              IsOk());
  EXPECT_THAT(
      HoldWithProc(kMinor, "bad_stat", proc),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("no start time")));
  for (std::string name : {"no_stat", "stat_dir", "bad_stat"}) {
    EXPECT_THAT(
        backing::Fstatat(DirFd::Cwd(), DaemonLockPath("0:75", LockDir(name))),
        StatusIs(absl::StatusCode::kNotFound));
  }
}

// An owner link a killed daemon left that cannot be removed (here a
// directory with a file in it) stops the start.
TEST(HoldDaemonLockTest, AnOwnerLinkThatCannotBeReplacedIsAnError) {
  constexpr mode_t kMode = 0700;
  std::string dir = LockDir("owner_dir");
  ASSERT_THAT(syscalls::mkdir(dir, kMode), IsOk());
  constexpr int kMinor = 74;
  std::string owner = DaemonOwnerLinkPath("0:74", dir);
  ASSERT_THAT(syscalls::mkdir(owner, kMode), IsOk());
  ASSERT_THAT(syscalls::mkdir(absl::StrCat(owner, "/in"), kMode), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("owner_dir.db"));
  EXPECT_THAT(Hold(Info(kMinor), cache, dir),
              StatusIs(testing::_, HasSubstr("replacing the owner link")));
}

// A lock the kernel refuses (flock(2) failing other than EWOULDBLOCK), and a
// look at the lock file, by its descriptor or by its name, that fails other
// than ENOENT, stop the start.
TEST(HoldDaemonLockTest, ALockOrALookThatFailsIsAnError) {
  constexpr int kRefused = 73;
  constexpr int kUnlooked = 72;
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("refused.db"));
  g_flock_error = ENOLCK;
  EXPECT_THAT(Hold(Info(kRefused), cache, LockDir("refused")),
              StatusIs(testing::_, HasSubstr("locking")));
  g_fstatat_error = EIO;
  EXPECT_THAT(Hold(Info(kUnlooked), cache, LockDir("unlooked")),
              StatusIs(testing::_, HasSubstr("fstatat (failed by the test)")));
  g_fstat_error = EIO;
  EXPECT_THAT(Hold(Info(kUnlooked), cache, LockDir("unstatted")),
              StatusIs(testing::_, HasSubstr("fstat (failed by the test)")));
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
  return backing::Mount("fusectl", kFusectl, "fusectl", 0, nullptr);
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
  ASSERT_THAT(backing::Umount2(kFusectl, MNT_DETACH), IsOk());
  EXPECT_THAT(PathStillNames(root, kFusectl), IsOkAndHolds(false));
  ASSERT_THAT(backing::Mount("fusectl", kFusectl, "fusectl", 0, nullptr),
              IsOk());
  EXPECT_THAT(PathStillNames(root, kFusectl), IsOkAndHolds(true));
}

// No link: the daemon has not made it yet or has removed it; nothing to wait
// for, and nothing to say.
TEST(CacheToWaitForTest, NoLinkIsNothingToWaitFor) {
  WarningCount warnings;
  EXPECT_FALSE(CacheToWaitFor("0:90", LockDir("no_link")).has_value());
  EXPECT_EQ(warnings.count, 0);
}

// A link that cannot be followed (here it leads to itself: ELOOP) is not
// waited on, with a warning that says so.
TEST(CacheToWaitForTest, ALinkThatCannotBeFollowedIsAWarning) {
  std::string dir = LockDir("loop");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  std::string link = DaemonCacheLinkPath("0:88", dir);
  ASSERT_THAT(syscalls::symlink(link, link), IsOk());
  WarningCount warnings;
  EXPECT_FALSE(CacheToWaitFor("0:88", dir).has_value());
  EXPECT_EQ(warnings.count, 1);
}

// A cache database on the very device of the mount being unmounted: held open
// across the unmount it would make the mount busy, so it is not waited on, with
// a warning.
TEST(CacheToWaitForTest, ACacheOnTheMountsOwnDeviceIsAWarning) {
  std::string dir = LockDir("own_device");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("own_device.db"));
  ASSERT_OK_AND_ASSIGN(struct stat st, backing::Fstatat(DirFd::Cwd(), cache));
  std::string device = absl::StrCat(major(st.st_dev), ":", minor(st.st_dev));
  ASSERT_THAT(syscalls::symlink(cache, DaemonCacheLinkPath(device, dir)),
              IsOk());
  WarningCount warnings;
  EXPECT_FALSE(CacheToWaitFor(device, dir).has_value());
  EXPECT_EQ(warnings.count, 1);
}

// The procfs path of the helper's own descriptor fails to stat only if procfs
// has gone from the namespace since the helper read mountinfo: not waited on,
// with a warning.
TEST(CacheToWaitForTest, AProcfsThatGoesAwayIsAWarning) {
  std::string dir = LockDir("no_procfs");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("no_procfs.db"));
  ASSERT_THAT(syscalls::symlink(cache, DaemonCacheLinkPath("0:80", dir)),
              IsOk());
  WarningCount warnings;
  g_fail_proc_fd_stat = true;
  EXPECT_FALSE(CacheToWaitFor("0:80", dir).has_value());
  g_fail_proc_fd_stat = false;
  EXPECT_EQ(warnings.count, 1);
}

// The name the operator is told: the file's path, and when procfs cannot give
// it, why.
TEST(CacheNameTest, TheFilesPathOrWhyThereIsNone) {
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("name.db"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::open(cache, O_RDONLY));
  EXPECT_THAT(CacheName(fd), testing::EndsWith("name.db"));
  EXPECT_THAT(CacheName(FileDescriptor()),
              AllOf(HasSubstr("of its daemon"), HasSubstr("/proc/self/fd/-1")));
}

TEST(HoldDaemonLockTest, AMountThatIsNotThereIsAnInternalError) {
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("hold2.db"));
  EXPECT_THAT(
      Hold("26 1 8:1 / / rw - ext4 /dev/vda rw\n", cache, LockDir("hold2")),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("/m")));
}

// A lock directory in which the lock file cannot be made (one that is not
// writable: here, procfs's root) is an error.
TEST(HoldDaemonLockTest, ADirectoryThatCannotBeUsedIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("hold3.db"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor proc, Proc());
  ASSERT_OK_AND_ASSIGN(FileDescriptor not_writable, Proc());
  EXPECT_THAT(
      HoldDaemonLock(std::move(not_writable), proc, Info(93), "/m", cache),
      testing::Not(IsOk()));
}

TEST(RemoveDaemonFilesTest, RemovesTheLinkAndTheLockFile) {
  std::string dir = LockDir("remove1");
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("remove1.db"));
  absl::StatusOr<DaemonLock> lock = Hold(Info(89), cache, dir);
  ASSERT_THAT(lock, IsOk());
  RemoveDaemonFiles(*lock);
  EXPECT_THAT(InodeTheHelperWaitsOn(89, dir),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ReadDaemonOwner("0:89", dir),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(backing::Fstatat(DirFd::Cwd(), LockFileIn(dir, *lock)),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(RemoveDaemonFilesTest, ARemovalThatFailsOnlyWarns) {
  // Gone already: nothing to say.
  ASSERT_OK_AND_ASSIGN(FileDescriptor empty,
                       OpenDaemonLockDir(LockDir("never_there")));
  {
    WarningCount warnings;
    RemoveDaemonFiles({.dir = std::move(empty),
                       .lock_name = "never_there.lock",
                       .owner_name = "never_there.owner",
                       .cache_name = "never_there.cache"});
    EXPECT_EQ(warnings.count, 0);
  }
  // A directory cannot be unlinked: a warning each, and the daemon goes on
  // shutting down.
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       backing::Openat(DirFd::Cwd(), "/", O_PATH));
  WarningCount warnings;
  RemoveDaemonFiles({.dir = std::move(root),
                     .lock_name = "proc",
                     .owner_name = "proc",
                     .cache_name = "proc"});
  EXPECT_EQ(warnings.count, 3);
}

// This process, as the owner link says it.
absl::StatusOr<DaemonOwner> Me() {
  ASSIGN_OR_RETURN(uint64_t start_time, ProcessStartTime(syscalls::getpid()));
  return DaemonOwner{.pid = syscalls::getpid(), .start_time = start_time};
}

MATCHER_P(IsOwner, owner, "") {
  return arg.pid == owner.pid && arg.start_time == owner.start_time;
}

// The owner link says which process made the links: the daemon.
TEST(HoldDaemonLockTest, SaysWhichProcessMadeTheLinks) {
  std::string dir = LockDir("owner1");
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("owner1.db"));
  ASSERT_THAT(Hold(Info(87), cache, dir), IsOk());
  ASSERT_OK_AND_ASSIGN(DaemonOwner me, Me());
  EXPECT_THAT(ReadDaemonOwner("0:87", dir), IsOkAndHolds(IsOwner(me)));
}

TEST(ReadDaemonOwnerTest, NoneIsNotFoundAndAnotherTextAnError) {
  std::string dir = LockDir("owner2");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  EXPECT_THAT(ReadDaemonOwner("0:86", dir),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(
      syscalls::symlink("/cache/x.db", DaemonOwnerLinkPath("0:86", dir)),
      IsOk());
  EXPECT_THAT(ReadDaemonOwner("0:86", dir),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("PID START")));
}

// No owner link: the daemon has shut down or has not made it yet; nothing to
// wait for, and nothing to say. One that says no pid and start time is not
// one the daemon made: not waited on, with a warning.
TEST(OwnerToWaitForTest, NoLinkIsNothingToWaitForAndAnotherTextAWarning) {
  std::string dir = LockDir("owner3");
  ASSERT_THAT(syscalls::mkdir(dir, 0700), IsOk());
  WarningCount warnings;
  EXPECT_FALSE(OwnerToWaitFor("0:84", dir).has_value());
  EXPECT_EQ(warnings.count, 0);
  ASSERT_THAT(
      syscalls::symlink("/cache/x.db", DaemonOwnerLinkPath("0:84", dir)),
      IsOk());
  EXPECT_FALSE(OwnerToWaitFor("0:84", dir).has_value());
  EXPECT_EQ(warnings.count, 1);
}

TEST(OwnerToWaitForTest, TheDaemonTheLinkNames) {
  std::string dir = LockDir("owner4");
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("owner4.db"));
  ASSERT_THAT(Hold(Info(83), cache, dir), IsOk());
  ASSERT_OK_AND_ASSIGN(DaemonOwner me, Me());
  EXPECT_THAT(OwnerToWaitFor("0:83", dir), testing::Optional(IsOwner(me)));
}

// The helper waits only while the daemon that made the links holds the
// instance lock: here this process holds it, and is the owner; a process
// with its pid but another start time (one that reused the pid) is not, nor
// is another pid; once the lock is free, nobody holds it.
TEST(OwnerHoldsTest, OnlyTheOwnerHoldingTheLock) {
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("owns.db"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor instance,
                       syscalls::open(cache, O_RDONLY));
  ASSERT_THAT(syscalls::flock(instance, LOCK_EX), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor waiter, syscalls::open(cache, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(DaemonOwner me, Me());
  EXPECT_THAT(OwnerHolds(waiter, me), IsOkAndHolds(true));
  EXPECT_THAT(
      OwnerHolds(waiter, {.pid = me.pid, .start_time = me.start_time + 1}),
      IsOkAndHolds(false));
  EXPECT_THAT(
      OwnerHolds(waiter, {.pid = me.pid + 1, .start_time = me.start_time}),
      IsOkAndHolds(false));
  ASSERT_THAT(instance.Close(), IsOk());
  EXPECT_THAT(OwnerHolds(waiter, me), IsOkAndHolds(false));
}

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

// The helper returns at once, and says why, unless the owner holds the lock:
// it is free, or another process holds it.
TEST(WaitWhileOwnerHoldsTest, ReturnsAtOnceUnlessTheOwnerHoldsIt) {
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("wait_owner.db"));
  ASSERT_OK_AND_ASSIGN(DaemonOwner me, Me());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor waiter,
                         syscalls::open(cache, O_RDONLY));
    LogText log;
    EXPECT_THAT(WaitWhileOwnerHolds("/m", waiter, "c.db", me), IsOk());
    EXPECT_THAT(log.text, HasSubstr("the cache database c.db is free"));
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor instance,
                       syscalls::open(cache, O_RDONLY));
  ASSERT_THAT(syscalls::flock(instance, LOCK_EX), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor waiter, syscalls::open(cache, O_RDONLY));
  LogText log;
  EXPECT_THAT(WaitWhileOwnerHolds("/m", waiter, "c.db",
                                  {.pid = me.pid + 1, .start_time = 0}),
              IsOk());
  EXPECT_THAT(log.text, HasSubstr("which another process holds; returning"));
}

// An owner that lets go between the helper's Probe and its read of the
// holder leaves the lock free, and the helper says that, not that another
// process holds it.
TEST(WaitWhileOwnerHoldsTest, AnOwnerThatLetsGoAfterTheProbeLeavesItFree) {
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("let_go.db"));
  ASSERT_OK_AND_ASSIGN(DaemonOwner me, Me());
  ASSERT_OK_AND_ASSIGN(FileDescriptor instance,
                       syscalls::open(cache, O_RDONLY));
  ASSERT_THAT(syscalls::flock(instance, LOCK_EX), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor waiter, syscalls::open(cache, O_RDONLY));
  LogText log;
  g_close_at_stat = &instance;
  EXPECT_THAT(WaitWhileOwnerHolds("/m", waiter, "c.db", me), IsOk());
  EXPECT_THAT(log.text, HasSubstr("the cache database c.db is free"));
  EXPECT_THAT(log.text, testing::Not(HasSubstr("another process")));
}

// Takes the lock of device 0:`minor` in `dir` and links `cache`, then, with the
// backing door poisoned, removes them as a shutdown does; exits 0 if the lock
// was taken and each of the three removals was refused with a warning.
[[noreturn]] void HoldThenRemoveBehindAPoisonedDoor(int minor,
                                                    const std::string &dir,
                                                    const std::string &cache) {
  absl::StatusOr<DaemonLock> lock = Hold(Info(minor), cache, dir);
  if (!lock.ok()) {
    LOG(ERROR) << lock.status();
    syscalls::_exit(1);
  }
  PoisonBacking();
  WarningCount warnings;
  RemoveDaemonFiles(*lock);
  // One refusal each: the cache link, the owner link and the lock file.
  constexpr int kDaemonFiles = 3;
  syscalls::_exit(warnings.count == kDaemonFiles ? 0 : 1);
}

// The lock directory is reached through the backing:: wrappers, which a
// poisoned backing door (dcfs/backing_door.h) refuses: a daemon whose door
// was poisoned leaves its files, as a killed daemon does. The helper does not
// wait on it (it holds no instance lock, and has exited), and the next daemon
// of the device number takes the lock and replaces the links. In a child: the
// door stays poisoned.
TEST(RemoveDaemonFilesTest, APoisonedBackingDoorLeavesTheFilesForTheNext) {
  // The minor of the device whose files the poisoned daemon leaves.
  constexpr int kMinor = 78;
  std::string dir = LockDir("poisoned");
  ASSERT_OK_AND_ASSIGN(std::string cache, MakeCache("poisoned.db"));
  absl::StatusOr<pid_t> child = syscalls::fork();
  ASSERT_THAT(child, IsOk());
  if (*child == 0) HoldThenRemoveBehindAPoisonedDoor(kMinor, dir, cache);
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(*child, &wait_status, 0), IsOk());
  ASSERT_EQ(wait_status, 0);
  EXPECT_THAT(backing::Fstatat(DirFd::Cwd(), DaemonLockPath("0:78", dir)),
              IsOk());
  // The helper: the owner the link names, which does not hold the cache.
  std::optional<DaemonOwner> owner = OwnerToWaitFor("0:78", dir);
  std::optional<FileDescriptor> held = CacheToWaitFor("0:78", dir);
  if (!owner.has_value() || !held.has_value()) {
    FAIL() << "the helper finds no owner or no cache to wait on";
  }
  EXPECT_EQ(owner->pid, *child);
  EXPECT_THAT(OwnerHolds(*held, *owner), IsOkAndHolds(false));
  // The next daemon of the device number.
  ASSERT_OK_AND_ASSIGN(std::string next_cache, MakeCache("poisoned_next.db"));
  ASSERT_THAT(Hold(Info(kMinor), next_cache, dir), IsOk());
  ASSERT_OK_AND_ASSIGN(DaemonOwner me, Me());
  EXPECT_THAT(ReadDaemonOwner("0:78", dir), IsOkAndHolds(IsOwner(me)));
  ASSERT_OK_AND_ASSIGN(ino_t inode, InodeAt(next_cache));
  EXPECT_THAT(InodeTheHelperWaitsOn(kMinor, dir), IsOkAndHolds(inode));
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
      backing::Openat(DirFd::Cwd(), path, O_RDWR | O_CREAT, 0600);
  char byte = 'x';
  if (!fd.ok() || !syscalls::flock(*fd, LOCK_EX).ok()) {
    (void)backing::Write(to_parent, &byte, 1);
    syscalls::_exit(1);
  }
  byte = 'h';
  (void)backing::Write(to_parent, &byte, 1);
  (void)backing::Read(from_parent, &byte, 1);
  if (unlink_it) (void)backing::Unlinkat(DirFd::Cwd(), path, 0);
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
      (void)backing::Write(fd_, "w", 1);
    }
  }

 private:
  const FileDescriptor &fd_;
};

void ExpectWaitsForTheHolder(int minor, bool holder_unlinks) {
  std::string dir = LockDir(absl::StrCat("wait", minor));
  ASSERT_OK_AND_ASSIGN(std::string cache,
                       MakeCache(absl::StrCat("wait", minor, ".db")));
  ASSERT_THAT(backing::Mkdirat(DirFd::Cwd(), dir, 0700), IsOk());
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
  ASSERT_THAT(backing::Read(holder_parent, &byte, 1), IsOk());
  ASSERT_EQ(byte, 'h');
  absl::StatusOr<pid_t> waiter = syscalls::fork();
  ASSERT_THAT(waiter, IsOk());
  if (*waiter == 0) {
    WaitingSink sink(waiter_child);
    absl::AddLogSink(&sink);
    absl::StatusOr<DaemonLock> lock = Hold(Info(minor), cache, dir);
    // The file it holds is the one at the path, whatever the holder did.
    char answer =
        lock.ok() && backing::Fstatat(DirFd::Cwd(), LockFileIn(dir, *lock)).ok()
            ? 'k'
            : 'e';
    (void)backing::Write(waiter_child, &answer, 1);
    syscalls::_exit(0);
  }
  // The holder lets go only once the waiter has said it is waiting (it
  // would otherwise pass if the holder exited first, without the wait), and
  // exiting is what lets the waiter have the lock.
  ASSERT_THAT(backing::Read(waiter_parent, &byte, 1), IsOk());
  ASSERT_EQ(byte, 'w');
  byte = 'r';
  ASSERT_THAT(backing::Write(holder_parent, &byte, 1), IsOk());
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(holder, &status, 0), IsOk());
  ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  ASSERT_THAT(backing::Read(waiter_parent, &byte, 1), IsOk());
  EXPECT_EQ(byte, 'k');
  ASSERT_THAT(syscalls::waitpid(*waiter, &status, 0), IsOk());
}

TEST(HoldDaemonLockTest, WaitsForADaemonThatIsStillShuttingDown) {
  ExpectWaitsForTheHolder(94, /*holder_unlinks=*/false);
}

// The holder removes the file before it exits: the waiter's lock, taken on the
// removed file's inode, is not at the path, so it takes the lock again on the
// file there.
TEST(HoldDaemonLockTest, WaitsAndThenLocksTheFileThatIsAtThePath) {
  ExpectWaitsForTheHolder(95, /*holder_unlinks=*/true);
}

}  // namespace
}  // namespace dcfs
