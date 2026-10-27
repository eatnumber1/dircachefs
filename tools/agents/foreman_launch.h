// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_LAUNCH_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_LAUNCH_H_

// `foreman launch` and `foreman stop` (design note section 2): the launch
// claims the lane, decides and sets up the branch, writes launch.json and
// starts the run owner detached, in its own session; it returns the run id at
// once. The owner (foreman_owner.h) is the only process that spawns children.

#include <sys/types.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/foreman_children.h"
#include "tools/agents/foreman_preflight.h"
#include "tools/test_first.h"

namespace dcfs::foreman {

struct LaunchOptions {
  std::string lane;
  std::string branch;
  std::string step;
  std::string base = "main";
  // The directory that holds the run directories.
  std::string runs_dir;
  std::string launcher_address;
  // The shell command lines of the two roles, for the backend "".
  std::string worker_command;
  std::string reviewer_command;
  // The backend of both roles (LaunchSpec.backend): "" runs the commands
  // above, "opencode" runs the program and the prompts below.
  std::string backend;
  std::string backend_binary;
  std::string model;
  std::string reviewer_model;
  std::string worker_prompt;
  std::string reviewer_prompt;
  Existing existing = Existing::kContinue;
  // How the owner's start time is read for owner.pid: a test makes it fail,
  // which no owner can be made to cause from outside (/proc/PID/stat of a
  // child of the launcher is readable even when the child is a zombie).
  absl::StatusOr<std::string> (*start_ticks)(pid_t) = ProcessStartTicks;
};

struct LaunchResult {
  std::string run_id;
  std::string run_dir;
};

// kUnavailable when another run holds the lane (the refusal is recorded in
// the holder's journal as run 2), kFailedPrecondition or kInvalidArgument
// when preflight refuses; nothing is written in either case but that record.
absl::StatusOr<LaunchResult> Launch(test_first::CommandRunner &git,
                                    const LaunchOptions &options);

// Asks the run's owner to stop: it signals its recorded live children, waits
// for them and ends (the journal's stop, signal, exit, stopped, release).
absl::Status RequestStop(std::string_view run_dir);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_LAUNCH_H_
