// SPDX-License-Identifier: MIT
// The stand-in for merge_lane in spool_git_test, run by the merge runner as
//   merge_lane_fake GIT LANES [--check] --lane N --branch B
// in the runner's checkout (the test's GitPaths.merge_lane is
// `merge_lane_fake GIT LANES`). Without --check it does what the real one does
// there: it fetches refs/heads/B of LANES/lane-N and fast-forwards the
// checkout's branch to it, with the git at GIT. It refuses a branch whose name
// starts with "refused", as a failed gate would, and it fails when
// DCFS_MAIN_REPO does not name the directory it runs in, which the runner sets
// it to.
//
// --delete-main, which the runner never passes, makes it a merge_lane that
// exits 0 and leaves the checkout without refs/heads/main.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"

namespace {

namespace syscalls = dcfs::syscalls;

// A refusal by the gate, and anything else that stops the stand-in.
constexpr int kRefused = 1;
constexpr int kFailed = 2;

struct Arguments {
  std::string git;
  std::string lanes;
  bool check = false;
  bool delete_main = false;
  std::string lane;
  std::string branch;
};

// `args` without the program's own name.
absl::StatusOr<Arguments> Parse(const std::vector<std::string_view> &args) {
  if (args.size() < 2) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: merge_lane_fake GIT LANES [--check] --lane N --branch B";
  }
  Arguments parsed = {.git = std::string(args[0]),
                      .lanes = std::string(args[1])};
  for (size_t i = 2; i < args.size(); ++i) {
    std::string_view arg = args[i];
    bool has_value = i + 1 < args.size();
    if (arg == "--check") {
      parsed.check = true;
    } else if (arg == "--delete-main") {
      parsed.delete_main = true;
    } else if (arg == "--lane" && has_value) {
      parsed.lane = args[++i];
    } else if (arg == "--branch" && has_value) {
      parsed.branch = args[++i];
    } else {
      return dcfs::InvalidArgumentErrorBuilder() << "unknown argument " << arg;
    }
  }
  return parsed;
}

// The value of DCFS_MAIN_REPO, from /proc/self/environ: NAME=VALUE entries,
// each ended by a NUL (proc_pid_environ(5)); "" when it is not set.
absl::StatusOr<std::string> MainRepo() {
  ASSIGN_OR_RETURN(std::string environment,
                   dcfs::testonly::ReadFileToString("/proc/self/environ"));
  for (std::string_view entry :
       absl::StrSplit(environment, '\0', absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&entry, "DCFS_MAIN_REPO=")) {
      return std::string(entry);
    }
  }
  return "";
}

// `GIT ARGS...` in the current directory, its output this program's.
absl::Status Git(const Arguments &arguments, std::vector<std::string> args) {
  args.insert(args.begin(), arguments.git);
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(arguments.git, args,
                                    dcfs::Capture::kNothing));
  if (run.wait_status != 0) {
    return dcfs::FailedPreconditionErrorBuilder()
           << "git " << args[1] << " failed";
  }
  return absl::OkStatus();
}

// The stand-in's work once the gate passed.
absl::Status Merge(const Arguments &arguments) {
  if (arguments.delete_main) {
    return Git(arguments, {"update-ref", "-d", "refs/heads/main"});
  }
  if (arguments.check) {
    absl::PrintF("check passed: lane-%s %s\n", arguments.lane,
                 arguments.branch);
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(Git(arguments, {"fetch", "-q",
                                  absl::StrCat(arguments.lanes, "/lane-",
                                               arguments.lane),
                                  absl::StrCat("refs/heads/", arguments.branch)}));
  RETURN_IF_ERROR(Git(arguments, {"merge", "-q", "--ff-only", "FETCH_HEAD"}));
  absl::PrintF("merged: lane-%s %s\n", arguments.lane, arguments.branch);
  return absl::OkStatus();
}

// The status the program exits with.
int Run(const std::vector<std::string_view> &args) {
  absl::StatusOr<Arguments> arguments = Parse(args);
  if (!arguments.ok()) {
    absl::PrintF("merge_lane_fake: %s\n", arguments.status().ToString());
    return kFailed;
  }
  absl::StatusOr<std::string> main_repo = MainRepo();
  absl::StatusOr<std::string> directory = syscalls::getcwd();
  if (!main_repo.ok() || !directory.ok() || *main_repo != *directory) {
    absl::PrintF("merge_lane_fake: DCFS_MAIN_REPO is not the directory it runs "
                 "in (%s, %s)\n",
                 main_repo.ok() ? *main_repo : main_repo.status().ToString(),
                 directory.ok() ? *directory : directory.status().ToString());
    return kFailed;
  }
  if (absl::StartsWith(arguments->branch, "refused")) {
    absl::PrintF("gate: %s refused\n", arguments->branch);
    return kRefused;
  }
  absl::Status merged = Merge(*arguments);
  if (!merged.ok()) {
    absl::PrintF("merge_lane_fake: %s\n", merged.ToString());
    return kFailed;
  }
  return 0;
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  std::vector<std::string_view> args(argv, argv + argc);
  // execve(2) takes an empty argv; then there is no name to drop.
  if (!args.empty()) args.erase(args.begin());
  return Run(args);
}
