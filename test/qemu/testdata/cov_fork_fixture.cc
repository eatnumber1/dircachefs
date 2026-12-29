// Step 26.14f: what a fork does to source-based coverage in continuous mode,
// for //test/qemu:coverage_pipeline_test.
//
//   cov_fork_fixture twice   a function that returns in both processes (what
//                            ForkDaemon did): the processes share the
//                            profile's counters, the function is entered once
//                            and left twice, and llvm-cov derives a negative
//                            count (printed as 4294967295, DA lines as 2^64-1)
//   cov_fork_fixture split   the same job with bedrock::ForkSplit, which
//   returns
//                            in the child only: every count is right
//
//   cov_fork_fixture exec    a function that forks a child which execs (what
//                            testutil sync-point did, inline): the child
//                            never returns, yet the same artifact appears
//   cov_fork_fixture execsplit  the same job through ForkExec(), whose child
//                            runs in a function of its own: every count is
//                            right (the boundary does it, not the attribute)
//
// The first two modes fork one child that exits 0 after `Child()` and a
// parent that waits for it. The parent's work is `Parent()`, the child's
// `Child()`: each runs once per fixture run, so the lcov must say 1 for each.
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstddef>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/fork_split.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls_process.h"

namespace {

constexpr int kExecFailed = 127;  // the shell's status for a failed exec
constexpr int kSignalBase = 128;  // and for a death by signal

struct Forked {
  std::optional<int> parent_status;
};

// Returns in the parent and in the child.
Forked ForkAndReturnTwice() {
  pid_t child = fork();
  if (child < 0) return Forked{.parent_status = 1};
  if (child == 0) return Forked{};
  int wait_status = 0;
  if (waitpid(child, &wait_status, 0) < 0) {
    return Forked{.parent_status = 1};
  }
  return Forked{.parent_status = WIFEXITED(wait_status) ? 0 : 1};
}

int Parent() { return 0; }
int Child() { return 0; }

int Twice() {
  Forked forked = ForkAndReturnTwice();
  if (forked.parent_status.has_value()) {
    return *forked.parent_status == 0 ? Parent() : 1;
  }
  return Child();
}

// The same job with ForkSplit: only the child returns.
int Split() {
  absl::StatusOr<int> child =
      dcfs::ForkSplit([]() -> absl::StatusOr<int> { return Child(); },
                      [](pid_t pid) {
                        int wait_status = 0;
                        if (waitpid(pid, &wait_status, 0) < 0) return 1;
                        return WIFEXITED(wait_status) ? Parent() : 1;
                      });
  return child.ok() ? *child : 1;
}

// The shape of testutil's sync-point: fork inline, the child execs.
int Exec() {
  int status = 0;
  absl::StatusOr<pid_t> pid = dcfs::syscalls::fork();

  if (pid.ok() && *pid == 0) {
    // execv(2) only returns on failure.
    dcfs::syscalls::_exit(
        dcfs::syscalls::execv("/bin/true", {{"true"}}).ok() ? 0 : kExecFailed);
  }
  if (!pid.ok() || !dcfs::syscalls::waitpid(*pid, &status, 0).ok()) {
    status = 1;
  } else {
    status = WIFEXITED(status) ? WEXITSTATUS(status)
                               : kSignalBase + WTERMSIG(status);
  }
  return status;
}

// The same job through ForkExec(), testutil's fork_exec(): the child's whole
// life is here, not in the caller. The attribute only drops this function's
// own zero lines; the function boundary is what keeps the counts right.
__attribute__((no_profile_instrument_function)) absl::StatusOr<pid_t>
ForkExec() {
  absl::StatusOr<pid_t> pid = dcfs::syscalls::fork();

  if (!pid.ok() || *pid != 0) return pid;
  // execv(2) only returns on failure.
  dcfs::syscalls::_exit(
      dcfs::syscalls::execv("/bin/true", {{"true"}}).ok() ? 0 : kExecFailed);
}

int ExecSplit() {
  int status = 0;
  absl::StatusOr<pid_t> pid = ForkExec();

  if (!pid.ok() || !dcfs::syscalls::waitpid(*pid, &status, 0).ok()) {
    status = 1;
  } else {
    status = WIFEXITED(status) ? WEXITSTATUS(status)
                               : kSignalBase + WTERMSIG(status);
  }
  return status;
}

}  // namespace

int main(int argc, char *argv[]) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::string_view mode = args.size() == 2 ? args[1] : "";
  if (mode == "twice") return Twice();
  if (mode == "split") return Split();
  if (mode == "exec") return Exec();
  if (mode == "execsplit") return ExecSplit();
  return 2;
}
