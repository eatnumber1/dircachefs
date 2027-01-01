// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs as mount(8), umount(8) and fsck(8) run it: `mount.dcfs SOURCE MOUNTPOINT
// -o OPTIONS`, `umount.fuse.dcfs MOUNTPOINT` and `fsck.dcfs FLAGS SOURCE`, with
// the exit statuses and messages they give, and the daemon that the first
// leaves behind. The source is a disk of its own, so that it can be busy and be
// remounted.
//
// Elsewhere: that the umount helper waits for its daemon
// (crashed_daemon_test.cc), and the same programs under systemd, fstab and
// util-linux's mount (mount_dcfs_systemd_test.cc).
#include <fcntl.h>
#include <sched.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers)
#include <signal.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* and MNT_* macros)
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/mount_programs.h"
#include "test/qemu/guest/reclaim.h"
#include "test/qemu/guest/syslog_receiver.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::ResultOf;
using ::testing::SizeIs;
using ::testing::StartsWith;

constexpr std::string_view kDisk = "/dev/vdb";
constexpr std::string_view kSource = "/tmp/src";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";
constexpr std::string_view kSyslog = "/dev/log";
constexpr uid_t kNobody = 65534;

// The exit statuses of mount(8), umount(8) and fsck(8), "EXIT STATUS".
constexpr int kMountUsage = 1;
constexpr int kMountFailed = 32;
constexpr int kFsckCorrected = 1;
constexpr int kFsckUncorrected = 4;
constexpr int kFsckOperational = 8;
constexpr int kFsckUsage = 16;

// That a call fails with `error`, an errno.
auto FailsWith(int error) {
  return ResultOf(
      "errno", [](const absl::Status &status) { return CarriedErrno(status); },
      error);
}

// Runs dcfs by its name `argv[0]`, in /sbin as it is installed.
absl::StatusOr<Outcome> RunHelper(const std::vector<std::string> &argv,
                                  const ProgramSetting &setting = {}) {
  return RunAs(absl::StrCat("/sbin/", argv.front()), argv, setting);
}

absl::StatusOr<Outcome> MountDcfs(const std::string &options,
                                  std::string_view source = kSource,
                                  std::string_view mountpoint = kMnt) {
  return RunHelper({"mount.dcfs", "-o", options, std::string(source),
                    std::string(mountpoint)});
}

absl::StatusOr<Outcome> UmountHelper(const std::vector<std::string> &args) {
  std::vector<std::string> argv = {"umount.fuse.dcfs"};
  argv.insert(argv.end(), args.begin(), args.end());
  return RunHelper(argv);
}

absl::StatusOr<Outcome> Fsck(const std::vector<std::string> &args) {
  std::vector<std::string> argv = {"fsck.dcfs"};
  argv.insert(argv.end(), args.begin(), args.end());
  return RunHelper(argv);
}

// Unmounts `mountpoint` and returns once `daemon` has exited. The statfs is a
// request queued behind the RELEASE of every file closed before it, which the
// kernel sends in the background: the daemon has served them when it answers
// (test/qemu/guest/destroy_open_file_test.cc).
absl::Status UnmountAndAwait(const Daemon &daemon,
                             std::string_view mountpoint = kMnt) {
  RETURN_IF_ERROR(syscalls::statfs(mountpoint).status());
  RETURN_IF_ERROR(RunCommand({"/bin/umount", std::string(mountpoint)}));
  return AwaitExit(daemon);
}

class MountDcfsTest : public ::testing::Test {
 protected:
  // The names dcfs is installed by (@bedrock//test/qemu:make_guest_image).
  static void SetUpTestSuite() {
    ASSERT_THAT(Mkdir("/sbin"), IsOk());
    for (std::string_view name :
         {"mount.dcfs", "mount.fuse.dcfs", "umount.fuse.dcfs", "umount.fuse",
          "fsck.dcfs"}) {
      ASSERT_THAT(syscalls::symlink(kDcfsBinary, absl::StrCat("/sbin/", name)),
                  IsOk());
    }
    ASSERT_THAT(Mkdir(kSource), IsOk());
    ASSERT_THAT(RunCommand({"/bin/mount", "-t", "fusectl", "fusectl",
                            std::string(kFusectl)}),
                IsOk());
  }

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(syslog_, SyslogReceiver::Start(kSyslog));
    ASSERT_THAT(
        RunCommand({"/bin/mount", std::string(kDisk), std::string(kSource)}),
        IsOk());
    for (std::string_view name : {"0", "1"}) {
      ASSERT_THAT(WriteFile(absl::StrCat(kSource, "/file_", name),
                            absl::StrCat("content ", name)),
                  IsOk());
    }
  }

  // Each test ends its daemons and mounts; after one that failed they are
  // ended here, for the next.
  void TearDown() override {
    ASSERT_OK_AND_ASSIGN(std::vector<Daemon> left, Daemons());
    EXPECT_THAT(left, IsEmpty());
    for (const Daemon &daemon : left) {
      EXPECT_THAT(syscalls::kill(daemon.pid, SIGKILL), IsOk());
      EXPECT_THAT(AwaitExit(daemon), IsOk());
    }
    for (std::string_view path : {kMnt, kSource}) {
      ASSERT_OK_AND_ASSIGN(std::vector<Mount> mounts, MountsAt(path));
      EXPECT_THAT(mounts, SizeIs(path == kSource ? 1 : 0)) << path;
      for (size_t i = 0; i < mounts.size(); ++i) {
        EXPECT_THAT(BackingUmount2(path, MNT_DETACH), IsOk());
      }
    }
    EXPECT_THAT(NothingReclaimed(), IsOk());
    EXPECT_THAT(syscalls::unlink(kSyslog), IsOk());
  }

  // The options of a mount with a cache of the test's own, after `options`.
  static std::string WithCache(std::string_view options = "") {
    return absl::StrCat(options, options.empty() ? "" : ",",
                        "cache_db=", CachePath());
  }

  static std::string CachePath() {
    return absl::StrCat(
        "/cache/",
        ::testing::UnitTest::GetInstance()->current_test_info()->name(), ".db");
  }

  // Checks that nothing is mounted at `mountpoint` and no daemon is left once
  // those that are ending have ended.
  static void ExpectNothingLeft(std::string_view mountpoint = kMnt) {
    ASSERT_OK_AND_ASSIGN(std::vector<Daemon> daemons, Daemons());
    for (const Daemon &daemon : daemons) {
      EXPECT_THAT(AwaitExit(daemon), IsOk());
    }
    EXPECT_THAT(MountsAt(mountpoint), IsOkAndHolds(IsEmpty()));
  }

  // The machine's logger, which a daemon warns about if it is not there.
  std::unique_ptr<SyslogReceiver> absl_nullable syslog_;
};

TEST_F(MountDcfsTest, ACallerWhoIsNotRootIsRefusedWithTheReason) {
  EXPECT_THAT(
      RunHelper({"mount.dcfs", "-o", WithCache(), std::string(kSource),
                 std::string(kMnt)},
                {.credentials =
                     ChildCredentials{.uid = kAliceUid, .gid = kAliceGid}}),
      Exits(kMountUsage, AllOf(HasSubstr("root"), HasSubstr("CAP_SYS_ADMIN"))));
  ExpectNothingLeft();
}

TEST_F(MountDcfsTest, ReadOnlyIsTheMountOfDcfsAlone) {
  ASSERT_THAT(MountDcfs(WithCache("ro")), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(WriteFile(absl::StrCat(kMnt, "/new")), FailsWith(EROFS));
  EXPECT_THAT(MountsAt(kMnt),
              IsOkAndHolds(ElementsAre(
                  Field("options", &Mount::options, Contains("ro")))));
  EXPECT_THAT(WriteFile(absl::StrCat(kSource, "/new")), IsOk());
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
}

// Each mistake is refused with a message that names it, and mounts nothing.
TEST_F(MountDcfsTest, AMistakeIsNamedAndMountsNothing) {
  // An option dcfs does not know, and one of the backing's own.
  EXPECT_THAT(MountDcfs(WithCache("bogus")),
              Exits(kMountUsage, HasSubstr("bogus")));
  ExpectNothingLeft();
  EXPECT_THAT(MountDcfs(WithCache("noatime")),
              Exits(kMountUsage, HasSubstr("noatime")));
  ExpectNothingLeft();
  // It is always on.
  EXPECT_THAT(MountDcfs(WithCache("allow_other")),
              Exits(kMountUsage, AllOf(HasSubstr("always allows other users"),
                                       HasSubstr("remove it"))));
  ExpectNothingLeft();

  std::string file = "/tmp/regular-file";
  ASSERT_THAT(WriteFile(file), IsOk());
  EXPECT_THAT(MountDcfs(WithCache(), kSource, file),
              Exits(kMountUsage, HasSubstr(file)));
  ExpectNothingLeft(file);
  EXPECT_THAT(MountDcfs(WithCache(), "/nonexistent"),
              Exits(kMountFailed, HasSubstr("/nonexistent")));
  ExpectNothingLeft();
}

TEST_F(MountDcfsTest, FakeMountsNothing) {
  EXPECT_THAT(RunHelper({"mount.dcfs", "-f", "-o", WithCache(),
                         std::string(kSource), std::string(kMnt)}),
              Exits(0, ""));
  ExpectNothingLeft();
}

TEST_F(MountDcfsTest, MountRunsItForItsType) {
  ASSERT_THAT(RunCommand({"/bin/mount", "-t", "dcfs", "-o", WithCache(),
                          std::string(kSource), std::string(kMnt)}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(ReadFileToString(absl::StrCat(kMnt, "/file_0")),
              IsOkAndHolds("content 0"));
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
}

TEST_F(MountDcfsTest, ARemountChangesTheMountOfDcfsAlone) {
  std::string file = absl::StrCat(kMnt, "/remounted");
  ASSERT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(MountDcfs("remount,ro"), Exits(0, ""));
  EXPECT_THAT(WriteFile(file), FailsWith(EROFS));
  EXPECT_THAT(WriteFile(absl::StrCat(kSource, "/backing")), IsOk());
  EXPECT_THAT(MountDcfs("remount"), Exits(0, ""));
  EXPECT_THAT(WriteFile(file), IsOk());

  // An option of the backing's own that libmount adds from fstab cannot take
  // effect: it is ignored with a warning.
  EXPECT_THAT(MountDcfs("remount,ro,noatime,nofail"),
              Exits(0, HasSubstr("s noatime")));
  EXPECT_THAT(WriteFile(file), FailsWith(EROFS));
  EXPECT_THAT(MountDcfs("remount,rw"), Exits(0, ""));
  EXPECT_THAT(WriteFile(file), IsOk());

  // What is not a mount of dcfs is not remounted.
  EXPECT_THAT(MountDcfs("remount,ro", kSource, kSource),
              Exits(kMountFailed, Not(IsEmpty())));
  EXPECT_THAT(WriteFile(absl::StrCat(kSource, "/backing")), IsOk());
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
}

// What libmount adds to a helper's options is no mistake.
TEST_F(MountDcfsTest, TheOptionsLibmountAddsAreTaken) {
  ASSERT_THAT(MountDcfs(WithCache("rw,nofail,_netdev,noauto,defaults")),
              Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
}

// The daemon keeps nothing of its caller's: not the output, the directory or
// the session. Its log goes to syslog, and its descriptor 2 is the socket to
// it.
TEST_F(MountDcfsTest, TheDaemonLeavesItsCaller) {
  ASSERT_THAT(MountDcfs(WithCache("stderrthreshold=0")), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  std::string proc = absl::StrCat("/proc/", daemon.pid);
  for (int fd : {STDIN_FILENO, STDOUT_FILENO}) {
    EXPECT_THAT(syscalls::readlink(absl::StrCat(proc, "/fd/", fd)),
                IsOkAndHolds("/dev/null"));
  }
  EXPECT_THAT(syscalls::readlink(absl::StrCat(proc, "/fd/", STDERR_FILENO)),
              IsOkAndHolds(StartsWith("socket:[")));
  EXPECT_THAT(syscalls::readlink(absl::StrCat(proc, "/cwd")),
              IsOkAndHolds("/"));
  ASSERT_OK_AND_ASSIGN(std::string stat,
                       ReadFileToString(absl::StrCat(proc, "/stat")));
  // proc_pid_stat(5): PID (COMM) STATE PPID PGRP SESSION ...
  std::vector<std::string> fields = absl::StrSplit(stat, ' ');
  constexpr size_t kSession = 5;
  ASSERT_GT(fields.size(), kSession);
  EXPECT_EQ(fields[kSession], absl::StrCat(daemon.pid));
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
  EXPECT_THAT(syslog_->Finish(),
              IsOkAndHolds(Contains(
                  AllOf(HasSubstr(absl::StrCat("dcfs[", daemon.pid, "]")),
                        HasSubstr("starting")))));
}

// A daemon that crashes says where: its descriptor 2 is the logger's.
// No proof, and none tried: the kernel's signal ends a whole daemon, and
// another process gets what it wrote.
TEST_F(MountDcfsTest, ACrashOfTheDaemonIsInTheLog) {
  ASSERT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  ASSERT_THAT(syscalls::kill(daemon.pid, SIGSEGV), IsOk());
  EXPECT_THAT(AwaitExit(daemon), IsOk());
  // "*** SIGSEGV received", or a sanitizer's "SEGV on unknown address".
  EXPECT_THAT(syslog_->Finish(), IsOkAndHolds(Contains(HasSubstr("SEGV"))));
  EXPECT_THAT(RunCommand({"/bin/umount", std::string(kMnt)}), IsOk());
}

// One option, stderrthreshold, governs syslog too: by default no INFO line.
TEST_F(MountDcfsTest, SyslogFollowsTheThreshold) {
  ASSERT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
  EXPECT_THAT(syslog_->Finish(),
              IsOkAndHolds(Each(Not(HasSubstr("starting")))));
}

// A start that fails after the fork, here on a database that another process
// writes, is the wrapper's failure.
TEST_F(MountDcfsTest, AFailureOfTheDaemonIsTheWrappersOwn) {
  sqlite3::ConnectionFactory factory = {.path = CachePath(), .vfs_name = ""};
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection writer, factory.Open());
  ASSERT_THAT(writer.Exec("BEGIN IMMEDIATE"), IsOk());
  EXPECT_THAT(MountDcfs(WithCache()), Exits(kMountFailed, HasSubstr("locked")));
  ExpectNothingLeft();
  EXPECT_THAT(writer.Exec("ROLLBACK"), IsOk());
}

// In the foreground dcfs logs to its standard error alone. A SIGTERM ends it
// with status 0 and leaves the mount dead, for an umount (russ, 2026-12-11:
// "Yes, on a signal just leave a dead mount.").
TEST_F(MountDcfsTest, InTheForegroundItStaysAndLeavesADeadMount) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> absl_nonnull mount,
                       StartDcfsMount({.source = std::string(kSource),
                                       .mountpoint = std::string(kMnt),
                                       .cache_db = CachePath(),
                                       .flags = {"stderrthreshold=0"}}));
  EXPECT_THAT(mount->Alive(), IsOk());
  EXPECT_THAT(mount->Log(), IsOkAndHolds(HasSubstr("starting")));
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  EXPECT_THAT(mount->Reap(), IsOkAndHolds(0));
  EXPECT_THAT(syslog_->Finish(), IsOkAndHolds(Each(Not(HasSubstr("dcfs[")))));

  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(ListDirectory(kMnt).status(), FailsWith(ENOTCONN));
  EXPECT_THAT(RunCommand({"/bin/umount", std::string(kMnt)}), IsOk());
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(IsEmpty()));
}

// dcfs reads the source through a clone of its mount without the mounts below
// it (CloneSource): it serves the file that such a mount covers.
TEST_F(MountDcfsTest, AFileMountedBelowTheSourceIsNotServed) {
  std::string covered = absl::StrCat(kSource, "/file_0");
  ASSERT_THAT(RunCommand({"/bin/mount", "-o", "bind",
                          absl::StrCat(kSource, "/file_1"), covered}),
              IsOk());
  EXPECT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  EXPECT_THAT(ReadFileToString(absl::StrCat(kMnt, "/file_0")),
              IsOkAndHolds("content 0"));
  EXPECT_THAT(ReadFileToString(covered), IsOkAndHolds("content 1"));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
  EXPECT_THAT(RunCommand({"/bin/umount", covered}), IsOk());
}

// The mount table names the source as it was written, and shows no mount of
// dcfs's own: its clone is in a namespace of its own. The source's mount stays
// the administrator's: busy, and read-only when they make it so.
TEST_F(MountDcfsTest, TheSourcesMountStaysTheAdministrators) {
  ASSERT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(ElementsAre(AllOf(
                                  Field("type", &Mount::type, "fuse.dcfs"),
                                  Field("source", &Mount::source, kSource)))));
  EXPECT_THAT(MountsAt(kSource), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(BackingUmount2(kSource, 0), FailsWith(EBUSY));

  std::string source = std::string(kSource);
  ASSERT_THAT(RunCommand({"/bin/mount", "-o", "remount,ro", source}), IsOk());
  EXPECT_THAT(WriteFile(absl::StrCat(kMnt, "/after")), FailsWith(EROFS));
  EXPECT_THAT(RunCommand({"/bin/mount", "-o", "remount,rw", source}), IsOk());
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
}

TEST_F(MountDcfsTest, ItMountsOverItsSource) {
  ASSERT_THAT(MountDcfs(WithCache(), kSource, kSource), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(MountsAt(kSource), IsOkAndHolds(SizeIs(2)));
  EXPECT_THAT(ReadFileToString(absl::StrCat(kSource, "/file_1")),
              IsOkAndHolds("content 1"));
  EXPECT_THAT(UnmountAndAwait(daemon, kSource), IsOk());
}

// The daemon goes to "/", which does not change what a relative path means.
TEST_F(MountDcfsTest, RelativePathsAreTheCallers) {
  ASSERT_THAT(Mkdir("/tmp/relative"), IsOk());
  ASSERT_THAT(RunHelper({"mount.dcfs", "-o", "cache_db=relative.db",
                         "../tmp/src", "relative"},
                        {.directory = "/tmp"}),
              Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(ReadFileToString("/tmp/relative/file_0"),
              IsOkAndHolds("content 0"));
  EXPECT_THAT(syscalls::stat("/tmp/relative.db"), IsOk());
  EXPECT_THAT(UnmountAndAwait(daemon, "/tmp/relative"), IsOk());
}

TEST_F(MountDcfsTest, OtherUsersReachTheMount) {
  ASSERT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(
      RunAs("/bin/cat", {"cat", absl::StrCat(kMnt, "/file_0")},
            {.credentials = ChildCredentials{.uid = kNobody, .gid = kNobody}}),
      Exits(0, "content 0"));
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
}

// libmount looks for the helpers by the type in the mount table, fuse.dcfs, or
// by fuse; each says which program it is.
TEST_F(MountDcfsTest, EachNameSaysItsVersion) {
  EXPECT_THAT(RunHelper({"mount.fuse.dcfs", "-V"}),
              Exits(0, StartsWith("mount.dcfs (dcfs ")));
  EXPECT_THAT(RunHelper({"umount.fuse.dcfs", "-V"}),
              Exits(0, StartsWith("umount.fuse.dcfs (dcfs ")));
  EXPECT_THAT(RunHelper({"umount.fuse", "-V"}),
              Exits(0, StartsWith("umount.fuse.dcfs (dcfs ")));
  EXPECT_THAT(RunHelper({"fsck.dcfs", "-V"}),
              Exits(0, StartsWith("fsck.dcfs (dcfs ")));
}

TEST_F(MountDcfsTest, AWrongCommandLineIsShownTheUsage) {
  EXPECT_THAT(RunHelper({"mount.dcfs", "-x"}),
              Exits(kMountUsage, HasSubstr("usage: mount.dcfs")));
  // No mount point, only an option, and two mount points.
  auto umount_usage = Exits(kMountUsage, HasSubstr("usage: umount.fuse.dcfs"));
  EXPECT_THAT(UmountHelper({}), umount_usage);
  EXPECT_THAT(UmountHelper({"-f"}), umount_usage);
  EXPECT_THAT(UmountHelper({std::string(kMnt), "/tmp"}), umount_usage);
  // No device, two devices, and an option without its value.
  auto fsck_usage = Exits(kFsckUsage, HasSubstr("usage: fsck.dcfs"));
  EXPECT_THAT(Fsck({}), fsck_usage);
  EXPECT_THAT(Fsck({"/dev/a", "/dev/b"}), fsck_usage);
  EXPECT_THAT(Fsck({"-o"}), fsck_usage);
}

// A copy of the mount in another mount namespace keeps its superblock: the
// helper returns with the daemon alive, which ends with the namespace.
TEST_F(MountDcfsTest, ACopyInAnotherNamespaceKeepsTheDaemon) {
  ASSERT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  ASSERT_OK_AND_ASSIGN(auto sockets,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(pid_t holder, syscalls::fork());
  if (holder == 0) {
    // Says when it has the namespace, and keeps it until the test's end of the
    // socket closes.
    sockets.first = FileDescriptor();
    char byte = 0;
    bool held = syscalls::unshare(CLONE_NEWNS).ok() &&
                BackingWrite(sockets.second, "x", 1).ok() &&
                BackingRead(sockets.second, &byte, 1).ok();
    syscalls::_exit(held ? 0 : kExitSetupFailed);
  }
  sockets.second = FileDescriptor();
  char byte = 0;
  EXPECT_THAT(BackingRead(sockets.first, &byte, 1), IsOkAndHolds(1U));

  EXPECT_THAT(UmountHelper({std::string(kMnt)}), Exits(0, ""));
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Runs(daemon), IsOkAndHolds(true));
  sockets.first = FileDescriptor();
  int status = -1;
  EXPECT_THAT(syscalls::waitpid(holder, &status, 0), IsOk());
  EXPECT_EQ(status, 0);
  EXPECT_THAT(AwaitExit(daemon), IsOk());
}

// A busy mount: the helper fails with umount's own status and message; with -r
// it is remounted read-only, and with -l detached, and neither waits for the
// daemon, which ends when the last user lets go.
TEST_F(MountDcfsTest, ABusyMountIsLeftOrDetachedAtOnce) {
  std::string mnt = std::string(kMnt);
  ASSERT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  ASSERT_OK_AND_ASSIGN(FileDescriptor user,
                       syscalls::open(mnt, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(Outcome native, RunAs("/bin/umount", {"umount", mnt}));
  ASSERT_NE(native.status, 0);
  EXPECT_THAT(UmountHelper({mnt}), Exits(native.status, HasSubstr("busy")));
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(Runs(daemon), IsOkAndHolds(true));

  EXPECT_THAT(UmountHelper({"-r", mnt}), Exits(0, testing::_));
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(Runs(daemon), IsOkAndHolds(true));

  EXPECT_THAT(UmountHelper({"-l", mnt}), Exits(0, ""));
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Runs(daemon), IsOkAndHolds(true));
  user = FileDescriptor();
  EXPECT_THAT(AwaitExit(daemon), IsOk());
}

TEST_F(MountDcfsTest, ForceUnmounts) {
  ASSERT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  EXPECT_THAT(UmountHelper({"-f", std::string(kMnt)}), Exits(0, ""));
  ExpectNothingLeft();
}

// umount(8) runs the helper named umount.fuse for every FUSE mount: another
// filesystem is just unmounted, with umount's options and status.
TEST_F(MountDcfsTest, WhatIsNotOfDcfsIsJustUnmounted) {
  std::string other = "/tmp/other";
  ASSERT_THAT(Mkdir(other), IsOk());
  ASSERT_THAT(RunCommand({"/bin/mount", "-t", "tmpfs", "tmpfs", other}),
              IsOk());
  EXPECT_THAT(RunHelper({"umount.fuse", "-n", other}), Exits(0, ""));
  EXPECT_THAT(MountsAt(other), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(UmountHelper({other}), Exits(Not(0), testing::_));
}

// fsck.dcfs has no device to check: it checks the cache, and makes none.
TEST_F(MountDcfsTest, FsckChecksTheCacheAndMakesNone) {
  std::string source = std::string(kSource);
  EXPECT_THAT(Fsck({"-n", "-o", WithCache(), source}),
              Exits(0, HasSubstr("no device to check")));
  EXPECT_THAT(syscalls::stat(CachePath()).status(), FailsWith(ENOENT));

  constexpr size_t kGarbageBytes = 8192;
  ASSERT_THAT(WriteFile(CachePath(), std::string(kGarbageBytes, 'x')), IsOk());
  EXPECT_THAT(Fsck({"-n", "-o", WithCache(), source}),
              Exits(kFsckUncorrected, HasSubstr("is corrupt")));
  EXPECT_THAT(syscalls::stat(CachePath()), IsOk());
  EXPECT_THAT(Fsck({"-y", "-o", WithCache(), source}),
              Exits(kFsckCorrected, HasSubstr("starts cold")));
  EXPECT_THAT(syscalls::stat(CachePath()).status(), FailsWith(ENOENT));
}

TEST_F(MountDcfsTest, FsckLeavesTheCacheOfARunningDaemon) {
  std::string source = std::string(kSource);
  ASSERT_THAT(MountDcfs(WithCache()), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(Fsck({"-y", "-o", WithCache(), source}),
              Exits(kFsckOperational, HasSubstr("in use by a running dcfs")));
  EXPECT_THAT(syscalls::stat(CachePath()), IsOk());
  EXPECT_THAT(Runs(daemon), IsOkAndHolds(true));
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
  EXPECT_THAT(Fsck({"-n", "-o", WithCache(), source}),
              Exits(0, HasSubstr(": clean")));
}

// Without -o it looks for the options in fstab, by findmnt, which is not here.
TEST_F(MountDcfsTest, FsckNeedsTheMountsOptions) {
  EXPECT_THAT(Fsck({"-n", "/dev/nowhere"}),
              Exits(kFsckOperational, HasSubstr("fstab")));
  EXPECT_THAT(Fsck({"-n", "-o", "ro", std::string(kSource)}),
              Exits(kFsckOperational, HasSubstr("cache_db")));
}

// No proof: tried crux-llvm, which cannot run a live FUSE mount or the Linux
// VFS creating a cache database through a dangling symlink.
// Through a dangling symlink whose target directory exists, the daemon starts
// cold (putting the database and mark beside the target) and fsck --with-source
// checks the cache through the link.
TEST_F(MountDcfsTest, DaemonStartsColdThroughDanglingLinkAndFsckWithSource) {
  std::string real_dir = "/tmp/fsck_symlink_real";
  ASSERT_THAT(Mkdir(real_dir), IsOk());
  std::string target = absl::StrCat(real_dir, "/target.db");
  std::string link = "/tmp/fsck_symlink.db";
  ASSERT_THAT(syscalls::symlink(target, link), IsOk());
  std::string opt = absl::StrCat("cache_db=", link);
  std::string source = std::string(kSource);

  ASSERT_THAT(MountDcfs(opt), Exits(0, ""));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(ReadFileToString(absl::StrCat(kMnt, "/file_0")),
              IsOkAndHolds("content 0"));
  EXPECT_THAT(UnmountAndAwait(daemon), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat link_st,
                       BackingFstatat(DirFd::kCwd, link, AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISLNK(link_st.st_mode));
  EXPECT_THAT(syscalls::stat(target), IsOk());
  EXPECT_THAT(syscalls::stat(absl::StrCat(target, "-recorded")), IsOk());
  EXPECT_THAT(syscalls::stat(absl::StrCat(link, "-recorded")).status(),
              FailsWith(ENOENT));
  EXPECT_THAT(
      Fsck({"-n", "--with-source", "-o", opt, source}),
      Exits(0, AllOf(HasSubstr(link), HasSubstr(target), HasSubstr(": clean"),
                     HasSubstr("0 differences"))));
}

// No proof, and none tried: exercises Linux openat(O_PATH) succeeding where
// glibc realpath(3) fails with ENAMETOOLONG past PATH_MAX in mount.dcfs.
TEST_F(MountDcfsTest, AnUnresolvableMountPointFailsBeforeFork) {
  constexpr size_t kSegmentBytes = 200;
  constexpr size_t kHalfDepth = 11;  // 2200 bytes per half (> PATH_MAX total)
  constexpr mode_t kDirMode = 0755;
  std::string base = "/tmp/too_long";
  ASSERT_THAT(Mkdir(base), IsOk());
  std::string segment(kSegmentBytes, 'a');
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      BackingOpenat(DirFd::kCwd, base, O_RDONLY | O_DIRECTORY));
  std::string first_half = base;
  for (size_t i = 0; i < kHalfDepth; ++i) {
    ASSERT_THAT(BackingMkdirat(dir, segment, kDirMode), IsOk());
    ASSERT_OK_AND_ASSIGN(dir,
                         BackingOpenat(dir, segment, O_RDONLY | O_DIRECTORY));
    absl::StrAppend(&first_half, "/", segment);
  }
  std::string second_half;
  for (size_t i = 0; i < kHalfDepth; ++i) {
    ASSERT_THAT(BackingMkdirat(dir, segment, kDirMode), IsOk());
    ASSERT_OK_AND_ASSIGN(dir,
                         BackingOpenat(dir, segment, O_RDONLY | O_DIRECTORY));
    if (!second_half.empty()) second_half.push_back('/');
    second_half.append(segment);
  }
  ASSERT_THAT(syscalls::symlink(first_half, absl::StrCat(base, "/l1")), IsOk());
  ASSERT_THAT(syscalls::symlink(second_half, absl::StrCat(first_half, "/l2")),
              IsOk());
  std::string mountpoint = absl::StrCat(base, "/l1/l2");
  EXPECT_THAT(MountDcfs(WithCache(), kSource, mountpoint),
              Exits(kMountFailed, AllOf(HasSubstr("realpath("),
                                        HasSubstr("File name too long"))));
  ExpectNothingLeft(mountpoint);
  EXPECT_THAT(syscalls::stat(CachePath()).status(), FailsWith(ENOENT));
}

}  // namespace
}  // namespace dcfs
