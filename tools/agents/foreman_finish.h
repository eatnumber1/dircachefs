// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_FINISH_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_FINISH_H_

// What a run leaves when it ends (foreman.py finish, generate_summary,
// save_report, build_tokens and record_ledger_row): tokens.json, summary.md,
// report.md, the ledger row and the dashboard refresh. The functions here
// build the texts and the command lines; the owner writes the files and runs
// the commands, and journals each.

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {

// One turn of a role, as tokens.json records it.
struct Session {
  // foreman.py's roles: `single` (a worker with no review), `worker`, `review`.
  std::string role;
  // The files of the turn (`worker`, `review1`).
  std::string name;
  // The model the turn asked for.
  std::string model;
  TurnResult::Usage usage;
  // The calls the CLI refused, one line each.
  std::vector<std::string> denials;
};

// tokens.json (foreman.py build_tokens): `sessions` and `total`, where a
// figure that is unknown in any session is null in the total.
absl::StatusOr<std::string> TokensJson(const std::vector<Session> &sessions);

struct SummaryInput {
  std::string step;
  std::string lane;
  std::string branch;
  std::string base;
  RunMode mode = RUN_MODE_SINGLE;
  // Why the run failed; "" for a run that did not.
  std::string error;
  // `git log --oneline base..HEAD` and `git status --short` of the lane.
  std::string commits;
  std::string uncommitted;
  // The reviewer's text (orchestrator mode).
  std::string last_review;
  // One line per history check, when the run checks its history.
  bool checked_history = false;
  std::vector<std::string> history;
  std::vector<Session> sessions;
};

// summary.md (foreman.py generate_summary). The quota section is not written:
// the meters are not ported yet.
std::string SummaryMarkdown(const SummaryInput &input);

// report.md: the worker's text less its JOB-COMPLETE line (save_report).
std::string ReportMarkdown(std::string_view text);

struct LedgerInput {
  // The program and leading arguments of dashboard_lanes.py.
  std::vector<std::string> dashboard_lanes_cmd;
  std::string step;
  RunMode mode = RUN_MODE_SINGLE;
  // The step whose subagent delegated this run; "" for none.
  std::string parent;
  bool failed = false;
  // The review rounds that ran.
  int rounds = 0;
  std::vector<Session> sessions;
};

// The commands that add the run's ledger rows, one per requested model so that
// review spend is not charged to the worker's model; the rounds go on the
// first row (foreman.py record_ledger_row).
std::vector<std::vector<std::string>> LedgerCommands(const LedgerInput &input);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_FINISH_H_
