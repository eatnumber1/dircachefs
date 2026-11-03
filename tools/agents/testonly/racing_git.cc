// SPDX-License-Identifier: MIT
// A git for spool_git_test that races the merge runner. Run as
//   racing_git ARGS... fetch ... REPOSITORY REF
// it first moves REF of the repository REPOSITORY back to its parent, as the
// lane's own git might between the runner's read of the branch and its fetch.
// Then, as for any other command, it runs the real git with ARGS.... The real
// git is Alpine's, where spool_git_test unpacks it.

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls_process.h"

namespace {

namespace syscalls = dcfs::syscalls;

constexpr std::string_view kGit = "/usr/bin/git";
// What the stand-in exits with when it cannot race or run git.
constexpr int kFailed = 2;

// `git -C repository ARGS...`, which must exit 0: its standard output.
absl::StatusOr<std::string> Git(std::string_view repository,
                                std::vector<std::string> args) {
  std::string name = args.front();
  args.insert(args.begin(), {std::string(kGit), "-C", std::string(repository)});
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(kGit, args, dcfs::Capture::kStdout));
  if (run.wait_status != 0) {
    return dcfs::FailedPreconditionErrorBuilder()
           << "git " << name << " failed in " << repository;
  }
  return std::move(run.output);
}

// REF of `repository` names its first parent: "<rev>^ ... means the first
// parent of that commit object" (gitrevisions(7)). update-ref stores an object
// name (git-update-ref(1)), so rev-parse names the parent first.
absl::Status MoveBack(std::string_view repository, std::string_view ref) {
  ASSIGN_OR_RETURN(std::string parent,
                   Git(repository, {"rev-parse", "--verify",
                                    absl::StrCat(ref, "^")}));
  return Git(repository, {"update-ref", std::string(ref),
                          std::string(absl::StripTrailingAsciiWhitespace(
                              parent))})
      .status();
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  std::vector<std::string> args(argv, argv + argc);
  if (args.size() > 2 && absl::c_linear_search(args, "fetch")) {
    absl::Status moved = MoveBack(args[args.size() - 2], args.back());
    if (!moved.ok()) {
      absl::FPrintF(stderr, "racing_git: %s\n", moved.ToString());
      return kFailed;
    }
  }
  // The real git's own name first; execve(2) takes an empty argv.
  if (args.empty()) args.emplace_back();
  args.front() = kGit;
  absl::Status run = syscalls::execv(kGit, args);
  absl::FPrintF(stderr, "racing_git: %s\n", run.ToString());
  return kFailed;
}
