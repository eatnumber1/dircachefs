// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A git for spool_git_test that is killed by a signal. Run as the runner's git,
// it sends itself SIGKILL, as an out-of-memory kill would, when its arguments
// hold the word in the environment variable DYING_GIT_MATCH; with that unset
// it dies on `rev-list` or `cat-file`, when it checks or lists objects. Any
// other command runs the real git with its arguments. The real git is Alpine's,
// where the test unpacks it.

// NOLINTNEXTLINE(modernize-deprecated-headers): SIGKILL is defined here.
#include <signal.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"

namespace {

namespace syscalls = dcfs::syscalls;

constexpr std::string_view kGit = "/usr/bin/git";
// What the stand-in exits with when it cannot die or run git.
constexpr int kFailed = 2;

std::string MatchPattern() {
  for (std::string_view entry : syscalls::environment()) {
    if (absl::ConsumePrefix(&entry, "DYING_GIT_MATCH=")) {
      return std::string(entry);
    }
  }
  return "";
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  std::vector<std::string> args(argv, argv + argc);
  std::string match = MatchPattern();
  bool should_die = false;
  if (!match.empty()) {
    should_die = absl::c_linear_search(args, match);
  } else {
    should_die = absl::c_linear_search(args, "rev-list") ||
                 absl::c_linear_search(args, "cat-file");
  }
  if (should_die) {
    // SIGKILL "cannot be caught, blocked, or ignored" (signal(7)), and pause(2)
    // sleeps "until a signal is delivered that either terminates the process"
    // or is caught: once the kill is sent, the process ends by it.
    absl::Status killed = syscalls::kill(syscalls::getpid(), SIGKILL);
    if (killed.ok()) killed = syscalls::pause();
    absl::FPrintF(stderr, "dying_git: %s\n", killed.ToString());
    return kFailed;
  }
  // The real git's own name first; execve(2) takes an empty argv.
  if (args.empty()) args.emplace_back();
  args.front() = kGit;
  absl::Status run = syscalls::execv(kGit, args);
  absl::FPrintF(stderr, "dying_git: %s\n", run.ToString());
  return kFailed;
}
