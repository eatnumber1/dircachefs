// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The umount helper run between a daemon's mount and the moment it serves,
// before and after its lock file in /run/dcfs has the mount's device's name
// (russ, 2026-12-11, "Option 1": what can fail is done before the mount, and
// after it the lock file is only renamed). The daemon is
// //dcfs:main_static_hold (dcfs/testonly/hold_hooks.cc): armed, it stops
// before each backing rename (the lock file's) and, with `after_rename`, after
// it too, and says so on a FIFO. Held before its lock file is at the name, the
// helper finds nothing and does not wait; held after, it waits for the daemon
// whose lock file it is to exit. Released, the daemon finds its connection
// gone, removes its lock file and fails, and the mount wrapper says so. A
// wrapper that ends before a hold fails the test (a pidfd of it is polled
// with the FIFO): no timed wait.

#include <fcntl.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/testonly/cache_rows.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header
#include <stdlib.h>

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";

// The names in /run/dcfs.
std::vector<std::string> LockDirNames() {
  absl::StatusOr<std::vector<std::string>> names =
      ListDirectory(kDaemonLockDir);
  return names.value_or(std::vector<std::string>());
}

// fusectl, which the helper needs to tell whether its unmount ended the
// mount (it looks for the daemon's files only then).
absl::Status MountFusectl() {
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  if (absl::StrContains(mountinfo, absl::StrCat(" ", kFusectl, " "))) {
    return absl::OkStatus();
  }
  return BackingMount("fusectl", kFusectl, "fusectl", 0, nullptr);
}

// A daemon started armed in the hold directory `name`, with the mount
// wrapper, which waits for its report, in a child: its wait status and
// output come back on a file.
class HeldStart {
 public:
  // `after_rename`: hold after each rename too.
  absl::Status Start(std::string_view name, bool after_rename = false,
                     std::string_view source = "",
                     std::string_view mountpoint = kMnt) {
    hold_dir_ = absl::StrCat("/tmp/", name);
    RETURN_IF_ERROR(MountFusectl());
    RETURN_IF_ERROR(Mkdir(hold_dir_));
    constexpr mode_t kFifoMode = 0600;
    for (std::string_view leaf : {"event", "gate"}) {
      RETURN_IF_ERROR(
          BackingMknodat(DirFd::kCwd, File(leaf), S_IFIFO | kFifoMode, 0));
    }
    // O_RDWR: neither open waits for the daemon.
    ASSIGN_OR_RETURN(event_, BackingOpenat(DirFd::kCwd, File("event"), O_RDWR));
    ASSIGN_OR_RETURN(gate_, BackingOpenat(DirFd::kCwd, File("gate"), O_RDWR));
    // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has no other thread
    if (::setenv("DCFS_HOLD_DIR", hold_dir_.c_str(), 1) != 0) {
      return absl::InternalError("setenv DCFS_HOLD_DIR");
    }
    RETURN_IF_ERROR(WriteFile(File("armed")));
    if (after_rename) RETURN_IF_ERROR(WriteFile(File("after_rename")));
    std::string src(source);
    if (src.empty()) {
      src = absl::StrCat(TestTmp(), "/", name, "_src");
      RETURN_IF_ERROR(Mkdir(src));
    }
    wrapper_out_ = absl::StrCat(TestTmp(), "/", name, "_wrapper.out");
    ASSIGN_OR_RETURN(wrapper_, syscalls::fork());
    if (wrapper_ == 0) {
      std::vector<std::string> argv = {
          "mount.dcfs", "-o",
          absl::StrCat("dcfs.cache_db=/cache/", name, ".db"), src,
          std::string(mountpoint)};
      absl::StatusOr<ProgramRun> run =
          RunProgram(kDcfsBinary, argv, Capture::kOutput);
      std::string said = run.ok()
                             ? absl::StrCat(run->wait_status, "\n", run->output)
                             : absl::StrCat("-1\n", run.status().ToString());
      syscalls::_exit(WriteFile(wrapper_out_, said).ok() ? 0 : 1);
    }
    ASSIGN_OR_RETURN(wrapper_done_, syscalls::pidfd_open(wrapper_));
    return absl::OkStatus();
  }

  // Waits until the daemon stops at its next rename, before it ('R') or after
  // it ('r'), as `expected`; an error if the wrapper ends first.
  absl::Status AtRename(char expected = 'R') {
    std::array<syscalls::PollEntry, 2> wait = {
        syscalls::PollEntry{.fd = event_, .events = POLLIN},
        syscalls::PollEntry{.fd = wrapper_done_, .events = POLLIN}};
    RETURN_IF_ERROR(syscalls::poll(wait, absl::InfiniteDuration()).status());
    if ((wait[0].revents & POLLIN) == 0) {
      return absl::FailedPreconditionError(absl::StrCat(
          "the mount wrapper ended before the daemon stopped at a rename: ",
          ReadFileToString(wrapper_out_).value_or("")));
    }
    char reported = 0;
    RETURN_IF_ERROR(BackingRead(event_, &reported, 1).status());
    if (reported != expected) {
      return absl::InternalError(
          absl::StrCat("held at '", std::string_view(&reported, 1), "'"));
    }
    return absl::OkStatus();
  }

  // Lets the daemon go on from its hold, armed or not.
  absl::Status Release(bool stay_armed) {
    if (!stay_armed) {
      RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, File("armed"), 0));
    }
    char go = 'g';
    return BackingWrite(gate_, &go, 1).status();
  }

  // The child that runs the mount wrapper.
  pid_t runner() const { return wrapper_; }

  // The wrapper's wait status and output, once it has exited.
  absl::StatusOr<std::string> Said() {
    int wait_status = -1;
    RETURN_IF_ERROR(syscalls::waitpid(wrapper_, &wait_status, 0).status());
    if (wait_status != 0) {
      return absl::InternalError("the wrapper's child failed");
    }
    return ReadFileToString(wrapper_out_);
  }

 private:
  std::string File(std::string_view leaf) const {
    return absl::StrCat(hold_dir_, "/", leaf);
  }

  std::string hold_dir_;
  FileDescriptor event_;
  FileDescriptor gate_;
  std::string wrapper_out_;
  pid_t wrapper_ = 0;
  FileDescriptor wrapper_done_;
};

// The device of the dcfs mount at /mnt; nullopt if there is none, an error if
// mountinfo cannot be read (which says nothing of any mount).
absl::StatusOr<std::optional<std::string>> DeviceAtMnt() {
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  return MountDeviceOfFuseDcfs(mountinfo, kMnt);
}

TEST(StartupWindowTest, TheHelperBeforeTheLockFileIsInPlaceDoesNotWait) {
  HeldStart start;
  ASSERT_THAT(start.Start("before"), IsOk());
  // Mounted, and stopped before its lock file has the device's name: its
  // files are under its own pending names only.
  ASSERT_THAT(start.AtRename(), IsOk());
  LOG(INFO) << "the daemon stopped at its first rename; unmounting";
  ASSERT_OK_AND_ASSIGN(std::optional<std::string> found, DeviceAtMnt());
  if (!found.has_value()) FAIL() << "no dcfs mount at /mnt";
  const std::string &device = *found;
  std::vector<std::string> pending = LockDirNames();
  EXPECT_THAT(pending, testing::Contains(testing::StartsWith("pending-")));
  EXPECT_THAT(pending, testing::Each(testing::StartsWith("pending-")));

  // The helper: no lock file for the device, so it does not wait.
  std::vector<std::string> helper = {"umount.fuse.dcfs", "-v",
                                     std::string(kMnt)};
  ASSERT_OK_AND_ASSIGN(ProgramRun unmounted,
                       RunProgram(kDcfsBinary, helper, Capture::kOutput));
  EXPECT_EQ(unmounted.wait_status, 0) << unmounted.output;
  EXPECT_THAT(unmounted.output,
              HasSubstr(absl::StrCat(
                  "no daemon's lock file is at device ", device,
                  " (its daemon has shut down, or is still starting): not "
                  "waiting")));
  EXPECT_THAT(DeviceAtMnt(), absl_testing::IsOkAndHolds(std::nullopt));

  // Released, unarmed: the daemon finds its connection gone and fails; the
  // wrapper says so. Nothing of it is left in /run/dcfs.
  ASSERT_THAT(start.Release(/*stay_armed=*/false), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string said, start.Said());
  EXPECT_THAT(said, Not(testing::StartsWith("0\n"))) << said;
  EXPECT_THAT(LockDirNames(), IsEmpty());
}

// Held once its lock file is at the device's name, before it serves: the
// helper waits for the daemon whose lock file it is to exit, which is when it
// runs no more code and, on this orderly exit, has let go of its database
// (formal/instance.tla, MakerStopped and OwnerReleased).
TEST(StartupWindowTest, TheHelperAfterTheLockFileIsInPlaceWaitsForItsMaker) {
  HeldStart start;
  ASSERT_THAT(start.Start("after", /*after_rename=*/true), IsOk());
  ASSERT_THAT(start.AtRename('R'), IsOk());
  ASSERT_THAT(start.Release(/*stay_armed=*/true), IsOk());
  ASSERT_THAT(start.AtRename('r'), IsOk());
  LOG(INFO) << "the daemon stopped after its lock file's rename; unmounting";
  ASSERT_OK_AND_ASSIGN(std::optional<std::string> found, DeviceAtMnt());
  if (!found.has_value()) FAIL() << "no dcfs mount at /mnt";
  const std::string &device = *found;
  EXPECT_THAT(syscalls::stat(DaemonLockPath(device)), IsOk());

  ASSERT_OK_AND_ASSIGN(auto stderr_pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[ours, helpers] = stderr_pair;
  // The helper's exit when its setup in the child fails, and when exec does.
  constexpr int kSetupFailed = 126;
  constexpr int kExecFailed = 127;
  std::vector<std::string> argv = {"umount.fuse.dcfs", std::string(kMnt), "-v"};
  ASSERT_OK_AND_ASSIGN(pid_t helper, syscalls::fork());
  if (helper == 0) {
    if (!syscalls::dup2(helpers, STDERR_FILENO).ok()) {
      syscalls::_exit(kSetupFailed);
    }
    syscalls::execv(kDcfsBinary, argv).IgnoreError();
    syscalls::_exit(kExecFailed);
  }
  ASSERT_THAT(helpers.Close(), IsOk());
  // What it says until it waits, or until it ends (the code before this
  // change returned at once).
  std::string said;
  constexpr std::string_view kWaiting =
      "waiting for the daemon its lock file names to exit";
  // chosen: the size of one read; the loop reads until the line or the end.
  constexpr size_t kReadBytes = 256;
  std::array<char, kReadBytes> buf{};
  while (!absl::StrContains(said, kWaiting)) {
    ASSERT_OK_AND_ASSIGN(size_t n, BackingRead(ours, buf.data(), buf.size()));
    if (n == 0) break;
    said.append(buf.data(), n);
  }
  ASSERT_THAT(said, HasSubstr(kWaiting));

  // Released: the daemon finds its connection gone, shuts down and exits;
  // only then does the helper return.
  ASSERT_THAT(start.Release(/*stay_armed=*/false), IsOk());
  int helper_status = -1;
  ASSERT_THAT(syscalls::waitpid(helper, &helper_status, 0), IsOk());
  EXPECT_EQ(helper_status, 0) << said;
  ASSERT_OK_AND_ASSIGN(std::string wrapper_said, start.Said());
  EXPECT_THAT(wrapper_said, Not(testing::StartsWith("0\n"))) << wrapper_said;
  EXPECT_THAT(LockDirNames(), IsEmpty());
}

// A start that cannot mount its own fusectl (hold_hooks.cc's fail_fsopen:
// fsopen fails with EPERM, as without CAP_SYS_ADMIN) refuses to start
// (russ, 2026-12-19, row F1630: "We should fail to start if fusectl is not
// mounted"): the wrapper exits non-zero naming the call and its errno, and
// nothing is mounted or left in /run/dcfs.
TEST(StartupWindowTest, AStartThatCannotMountFusectlRefusesAndLeavesNothing) {
  std::string hold_dir = "/tmp/no_fusectl";
  ASSERT_THAT(Mkdir(hold_dir), IsOk());
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has no other thread
  ASSERT_EQ(::setenv("DCFS_HOLD_DIR", hold_dir.c_str(), 1), 0);
  std::string fail = absl::StrCat(hold_dir, "/fail_fsopen");
  ASSERT_THAT(WriteFile(fail), IsOk());
  std::string src = absl::StrCat(TestTmp(), "/no_fusectl_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string before, ReadMountinfo());

  std::vector<std::string> argv = {"mount.dcfs", "-o",
                                   "dcfs.cache_db=/cache/no_fusectl.db", src,
                                   std::string(kMnt)};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram(kDcfsBinary, argv, Capture::kOutput));
  EXPECT_NE(run.wait_status, 0) << run.output;
  EXPECT_THAT(run.output, HasSubstr("fsopen(fusectl)")) << run.output;
  EXPECT_THAT(run.output, HasSubstr("EPERM")) << run.output;
  EXPECT_THAT(run.output, HasSubstr("mounts fusectl for itself")) << run.output;
  EXPECT_THAT(ReadMountinfo(), absl_testing::IsOkAndHolds(before));
  EXPECT_THAT(LockDirNames(), IsEmpty());
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, fail, 0), IsOk());
}

// A start that cannot say which mount of the backing it serves
// (fail_mount_id), and one whose cache has lost its dirty table, so that its
// recovery fails (Startup), over a cache an earlier run left: each refuses
// to start, says why and leaves nothing mounted. The start after the first
// serves.
TEST(StartupWindowTest, AStartThatFailsAtItsRecoveryRefusesAndLeavesNothing) {
  std::string hold_dir = "/tmp/failed_start";
  std::string cache = "/cache/failed_start.db";
  ASSERT_THAT(Mkdir(hold_dir), IsOk());
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has no other thread
  ASSERT_EQ(::setenv("DCFS_HOLD_DIR", hold_dir.c_str(), 1), 0);
  std::string src = absl::StrCat(TestTmp(), "/failed_start_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  MountSpec spec = {
      .source = src, .mountpoint = std::string(kMnt), .cache_db = cache};
  auto serves = [&] {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> run,
                         DcfsMount::Start(spec));
    EXPECT_THAT(run->Unmount(), IsOk());
  };
  auto refuses = [&](std::string_view why) {
    ASSERT_OK_AND_ASSIGN(std::string before, ReadMountinfo());
    std::vector<std::string> argv = {"mount.dcfs", "-o",
                                     absl::StrCat("dcfs.cache_db=", cache), src,
                                     std::string(kMnt)};
    ASSERT_OK_AND_ASSIGN(ProgramRun run,
                         RunProgram(kDcfsBinary, argv, Capture::kOutput));
    EXPECT_NE(run.wait_status, 0) << run.output;
    EXPECT_THAT(run.output, HasSubstr(why));
    EXPECT_THAT(ReadMountinfo(), absl_testing::IsOkAndHolds(before));
    EXPECT_THAT(LockDirNames(), IsEmpty());
  };
  serves();
  std::string armed = absl::StrCat(hold_dir, "/fail_mount_id");
  ASSERT_THAT(WriteFile(armed), IsOk());
  refuses("hold_hooks: fail_mount_id");
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, armed, 0), IsOk());
  serves();
  ASSERT_THAT(ExecOnCache(cache, "DROP TABLE dirty"), IsOk());
  refuses("no such table");
}

// Where syslog daemons take messages (syslog(3)'s _PATH_LOG).
constexpr std::string_view kLogSocket = "/dev/log";

// A logger: a datagram socket bound at /dev/log, as syslogd's, whose reads do
// not block.
absl::StatusOr<FileDescriptor> BindLogger() {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0));
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  kLogSocket.copy(address.sun_path, kLogSocket.size());
  RETURN_IF_ERROR(syscalls::bind(
      fd, reinterpret_cast<const sockaddr &>(address), sizeof(address)));
  return fd;
}

// The datagrams `logger` holds now, until none is left.
absl::StatusOr<std::vector<std::string>> Drain(const FileDescriptor &logger) {
  // chosen: longer than any line the daemon logs here.
  constexpr size_t kLongest = 4096;
  std::array<char, kLongest> line{};
  std::vector<std::string> lines;
  while (true) {
    absl::StatusOr<size_t> n = BackingRead(logger, line.data(), line.size());
    if (!n.ok()) {
      if (StatusToErrno(n.status()) == EAGAIN) return lines;
      return n.status();
    }
    lines.emplace_back(line.data(), *n);
  }
}

// The process whose parent is `parent`, in /proc: the mount wrapper under the
// child that runs it, or -1.
absl::StatusOr<pid_t> ChildOf(pid_t parent) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory("/proc"));
  for (const std::string &name : names) {
    pid_t pid = 0;
    if (!absl::SimpleAtoi(name, &pid)) continue;
    // "PID (COMM) STATE PPID ...": COMM may hold spaces and parentheses.
    // A process that has gone since the listing has no stat: not the one.
    absl::StatusOr<std::string> stat =
        ReadFileToString(absl::StrCat("/proc/", name, "/stat"));
    if (!stat.ok()) {
      // Gone since the listing, or while it was read: not the one. Anything
      // else is the test's.
      int error = StatusToErrno(stat.status());
      if (error == ENOENT || error == ESRCH) continue;
      return stat.status();
    }
    size_t comm_end = stat->rfind(')');
    if (comm_end == std::string::npos) continue;
    std::vector<std::string_view> after =
        absl::StrSplit(std::string_view(*stat).substr(comm_end + 2), ' ');
    pid_t ppid = -1;
    if (after.size() > 1 && absl::SimpleAtoi(after[1], &ppid) &&
        ppid == parent) {
      return pid;
    }
  }
  return -1;
}

// A daemon that cannot tell the waiting wrapper, which lives, that it serves
// (hold_hooks.cc's fail_ready_send: its send fails with EBADF) ends the
// loop right after the INIT's message: the wrapper, which would wait as long as
// the daemon served, says the daemon ended before it was ready, and exits
// non-zero. Nothing is mounted (row F1453).
TEST(StartupWindowTest, ADaemonThatCannotTellALiveWrapperItServesEnds) {
  std::string hold_dir = "/tmp/no_ready";
  ASSERT_THAT(Mkdir(hold_dir), IsOk());
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has no other thread
  ASSERT_EQ(::setenv("DCFS_HOLD_DIR", hold_dir.c_str(), 1), 0);
  std::string fail = absl::StrCat(hold_dir, "/fail_ready_send");
  ASSERT_THAT(WriteFile(fail), IsOk());
  std::string src = absl::StrCat(TestTmp(), "/no_ready_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(MountFusectl(), IsOk());
  // The daemon's own log, which it sends to /dev/log: its ERROR says why it
  // ended.
  ASSERT_OK_AND_ASSIGN(FileDescriptor logger, BindLogger());

  std::vector<std::string> argv = {"mount.dcfs", "-o",
                                   "dcfs.cache_db=/cache/no_ready.db", src,
                                   std::string(kMnt)};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram(kDcfsBinary, argv, Capture::kOutput));
  EXPECT_NE(run.wait_status, 0) << run.output;
  EXPECT_THAT(run.output, HasSubstr("before it was ready")) << run.output;
  // The wrapper returned once the daemon exited, which logged first.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> logged, Drain(logger));
  EXPECT_THAT(logged, testing::Contains(HasSubstr("could not tell the waiting "
                                                  "mount helper")));
  EXPECT_THAT(logged, testing::Each(Not(HasSubstr("dead"))));
  EXPECT_THAT(DeviceAtMnt(), absl_testing::IsOkAndHolds(std::nullopt));
  EXPECT_THAT(LockDirNames(), IsEmpty());
  EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, fail, 0), IsOk());
}

// The mount wrapper killed while the daemon starts, before it has attached the
// mount: as when mount(8) is killed before its mount(2), nothing is mounted,
// and the daemon, which nobody can reach, ends and leaves its cache free (row
// F1453). Until its lock file has the device's name the daemon itself keeps
// the mount, and with it the device number the name is made of, whatever
// becomes of the wrapper (formal/instance.tla, NamedToOwn and the known bug
// instance_sends_early).
TEST(StartupWindowTest, AWrapperKilledBeforeTheAttachLeavesNothing) {
  ASSERT_THAT(MountFusectl(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       ListDirectory(kFusectl));
  HeldStart start;
  ASSERT_THAT(start.Start("gone"), IsOk());
  ASSERT_THAT(start.AtRename(), IsOk());
  // The daemon waits at its hold, before its lock file has its name, and the
  // mount wrapper waits for it. Kill the wrapper and wait for its end, which
  // closes its end of the channel.
  ASSERT_OK_AND_ASSIGN(pid_t wrapper, ChildOf(start.runner()));
  ASSERT_GT(wrapper, 0);
  ASSERT_OK_AND_ASSIGN(pid_t daemon, ChildOf(wrapper));
  ASSERT_GT(daemon, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor daemon_gone,
                       syscalls::pidfd_open(daemon));
  ASSERT_OK_AND_ASSIGN(FileDescriptor gone, syscalls::pidfd_open(wrapper));
  ASSERT_THAT(syscalls::kill(wrapper, SIGKILL), IsOk());
  std::array<syscalls::PollEntry, 1> wait = {
      syscalls::PollEntry{.fd = gone, .events = POLLIN}};
  ASSERT_THAT(syscalls::poll(wait, absl::InfiniteDuration()), IsOk());

  EXPECT_THAT(DeviceAtMnt(), absl_testing::IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ListDirectory(kFusectl),
              absl_testing::IsOkAndHolds(testing::SizeIs(before.size() + 1)));
  ASSERT_THAT(start.Release(/*stay_armed=*/false), IsOk());
  std::array<syscalls::PollEntry, 1> daemon_wait = {
      syscalls::PollEntry{.fd = daemon_gone, .events = POLLIN}};
  ASSERT_THAT(syscalls::poll(daemon_wait, absl::InfiniteDuration()), IsOk());
  EXPECT_THAT(DeviceAtMnt(), absl_testing::IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ListDirectory(kFusectl),
              absl_testing::IsOkAndHolds(testing::SizeIs(before.size())));
  EXPECT_THAT(LockDirNames(), IsEmpty());
}

// The mount point removed while the daemon starts: the attach fails, mount(8)
// says so, and nothing is left. The wrapper returns only once the daemon has
// ended, so the same cache serves the next mount at once.
TEST(StartupWindowTest, AnAttachThatFailsIsReportedAndLeavesTheCacheFree) {
  std::string src = absl::StrCat(TestTmp(), "/removed_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/served")), IsOk());
  std::string at = absl::StrCat(TestTmp(), "/removed_mnt");
  ASSERT_THAT(Mkdir(at), IsOk());
  HeldStart start;
  ASSERT_THAT(start.Start("removed", /*after_rename=*/true, src, at), IsOk());
  ASSERT_THAT(start.AtRename('R'), IsOk());
  ASSERT_THAT(start.Release(/*stay_armed=*/true), IsOk());
  ASSERT_THAT(start.AtRename('r'), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, at, AT_REMOVEDIR), IsOk());
  ASSERT_THAT(start.Release(/*stay_armed=*/false), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string said, start.Said());
  EXPECT_THAT(said, Not(testing::StartsWith("0\n"))) << said;
  EXPECT_THAT(said, HasSubstr(at));
  EXPECT_THAT(said, HasSubstr("ENOENT"));
  EXPECT_THAT(LockDirNames(), IsEmpty());

  ASSERT_THAT(Mkdir(at), IsOk());
  std::vector<std::string> argv = {"mount.dcfs", "-o",
                                   "dcfs.cache_db=/cache/removed.db", src, at};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram(kDcfsBinary, argv, Capture::kOutput));
  ASSERT_EQ(run.wait_status, 0) << run.output;
  EXPECT_THAT(ListDirectory(at),
              absl_testing::IsOkAndHolds(testing::Contains("served")));
  EXPECT_THAT(BackingUmount2(at, 0), IsOk());
}

}  // namespace
}  // namespace dcfs
