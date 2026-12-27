// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/presubmit_child.h"

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>
// WIFSIGNALED, WTERMSIG and WEXITSTATUS: misc-include-cleaner attributes the
// POSIX macros to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>

// NOLINTNEXTLINE(modernize-deprecated-headers): the signal names are here.
#include <signal.h>
#include <unistd.h>

// O_RDONLY.
// NOLINTNEXTLINE(modernize-deprecated-headers): it is defined here.
#include <fcntl.h>

#include <cerrno>
#include <cstddef>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "tools/process_runner.h"

namespace dcfs {
namespace {

// The status a child that could not be executed has (subprocess.h).
constexpr int kNotExecuted = 127;
// The entry of the signals in what RunWatched polls (the output is the first).
constexpr size_t kSignalEntry = 1;
// bash(1), "Exit Status": 128+N for a fatal signal N.
constexpr int kSignalStatusBase = 128;

// In the child: its streams become `fd`, the signals the presubmit blocks are
// unblocked again, the environment is set and the program runs.
[[noreturn]] void ExecChild(std::string_view program,
                            std::span<const std::string> argv,
                            const ChildOptions &options,
                            const FileDescriptor &fd) {
  sigset_t all;
  sigfillset(&all);
  LogIfFailed(syscalls::pthread_sigmask(SIG_UNBLOCK, all),
              "the program runs with the presubmit's signals blocked");
  bool out = options.streams != ChildStreams::kStderr;
  bool err = options.streams != ChildStreams::kStdout;
  if ((out && !syscalls::dup2(fd, STDOUT_FILENO).ok()) ||
      (err && !syscalls::dup2(fd, STDERR_FILENO).ok())) {
    syscalls::_exit(kNotExecuted);
  }
  // NOLINTBEGIN(concurrency-mt-unsafe): the child has one thread.
  for (const auto &[name, value] : options.environment) {
    if (setenv(name.c_str(), value.c_str(), 1) != 0) {
      syscalls::_exit(kNotExecuted);
    }
  }
  // NOLINTEND(concurrency-mt-unsafe)
  // The line goes to the captured output, where the exit status 127 is read.
  LogIfFailed(syscalls::execv(program, argv), "the program is not run");
  syscalls::_exit(kNotExecuted);
}

// The pids of the children of `pid`, from ps(1).
std::vector<pid_t> ChildrenOf(pid_t pid, std::string_view path) {
  std::vector<pid_t> children;
  std::vector<std::string> argv = {"ps", "-o", "pid=", "--ppid",
                                   absl::StrCat(pid)};
  absl::StatusOr<std::string> ps = ResolveProgram("ps", path);
  absl::StatusOr<ProgramRun> run =
      ps.ok() ? RunProgram(*ps, argv, Capture::kStdout)
              : absl::StatusOr<ProgramRun>(ps.status());
  if (run.ok()) {
    for (std::string_view line :
         absl::StrSplit(run->output, '\n', absl::SkipWhitespace())) {
      int child = 0;
      if (absl::SimpleAtoi(absl::StripAsciiWhitespace(line), &child)) {
        children.push_back(child);
      }
    }
  }
  return children;
}

// Ends `pid` and its descendants, the deepest first, so that none outlives
// the parent that would have waited for it. The tree is a snapshot: each
// victim is signalled through SignalChildOf, so that one that has since
// exited, and whose pid another process took, is left alone.
void KillTree(pid_t pid, std::string_view path) {
  std::vector<std::pair<pid_t, pid_t>> tree = {{pid, syscalls::getpid()}};
  size_t at = 0;
  while (at < tree.size()) {
    pid_t parent = tree[at++].first;
    for (pid_t child : ChildrenOf(parent, path)) {
      tree.emplace_back(child, parent);
    }
  }
  for (const auto &[victim, parent] : std::views::reverse(tree)) {
    // ESRCH: it ended since the snapshot.
    LogIfFailed(OkIfErrno(SignalChildOf(victim, parent, SIGTERM), ESRCH),
                "the process is left running");
  }
}

}  // namespace

pid_t ProcessParentOf(pid_t pid) {
  absl::StatusOr<FileDescriptor> stat =
      syscalls::open(absl::StrCat("/proc/", pid, "/stat"), O_RDONLY);
  absl::StatusOr<std::string> text =
      stat.ok() ? ReadAll(*stat) : absl::StatusOr<std::string>(stat.status());
  // `pid (comm) state ppid ...`: the name may hold spaces and parentheses, so
  // the fields are read after its last parenthesis.
  std::string rest = text.ok() ? text->substr(text->rfind(')') + 1) : " x 0";
  std::vector<std::string> fields =
      absl::StrSplit(rest, ' ', absl::SkipEmpty());
  pid_t parent = 0;
  // 0, which no parent is, when the line is not one of a process's.
  if (fields.size() < 2 || !absl::SimpleAtoi(fields[1], &parent)) return 0;
  return parent;
}

absl::Status SignalChildOf(pid_t pid, pid_t parent, int sig) {
  // Opened first: the pidfd pins this process, so that the check and the
  // signal are about the same one, whatever happens to the pid.
  absl::StatusOr<FileDescriptor> held = syscalls::pidfd_open(pid);
  if (!held.ok() || ProcessParentOf(pid) != parent) return absl::OkStatus();
  // ESRCH (it ended after the check) is the caller's to ignore.
  return syscalls::pidfd_send_signal(*held, sig);
}

absl::StatusOr<ChildResult> RunWatched(
    std::string_view program, std::span<const std::string> argv,
    const ChildOptions &options, const FileDescriptor &signals,
    absl::FunctionRef<void(std::string_view)> sink) {
  ASSIGN_OR_RETURN(auto pipe, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(pid_t child, syscalls::fork());
  if (child == 0) ExecChild(program, argv, options, pipe.second);
  // Left open here, the child's end would keep the read below from ending.
  LogIfFailed(pipe.second.Close(), "the child's end of the pipe is not closed");
  ChildResult result;
  // Chosen: one page, what a read of the pipe returns at most at once.
  constexpr size_t kChunkBytes = 4096;
  char buffer[kChunkBytes];
  while (true) {
    syscalls::PollEntry entries[] = {{.fd = pipe.first, .events = POLLIN},
                                     {.fd = signals, .events = POLLIN}};
    ASSIGN_OR_RETURN(int ready,
                     syscalls::poll(entries, absl::InfiniteDuration()));
    if (ready == 0) continue;
    if (entries[kSignalEntry].revents != 0) {
      KillTree(child, options.path);
      result.interrupted = true;
      break;
    }
    ASSIGN_OR_RETURN(size_t n, BackingRead(pipe.first, buffer, sizeof(buffer)));
    if (n == 0) break;
    sink(std::string_view(buffer, n));
  }
  // Nothing reads the pipe now: a child blocked writing ends on EPIPE.
  LogIfFailed(pipe.first.Close(), "the read end of the child's pipe");
  int wait_status = 0;
  while (true) {
    absl::StatusOr<pid_t> reaped = syscalls::waitpid(child, &wait_status, 0);
    if (reaped.ok()) break;
    if (StatusToErrno(reaped.status()) != EINTR) return reaped.status();
  }
  result.exit_code = WIFSIGNALED(wait_status)
                         ? kSignalStatusBase + WTERMSIG(wait_status)
                         : WEXITSTATUS(wait_status);
  return result;
}

}  // namespace dcfs
