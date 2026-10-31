// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_HISTORY_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_HISTORY_H_

// The history checks of a step branch (foreman.py run_history_checks): main's
// commit_subjects.sh on the commits above the base, and main's test_first_tool
// on them, both run from a checkout of main's tip beside the lane,
// `<lane>.gate` (a branch that changed the checker was judged by the
// changed checker, and main's checker rejected the slice).

#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "tools/test_first.h"

namespace dcfs::foreman {

struct HistoryCheck {
  // What summary.md and the fix prompt call it: `commit subjects` or
  // `test first`.
  std::string name;
  // The command line; "" for a check that did not run.
  std::string command;
  int exit_code = 0;
  bool ok = true;
  // Standard output and error, or why the check did not run.
  std::string output;
};

struct HistoryOutcome {
  // The commits above the base, oldest first. None: nothing was checked.
  std::vector<std::string> commits;
  std::vector<HistoryCheck> checks;
};

struct HistoryOptions {
  std::string lane;
  // The ref the branch started at; its commits are `base..HEAD`.
  std::string base;
  // The repository whose `main` the checks run from.
  std::string main_repo;
  // The programs the checks run (foreman.py bash_bin, bazel_bin): looked up
  // in PATH unless they have a '/'. The Bazel is the one main's gate
  // (tools/agents/bazel_gate.py in the gate checkout) runs: its name must be
  // `bazel` or `bazelisk`, as the gate requires.
  std::string bash = "bash";
  std::string bazel = "bazel";
  // Where the processes of the machine are listed (proc(5)); a test points it
  // at a tree of its own.
  std::string proc_root = "/proc";
  // Only list the commits above the base (--no_history_check: a job that is
  // not a plan step still has to have made a commit).
  bool list_only = false;
};

// Runs the checks. A check that exits non-zero is a finding in the outcome;
// the error is for a command that could not be run, or git failing to read
// main or to check it out at `<lane>.gate` (the worker cannot fix those).
// `*gate_placed`, when given, says whether the run got as far as placing the
// gate checkout (it read main, pruned stale registrations, and went on to
// create or move `<lane>.gate`), whatever the result: the checkout is the
// caller's to release only then, and a run that failed before that has touched
// none that another run made.
absl::StatusOr<HistoryOutcome> RunHistoryChecks(
    test_first::CommandRunner &runner, const HistoryOptions &options,
    bool *absl_nullable gate_placed = nullptr);

// The gate checkout of a lane (RunHistoryChecks makes it, ReleaseGate gives it
// back).
std::string GatePath(std::string_view lane);

// The pids, in ascending order, of the processes working in `gate`: those whose
// directory is the gate or below it (proc(5): /proc/PID/cwd is a symbolic link
// to the current working directory of the process), found under `proc_root`.
// Not `self` (the run's owner), not its children (the run is ending, so they
// are done), and not the checkout's Bazel server, whose command line starts
// with `bazel(<name of the gate>)` and which ReleaseGate shuts down itself. A
// process that this user cannot inspect (proc(5) allows the directory link to
// its owner and root) or that exits meanwhile is not counted: it is not one of
// the agent's own.
absl::StatusOr<std::vector<pid_t>> GateUsers(std::string_view gate,
                                             std::string_view proc_root,
                                             pid_t self);

// Gives back the gate checkout that the history checks made, whatever their
// result: `bazel shutdown`, then `bazel clean --expunge` to free the output
// base (hundreds of thousands of inodes; three inode emergencies on
// 2026-10-31), both in the gate and through its Bazel gate, then
// `git worktree remove --force` and `git worktree prune` from the lane
// (https://git-scm.com/docs/git-worktree). Returns why the checkout was not
// released, "" when it was. A failing step stops the release, and a checkout
// that a process other than the run's own works in (GateUsers) is left alone:
// two runs on one lane share it. `<lane>.gate` is the only directory removed;
// `git worktree prune` also drops other dead registrations of the lane.
std::string ReleaseGate(test_first::CommandRunner &runner,
                        const HistoryOptions &options);

// The verdicts, as summary.md shows them: `commit subjects ok; test first
// FAILED (exit 1)`.
std::string DescribeHistory(const HistoryOutcome &outcome);

// The commands, exit codes and output of the checks (history1.out).
std::string HistoryReport(const HistoryOutcome &outcome);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_HISTORY_H_
