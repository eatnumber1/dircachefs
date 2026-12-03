// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A git for spool_runner_main_test that kills the merge runner right after the
// runner's git moved main. Run as the runner's git,
//   killing_git ARGS... -C REPOSITORY ARGS...
// it runs the real git with all of ARGS. When they hold `merge` and the HEAD of
// REPOSITORY moved, it then sends SIGKILL to its parent, the runner, which is
// waiting for it: a crash between the fast-forward of main and the record of
// it. A merge that moves nothing (a retry) kills nothing. The real git is
// Alpine's, where the test unpacks it.

// NOLINTNEXTLINE(modernize-deprecated-headers): SIGKILL is defined here.
#include <signal.h>
#include <sys/wait.h>  // WIFEXITED, WEXITSTATUS
#include <unistd.h>    // getppid

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls_process.h"

namespace {

namespace syscalls = dcfs::syscalls;

constexpr std::string_view kGit = "/usr/bin/git";
// What the stand-in exits with when it cannot run git or kill.
constexpr int kFailed = 2;

// The commit HEAD of `repository` names.
absl::StatusOr<std::string> Head(std::string_view repository) {
  std::vector<std::string> argv = {
      std::string(kGit), "-C", std::string(repository), "rev-parse", "HEAD"};
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(kGit, argv, dcfs::Capture::kStdout));
  if (run.wait_status != 0) {
    return dcfs::FailedPreconditionErrorBuilder()
           << "git rev-parse HEAD failed in " << repository;
  }
  return std::move(run.output);
}

// Runs the real git with `args` in a merge of `repository`, then kills the
// parent if HEAD moved: the status the program exits with.
absl::StatusOr<int> MergeThenKill(std::string_view repository,
                                  const std::vector<std::string> &args) {
  ASSIGN_OR_RETURN(std::string before, Head(repository));
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(kGit, args, dcfs::Capture::kNothing));
  ASSIGN_OR_RETURN(std::string after, Head(repository));
  if (before != after) {
    // getppid(2): "returns the process ID of the parent of the calling
    // process"; it has no error.
    RETURN_IF_ERROR(syscalls::kill(getppid(), SIGKILL));
  }
  return WIFEXITED(run.wait_status) ? WEXITSTATUS(run.wait_status) : kFailed;
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  std::vector<std::string> args(argv, argv + argc);
  // The real git's own name first; execve(2) takes an empty argv.
  if (args.empty()) args.emplace_back();
  args.front() = kGit;
  auto directory = absl::c_find(args, "-C");
  if (absl::c_linear_search(args, "merge") && directory != args.end() &&
      directory + 1 != args.end()) {
    absl::StatusOr<int> merged = MergeThenKill(*(directory + 1), args);
    if (!merged.ok()) {
      absl::FPrintF(stderr, "killing_git: %s\n", merged.status().ToString());
      return kFailed;
    }
    return *merged;
  }
  absl::Status run = syscalls::execv(kGit, args);
  absl::FPrintF(stderr, "killing_git: %s\n", run.ToString());
  return kFailed;
}
