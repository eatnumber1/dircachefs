// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_wrapup.h"

#include <fcntl.h>
#include <sys/types.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_finish.h"
#include "tools/agents/foreman_history.h"
#include "tools/agents/foreman_io.h"
#include "tools/agents/foreman_journal.h"
#include "tools/test_first.h"

namespace dcfs::foreman {
namespace {

// The roles of formal/foreman.tla (Roles).
constexpr std::string_view kWorker = "worker";
constexpr std::string_view kReviewer = "reviewer";

// The mode of a run's files: rw-r--r--, as the owner's other files.
constexpr mode_t kFileMode = 0644;

std::string FailedNames(const HistoryOutcome &outcome) {
  std::vector<std::string> failed;
  for (const HistoryCheck &check : outcome.checks) {
    if (!check.ok) {
      failed.push_back(
          absl::StrCat(check.name, " (exit ", check.exit_code, ")"));
    }
  }
  return absl::StrJoin(failed, ", ");
}

// Prints what went wrong with a command whose failure fails nothing.
void Report(std::string_view what,
            const absl::StatusOr<test_first::CommandResult> &result) {
  if (!result.ok()) {
    LOG(WARNING) << "foreman: " << what << ": " << result.status();
  } else if (result->exit_code != 0) {
    LOG(WARNING) << "foreman: " << what << ": exit " << result->exit_code
                 << ": " << result->output;
  }
}

bool Succeeded(const absl::StatusOr<test_first::CommandResult> &result) {
  return result.ok() && result->exit_code == 0;
}

}  // namespace

std::vector<std::string_view> Wrapup::Roles() const {
  if (launch_.mode() == RUN_MODE_SINGLE ||
      launch_.mode() == RUN_MODE_READ_ONLY) {
    return {kWorker};
  }
  return {kWorker, kReviewer};
}

std::string Wrapup::error() const {
  return error_.empty() ? history_error_ : error_;
}

absl::StatusOr<bool> Wrapup::TurnEnded(std::string_view role,
                                       const TurnResult &result) {
  turns_[std::string(role)] = result;
  if (!Active() || role != kWorker) return true;
  // foreman.py run_opencode: a turn is ok when it ended cleanly and said
  // JOB-COMPLETE.
  if (!result.ended_cleanly()) {
    error_ = result.error().description();
    return false;
  }
  if (!result.job_complete()) {
    error_ = "opencode ended without JOB-COMPLETE";
    return false;
  }
  if (launch_.mode() == RUN_MODE_READ_ONLY) {
    RETURN_IF_ERROR(WriteRunFile("report.md", ReportMarkdown(result.text())));
    RETURN_IF_ERROR(
        journal_.Record({.action = "report_written", .role = "worker"}));
    return true;
  }
  RETURN_IF_ERROR(CheckHistory());
  return error_.empty();
}

absl::Status Wrapup::CheckHistory() {
  HistoryOptions options = HistoryOptionsOfRun();
  // The run's to release only once the check placed the checkout: a check that
  // failed before that, or found nothing above the base, leaves the one that
  // is there to the run that made it.
  bool gate_placed = false;
  absl::StatusOr<HistoryOutcome> outcome =
      RunHistoryChecks(runner_, options, &gate_placed);
  gate_made_ = gate_made_ || gate_placed;
  if (!outcome.ok()) {
    // Git or a check's program failed: the worker cannot fix it, and the run
    // says so.
    error_ = outcome.status().ToString();
    return absl::OkStatus();
  }
  // A worker that said JOB-COMPLETE with nothing committed was reported done.
  if (outcome->commits.empty()) {
    error_ = absl::StrCat("the worker made no commit above ", launch_.base());
    return absl::OkStatus();
  }
  if (launch_.no_history_check()) return absl::OkStatus();
  checked_history_ = true;
  history_.push_back(absl::StrCat("after worker: ", DescribeHistory(*outcome)));
  RETURN_IF_ERROR(WriteRunFile("history1.out", HistoryReport(*outcome)));
  RETURN_IF_ERROR(
      journal_.Record({.action = "history_checked", .role = "worker"}));
  std::string failed = FailedNames(*outcome);
  if (!failed.empty()) {
    history_error_ = absl::StrCat("history check failed: ", failed);
  }
  return absl::OkStatus();
}

HistoryOptions Wrapup::HistoryOptionsOfRun() const {
  return {.lane = launch_.lane(),
          .base = launch_.base(),
          .main_repo = launch_.main_repo(),
          .bash = launch_.bash_binary(),
          .bazel = launch_.bazel_binary(),
          .list_only = launch_.no_history_check()};
}

absl::Status Wrapup::ReleaseGate() {
  if (!gate_made_) return absl::OkStatus();
  gate_made_ = false;
  std::string why = foreman::ReleaseGate(runner_, HistoryOptionsOfRun());
  if (why.empty()) return absl::OkStatus();
  std::string note = absl::StrCat("gate checkout not released: ", why);
  LOG(WARNING) << "foreman: " << note;
  history_.push_back(note);
  // A run that stopped or failed has no summary.md to carry the note: the
  // journal says that it happened and a file of the run says why.
  RETURN_IF_ERROR(WriteRunFile("gate_release.out", absl::StrCat(note, "\n")));
  return journal_.Record({.action = "gate_not_released"});
}

absl::Status Wrapup::WriteRunFile(std::string_view name,
                                  std::string_view text) {
  // O_EXCL: a run's file is written once.
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open(absl::StrCat(run_dir_, "/", name),
                                  O_WRONLY | O_CREAT | O_EXCL, kFileMode));
  RETURN_IF_ERROR(WriteAll(file, text));
  RETURN_IF_ERROR(backing::Fsync(file));
  return FsyncDirectory(run_dir_);
}

// `git -C lane args...`: git's output, whatever its exit, which summary.md
// shows as it is.
absl::StatusOr<std::string> Wrapup::Git(std::vector<std::string> args) {
  std::vector<std::string> argv = {"git", "-C", launch_.lane()};
  argv.insert(argv.end(), args.begin(), args.end());
  ASSIGN_OR_RETURN(test_first::CommandResult result, runner_.Run(argv));
  return std::move(result.output);
}

std::vector<Session> Wrapup::Sessions() const {
  std::vector<Session> sessions;
  for (std::string_view role : {kWorker, kReviewer}) {
    auto turn = turns_.find(std::string(role));
    if (turn == turns_.end()) continue;
    Session session;
    if (role == kWorker) {
      session.role =
          launch_.mode() == RUN_MODE_ORCHESTRATOR ? "worker" : "single";
      session.name = "worker";
      session.model = launch_.model();
    } else {
      session.role = "review";
      session.name = "review1";
      session.model = launch_.reviewer_model().empty()
                          ? launch_.model()
                          : launch_.reviewer_model();
    }
    session.usage = turn->second.usage();
    session.denials.assign(turn->second.denials().begin(),
                           turn->second.denials().end());
    sessions.push_back(std::move(session));
  }
  return sessions;
}

absl::Status Wrapup::Finish() {
  std::vector<Session> sessions = Sessions();
  ASSIGN_OR_RETURN(std::string tokens, TokensJson(sessions));
  RETURN_IF_ERROR(WriteRunFile("tokens.json", tokens));
  RETURN_IF_ERROR(journal_.Record({.action = "tokens_written"}));

  SummaryInput summary = {
      .step = launch_.step(),
      .lane = launch_.lane(),
      .branch = launch_.branch(),
      .base = launch_.base(),
      .mode = launch_.mode(),
      .error = error(),
      .checked_history = checked_history_ || !history_.empty(),
      .history = history_,
      .sessions = sessions};
  if (launch_.mode() != RUN_MODE_READ_ONLY) {
    ASSIGN_OR_RETURN(
        summary.commits,
        Git({"log", "--oneline", absl::StrCat(launch_.base(), "..HEAD")}));
    ASSIGN_OR_RETURN(summary.uncommitted, Git({"status", "--short"}));
  }
  auto review = turns_.find(std::string(kReviewer));
  if (review != turns_.end()) summary.last_review = review->second.text();
  RETURN_IF_ERROR(WriteRunFile("summary.md", SummaryMarkdown(summary)));
  RETURN_IF_ERROR(journal_.Record({.action = "summary_written"}));

  LedgerInput ledger = {
      .dashboard_lanes_cmd = {launch_.dashboard_lanes_cmd().begin(),
                              launch_.dashboard_lanes_cmd().end()},
      .step = launch_.step(),
      .mode = launch_.mode(),
      .parent = launch_.parent(),
      .failed = !error().empty(),
      .rounds = review != turns_.end() ? 1 : 0,
      .sessions = sessions};
  bool added = true;
  for (const std::vector<std::string> &argv : LedgerCommands(ledger)) {
    absl::StatusOr<test_first::CommandResult> result = runner_.Run(argv);
    Report("ledger", result);
    added = added && Succeeded(result);
  }
  if (!added) return absl::OkStatus();
  return journal_.Record({.action = "ledger_added"});
}

void Wrapup::RefreshDashboard() {
  std::vector<std::string> argv(launch_.dashboard_cmd().begin(),
                                launch_.dashboard_cmd().end());
  argv.emplace_back("refresh");
  Report("dashboard refresh", runner_.Run(argv));
}

}  // namespace dcfs::foreman
