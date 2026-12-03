// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The umount helper (umount.fuse.dcfs) with real daemons (docs/design.md,
// "Unmount"): it returns only once the cache database of the mount it
// unmounted is free, also when the daemon was killed; it says nothing on
// success unless run with -v; it waits for that mount's database only; and a
// database under the mount does not keep the mount busy.
//
// The first test makes the gap between a dying daemon's lock releases last:
// before the kill it copies the daemon's descriptors of its cache database
// with pidfd_getfd(2), so after the daemon has exited the database is still
// locked (kernel_facts_test, "FlockFactsTest"). The helper, run with -v, must
// not return until the test lets the copies go, on the helper's "waiting"
// line. Nothing is timed: lines, exits and the mount table are the events.
#include <fcntl.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/fd.h"
#include "dcfs/instance_lock.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/proc_file.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Each;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";
// The helper's -v line before it waits for a cache database a dcfs process
// still holds.
constexpr std::string_view kWaiting = "waiting for the cache database";

// fusectl, from which the helper learns that the unmount ended the mount's
// superblock: without it the helper never waits (docs/design.md, "Unmount").
absl::Status MountFusectl() {
  ASSIGN_OR_RETURN(std::string mountinfo,
                   testonly::ReadFileToString("/proc/self/mountinfo"));
  if (absl::StrContains(mountinfo, absl::StrCat(" ", kFusectl, " "))) {
    return absl::OkStatus();
  }
  return testonly::RunCommand(
      {"/bin/mount", "-t", "fusectl", "fusectl", std::string(kFusectl)});
}

// Copies of every descriptor process `pid` (`pidfd`) has open on the file at
// `path`.
absl::StatusOr<std::vector<FileDescriptor>> CopyDescriptorsOn(
    pid_t pid, const FileDescriptor &pidfd, std::string_view path) {
  ASSIGN_OR_RETURN(std::vector<int> fds, testonly::DescriptorsOn(pid, path));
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
    syscalls::execv(kDcfsBinary, argv).IgnoreError();
    syscalls::_exit(kExitExecFailed);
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
      ::testing::UnitTest::GetInstance()->current_test_info()->name());
};

TEST_F(CrashedDaemonTest, TheHelperReturnsOnlyOnceTheCacheDatabaseIsFree) {
  std::string mnt = "/mnt";
  std::string cache = "/cache/crashed.db";
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> crashed,
      DcfsMount::Start({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  ASSERT_OK_AND_ASSIGN(pid_t daemon, crashed->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(daemon));
  ASSERT_OK_AND_ASSIGN(std::vector<FileDescriptor> copies,
                       CopyDescriptorsOn(daemon, pidfd, cache));
  ASSERT_THAT(crashed->Kill(), IsOk());
  // Readable once the daemon has exited, every file of its own closed. It is
  // not reaped until the helper is done: a zombie keeps its pid and start time,
  // as a daemon still dying does, and the lock the copies keep is the one it
  // took (/proc/locks names it).
  ASSERT_THAT(syscalls::poll(pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
  ASSERT_THAT(CacheIsFree(cache), IsOkAndHolds(false))
      << "the copies of the dead daemon's descriptors keep its lock";

  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(mnt, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadUntil(helper.stderr_read, kWaiting));
  // Its standard error ended without the line: the helper has exited, with the
  // cache database locked.
  EXPECT_THAT(said, HasSubstr(kWaiting))
      << "the umount helper returned while the dead daemon's cache database "
         "was still locked";
  // And it has not returned after saying it.
  EXPECT_THAT(syscalls::waitid(helper.pid, WEXITED | WNOHANG | WNOWAIT),
              IsOkAndHolds(Field(&syscalls::WaitIdResult::pid, 0)))
      << "the helper said it waits, then returned";

  copies.clear();
  EXPECT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  ASSERT_THAT(crashed->Reap(), IsOk());
  EXPECT_THAT(CacheIsFree(cache), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> again,
      DcfsMount::Start({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  EXPECT_THAT(again->Unmount(), IsOk());
}

// umount(8) says nothing on success, and neither does its helper without -v,
// even when it waits. The test holds the database past the daemon's exit, so
// that the helper most likely finds it held; whether it does or not, nothing
// may be written.
TEST_F(CrashedDaemonTest, AHealthyUnmountWritesNothingWithoutV) {
  std::string mnt = "/mnt";
  std::string cache = "/cache/quiet.db";
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::Start({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
  ASSERT_OK_AND_ASSIGN(std::vector<FileDescriptor> copies,
                       CopyDescriptorsOn(pid, pidfd, cache));
  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(mnt));
  ASSERT_THAT(syscalls::poll(pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
  copies.clear();
  ASSERT_OK_AND_ASSIGN(std::string said, testonly::ReadAll(helper.stderr_read));
  // A failed unmount leaves the daemon serving: the mount's destructor ends it.
  ASSERT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  EXPECT_EQ(said, "");
  ASSERT_OK_AND_ASSIGN(int daemon_status, daemon->Reap());
  EXPECT_EQ(WIFEXITED(daemon_status) ? WEXITSTATUS(daemon_status) : -1, 0);
}

// With -v the helper says what it unmounts, where it found the connection and
// that the cache database is free, each line as umount(8)'s own read: the
// program's name, no log prefix.
TEST_F(CrashedDaemonTest, UnderVTheHelperSaysWhatItDoes) {
  std::string mnt = "/mnt";
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> daemon,
                       DcfsMount::Start({.source = src_,
                                         .mountpoint = mnt,
                                         .cache_db = "/cache/verbose.db"}));
  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(mnt, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string said, testonly::ReadAll(helper.stderr_read));
  ASSERT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  ASSERT_OK_AND_ASSIGN(int daemon_status, daemon->Reap());
  EXPECT_EQ(WIFEXITED(daemon_status) ? WEXITSTATUS(daemon_status) : -1, 0);
  std::vector<std::string> lines =
      absl::StrSplit(said, '\n', absl::SkipEmpty());
  EXPECT_THAT(lines, Each(StartsWith("umount.fuse.dcfs: "))) << said;
  EXPECT_THAT(said, HasSubstr("umount.fuse.dcfs: unmounting /mnt"));
  EXPECT_THAT(said,
              HasSubstr("its FUSE connection is /sys/fs/fuse/connections/"));
  EXPECT_THAT(said, HasSubstr("is free; returning"));
}

// The daemon removes its links and its lock file just before it lets go of its
// cache database, the lock the helper waits on: when the helper has returned,
// nothing of the daemon is left in /run/dcfs.
TEST_F(CrashedDaemonTest, AHealthyUnmountLeavesNoFilesOfTheDaemon) {
  std::string mnt = "/mnt";
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::Start(
          {.source = src_, .mountpoint = mnt, .cache_db = "/cache/files.db"}));
  ASSERT_OK_AND_ASSIGN(std::string mountinfo, ReadMountinfo());
  std::optional<std::string> device = MountDeviceOfFuseDcfs(mountinfo, mnt);
  if (!device.has_value()) FAIL() << mountinfo;
  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(mnt));
  ASSERT_OK_AND_ASSIGN(std::string said, testonly::ReadAll(helper.stderr_read));
  ASSERT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  EXPECT_THAT(syscalls::stat(DaemonLockPath(*device)),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(syscalls::readlink(DaemonCacheLinkPath(*device)),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(syscalls::readlink(DaemonOwnerLinkPath(*device)),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(daemon->Reap(), IsOk());
}

// A killed daemon leaves its link to its cache database behind. When another
// daemon takes that database, the link is stale: unmounting the dead mount
// waits for nothing, not for the daemon that now has the database.
TEST_F(CrashedDaemonTest, TheHelperDoesNotWaitForAnotherMountOfTheDatabase) {
  std::string dead_mnt = "/mnt";
  std::string live_mnt = "/mnt_again";
  std::string cache = "/cache/shared.db";
  ASSERT_THAT(Mkdir(live_mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> dead,
      DcfsMount::Start(
          {.source = src_, .mountpoint = dead_mnt, .cache_db = cache}));
  ASSERT_THAT(dead->Kill(), IsOk());
  ASSERT_THAT(dead->Reap(), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> live,
      DcfsMount::Start(
          {.source = src_, .mountpoint = live_mnt, .cache_db = cache}));

  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(dead_mnt, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string said,
                       ReadUntil(helper.stderr_read, kWaiting));
  EXPECT_THAT(said, Not(HasSubstr(kWaiting)))
      << "the helper of the dead mount waits for the live one's daemon";
  if (absl::StrContains(said, kWaiting)) {
    ASSERT_THAT(syscalls::kill(helper.pid, SIGKILL), IsOk());
  }
  EXPECT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  EXPECT_THAT(live->Unmount(), IsOk());
}

// A bind mount keeps the mount's superblock, and its daemon, when the other
// copy is unmounted: that helper does not wait. The helper of the copy that
// ends the superblock does, until the daemon has let go of its cache database.
TEST_F(CrashedDaemonTest, TheHelperWaitsOnlyWhenTheUnmountEndsTheMount) {
  std::string mnt = "/mnt";
  std::string copy = "/mnt_copy";
  std::string cache = "/cache/copies.db";
  ASSERT_THAT(Mkdir(copy), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::Start({.source = src_, .mountpoint = mnt, .cache_db = cache}));
  ASSERT_THAT(testonly::RunCommand({"/bin/mount", "--bind", mnt, copy}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
  ASSERT_OK_AND_ASSIGN(std::vector<FileDescriptor> copies,
                       CopyDescriptorsOn(pid, pidfd, cache));

  ASSERT_OK_AND_ASSIGN(Helper first, StartHelper(mnt, {"-v"}));
  ASSERT_OK_AND_ASSIGN(std::string first_said,
                       testonly::ReadAll(first.stderr_read));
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

// A cache database under the very mount being unmounted (here dcfs is mounted
// over its source, and the database is in the source): the helper must not
// hold it open across the unmount, which would make the mount busy.
TEST_F(CrashedDaemonTest, ACacheUnderTheMountDoesNotKeepItBusy) {
  std::string dir = absl::StrCat(TestTmp(), "/over");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::Start(
          {.source = dir, .mountpoint = dir, .cache_db = dir + "/cache.db"}));
  ASSERT_OK_AND_ASSIGN(Helper helper, StartHelper(dir));
  ASSERT_OK_AND_ASSIGN(std::string said, testonly::ReadAll(helper.stderr_read));
  ASSERT_THAT(HelperExit(helper.pid), IsOkAndHolds(0)) << said;
  ASSERT_OK_AND_ASSIGN(int daemon_status, daemon->Reap());
  EXPECT_EQ(WIFEXITED(daemon_status) ? WEXITSTATUS(daemon_status) : -1, 0);
}

}  // namespace
}  // namespace dcfs
