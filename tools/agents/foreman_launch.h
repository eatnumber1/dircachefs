// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_LAUNCH_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_LAUNCH_H_

// `foreman launch` and `foreman stop` (design note section 2): the launch
// claims the lane, decides and sets up the branch, writes launch.json and
// starts the run owner detached, in its own session; it returns the run id at
// once. The owner (foreman_owner.h) is the only process that spawns children.

#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/foreman.pb.h"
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
  // What the run does besides its turns (LaunchSpec.mode). Every mode but
  // RUN_MODE_TURNS needs the two dashboard commands, and a write mode the
  // main repository the history checks run from.
  RunMode mode = RUN_MODE_TURNS;
  std::string parent;
  // The program and leading arguments of dashboard_lanes.py and dashboard.py.
  std::vector<std::string> dashboard_lanes_cmd;
  std::vector<std::string> dashboard_cmd;
  std::string main_repo;
  bool no_history_check = false;
  // The programs of the history checks.
  std::string bash_binary = "bash";
  std::string bazel_binary = "bazel";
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

// The F number a step label names: "F187" for "F187s3", "" for a label with
// none (foreman.py f_number_problem).
std::string FNumberOf(std::string_view step);

// The mode named by `--mode`, or kInvalidArgument.
absl::StatusOr<RunMode> ParseRunMode(std::string_view name);

// The main repository: `flag`, else `from_env` ($DCFS_MAIN_REPO), else
// `home`/Sources/dircachefs (foreman.py default_main_repo, the convention of
// dashboard_lanes.py too).
std::string MainRepoOf(std::string_view flag, std::string_view from_env,
                       std::string_view home);

// A dashboard command given as one flag: split at spaces, or `python3 -I` on
// `script` of the main repository when the flag is empty (foreman.py runs the
// sibling script with sys.executable -I).
std::vector<std::string> DashboardCommand(std::string_view flag,
                                          std::string_view main_repo,
                                          std::string_view script);

// kInvalidArgument when the lane is not a directory, the F number of
// the step was not issued or the options lack what the mode needs; all
// three come before the claim. kUnavailable when another run holds the lane
// (the refusal is recorded in the holder's journal as run 2),
// kFailedPrecondition or kInvalidArgument when preflight refuses; nothing is
// written in any refusal but that record.
absl::StatusOr<LaunchResult> Launch(test_first::CommandRunner &runner,
                                    const LaunchOptions &options);

// Asks the run's owner to stop: it signals its recorded live children, waits
// for them and ends (the journal's stop, signal, exit, stopped, release).
absl::Status RequestStop(std::string_view run_dir);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_LAUNCH_H_
