// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

#include "tools/agents/testonly/lane_sandbox_guest.h"

#include <fcntl.h>
#include <linux/prctl.h>
#include <poll.h>
#include <sched.h>
// include-cleaner looks for SIGKILL in <signal.h> and WIFEXITED in <stdlib.h>,
// not in <csignal> and <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOk;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr mode_t kDirectoryMode = 0755;
constexpr mode_t kExecutableMode = 0755;
// What the child exits with when it cannot get to its command: the shell
// convention of sh(1) (126: found but not executable, 127: not found).
constexpr int kEnterFailed = 126;
constexpr int kExecFailed = 127;

// The fields of /proc/PID/stat that name a process: its parent, its state and
// its start time in clock ticks since boot, which with the pid identifies it
// for good.
struct ProcStat {
  pid_t pid;
  pid_t parent;
  char state;
  std::string start;
};

// The fields after `(comm)` in /proc/PID/stat (proc_pid_stat(5)): state is
// field 3, parent field 4 and starttime field 22, counting from 1 at the pid.
constexpr size_t kStateField = 0;
constexpr size_t kParentField = 1;
constexpr size_t kStartTimeField = 19;

// How many bytes of the probe's output one read takes: a performance choice,
// the loop reads to the first line end whatever the size.
constexpr size_t kReadBytes = 256;

// What precedes the daemon's pid in the probe's line.
constexpr std::string_view kDaemonKey = "daemon=";

std::optional<ProcStat> ReadStat(pid_t pid) {
  absl::StatusOr<std::string> text =
      testonly::ReadFileToString(absl::StrCat("/proc/", pid, "/stat"));
  if (!text.ok()) return std::nullopt;
  // "pid (comm) state ppid ...": comm may hold spaces and parentheses, so
  // the fields are those after the last ')' (proc_pid_stat(5)).
  size_t close = text->rfind(')');
  if (close == std::string::npos) return std::nullopt;
  std::vector<std::string_view> fields =
      absl::StrSplit(std::string_view(*text).substr(close + 2), ' ');
  if (fields.size() <= kStartTimeField) return std::nullopt;
  ProcStat stat{.pid = pid,
                .parent = 0,
                .state = fields[kStateField][0],
                .start = std::string(fields[kStartTimeField])};
  if (!absl::SimpleAtoi(fields[kParentField], &stat.parent)) {
    return std::nullopt;
  }
  return stat;
}

// Every process of the guest, by what /proc says now.
std::vector<ProcStat> AllProcesses() {
  std::vector<ProcStat> all;
  absl::StatusOr<std::vector<std::string>> names =
      testonly::ListDirectory("/proc");
  if (!names.ok()) return all;
  for (const std::string &name : *names) {
    pid_t pid = 0;
    if (!absl::SimpleAtoi(name, &pid)) continue;
    if (std::optional<ProcStat> stat = ReadStat(pid)) all.push_back(*stat);
  }
  return all;
}

// The innermost pid of `pid`: the last number of the NSpid line of
// /proc/PID/status (proc_pid_status(5)), what the process calls itself.
std::optional<pid_t> InnermostPid(pid_t pid) {
  absl::StatusOr<std::string> status =
      testonly::ReadFileToString(absl::StrCat("/proc/", pid, "/status"));
  if (!status.ok()) return std::nullopt;
  for (std::string_view line : absl::StrSplit(*status, '\n')) {
    if (!absl::ConsumePrefix(&line, "NSpid:")) continue;
    std::vector<std::string_view> ids =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    pid_t inner = 0;
    if (!ids.empty() && absl::SimpleAtoi(ids.back(), &inner)) return inner;
  }
  return std::nullopt;
}

// The pid the probe's daemon reported, from `ready app=PID daemon=PID`.
std::optional<pid_t> DaemonPid(std::string_view said) {
  size_t at = said.find(kDaemonKey);
  if (at == std::string_view::npos) return std::nullopt;
  size_t from = at + kDaemonKey.size();
  std::string_view text = said.substr(from, said.find('\n') - from);
  pid_t pid = 0;
  if (!absl::SimpleAtoi(text, &pid)) return std::nullopt;
  return pid;
}

// The processes below `root` as `all` shows them, parents before children.
std::vector<ProcStat> Descendants(const std::vector<ProcStat> &all,
                                  pid_t root) {
  std::set<pid_t> below;
  for (bool grew = true; grew;) {
    grew = false;
    for (const ProcStat &stat : all) {
      bool child = stat.parent == root || below.contains(stat.parent);
      if (child && below.insert(stat.pid).second) grew = true;
    }
  }
  std::vector<ProcStat> found;
  for (const ProcStat &stat : all) {
    if (below.contains(stat.pid)) found.push_back(stat);
  }
  return found;
}

}  // namespace

absl::Status WriteFile(std::string_view path, std::string_view contents,
                       mode_t mode) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, mode));
  RETURN_IF_ERROR(
      backing::Write(fd, contents.data(), contents.size()).status());
  return backing::Fchmod(fd, mode);
}

absl::Status CopyExecutable(std::string_view path, std::string_view to) {
  ASSIGN_OR_RETURN(std::string contents, ReadFileToString(path));
  return WriteFile(to, contents, kExecutableMode);
}

absl::Status MakeDirectories(std::string_view path) {
  std::string made;
  for (std::string_view part : absl::StrSplit(path.substr(1), '/')) {
    absl::StrAppend(&made, "/", part);
    absl::Status status = syscalls::mkdir(made, kDirectoryMode);
    if (!status.ok() && !absl::IsAlreadyExists(status)) return status;
  }
  return absl::OkStatus();
}

absl::Status EnterHostRoot(const std::string &host, const Setup &setup) {
  RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
  // Nothing of this namespace's mounts reaches the guest's, and a move needs
  // a parent that is not shared.
  RETURN_IF_ERROR(
      backing::Mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  // A mount of its own to move, with the guest's /dev and a procfs in it.
  RETURN_IF_ERROR(
      backing::Mount(host.c_str(), host, nullptr, MS_BIND, nullptr));
  RETURN_IF_ERROR(
      backing::Mount("proc", absl::StrCat(host, "/proc"), "proc", 0, nullptr));
  RETURN_IF_ERROR(backing::Mount("/dev", absl::StrCat(host, "/dev"), nullptr,
                                 MS_BIND, nullptr));
  // Under `bazel coverage` the guest collects the profiles of the programs it
  // runs in /cov (test/qemu/README.md "Coverage"), so the launcher's profile
  // is written there too.
  if (syscalls::stat("/cov").ok()) {
    RETURN_IF_ERROR(backing::Mount("/cov", absl::StrCat(host, "/cov"), nullptr,
                                   MS_BIND, nullptr));
  }
  if (setup) RETURN_IF_ERROR(setup());
  RETURN_IF_ERROR(syscalls::chdir(host));
  return backing::Mount(".", "/", nullptr, MS_MOVE, nullptr);
}

absl::StatusOr<Started> Start(const std::string &host,
                              const std::vector<std::string> &launcher_argv,
                              const StartOptions &options) {
  ASSIGN_OR_RETURN(auto channel, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  std::pair<FileDescriptor, FileDescriptor> status_pipe;
  if (options.status_fd.has_value()) {
    ASSIGN_OR_RETURN(status_pipe,
                     syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  }
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (!syscalls::dup2(channel.second, STDOUT_FILENO).ok() ||
        !syscalls::dup2(channel.second, STDERR_FILENO).ok()) {
      syscalls::_exit(kEnterFailed);
    }
    // socketpair here sets close-on-exec (dcfs/syscalls.h), so the original
    // numbers close at the execs below; dup2 clears it on the copy only, so
    // the sandbox inherits one writable copy of the status stream.
    if (options.status_fd.has_value() &&
        !syscalls::dup2(status_pipe.second, *options.status_fd).ok()) {
      syscalls::_exit(kEnterFailed);
    }
    absl::Status entered = EnterHostRoot(host, options.setup);
    if (!entered.ok()) {
      absl::FPrintF(stderr, "EnterHostRoot: %s\n", entered.ToString());
      syscalls::_exit(kEnterFailed);
    }
    // The guest's busybox, found through the root this process still has.
    std::vector<std::string> argv = {"chroot", "."};
    if (options.run_as.has_value()) {
      argv.insert(argv.end(), {options.run_as->program, "runas",
                               absl::StrCat(options.run_as->uid),
                               absl::StrCat(options.run_as->gid)});
    }
    argv.insert(argv.end(), launcher_argv.begin(), launcher_argv.end());
    absl::Status failed = syscalls::execv(kGuestBusybox, argv);
    absl::FPrintF(stderr, "execv: %s\n", failed.ToString());
    syscalls::_exit(kExecFailed);
  }
  return Started{.pid = pid,
                 .output = std::move(channel.first),
                 .status = std::move(status_pipe.first)};
}

absl::StatusOr<Outcome> Finish(Started started) {
  Outcome outcome;
  // The child's copies of the write end are the only ones: the end of the
  // stream is the end of every process that kept the output open.
  ASSIGN_OR_RETURN(outcome.output, ReadAll(started.output));
  if (started.status.valid()) {
    ASSIGN_OR_RETURN(outcome.status, ReadAll(started.status));
  }
  int status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(started.pid, &status, 0).status());
  outcome.exit_status =
      WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
  return outcome;
}

namespace {

// The output of the probe up to its first line end: `ready app=PID daemon=PID`
// once its daemon runs. Blocks until it says so (the event, not a delay).
absl::StatusOr<std::string> ReadFirstLine(const FileDescriptor &output) {
  std::string said;
  while (!absl::StrContains(said, '\n')) {
    char buf[kReadBytes];
    ASSIGN_OR_RETURN(size_t n, backing::Read(output, buf, sizeof(buf)));
    if (n == 0) {
      return absl::UnavailableError(
          absl::StrCat("the launcher ended before the daemon was up: ", said));
    }
    said.append(buf, n);
  }
  return said;
}

// A pidfd names a process for good (no reuse of a number), and polls readable
// once it has exited. Opened first, then checked against the start time read
// before, so that it is the process that was watched.
absl::StatusOr<std::vector<std::pair<ProcStat, FileDescriptor>>> OpenPidfds(
    const std::vector<ProcStat> &watched) {
  std::vector<std::pair<ProcStat, FileDescriptor>> pidfds;
  for (const ProcStat &stat : watched) {
    ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::pidfd_open(stat.pid));
    std::optional<ProcStat> again = ReadStat(stat.pid);
    if (!again.has_value() || again->start != stat.start) {
      return absl::FailedPreconditionError(
          absl::StrCat("pid ", stat.pid, " was not the process watched"));
    }
    pidfds.emplace_back(stat, std::move(fd));
  }
  return pidfds;
}

// Whether `stat` still names a live process: the number and the start time
// read before, so that no other process is taken for it.
bool IsAlive(const ProcStat &stat) {
  std::optional<ProcStat> now = ReadStat(stat.pid);
  return now.has_value() && now->start == stat.start && now->state != 'Z';
}

void ExpectEveryProcessDead(
    const std::vector<std::pair<ProcStat, FileDescriptor>> &pidfds) {
  for (const auto &[stat, fd] : pidfds) {
    std::vector<syscalls::PollEntry> entries = {{.fd = fd, .events = POLLIN}};
    ASSERT_OK_AND_ASSIGN(int ready,
                         syscalls::poll(entries, absl::InfiniteDuration()));
    EXPECT_EQ(ready, 1) << "pid " << stat.pid;
    // Dead, and not merely reported so: gone, a zombie nobody reaped, or a
    // number a new process took (another start time). Never a live process.
    std::optional<ProcStat> now = ReadStat(stat.pid);
    if (now.has_value() && now->start == stat.start) {
      EXPECT_THAT(std::string(1, now->state), testing::AnyOf("Z", "X"))
          << "pid " << stat.pid << " still runs";
    }
  }
}

// The payload below `launcher`: the process that calls itself pid 2,
// bubblewrap's init being pid 1.
constexpr pid_t kPayloadInnerPid = 2;

absl::StatusOr<pid_t> PayloadPid(pid_t launcher) {
  for (const ProcStat &stat : Descendants(AllProcesses(), launcher)) {
    if (InnermostPid(stat.pid) == kPayloadInnerPid) return stat.pid;
  }
  return absl::NotFoundError("no process below the launcher is pid 2");
}

}  // namespace

absl::StatusOr<pid_t> WaitForDaemon(const Started &started) {
  ASSIGN_OR_RETURN(std::string said, ReadFirstLine(started.output));
  std::optional<pid_t> reported = DaemonPid(said);
  if (!reported.has_value()) {
    return absl::InternalError(absl::StrCat("not a ready line: ", said));
  }
  for (const ProcStat &stat : Descendants(AllProcesses(), started.pid)) {
    if (InnermostPid(stat.pid) == reported) return stat.pid;
  }
  return absl::NotFoundError(absl::StrCat(
      "no process below the launcher is pid ", *reported, " of its namespace"));
}

// If the property fails, nothing ends the processes inside but the guest: the
// test's own cleanups kill what they can, and a test that times out, or dies,
// ends the guest, which ends every process in it (test/qemu/guest/init
// reboots the VM when the test returns).
void ExpectSigkillOfTheLauncherEndsEveryProcessInside(Started started) {
  pid_t launcher = started.pid;
  bool reaped = false;
  absl::Cleanup stop_launcher = [&] {
    if (reaped) return;
    syscalls::kill(launcher, SIGKILL).IgnoreError();
    syscalls::waitpid(launcher, nullptr, 0).status().IgnoreError();
  };
  // The daemon is up, and among the processes below the launcher.
  ASSERT_THAT(WaitForDaemon(started), IsOk());

  // The launcher process is bwrap itself: it did not stay behind as a parent
  // of one, so its death is the death of bwrap's monitor.
  ASSERT_OK_AND_ASSIGN(std::string exe, syscalls::readlink(absl::StrCat(
                                            "/proc/", launcher, "/exe")));
  EXPECT_THAT(exe, HasSubstr("bwrap"));

  // Everything below the launcher as /proc shows it now.
  std::vector<ProcStat> watched = Descendants(AllProcesses(), launcher);
  // bwrap's init (inside pid 1), the payload (2) and the daemon at least.
  ASSERT_THAT(watched.size(), Gt(2u));

  ASSERT_OK_AND_ASSIGN(auto pidfds, OpenPidfds(watched));
  // Whatever of the watched is still alive when the test ends is killed.
  absl::Cleanup kill_survivors = [&] {
    for (const auto &[stat, fd] : pidfds) {
      if (IsAlive(stat)) syscalls::kill(stat.pid, SIGKILL).IgnoreError();
    }
  };

  ASSERT_THAT(syscalls::kill(launcher, SIGKILL), IsOk());
  // The launcher was this test's child: reaped here.
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(launcher, &status, 0), IsOk());
  reaped = true;
  EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
  ExpectEveryProcessDead(pidfds);
}

void ExpectSigtermOfTheLauncherIsAHardKillOfThePayload(
    Started started, const std::string &ran_marker,
    const std::string &term_marker) {
  ASSERT_EQ(::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0), 0);
  absl::Cleanup reset_subreaper = [] {
    while (syscalls::waitpid(-1, nullptr, WNOHANG).ok()) {
    }
    ::prctl(PR_SET_CHILD_SUBREAPER, 0, 0, 0, 0);
  };
  pid_t launcher = started.pid;
  bool reaped = false;
  absl::Cleanup stop_launcher = [&] {
    if (reaped) return;
    syscalls::kill(launcher, SIGKILL).IgnoreError();
    syscalls::waitpid(launcher, nullptr, 0).status().IgnoreError();
  };
  ASSERT_OK_AND_ASSIGN(std::string said, ReadFirstLine(started.output));
  ASSERT_EQ(said, "ready\n");
  EXPECT_THAT(syscalls::stat(ran_marker), IsOk());
  ASSERT_THAT(PayloadPid(launcher), IsOk());
  std::vector<ProcStat> watched = Descendants(AllProcesses(), launcher);
  // bwrap's init (inside pid 1) and the payload (2) at least.
  ASSERT_THAT(watched.size(), Gt(1u));
  ASSERT_OK_AND_ASSIGN(auto pidfds, OpenPidfds(watched));
  absl::Cleanup kill_survivors = [&] {
    for (const auto &[stat, fd] : pidfds) {
      if (IsAlive(stat)) syscalls::kill(stat.pid, SIGKILL).IgnoreError();
    }
  };

  ASSERT_THAT(syscalls::kill(launcher, SIGTERM), IsOk());
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(launcher, &status, 0), IsOk());
  reaped = true;
  // The launcher is bubblewrap's monitor: SIGTERM ends it by default.
  EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM) << status;
  int child_status = 0;
  ASSERT_OK_AND_ASSIGN(pid_t reaped_child,
                       syscalls::waitpid(-1, &child_status, 0));
  // The subreaper reaps bubblewrap's namespace init (reparented on monitor
  // exit), which died by SIGKILL (--die-with-parent / PR_SET_PDEATHSIG).
  EXPECT_TRUE(WIFSIGNALED(child_status) && WTERMSIG(child_status) == SIGKILL)
      << "child " << reaped_child << " status " << child_status;
  ExpectEveryProcessDead(pidfds);
  // The payload was killed (--die-with-parent, the PID namespace's init), not
  // told: its handler did not run.
  EXPECT_THAT(syscalls::stat(term_marker), Not(IsOk()));
}

void ExpectSigtermOfThePayloadRunsItsHandler(Started started,
                                             const std::string &ran_marker,
                                             const std::string &term_marker) {
  pid_t launcher = started.pid;
  bool reaped = false;
  absl::Cleanup stop_launcher = [&] {
    if (reaped) return;
    syscalls::kill(launcher, SIGKILL).IgnoreError();
    syscalls::waitpid(launcher, nullptr, 0).status().IgnoreError();
  };
  ASSERT_OK_AND_ASSIGN(std::string said, ReadFirstLine(started.output));
  ASSERT_EQ(said, "ready\n");
  EXPECT_THAT(syscalls::stat(ran_marker), IsOk());
  ASSERT_OK_AND_ASSIGN(pid_t payload, PayloadPid(launcher));
  ASSERT_THAT(syscalls::kill(payload, SIGTERM), IsOk());
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(launcher, &status, 0), IsOk());
  reaped = true;
  EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << status;
  EXPECT_THAT(syscalls::stat(term_marker), IsOk());
}

}  // namespace dcfs::testonly
