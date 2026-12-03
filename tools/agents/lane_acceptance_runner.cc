// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/lane_acceptance_runner.h"

#include <fcntl.h>
// include-cleaner looks for the W* macros in <stdlib.h>, not <cstdlib>, for
// SIGKILL in <signal.h> and for POLLIN in <sys/poll.h>.
// NOLINTBEGIN(modernize-deprecated-headers): the macros are defined there.
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>
// NOLINTEND(modernize-deprecated-headers)
#include <unistd.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "tools/agents/lane_acceptance.h"

namespace dcfs::lane_acceptance {
namespace {

// What the child exits with when it cannot get to the launcher: sh(1)'s
// convention (126: found but not executable or redirection failed, 127: not
// found).
constexpr int kRedirectFailed = 126;
constexpr int kExecFailed = 127;
// How many bytes of the payload's output one read takes: a performance
// choice, the loop reads to the first line end whatever the size.
constexpr size_t kReadBytes = 256;
// The payload of the kill path: a daemon in a session of its own, then the
// line the runner waits for, then a process that waits for input forever. It
// is python3, not setsid(1): it was written for the lane image, which had no
// util-linux setsid (the first real run: "setsid: command not found"); the
// host's root has python3 too, so the payload is as it was.
constexpr std::string_view kKillPayload =
    "import os, sys\n"
    "if os.fork() == 0:\n"
    "    os.setsid()\n"
    "    os.execvp('cat', ['cat'])\n"
    "sys.stdout.write('ready\\n')\n"
    "sys.stdout.flush()\n"
    "os.execvp('cat', ['cat'])\n";
// The fields of /proc/PID/stat after `(comm)` (proc_pid_stat(5), counting
// from 1 at the pid): state is field 3, parent 4, starttime 22.
constexpr size_t kStateField = 0;
constexpr size_t kParentField = 1;
constexpr size_t kStartTimeField = 19;

struct Child {
  pid_t pid;
  FileDescriptor output;
  FileDescriptor status;  // invalid without a status stream
};

// Forks and executes `argv` (element 0 is the program's path) with standard
// input `input` (the child's own copy), output and error to a socket, and the
// write end of a status socket as descriptor kStatusFd when `with_status`.
absl::StatusOr<Child> Spawn(const std::vector<std::string> &argv,
                            const FileDescriptor &input, bool with_status) {
  ASSIGN_OR_RETURN(auto channel, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  std::pair<FileDescriptor, FileDescriptor> status_pipe;
  if (with_status) {
    ASSIGN_OR_RETURN(status_pipe,
                     syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  }
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (!syscalls::dup2(input, STDIN_FILENO).ok() ||
        !syscalls::dup2(channel.second, STDOUT_FILENO).ok() ||
        !syscalls::dup2(channel.second, STDERR_FILENO).ok()) {
      syscalls::_exit(kRedirectFailed);
    }
    // socketpair sets close-on-exec (dcfs/syscalls.h), so the originals close
    // at the exec; dup2 clears it on the copy only.
    if (with_status && !syscalls::dup2(status_pipe.second, kStatusFd).ok()) {
      syscalls::_exit(kRedirectFailed);
    }
    absl::Status failed = syscalls::execv(argv[0], argv);
    absl::FPrintF(stderr, "execv %s: %s\n", argv[0], failed.ToString());
    syscalls::_exit(kExecFailed);
  }
  return Child{.pid = pid,
               .output = std::move(channel.first),
               .status = std::move(status_pipe.first)};
}

int Decode(int wait_status) {
  return WIFEXITED(wait_status) ? WEXITSTATUS(wait_status)
                                : -WTERMSIG(wait_status);
}

// The output up to its first line end. Blocks until the line is there (the
// event, not a delay).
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

struct ProcessInfo {
  pid_t pid = 0;
  pid_t parent = 0;
  char state = '?';
  std::string start;
};

std::optional<ProcessInfo> ReadProcess(pid_t pid) {
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(absl::StrCat("/proc/", pid, "/stat"), O_RDONLY);
  if (!fd.ok()) return std::nullopt;
  absl::StatusOr<std::string> text = ReadAll(*fd);
  if (!text.ok()) return std::nullopt;
  // "pid (comm) state ppid ...": comm may hold spaces and parentheses, so
  // the fields are those after the last ')'.
  size_t close = text->rfind(')');
  if (close == std::string::npos) return std::nullopt;
  std::vector<std::string_view> fields =
      absl::StrSplit(std::string_view(*text).substr(close + 2), ' ');
  if (fields.size() <= kStartTimeField) return std::nullopt;
  ProcessInfo info{.pid = pid,
                   .state = fields[kStateField][0],
                   .start = std::string(fields[kStartTimeField])};
  if (!absl::SimpleAtoi(fields[kParentField], &info.parent)) {
    return std::nullopt;
  }
  return info;
}

// Every process /proc shows now.
std::vector<ProcessInfo> AllProcesses() {
  std::vector<ProcessInfo> all;
  // A /proc that cannot be listed shows no process: the kill check then
  // watched too few of them and fails, which says as much as the error would.
  for (const std::string &name :
       ListDirectory("/proc").value_or(std::vector<std::string>())) {
    pid_t pid = 0;
    if (!absl::SimpleAtoi(name, &pid)) continue;
    // A process that exited since the listing is not in the table.
    if (std::optional<ProcessInfo> info = ReadProcess(pid)) {
      all.push_back(*info);
    }
  }
  return all;
}

// Whether `watched` still names a live process: the number and the start time
// read before, so that no other process is taken for it.
bool IsAlive(const ProcessInfo &watched) {
  std::optional<ProcessInfo> now = ReadProcess(watched.pid);
  return now.has_value() && now->start == watched.start && now->state != 'Z' &&
         now->state != 'X';
}

}  // namespace

absl::StatusOr<Response> LauncherRunner::Run(const Request &request) {
  ASSIGN_OR_RETURN(FileDescriptor null, syscalls::open("/dev/null", O_RDONLY));
  std::vector<std::string> argv = LauncherArgv(spec_, request);
  ASSIGN_OR_RETURN(Child child, Spawn(argv, null, request.status_stream));
  Response response;
  absl::StatusOr<std::string> output = ReadAll(child.output);
  absl::StatusOr<std::string> status =
      child.status.valid() ? ReadAll(child.status) : std::string();
  // A child that was started is always waited for.
  int wait_status = 0;
  absl::Status waited = syscalls::waitpid(child.pid, &wait_status, 0).status();
  RETURN_IF_ERROR(output.status());
  RETURN_IF_ERROR(status.status());
  RETURN_IF_ERROR(waited);
  response.output = *std::move(output);
  response.status_stream = *std::move(status);
  response.exit_status = Decode(wait_status);
  return response;
}

namespace {

// The pidfds of the processes below `root` as `table` has them, each with
// what /proc said of it. A pidfd names a process for good, and polls readable
// once it has exited. A process gone already, or not the one listed (its
// number reused), has nothing left to wait for. `unwatched` counts the ones
// still alive that no pidfd could be opened for.
using Watched = std::vector<std::pair<ProcessInfo, FileDescriptor>>;

Watched WatchBelow(pid_t root, const std::vector<ProcessInfo> &table,
                   size_t &unwatched) {
  std::vector<std::pair<pid_t, pid_t>> pairs;
  pairs.reserve(table.size());
  for (const ProcessInfo &info : table) {
    pairs.emplace_back(info.pid, info.parent);
  }
  Watched watched;
  for (pid_t pid : Descendants(pairs, root)) {
    for (const ProcessInfo &info : table) {
      if (info.pid != pid) continue;
      absl::StatusOr<FileDescriptor> fd = syscalls::pidfd_open(pid);
      std::optional<ProcessInfo> again = ReadProcess(pid);
      bool same = again.has_value() && again->start == info.start;
      if (fd.ok() && same) {
        watched.emplace_back(info, *std::move(fd));
      } else if (same) {
        ++unwatched;
      }
    }
  }
  return watched;
}

}  // namespace

absl::StatusOr<KillReport> LauncherRunner::KillPath() {
  ASSIGN_OR_RETURN(auto input, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  Request request{.name = "kill",
                  .command = {"python3", "-c", std::string(kKillPayload)}};
  ASSIGN_OR_RETURN(Child child,
                   Spawn(LauncherArgv(spec_, request), input.second, false));
  bool reaped = false;
  Watched watched;
  // Whatever of the launcher and of the watched processes is alive when this
  // returns is killed: an error must not leave a daemon behind.
  absl::Cleanup cleanup = [&] {
    for (const auto &[info, fd] : watched) {
      if (IsAlive(info)) syscalls::kill(info.pid, SIGKILL).IgnoreError();
    }
    if (reaped) return;
    syscalls::kill(child.pid, SIGKILL).IgnoreError();
    syscalls::waitpid(child.pid, nullptr, 0).status().IgnoreError();
  };

  ASSIGN_OR_RETURN(std::string said, ReadFirstLine(child.output));
  if (said != "ready\n") {
    return absl::FailedPreconditionError(
        absl::StrCat("the kill path's payload did not start: ", said));
  }
  // The launcher is bubblewrap itself (it execs), so these are bubblewrap's
  // monitor's descendants: init, the payload and the daemon (still the
  // payload's child here, not yet reparented).
  KillReport report;
  watched = WatchBelow(child.pid, AllProcesses(), report.unwatched);
  report.watched = watched.size();

  RETURN_IF_ERROR(syscalls::kill(child.pid, SIGKILL));
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(child.pid, &wait_status, 0).status());
  reaped = true;
  report.launcher_killed =
      WIFSIGNALED(wait_status) && WTERMSIG(wait_status) == SIGKILL;
  for (const auto &[info, fd] : watched) {
    // No timeout: the death of the process is the event. A kill path that
    // does not end every process makes this wait forever, and a person
    // interrupts it.
    std::vector<syscalls::PollEntry> entries = {{.fd = fd, .events = POLLIN}};
    RETURN_IF_ERROR(syscalls::poll(entries, absl::InfiniteDuration()).status());
    if (IsAlive(info)) ++report.survivors;
  }
  return report;
}

}  // namespace dcfs::lane_acceptance

namespace dcfs::lane_acceptance {

namespace {

// rm(1), at the path every host with /bin as /usr/bin has it.
constexpr std::string_view kRm = "/bin/rm";

// What `git -C directory ARGS...` printed on standard output; a git that
// cannot start, or does not exit 0, is an error.
absl::StatusOr<std::string> AskGit(std::string_view git,
                                   std::string_view directory,
                                   std::vector<std::string> args) {
  std::vector<std::string> argv = {"git", "-C", std::string(directory)};
  argv.insert(argv.end(), args.begin(), args.end());
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(git, argv, Capture::kStdout));
  if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
    return absl::FailedPreconditionError(
        absl::StrCat("git ", args.front(), " failed in ", directory));
  }
  return run.output;
}

// Removes the tree at `path` if there is one, not following a link. Best
// effort: a failure here never hides the error that led to it. The scratch
// holds only what the check made, which its user can remove (nothing in it is
// read-only: the bazel check runs `bazel --version`).
void RemoveTree(std::string_view path) {
  RunProgram(kRm,
             std::vector<std::string>{"rm", "-rf", "--", std::string(path)},
             Capture::kNothing)
      .status()
      .IgnoreError();
}

}  // namespace

absl::StatusOr<WorkspaceState> GitWorkspace::State() {
  WorkspaceState state;
  if (commit_.empty()) {
    ASSIGN_OR_RETURN(std::string head,
                     AskGit(git_, directory_, {"rev-parse", "HEAD"}));
    state.commit = std::string(absl::StripAsciiWhitespace(head));
  } else {
    state.commit = commit_;
  }
  ASSIGN_OR_RETURN(std::string status,
                   AskGit(git_, directory_, {"status", "--porcelain"}));
  state.clean = status.empty();
  return state;
}

absl::Status RunInSandbox(const SandboxRun &run,
                          std::vector<CheckResult> &results) {
  // The scratch is the check's own, so it goes whatever the run did, unless
  // the caller asked to look at it.
  absl::Cleanup remove_scratch = [&run] {
    if (!run.keep_scratch) RemoveTree(run.scratch);
  };
  ASSIGN_OR_RETURN(Layout layout, MakeLayout(run.scratch));
  HostPaths host = run.host;
  if (!run.workspace.empty()) {
    host.bazel_version_file = absl::StrCat(run.workspace, "/.bazelversion");
  }
  Facts facts =
      GatherFacts(layout.lane, syscalls::geteuid(), syscalls::getegid(), host);
  LauncherRunner runner({.launcher = run.launcher,
                         .bwrap = run.bwrap,
                         .home = run.home,
                         .lane = layout.lane,
                         .bazel_cache = layout.bazel_cache,
                         .gate_slots = layout.gate_slots});
  results = RunChecks(runner, facts, run.kvm);
  return absl::OkStatus();
}

}  // namespace dcfs::lane_acceptance
