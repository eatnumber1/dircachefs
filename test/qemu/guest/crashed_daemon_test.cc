// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The umount helper (umount.fuse.dcfs) with real daemons (docs/design.md,
// "Unmount"): it returns only once the flock of the lock file at the mount's
// device name is free (russ, 2026-12-12: "Change the main path to the simpler
// flock version"), also when the daemon was killed; after an orderly stop the
// cache database is free by then; it says nothing on success unless run with
// -v; it waits for that mount's daemon only; and a database under the mount
// does not keep the mount busy.
//
// Some tests keep the lock file's flock past the daemon's exit: before the
// daemon exits they copy its descriptors of its lock file with
// pidfd_getfd(2) (kernel_facts_test, "FlockFactsTest"). The helper, run with
// -v, must not return until the test lets the copies go, on the helper's
// "waiting" line. Nothing is timed: lines, exits and the mount table are the
// events.
//
// And the start after a crash, which recovers: its re-read of what the
// recovery forgot moves no access time on the backing. And the start over a
// damaged database, which is refused. And the first start after an update from
// v0.3.0, over a source that is read-only by then.
#include <bits/time.h>
#include <fcntl.h>
#include <linux/stat.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros, MNT_FORCE)
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "dcfs/instance_lock.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/testonly/schema_before_mark.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::AllOfArray;
using ::testing::Each;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";
// The helper's -v line before it waits for the flock of a daemon's lock file.
constexpr std::string_view kWaiting =
    "waiting for the daemon its lock file names to exit";

// fusectl, from which the helper learns that the unmount ended the mount's
// superblock: without it the helper never waits (docs/design.md, "Unmount").
absl::Status MountFusectl() {
  ASSIGN_OR_RETURN(std::string mountinfo,
                   ReadFileToString("/proc/self/mountinfo"));
  if (absl::StrContains(mountinfo, absl::StrCat(" ", kFusectl, " "))) {
    return absl::OkStatus();
  }
  return RunCommand(
      {"/bin/mount", "-t", "fusectl", "fusectl", std::string(kFusectl)});
}

// Copies of every descriptor process `pid` (`pidfd`) has open on the file at
// `path`.
absl::StatusOr<std::vector<FileDescriptor>> CopyDescriptorsOn(
    pid_t pid, const FileDescriptor &pidfd, std::string_view path) {
  ASSIGN_OR_RETURN(std::vector<int> fds, DescriptorsOn(pid, path));
  std::vector<FileDescriptor> copies;
  copies.reserve(fds.size());
  for (int fd : fds) {
    ASSIGN_OR_RETURN(FileDescriptor copy, syscalls::pidfd_getfd(pidfd, fd));
    copies.push_back(std::move(copy));
  }
  return copies;
}

// Whether a new instance could take the cache database at `path` now (and
// lets go of it at once).
absl::StatusOr<bool> CacheIsFree(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(std::optional<InstanceLock> lock,
                   InstanceLock::TryAcquire(std::move(fd)));
  return lock.has_value();
}

// The lock file at the device name of the dcfs mount at `mnt`.
absl::StatusOr<std::string> LockFileOf(std::string_view mnt) {
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  std::optional<std::string> device = MountDeviceOfFuseDcfs(mountinfo, mnt);
  if (!device.has_value()) {
    return absl::NotFoundError(absl::StrCat("no dcfs mount at ", mnt));
  }
  return DaemonLockPath(*device);
}

// A running umount helper, with its standard error.
struct Helper {
  pid_t pid;
  FileDescriptor stderr_read;
};

// The umount helper for `target`, run as umount(8) runs it (`options` after
// the target, as util-linux passes them), its standard error on a socket.
absl::StatusOr<Helper> StartHelper(std::string_view target,
                                   std::vector<std::string> options = {}) {
  ASSIGN_OR_RETURN(auto stderr_pair,
                   syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[ours, helpers] = stderr_pair;
  std::vector<std::string> argv = {"umount.fuse.dcfs", std::string(target)};
  argv.insert(argv.end(), options.begin(), options.end());
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (!syscalls::dup2(helpers, STDERR_FILENO).ok()) {
      syscalls::_exit(kExitSetupFailed);
    }
    // execv(2) only returns on failure.
    syscalls::_exit(syscalls::execv(kDcfsBinary, argv).ok() ? 0
                                                            : kExitExecFailed);
  }
  return Helper{.pid = pid, .stderr_read = std::move(ours)};
}

// What `fd` yields until it has said `line` or has ended (its writers have
// exited).
absl::StatusOr<std::string> ReadUntil(const FileDescriptor &fd,
                                      std::string_view line) {
  std::string said;
  // chosen: the size of one read. The loop goes on until `line` is said, so
  // the size only sets how many reads it takes.
  constexpr size_t kReadBytes = 256;
  char buf[kReadBytes];
  while (!absl::StrContains(said, line)) {
    ASSIGN_OR_RETURN(size_t n, syscalls::read(fd, buf, sizeof(buf)));
    if (n == 0) break;
    said.append(buf, n);
  }
  return said;
}

// The helper's exit status, once it has exited; -1 if a signal ended it.
absl::StatusOr<int> HelperExit(pid_t pid) {
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(pid, &wait_status, 0).status());
  return WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : -1;
}

class CrashedDaemonTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(src_), IsOk());
    ASSERT_THAT(MountFusectl(), IsOk());
  }

  // A source of its own for each test.
  std::string src_ = absl::StrCat(
      TestTmp(), "/",
      absl::StrReplaceAll(
          ::testing::UnitTest::GetInstance()->current_test_info()->name(),
          {{"/", "_"}}));
};

// A killed daemon: the helper waits while the flock of its lock file is
// held, here past the daemon's exit by copies of its descriptors, and
// returns once it is free. What it promises after a kill is only that the
// daemon runs no more code: the kernel may let go of the lock file before
// the instance lock (formal/instance.tla, instance_kill_limit).
TEST_F(CrashedDaemonTest, TheHelperReturnsOnlyOnceTheLockFileIsFree) {
  std::string mnt = "/mnt";
  std::string cache = "/cache/crashed.db";
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> crashed,
      StartDcfsMount({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  ASSERT_OK_AND_ASSIGN(std::string lock_file, LockFileOf(mnt));
  ASSERT_OK_AND_ASSIGN(pid_t daemon, crashed->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(daemon));
  ASSERT_OK_AND_ASSIGN(std::vector<FileDescriptor> copies,
                       CopyDescriptorsOn(daemon, pidfd, lock_file));
  ASSERT_EQ(copies.size(), 1U);
  ASSERT_THAT(crashed->Kill(), IsOk());
  // Readable once the daemon has exited, every file of its own closed: its
  // database is free, its lock file's flock still held by the copies.
  ASSERT_THAT(syscalls::poll(pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
  ASSERT_THAT(CacheIsFree(cache), IsOkAndHolds(true));

  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(mnt, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadUntil(helper.stderr_read, kWaiting));
  // Its standard error ended without the line: the helper has exited, with the
  // lock file's flock held.
  EXPECT_THAT(said, HasSubstr(kWaiting))
      << "the umount helper returned while the lock file was still locked";
  // And it has not returned after saying it.
  EXPECT_THAT(syscalls::waitid(helper.pid, WEXITED | WNOHANG | WNOWAIT),
              IsOkAndHolds(Field(&syscalls::WaitIdResult::pid, 0)))
      << "the helper said it waits, then returned";

  copies.clear();
  EXPECT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  ASSERT_THAT(crashed->Reap(), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> again,
      StartDcfsMount({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  EXPECT_THAT(again->Unmount(), IsOk());
}

// umount(8) says nothing on success, and neither does its helper without -v,
// even when it waits. The test holds the lock file's flock past the daemon's
// exit, so that the helper most likely finds it held; whether it does or not,
// nothing may be written.
TEST_F(CrashedDaemonTest, AHealthyUnmountWritesNothingWithoutV) {
  std::string mnt = "/mnt";
  std::string cache = "/cache/quiet.db";
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      StartDcfsMount({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  ASSERT_OK_AND_ASSIGN(std::string lock_file, LockFileOf(mnt));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
  ASSERT_OK_AND_ASSIGN(std::vector<FileDescriptor> copies,
                       CopyDescriptorsOn(pid, pidfd, lock_file));
  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(mnt));
  ASSERT_THAT(syscalls::poll(pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
  copies.clear();
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadAllFromBacking(helper.stderr_read));
  // A failed unmount leaves the daemon serving: the mount's destructor ends it.
  ASSERT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  EXPECT_EQ(said, "");
  ASSERT_OK_AND_ASSIGN(int daemon_status, daemon->Reap());
  EXPECT_EQ(WIFEXITED(daemon_status) ? WEXITSTATUS(daemon_status) : -1, 0);
}

// With -v the helper says what it unmounts, where it found the connection and
// that the daemon has exited, each line as umount(8)'s own read: the
// program's name, no log prefix.
TEST_F(CrashedDaemonTest, UnderVTheHelperSaysWhatItDoes) {
  std::string mnt = "/mnt";
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount({.source = src_,
                                       .mountpoint = mnt,
                                       .cache_db = "/cache/verbose.db"}));
  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(mnt, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadAllFromBacking(helper.stderr_read));
  ASSERT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  ASSERT_OK_AND_ASSIGN(int daemon_status, daemon->Reap());
  EXPECT_EQ(WIFEXITED(daemon_status) ? WEXITSTATUS(daemon_status) : -1, 0);
  std::vector<std::string> lines =
      absl::StrSplit(said, '\n', absl::SkipEmpty());
  EXPECT_THAT(lines, Each(StartsWith("umount.fuse.dcfs: "))) << said;
  EXPECT_THAT(said, HasSubstr("umount.fuse.dcfs: unmounting /mnt"));
  EXPECT_THAT(said,
              HasSubstr("its FUSE connection is /sys/fs/fuse/connections/"));
  EXPECT_THAT(said, HasSubstr("its daemon has exited; returning"));
}

// An orderly stop: the daemon removes its lock file and lets go of its cache
// database in its own code, then exits; the helper returns once the kernel
// has let go of the lock file's flock. When the helper has returned nothing
// of the daemon is left in /run/dcfs and the database is free at once, so
// `umount X && mount X` succeeds (formal/instance.tla,
// HelperReturnedMeansFree; russ, 2026-12-12).
TEST_F(CrashedDaemonTest, AfterAnOrderlyStopTheHelpersReturnFindsTheCacheFree) {
  std::string mnt = "/mnt";
  std::string cache = "/cache/files.db";
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      StartDcfsMount({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  ASSERT_OK_AND_ASSIGN(std::string lock_file, LockFileOf(mnt));
  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(mnt));
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadAllFromBacking(helper.stderr_read));
  ASSERT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  EXPECT_THAT(CacheIsFree(cache), IsOkAndHolds(true));
  EXPECT_THAT(syscalls::stat(lock_file), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(daemon->Reap(), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> again,
      StartDcfsMount({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  EXPECT_THAT(again->Unmount(), IsOk());
}

// No other process gets into the database of a daemon that serves, also once it
// has made a sync point and copied its log into the database: nothing in it
// closed a descriptor of the file, which would drop its locks.
TEST_F(CrashedDaemonTest, NoOtherProcessOpensTheDatabaseOfALiveDaemon) {
  std::string mnt = "/mnt";
  std::string cache = "/cache/only.db";
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  auto refused = [&] {
    EXPECT_THAT(sqlite3::ConnectionFactory{.path = cache}.Open(),
                StatusIs(absl::StatusCode::kUnavailable,
                         HasSubstr("database is locked")));
  };
  refused();
  ASSERT_OK_AND_ASSIGN(struct stat before, syscalls::stat(cache));
  // More pages than SQLite lets the log have before it copies them: at least
  // one for each change (its default is 1000, sqlite.org/wal.html).
  constexpr int kChanges = 1500;
  for (int i = 0; i < kChanges; ++i) {
    ASSERT_THAT(Mkdir(absl::StrCat(mnt, "/d", i)), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(struct stat after, syscalls::stat(cache));
  ASSERT_GT(after.st_size, before.st_size) << "the log was not copied";
  refused();
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                         BackingOpenat(DirFd::kCwd, mnt, O_RDONLY));
    ASSERT_THAT(BackingIoctl<kDcfsIocSync>(root).status(), IsOk());
  }
  refused();
  ASSERT_THAT(mount->Unmount(), IsOk());
  EXPECT_THAT(sqlite3::ConnectionFactory{.path = cache}.Open(), IsOk());
}

// A killed daemon leaves its lock file behind. When another daemon takes its
// database at another mount point, unmounting the dead mount waits for
// nothing: the lock file's maker has exited, and the live daemon's lock file
// is at its own device's name.
TEST_F(CrashedDaemonTest, TheHelperDoesNotWaitForAnotherMountOfTheDatabase) {
  std::string dead_mnt = "/mnt";
  std::string live_mnt = "/mnt_again";
  std::string cache = "/cache/shared.db";
  ASSERT_THAT(Mkdir(live_mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> dead,
      StartDcfsMount(
          {.source = src_, .mountpoint = dead_mnt, .cache_db = cache}));
  ASSERT_THAT(dead->Kill(), IsOk());
  ASSERT_THAT(dead->Reap(), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> live,
      StartDcfsMount(
          {.source = src_, .mountpoint = live_mnt, .cache_db = cache}));

  // The helper's flock of the killed daemon's lock file is granted at once:
  // it returns while the live daemon still serves (waiting for that one, it
  // would not return until the test's end).
  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(dead_mnt, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadAllFromBacking(helper.stderr_read));
  EXPECT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  EXPECT_THAT(said, HasSubstr("its daemon has exited; returning"));
  EXPECT_THAT(live->Running(), IsOk());
  EXPECT_THAT(live->Unmount(), IsOk());
}

// A bind mount keeps the mount's superblock, and its daemon, when the other
// copy is unmounted: that helper does not wait. The helper of the copy that
// ends the superblock does, until the flock of the daemon's lock file is free
// (here held past its exit by copies of its descriptors).
TEST_F(CrashedDaemonTest, TheHelperWaitsOnlyWhenTheUnmountEndsTheMount) {
  std::string mnt = "/mnt";
  std::string copy = "/mnt_copy";
  std::string cache = "/cache/copies.db";
  ASSERT_THAT(Mkdir(copy), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      StartDcfsMount({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  ASSERT_THAT(RunCommand({"/bin/mount", "--bind", mnt, copy}), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string lock_file, LockFileOf(mnt));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
  ASSERT_OK_AND_ASSIGN(std::vector<FileDescriptor> copies,
                       CopyDescriptorsOn(pid, pidfd, lock_file));

  ASSERT_OK_AND_ASSIGN(Helper first, StartHelper(mnt, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string first_said,
                       ReadAllFromBacking(first.stderr_read));
  ASSERT_THAT(HelperExit(first.pid), IsOkAndHolds(0)) << first_said;
  EXPECT_THAT(first_said, HasSubstr("is still mounted elsewhere"));
  EXPECT_THAT(first_said, Not(HasSubstr(kWaiting)));

  ASSERT_OK_AND_ASSIGN(Helper last, StartHelper(copy, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string last_said,
                       ReadUntil(last.stderr_read, kWaiting));
  EXPECT_THAT(last_said, HasSubstr(kWaiting))
      << "the helper of the last mount did not wait for the daemon";
  EXPECT_THAT(last_said, Not(HasSubstr("still mounted elsewhere")));
  // The daemon has let go of everything but the copies the test holds.
  ASSERT_THAT(syscalls::poll(pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
  EXPECT_THAT(syscalls::waitid(last.pid, WEXITED | WNOHANG | WNOWAIT),
              IsOkAndHolds(Field(&syscalls::WaitIdResult::pid, 0)))
      << "the helper said it waits, then returned";
  copies.clear();
  EXPECT_THAT(HelperExit(last.pid), IsOkAndHolds(0)) << last_said;
  EXPECT_THAT(daemon->Reap(), IsOk());
}

// Runs `sql` on the cache database at `path`, which no daemon has, and leaves
// it as an orderly stop does: one file, no WAL.
absl::Status RunSql(const std::string &path, std::string_view sql) {
  sqlite3::ConnectionFactory factory = {.path = path, .vfs_name = ""};
  ASSIGN_OR_RETURN(sqlite3::Connection db, factory.Open());
  RETURN_IF_ERROR(db.ExecScript(sql));
  return db.Close();
}

// The number that `sql` counts in the cache database at `path`.
absl::StatusOr<int64_t> CountRows(const std::string &path,
                                  std::string_view sql) {
  sqlite3::ConnectionFactory factory = {.path = path, .vfs_name = ""};
  ASSIGN_OR_RETURN(sqlite3::Connection db, factory.Open());
  ASSIGN_OR_RETURN(sqlite3::Statement count,
                   sqlite3::Statement::Prepare(db, sql));
  RETURN_IF_ERROR(count.Step().status());
  return count.Column<int64_t>(0);
}

// How many rows held_mounts has in the cache database at `path`.
absl::StatusOr<int64_t> HeldMountRows(const std::string &path) {
  return CountRows(path, "SELECT count(*) FROM held_mounts");
}

// The first start of this version with a cache of v0.3.0, which has schema
// version 21 and no names in closed_mountpoints, syncs the source, but not one
// that is mounted read-only (row F3228): it serves, and the record says that
// what was changed before may be in memory alone (".").
TEST_F(CrashedDaemonTest, AnUpdateFromV030StartsOverAReadOnlyMount) {
  std::string cache = "/cache/update.db";
  MountSpec spec = {.source = src_, .mountpoint = "/mnt", .cache_db = cache};
  ASSERT_THAT(Mkdir(src_ + "/d"), IsOk());
  ASSERT_THAT(WriteFile(src_ + "/d/f", "read before"), IsOk());
  auto serves = [&] {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                         StartDcfsMount(spec));
    EXPECT_THAT(ReadFileToString("/mnt/d/f"), IsOkAndHolds("read before"));
    EXPECT_THAT(daemon->Unmount(), IsOk());
  };
  ASSERT_NO_FATAL_FAILURE(serves());
  ASSERT_THAT(RunSql(cache, kToTheSchemaBeforeTheMark), IsOk());
  ASSERT_THAT(RunSql(cache,
                     "ALTER TABLE cache_state DROP COLUMN source_id_map;"
                     "ALTER TABLE cache_state DROP COLUMN unnamed_rows;"
                     "DROP TRIGGER inodes_deleted_dirty;"
                     "DROP TRIGGER inodes_inserted_dirty;"
                     "ALTER TABLE dirty DROP COLUMN fuse_gen;"
                     "UPDATE cache_state SET schema_version = 21, "
                     "closed_mountpoints = '';"),
              IsOk());
  ASSERT_THAT(BackingMount(src_.c_str(), src_, nullptr, MS_BIND, nullptr),
              IsOk());
  EXPECT_THAT(BackingMount(nullptr, src_, nullptr,
                           MS_REMOUNT | MS_BIND | MS_RDONLY, nullptr),
              IsOk());
  serves();
  EXPECT_THAT(CountRows(cache,
                        "SELECT count(*) FROM cache_state WHERE "
                        "closed_mountpoints = './'"),
              IsOkAndHolds(1));
  EXPECT_THAT(BackingUmount2(src_, 0), IsOk());
}

// A stop takes its own connection out of held_mounts only if its mount's
// superblock is gone (row F4045): not when `umount -f` of a busy mount ended
// the connection alone, whose file a program still has open
// (formal/known_bugs/stop_trusts_abort).
TEST_F(CrashedDaemonTest, AStopForgetsItsConnectionOnlyWithItsMount) {
  std::string mnt = "/mnt";
  std::string cache = "/cache/connection.db";
  MountSpec spec = {.source = src_, .mountpoint = mnt, .cache_db = cache};
  ASSERT_THAT(WriteFile(src_ + "/open", "open"), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> aborted,
                         StartDcfsMount(spec));
    ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                         syscalls::open(mnt + "/open", O_RDONLY));
    EXPECT_EQ(StatusToErrno(BackingUmount2(mnt, MNT_FORCE)), EBUSY);
    ASSERT_THAT(aborted->Reap(), IsOk());
    EXPECT_THAT(HeldMountRows(cache), IsOkAndHolds(1));
    // ENOTCONN from FUSE_FLUSH on the dead mount's connection.
    EXPECT_THAT(OkIfErrno(reader.Close(), ENOTCONN), IsOk());
    ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_THAT(daemon->Unmount(), IsOk());
  EXPECT_THAT(HeldMountRows(cache), IsOkAndHolds(0));
}

// A start over a database that holds a value dcfs never writes, where the
// value decides what the whole mount serves, or over one of another source, is
// refused before it changes anything: it names the file and says to delete it
// once no earlier mount can still write, mounts nothing, lets go
// of the database, leaves no lock file and no byte of the database changed
// (its held_mounts row of a connection that is gone included, which a start
// that goes on deletes). The same database with the value put back starts.
TEST_F(CrashedDaemonTest, ADamagedDatabaseIsRefusedAndLeftAsItWas) {
  std::string mnt = "/mnt";
  std::string cache = "/cache/damaged.db";
  MountSpec spec = {.source = src_, .mountpoint = mnt, .cache_db = cache};
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> first,
                         StartDcfsMount(spec));
    ASSERT_THAT(first->Unmount(), IsOk());
  }
  // The largest minor, which no mount has (the kernel gives out the lowest
  // free one).
  ASSERT_THAT(RunSql(cache, "INSERT INTO held_mounts VALUES (1048575)"),
              IsOk());
  struct Damage {
    std::string_view sql;
    std::string_view repair;
    std::string_view says;
  };
  // 4294967296 is 2^32: a number's low 32 bits are ones dcfs would take. A
  // flag is 0 or 1.
  for (const Damage &damage : {
           Damage{.sql = "UPDATE inodes SET fuse_gen = 4294967296 WHERE id = 1",
                  .repair = "UPDATE inodes SET fuse_gen = 0 WHERE id = 1",
                  .says = "column fuse_gen: 4294967296"},
           Damage{.sql = "UPDATE inodes SET handle_type = "
                         "handle_type + 4294967296 WHERE id = 1",
                  .repair = "UPDATE inodes SET handle_type = "
                            "handle_type - 4294967296 WHERE id = 1",
                  .says = "column handle_type: 42949"},
           Damage{.sql = "INSERT INTO held_mounts VALUES (4294967301)",
                  .repair = "DELETE FROM held_mounts "
                            "WHERE connection = 4294967301",
                  .says = "column connection: 4294967301"},
           Damage{.sql = "UPDATE cache_state SET schema_version = "
                         "schema_version + 4294967296",
                  .repair = "UPDATE cache_state SET schema_version = "
                            "schema_version - 4294967296",
                  .says = "schema version mismatch: found 42949"},
           Damage{.sql = "UPDATE cache_state SET clean_shutdown = 2",
                  .repair = "UPDATE cache_state SET clean_shutdown = 1",
                  .says = "column clean_shutdown: 2"},
           Damage{.sql = "UPDATE cache_state SET sync_owed = 2",
                  .repair = "UPDATE cache_state SET sync_owed = 0",
                  .says = "column sync_owed: 2"},
           Damage{.sql = "UPDATE directories SET children_complete = 2 "
                         "WHERE inode = 1",
                  .repair = "UPDATE directories SET children_complete = 0 "
                            "WHERE inode = 1",
                  .says = "column children_complete: 2"},
           // Its uuid's bytes, rotated by one: another filesystem's.
           Damage{.sql = "UPDATE cache_state SET source_identity = "
                         "CAST(substr(source_identity, 1, 1) || "
                         "substr(source_identity, 3) || "
                         "substr(source_identity, 2, 1) AS BLOB)",
                  .repair = "UPDATE cache_state SET source_identity = "
                            "CAST(substr(source_identity, 1, 1) || "
                            "substr(source_identity, -1) || "
                            "substr(source_identity, 2, 23) AS BLOB)",
                  .says = "was created for filesystem "},
           Damage{.sql = "UPDATE inodes SET backing_ino = backing_ino + 1 "
                         "WHERE id = 1",
                  .repair = "UPDATE inodes SET backing_ino = backing_ino - 1 "
                            "WHERE id = 1",
                  .says = "was created for a different source directory"},
       }) {
    SCOPED_TRACE(damage.sql);
    ASSERT_THAT(RunSql(cache, damage.sql), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string bytes, ReadFileToString(cache));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> cache_files,
                         ListDirectory("/cache"));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> lock_files,
                         ListDirectory(kDaemonLockDir));

    absl::StatusOr<std::unique_ptr<DaemonMount>> refused = StartDcfsMount(spec);
    EXPECT_THAT(refused.status().ToString(),
                AllOf(HasSubstr(damage.says),
                      HasSubstr(absl::StrCat(
                          "first unmount every dcfs mount of this source "
                          "(without -l), or reboot, then delete the database ",
                          cache, " to start a cold cache"))));

    ASSERT_OK_AND_ASSIGN(std::string mountinfo, ReadMountinfo());
    EXPECT_EQ(MountDeviceOfFuseDcfs(mountinfo, mnt), std::nullopt);
    EXPECT_THAT(CacheIsFree(cache), IsOkAndHolds(true));
    ASSERT_OK_AND_ASSIGN(std::string bytes_after, ReadFileToString(cache));
    // Not EXPECT_EQ: a failure would print the whole database.
    EXPECT_TRUE(bytes_after == bytes) << "the database changed";
    EXPECT_THAT(ListDirectory("/cache"), IsOkAndHolds(cache_files));
    EXPECT_THAT(ListDirectory(kDaemonLockDir), IsOkAndHolds(lock_files));
    if (refused.ok()) ASSERT_THAT((*refused)->Unmount(), IsOk());
    ASSERT_THAT(RunSql(cache, damage.repair), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  EXPECT_THAT(again->Unmount(), IsOk());
}

// A crashed run's cache offered to a start over another source: refused, and
// left as it was, the write-ahead log the crash left included, which holds
// what the run committed. Its own source's next start then has all of it.
TEST_F(CrashedDaemonTest, ACrashedCacheOfAnotherSourceIsLeftAsItWas) {
  std::string cache = "/cache/foreign.db";
  std::string wal = absl::StrCat(cache, "-wal");
  std::string other = "/src_other";
  ASSERT_THAT(Mkdir(other), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<DaemonMount> crashed,
        StartDcfsMount(
            {.source = src_, .mountpoint = "/mnt", .cache_db = cache}));
    ASSERT_THAT(Mkdir("/mnt/made"), IsOk());
    ASSERT_THAT(crashed->Crash(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string bytes, ReadFileToString(cache));
  ASSERT_OK_AND_ASSIGN(std::string wal_bytes, ReadFileToString(wal));
  ASSERT_FALSE(wal_bytes.empty());

  absl::StatusOr<std::unique_ptr<DaemonMount>> refused = StartDcfsMount(
      {.source = other, .mountpoint = "/mnt", .cache_db = cache});
  EXPECT_THAT(refused.status().ToString(),
              HasSubstr("was created for filesystem "));
  // And one that is refused before it looks at the cache.
  refused = StartDcfsMount({.source = src_,
                            .mountpoint = "/mnt",
                            .cache_db = cache,
                            .flags = {"mountpoints=not_there"}});
  EXPECT_THAT(refused.status().ToString(),
              HasSubstr("must name a directory in SOURCE's root"));
  // Not EXPECT_EQ: a failure would print the files.
  ASSERT_OK_AND_ASSIGN(std::string bytes_after, ReadFileToString(cache));
  EXPECT_TRUE(bytes_after == bytes) << "the database changed";
  ASSERT_OK_AND_ASSIGN(std::string wal_after, ReadFileToString(wal));
  EXPECT_TRUE(wal_after == wal_bytes) << "the write-ahead log changed";

  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> again,
      StartDcfsMount(
          {.source = src_, .mountpoint = "/mnt", .cache_db = cache}));
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, "/mnt/made"), IsOk());
  EXPECT_THAT(again->Unmount(), IsOk());
}

// What a program holds on the mount, which keeps the mount alive once its
// daemon is dead and it is detached (umount -l).
enum class Hold {
  kMapping,           // a writable shared mapping, its descriptor closed
  kWorkingDirectory,  // the mount's root as its working directory
  kRootDirectory,     // the mount's root as its root directory
  kMountNamespace,    // a mount namespace of its own that has the mount
  kFileAndWorkingDirectory,
  kNothing,
  // Has exited, and is not reaped until the holders end: a zombie, whose
  // /proc/PID/mountinfo cannot be opened (EINVAL).
  kExited,
};

// Takes `hold` in the calling process. A descriptor it keeps open goes in
// `kept`.
absl::Status BecomeHolder(Hold hold, std::vector<FileDescriptor> &kept) {
  switch (hold) {
    case Hold::kMapping: {
      ASSIGN_OR_RETURN(FileDescriptor file,
                       syscalls::open("/mnt/held", O_RDWR));
      constexpr size_t kLength = 4096;
      return syscalls::mmap(nullptr, kLength, PROT_READ | PROT_WRITE,
                            MAP_SHARED, file, 0)
          .status();
    }
    case Hold::kWorkingDirectory:
      return syscalls::chdir("/mnt");
    case Hold::kRootDirectory:
      return syscalls::chroot("/mnt");
    case Hold::kMountNamespace:
      RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
      // Not shared: the detaching umount in the test's namespace must not
      // reach this one.
      return BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr);
    case Hold::kFileAndWorkingDirectory: {
      ASSIGN_OR_RETURN(FileDescriptor file,
                       syscalls::open("/mnt/held", O_RDONLY));
      kept.push_back(std::move(file));
      return syscalls::chdir("/mnt");
    }
    case Hold::kNothing:
    case Hold::kExited:
      return absl::OkStatus();
  }
  return absl::InternalError("a hold of no kind");
}

// Programs forked to hold something, each waiting on its end of a socket for
// the test's end to close. Their destructor lets them go and reaps them.
class Holders {
 public:
  Holders() = default;
  Holders(Holders &&) = default;
  Holders(const Holders &) = delete;
  Holders &operator=(Holders &&) = delete;
  Holders &operator=(const Holders &) = delete;
  ~Holders() { End(); }

  // Lets them go and waits until each has exited, so that the kernel has
  // dropped everything they held.
  void End() {
    gates_.clear();
    for (pid_t pid : pids_) {
      int wait_status = 0;
      EXPECT_THAT(syscalls::waitpid(pid, &wait_status, 0), IsOk());
    }
    pids_.clear();
  }

  // A program that takes `hold` and says so; its pid.
  absl::StatusOr<pid_t> Start(Hold hold) {
    ASSIGN_OR_RETURN(auto sockets,
                     syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    auto &[ours, theirs] = sockets;
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) {
      // A bare fork copied every gate of the earlier programs: a gate that
      // stayed open here would keep that program from ending.
      gates_.clear();
      if (!ours.Close().ok()) syscalls::_exit(kExitSetupFailed);
      std::vector<FileDescriptor> kept;
      if (!BecomeHolder(hold, kept).ok()) syscalls::_exit(kExitSetupFailed);
      constexpr char kReady = 'r';
      if (!syscalls::send(theirs, &kReady, sizeof(kReady), MSG_NOSIGNAL).ok()) {
        syscalls::_exit(kExitSetupFailed);
      }
      char byte = 0;
      if (hold != Hold::kExited &&
          !BackingRead(theirs, &byte, sizeof(byte)).ok()) {
        syscalls::_exit(1);
      }
      syscalls::_exit(0);
    }
    pids_.push_back(pid);
    RETURN_IF_ERROR(theirs.Close());
    char byte = 0;
    ASSIGN_OR_RETURN(size_t said, BackingRead(ours, &byte, sizeof(byte)));
    if (said != sizeof(byte)) {
      return absl::InternalError("a holder ended before it held its mount");
    }
    gates_.push_back(std::move(ours));
    if (hold == Hold::kExited) {
      // Until it has exited, and no longer: it stays unreaped.
      RETURN_IF_ERROR(syscalls::waitid(pid, WEXITED | WNOWAIT).status());
    }
    return pid;
  }

 private:
  std::vector<pid_t> pids_;
  std::vector<FileDescriptor> gates_;
};

// The bytes of the cache database `cache` once its daemon was killed while
// the programs `holders` held the mount, and a program (this one) had a file
// open, whose descriptor is `reader`, and its mount was detached (umount -l):
// the mount lives on in their holds alone. `connection` is its FUSE
// connection's number. No WAL is left beside it (RunSql).
struct LeftByADeadMount {
  FileDescriptor reader;
  std::string bytes;
  uint32_t connection = 0;
  Holders holders;
  absl::btree_map<Hold, pid_t> holder_pids;
};
absl::StatusOr<LeftByADeadMount> LeaveADeadMount(
    const std::string &src, const std::string &cache,
    std::span<const Hold> holds = {}) {
  RETURN_IF_ERROR(WriteFile(src + "/held", "held"));
  ASSIGN_OR_RETURN(
      std::unique_ptr<DaemonMount> dead,
      StartDcfsMount({.source = src, .mountpoint = "/mnt", .cache_db = cache}));
  LeftByADeadMount left;
  // Before the reader: a forked program would have a copy of it.
  for (Hold hold : holds) {
    ASSIGN_OR_RETURN(pid_t pid, left.holders.Start(hold));
    left.holder_pids[hold] = pid;
  }
  ASSIGN_OR_RETURN(left.reader, syscalls::open("/mnt/held", O_RDONLY));
  ASSIGN_OR_RETURN(struct stat mount, syscalls::stat("/mnt"));
  left.connection = minor(mount.st_dev);
  RETURN_IF_ERROR(dead->Crash());
  RETURN_IF_ERROR(RunSql(cache, "PRAGMA user_version"));
  ASSIGN_OR_RETURN(left.bytes, ReadFileToString(cache));
  return left;
}

// The older-schema database a test plants: `bytes`, which this build's daemon
// left, with the newest version whose caches an update does not keep and `sql`
// run on it.
absl::Status PlantOlderCache(const std::string &path, std::string_view bytes,
                             std::string_view sql) {
  RETURN_IF_ERROR(WriteFile(path, bytes));
  return RunSql(path, absl::StrCat("UPDATE cache_state SET schema_version = ",
                                   OldestKept(kSchemaVersion, kSchemaSteps) - 1,
                                   "; ", sql));
}

// held_mounts as schemas 10 to 12 had it, and as none did.
constexpr std::string_view kHeldMountsOfV10 =
    "CREATE TABLE v10 (mount_id INTEGER PRIMARY KEY, "
    "connection INTEGER NOT NULL) STRICT; "
    "INSERT INTO v10 SELECT 7, connection FROM held_mounts; "
    "DROP TABLE held_mounts; ALTER TABLE v10 RENAME TO held_mounts;";
constexpr std::string_view kHeldMountsUnknown =
    "ALTER TABLE held_mounts RENAME COLUMN connection TO other;";
// Its pages lost: the table's root is an index's page.
constexpr std::string_view kHeldMountsMalformed =
    "PRAGMA writable_schema = ON; UPDATE sqlite_schema SET rootpage = "
    "(SELECT rootpage FROM sqlite_schema WHERE name = 'dentries_inode') "
    "WHERE name = 'held_mounts';";
// A database of another boot, whose connections all ended with it.
constexpr std::string_view kAnotherBoot =
    "UPDATE cache_state SET boot_id = 'another';";

// A cache of an older schema starts cold, which forgets its earlier mounts: a
// program that writes on through one would then change files the new cache
// serves as they were. So while one lives the start is refused, before it
// changes anything, and once none does it goes cold as ever.
TEST_F(CrashedDaemonTest, AnOlderCacheIsNotReplacedWhileItsMountLives) {
  constexpr Hold kHolds[] = {Hold::kMapping,
                             Hold::kWorkingDirectory,
                             Hold::kRootDirectory,
                             Hold::kMountNamespace,
                             Hold::kFileAndWorkingDirectory,
                             Hold::kNothing,
                             Hold::kExited};
  ASSERT_OK_AND_ASSIGN(LeftByADeadMount left,
                       LeaveADeadMount(src_, "/cache/older.db", kHolds));
  // The kernel prints a mapping's device in hex (show_vma_header_prefix):
  // read as decimal, a connection of this number would not be found.
  ASSERT_NE(absl::StrCat(absl::Hex(left.connection)),
            absl::StrCat(left.connection));
  // What the refusal says of the programs that keep the mount: one line each,
  // with all they hold, found by the kernel's answers about the dead mount
  // alone (a request to its daemon would fail: ENOTCONN).
  auto line = [](pid_t pid, std::string_view holds) {
    absl::StatusOr<std::string> comm =
        ReadFileToString(absl::StrCat("/proc/", pid, "/comm"));
    return absl::StrCat(
        "\n  PID ", pid, " (",
        absl::StripTrailingAsciiWhitespace(comm.ok() ? *comm : "?"),
        "): ", holds, "\n");
  };
  absl::btree_map<Hold, pid_t> &pids = left.holder_pids;
  std::vector<::testing::Matcher<const std::string &>> holders = {
      HasSubstr(line(syscalls::getpid(), "an open file")),
      HasSubstr(line(pids[Hold::kMapping], "a mapping")),
      HasSubstr(line(pids[Hold::kWorkingDirectory], "its working directory")),
      HasSubstr(line(pids[Hold::kRootDirectory], "its root directory")),
      HasSubstr(line(pids[Hold::kMountNamespace], "its mount namespace")),
      HasSubstr(line(pids[Hold::kFileAndWorkingDirectory],
                     "an open file, its working directory")),
      Not(HasSubstr(absl::StrCat("PID ", pids[Hold::kNothing], " "))),
      // A program that has exited holds nothing, and is no read that failed.
      Not(HasSubstr(absl::StrCat("PID ", pids[Hold::kExited], " "))),
      Not(HasSubstr("Reads in /proc that failed")),
  };
  MountSpec spec = {.source = src_, .mountpoint = "/mnt", .cache_db = ""};
  constexpr std::string_view kLives =
      "in /sys/fs/fuse/connections, is still there); first unmount every dcfs "
      "mount of this source (without -l), or reboot, then mount again";
  struct Refusal {
    std::string_view sql;
    std::string_view says;
  };
  int number = 0;
  for (const Refusal &refusal :
       {Refusal{.sql = "", .says = kLives},
        Refusal{.sql = kHeldMountsOfV10, .says = kLives},
        Refusal{.sql = kHeldMountsUnknown,
                .says = "); first unmount every dcfs mount of this source "
                        "(without -l), or reboot, then delete the database "
                        "/cache/older-3.db to start a cold cache"},
        // What a failing disk gives too, so with no advice to delete.
        Refusal{.sql = kHeldMountsMalformed,
                .says = "database disk image is malformed"}}) {
    SCOPED_TRACE(refusal.sql);
    spec.cache_db = absl::StrCat("/cache/older-", ++number, ".db");
    ASSERT_THAT(PlantOlderCache(spec.cache_db, left.bytes, refusal.sql),
                IsOk());
    ASSERT_OK_AND_ASSIGN(std::string bytes, ReadFileToString(spec.cache_db));
    absl::StatusOr<std::unique_ptr<DaemonMount>> refused = StartDcfsMount(spec);
    EXPECT_THAT(refused.status().ToString(), HasSubstr(refusal.says));
    if (refusal.says == kLives) {
      EXPECT_THAT(refused.status().ToString(), AllOfArray(holders));
    }
    ASSERT_OK_AND_ASSIGN(std::string after, ReadFileToString(spec.cache_db));
    EXPECT_TRUE(after == bytes) << "the database changed";
    ASSERT_OK_AND_ASSIGN(std::string mountinfo, ReadMountinfo());
    EXPECT_EQ(MountDeviceOfFuseDcfs(mountinfo, spec.mountpoint), std::nullopt);
    EXPECT_THAT(CacheIsFree(spec.cache_db), IsOkAndHolds(true));
  }

  // Goes cold: no record of a mount (before schema 10), or one of another
  // boot; then, the program's file closed, the record that was refused.
  auto goes_cold = [&](const std::string &cache, std::string_view sql) {
    SCOPED_TRACE(sql);
    ASSERT_THAT(PlantOlderCache(cache, left.bytes, sql), IsOk());
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<DaemonMount> cold,
        StartDcfsMount(
            {.source = src_, .mountpoint = "/mnt", .cache_db = cache}));
    EXPECT_THAT(cold->Log(),
                IsOkAndHolds(HasSubstr("starting a cold cache in its place")));
    EXPECT_THAT(cold->Unmount(), IsOk());
  };
  goes_cold("/cache/older-5.db", "DROP TABLE held_mounts;");
  goes_cold("/cache/older-6.db", kAnotherBoot);
  ASSERT_THAT(left.reader.Close(), IsOk());
  left.holders.End();
  goes_cold("/cache/older-7.db", "");
}

// `fsck -y` on a corrupt database deletes it, and with it the record of its
// earlier mounts: so not while one lives.
TEST_F(CrashedDaemonTest, FsckKeepsACorruptCacheWhileItsMountLives) {
  std::string cache = "/cache/fsck.db";
  ASSERT_OK_AND_ASSIGN(LeftByADeadMount left, LeaveADeadMount(src_, cache));
  auto fsck = [&](std::string_view flag,
                  std::string_view sql) -> absl::StatusOr<ProgramRun> {
    RETURN_IF_ERROR(WriteFile(cache, left.bytes));
    RETURN_IF_ERROR(RunSql(
        cache,
        absl::StrCat("UPDATE inodes SET xattrs_complete = 2 WHERE id = 1; ",
                     sql)));
    std::vector<std::string> argv = {"fsck.dcfs", std::string(flag), "-o",
                                     absl::StrCat("cache_db=", cache), src_};
    return RunProgram(kDcfsBinary, argv, Capture::kOutput);
  };
  auto exits = [](int status) {
    return Field(&ProgramRun::wait_status, W_EXITCODE(status, 0));
  };
  auto cache_there = [&] { return syscalls::stat(cache).ok(); };

  for (std::string_view flag : {"-y", "-a", "-p"}) {
    SCOPED_TRACE(flag);
    absl::StatusOr<ProgramRun> kept = fsck(flag, "");
    ASSERT_THAT(kept, IsOkAndHolds(exits(4)));
    EXPECT_THAT(kept->output,
                AllOf(HasSubstr("is corrupt (holds a flag dcfs never "
                                "writes: inodes.xattrs_complete of row 1"),
                      HasSubstr("not deleted"),
                      HasSubstr("in /sys/fs/fuse/connections, is still there"),
                      HasSubstr("first unmount every dcfs mount of this "
                                "source (without -l), or reboot, then ")));
    EXPECT_TRUE(cache_there());
  }
  // No record that can be read, or another boot's: deleted.
  for (std::string_view sql : {std::string_view("DROP TABLE held_mounts;"),
                               kHeldMountsUnknown, kAnotherBoot}) {
    SCOPED_TRACE(sql);
    EXPECT_THAT(fsck("-y", sql), IsOkAndHolds(exits(1)));
    EXPECT_FALSE(cache_there());
  }
  ASSERT_THAT(left.reader.Close(), IsOk());
  EXPECT_THAT(fsck("-y", ""), IsOkAndHolds(exits(1)));
  EXPECT_FALSE(cache_there());
}

// A removal and an unmount before the next sync point leave a dirty row whose
// inode row is gone. That is no damage: `fsck -y` must keep the cache, and with
// it the handles of the source's NFS clients.
TEST_F(CrashedDaemonTest, FsckFindsNoFaultAfterARemoval) {
  std::string mnt = "/mnt";
  std::string cache = "/cache/removed.db";
  ASSERT_THAT(WriteFile(src_ + "/gone", "gone"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      StartDcfsMount({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  ASSERT_THAT(syscalls::unlink(mnt + "/gone"), IsOk());
  ASSERT_THAT(daemon->Unmount(), IsOk());
  // Else a sync point came first, and the rest shows nothing.
  ASSERT_THAT(CountRows(cache,
                        "SELECT count(*) FROM dirty "
                        "WHERE inode NOT IN (SELECT id FROM inodes)"),
              IsOkAndHolds(1));

  for (std::string_view flag : {"-n", "-y"}) {
    SCOPED_TRACE(flag);
    std::vector<std::string> argv = {"fsck.dcfs", std::string(flag), "-o",
                                     absl::StrCat("cache_db=", cache), src_};
    ASSERT_OK_AND_ASSIGN(ProgramRun fsck,
                         RunProgram(kDcfsBinary, argv, Capture::kOutput));
    EXPECT_EQ(fsck.wait_status, W_EXITCODE(0, 0)) << fsck.output;
    EXPECT_THAT(syscalls::stat(cache), IsOk());
  }
}

// The helper given a symbolic link to the mount point, which names no mount as
// it stands, finds the mount by the link's canonical path, and waits for its
// daemon as for a mount given by its own (WhatToWaitFor,
// dcfs/umount_helper.cc).
TEST_F(CrashedDaemonTest, TheHelperGivenASymbolicLinkWaitsForTheDaemon) {
  std::string mnt = "/mnt";
  std::string link = "/mnt_link";
  ASSERT_THAT(syscalls::symlink(mnt, link), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      StartDcfsMount(
          {.source = src_, .mountpoint = mnt, .cache_db = "/cache/link.db"}));
  ASSERT_OK_AND_ASSIGN(std::string lock_file, LockFileOf(mnt));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
  ASSERT_OK_AND_ASSIGN(std::vector<FileDescriptor> copies,
                       CopyDescriptorsOn(pid, pidfd, lock_file));
  ASSERT_EQ(copies.size(), 1U);

  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(link, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadUntil(helper.stderr_read, kWaiting));
  EXPECT_THAT(said, HasSubstr(kWaiting))
      << "the umount helper returned while the lock file was still locked";
  // The daemon has let go of everything but the copies the test holds.
  ASSERT_THAT(syscalls::poll(pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
  EXPECT_THAT(syscalls::waitid(helper.pid, WEXITED | WNOHANG | WNOWAIT),
              IsOkAndHolds(Field(&syscalls::WaitIdResult::pid, 0)))
      << "the helper said it waits, then returned";
  copies.clear();
  EXPECT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  EXPECT_THAT(daemon->Reap(), IsOk());
}

// Without fusectl the helper cannot tell whether the unmount ended the
// superblock, and does not wait: it ends while the flock of the daemon's lock
// file is still held (by copies of its descriptors).
TEST_F(CrashedDaemonTest, WithoutFusectlTheHelperDoesNotWait) {
  std::string mnt = "/mnt";
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      StartDcfsMount(
          {.source = src_, .mountpoint = mnt, .cache_db = "/cache/noctl.db"}));
  ASSERT_OK_AND_ASSIGN(std::string lock_file, LockFileOf(mnt));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
  ASSERT_OK_AND_ASSIGN(std::vector<FileDescriptor> copies,
                       CopyDescriptorsOn(pid, pidfd, lock_file));
  ASSERT_EQ(copies.size(), 1U);
  ASSERT_THAT(BackingUmount2(kFusectl, 0), IsOk());

  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(mnt, {"-v"}));
  // All it says until it ends, or the line that says it waits.
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadUntil(helper.stderr_read, kWaiting));
  EXPECT_THAT(said, HasSubstr("unmounting /mnt"));
  EXPECT_THAT(said, Not(HasSubstr(kWaiting)));
  copies.clear();
  EXPECT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  EXPECT_THAT(daemon->Reap(), IsOk());
}

// A cache database under the very mount being unmounted (here dcfs is mounted
// over its source, and the database is in the source): the helper must not
// hold it open across the unmount, which would make the mount busy.
TEST_F(CrashedDaemonTest, ACacheUnderTheMountDoesNotKeepItBusy) {
  std::string dir = absl::StrCat(TestTmp(), "/over");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      StartDcfsMount(
          {.source = dir, .mountpoint = dir, .cache_db = dir + "/cache.db"}));
  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(dir));
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadAllFromBacking(helper.stderr_read));
  ASSERT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  ASSERT_OK_AND_ASSIGN(int daemon_status, daemon->Reap());
  EXPECT_EQ(WIFEXITED(daemon_status) ? WEXITSTATUS(daemon_status) : -1, 0);
}

// The access time of every path in `paths`, as statx reads it (which moves
// none).
absl::StatusOr<absl::btree_map<std::string, std::pair<int64_t, uint32_t>>>
AtimesOf(const std::vector<std::string> &paths) {
  absl::btree_map<std::string, std::pair<int64_t, uint32_t>> atimes;
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(
        struct statx stx,
        BackingStatx(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW, STATX_ATIME));
    atimes[path] = {stx.stx_atime.tv_sec, stx.stx_atime.tv_nsec};
  }
  return atimes;
}

// chosen: two days, more than relatime's one (fs/inode.c:
// relatime_need_update, Linux v7.3-rc7), so that any read of the backing
// moves an access time under relatime as under strictatime.
constexpr int64_t kOldAtimeAgo = int64_t{2} * 24 * 60 * 60;

// Puts the access time of `path` (a symlink's own) two days back (its
// modification time stays), so that a read of it would move it.
absl::Status AgeAtime(std::string_view path) {
  ASSIGN_OR_RETURN(struct timespec now,
                   syscalls::clock_gettime(CLOCK_REALTIME));
  struct timespec times[2] = {
      {.tv_sec = now.tv_sec - kOldAtimeAgo, .tv_nsec = 0},
      {.tv_sec = 0, .tv_nsec = UTIME_OMIT},
  };
  return BackingUtimensat(DirFd::kCwd, path, times, AT_SYMLINK_NOFOLLOW);
}

// A start that recovers after a crash re-reads at once what its recovery
// forgot (dcfs/backing.cc, RereadRecovered): the daemon's own reads, which
// no user asked for, so they move no access time on the backing, a
// directory's, a file's or that of a symlink whose target the cache still
// holds (xfstests generic/003). The backing is a tmpfs
// mounted at `src` with `atime_flag`. That a listing moves an access time on
// that mount at all is checked first, natively, on a directory of its own.
void ARecoveringStartMovesNoAccessTime(const std::string &src,
                                       uint64_t atime_flag) {
  ASSERT_THAT(BackingMount("tmpfs", src, "tmpfs", atime_flag, nullptr), IsOk());
  ASSERT_THAT(Mkdir(src + "/d"), IsOk());
  ASSERT_THAT(Mkdir(src + "/d/e"), IsOk());
  ASSERT_THAT(WriteFile(src + "/d/f", "f"), IsOk());
  ASSERT_THAT(WriteFile(src + "/g", "g"), IsOk());
  ASSERT_THAT(BackingSymlinkat("g", DirFd::kCwd, src + "/s"), IsOk());
  ASSERT_THAT(BackingSymlinkat("f", DirFd::kCwd, src + "/d/s"), IsOk());
  std::string mnt = "/mnt";
  std::string cache = absl::StrCat("/cache/atime-", atime_flag, ".db");
  {
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<DaemonMount> crashed,
        StartDcfsMount({.source = src, .mountpoint = mnt, .cache_db = cache}));
    // Every directory listed through dcfs, then a create in each: the crash
    // leaves their rows dirty, which the next start recovers and re-reads.
    ASSERT_THAT(ListTree(mnt), IsOk());
    ASSERT_THAT(WriteFile(mnt + "/h", "h"), IsOk());
    ASSERT_THAT(WriteFile(mnt + "/d/i", "i"), IsOk());
    ASSERT_THAT(WriteFile(mnt + "/d/e/j", "j"), IsOk());
    ASSERT_THAT(crashed->Crash(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> paths, ListTree(src));
  paths.push_back(src);
  for (const std::string &path : paths) ASSERT_THAT(AgeAtime(path), IsOk());
  std::string control = src + "/control";
  ASSERT_THAT(Mkdir(control), IsOk());
  ASSERT_THAT(AgeAtime(control), IsOk());
  ASSERT_OK_AND_ASSIGN(auto control_before, AtimesOf({control}));
  ASSERT_THAT(ListDirectory(control), IsOk());
  ASSERT_OK_AND_ASSIGN(auto control_after, AtimesOf({control}));
  ASSERT_NE(control_before, control_after)
      << "a listing does not move an access time on this mount";
  ASSERT_OK_AND_ASSIGN(auto before, AtimesOf(paths));

  // Its INFO lines too: the re-read's summary.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount({.source = src,
                                       .mountpoint = mnt,
                                       .cache_db = cache,
                                       .flags = {"stderrthreshold=0"}}));
  ASSERT_OK_AND_ASSIGN(auto after, AtimesOf(paths));
  ASSERT_THAT(again->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, again->Log());
  // The start did recover and re-read, every part of it.
  EXPECT_THAT(log, HasSubstr("the last run did not shut down cleanly"));
  EXPECT_THAT(log, HasSubstr("recovery: re-read "));
  EXPECT_THAT(log, HasSubstr(" 0 parts could not be read"));
  EXPECT_EQ(before, after);
  EXPECT_THAT(BackingUmount2(src, 0), IsOk());
}

class RecoveringStartTest
    : public CrashedDaemonTest,
      public testing::WithParamInterface<bedrock::NamedInput<uint64_t>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RecoveringStartTest, MovesNoAccessTime) {
  ARecoveringStartMovesNoAccessTime(src_, GetParam().input);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, RecoveringStartTest,
    testing::Values(bedrock::NamedInput<uint64_t>{"UnderRelatime", MS_RELATIME},
                    bedrock::NamedInput<uint64_t>{"UnderStrictatime",
                                                  MS_STRICTATIME}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
