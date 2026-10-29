// SPDX-License-Identifier: MIT
// The production Runner of lane_acceptance: runs each command in the sandbox
// by starting the real lane_sandbox_launcher (argv from LauncherArgv) as the
// invoking user, and the kill path by killing a launcher that holds a daemon
// and watching every process below it die.

#ifndef TOOLS_AGENTS_LANE_ACCEPTANCE_RUNNER_H_
#define TOOLS_AGENTS_LANE_ACCEPTANCE_RUNNER_H_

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

}  // namespace dcfs::lane_acceptance

#endif  // TOOLS_AGENTS_LANE_ACCEPTANCE_RUNNER_H_
