// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The production Runner of lane_acceptance: runs each command in the sandbox
// by starting the real lane_sandbox_launcher (argv from LauncherArgv) as the
// invoking user, and the kill path by killing a launcher that holds a daemon
// and watching every process below it die.

#ifndef TOOLS_AGENTS_LANE_ACCEPTANCE_RUNNER_H_
#define TOOLS_AGENTS_LANE_ACCEPTANCE_RUNNER_H_

#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/lane_acceptance.h"

namespace dcfs::lane_acceptance {

class LauncherRunner : public Runner {
 public:
  explicit LauncherRunner(LauncherSpec spec) : spec_(std::move(spec)) {}

  // Starts the launcher with standard input from /dev/null, reads its output
  // (and the status stream, if asked) to their ends and waits for it. The
  // error is a failure to start, read or wait, not a command that failed.
  absl::StatusOr<Response> Run(const Request &request) override;

  // Starts a launcher whose command leaves a daemon in its own session behind
  // and waits for input, waits until the daemon is up, collects the processes
  // below the launcher, kills the launcher with SIGKILL, and waits (on pidfds)
  // for every one of them to die.
  absl::StatusOr<KillReport> KillPath() override;

 private:
  LauncherSpec spec_;
};

// The production Workspace: asks `git` (the program's path) in `directory`
// for `rev-parse HEAD` (or uses `commit` when it is not empty) and for `status
// --porcelain`, the tree being clean when that prints nothing.
class GitWorkspace : public Workspace {
 public:
  GitWorkspace(std::string git, std::string directory, std::string commit)
      : git_(std::move(git)),
        directory_(std::move(directory)),
        commit_(std::move(commit)) {}

  absl::StatusOr<WorkspaceState> State() override;

 private:
  std::string git_;
  std::string directory_;
  std::string commit_;
};

// What a run of the checks in the sandbox is given.
struct SandboxRun {
  std::string launcher;
  std::string bwrap;
  std::string home;
  // The directory (from MakeScratch) that holds all the run writes.
  std::string scratch;
  // The workspace `bazel run` was started from (BUILD_WORKSPACE_DIRECTORY);
  // empty when there is none. Its .bazelversion is the version the bazel check
  // expects the sandbox's bazel to print.
  std::string workspace;
  bool kvm = false;           // also run the opt-in kvm check
  bool keep_scratch = false;  // leave the scratch for the caller to look at
  HostPaths host;             // where the facts are read; the real host's
};

// Makes the layout in `run.scratch`, reads the facts of the host, runs every
// check through a LauncherRunner over the layout, and removes the scratch
// unless `run.keep_scratch`. The checks' results go to `results`; the error is
// a layout that could not be made, with `results` untouched.
absl::Status RunInSandbox(const SandboxRun &run,
                          std::vector<CheckResult> &results);

}  // namespace dcfs::lane_acceptance

#endif  // TOOLS_AGENTS_LANE_ACCEPTANCE_RUNNER_H_
