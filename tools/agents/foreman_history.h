// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_HISTORY_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_HISTORY_H_

// The history checks of a step branch (foreman.py run_history_checks): main's
// commit_subjects.sh on the commits above the base, and main's test_first_tool
// on them, both run from a checkout of main's tip beside the lane,
// `<lane>.gate` (a branch that changed the checker was judged by the
// changed checker, and main's checker rejected the slice).

#include <string>
#include <string_view>
#include <vector>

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
  // Only list the commits above the base (--no_history_check: a job that is
  // not a plan step still has to have made a commit).
  bool list_only = false;
};

// Runs the checks. A check that exits non-zero is a finding in the outcome;
// the error is for a command that could not be run, or git failing to read
// main or to check it out at `<lane>.gate` (the worker cannot fix those). The
// checkout is persistent: it is made when it is not there, moved to main's tip
// on every run, and left as it is after the run, with Bazel's output base in
// it (a lane exists to keep a warm Bazel cache).
absl::StatusOr<HistoryOutcome> RunHistoryChecks(
    test_first::CommandRunner &runner, const HistoryOptions &options);

// The gate checkout of a lane (RunHistoryChecks makes it).
std::string GatePath(std::string_view lane);

// The verdicts, as summary.md shows them: `commit subjects ok; test first
// FAILED (exit 1)`.
std::string DescribeHistory(const HistoryOutcome &outcome);

// The commands, exit codes and output of the checks (history1.out).
std::string HistoryReport(const HistoryOutcome &outcome);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_HISTORY_H_
