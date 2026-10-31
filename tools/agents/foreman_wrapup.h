// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_WRAPUP_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_WRAPUP_H_

// What the run owner does around the turns of a run that has a mode
// (LaunchSpec.mode other than RUN_MODE_TURNS): judges the worker's turn,
// checks the branch's history, and at the end writes tokens.json, summary.md
// and report.md, adds the ledger row and refreshes the dashboard (foreman.py
// run_rounds and finish). Each file and command is a journal event.

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_finish.h"
#include "tools/agents/foreman_history.h"
#include "tools/agents/foreman_journal.h"
#include "tools/test_first.h"

namespace dcfs::foreman {

class Wrapup {
 public:
  // `journal` and `runner` outlive the Wrapup.
  Wrapup(const LaunchSpec &launch, std::string run_dir, Journal &journal,
         test_first::CommandRunner &runner)
      : launch_(launch),
        run_dir_(std::move(run_dir)),
        journal_(journal),
        runner_(runner) {}

  // Whether the run has a mode, and so a wrap-up.
  bool Active() const { return launch_.mode() != RUN_MODE_TURNS; }

  // The roles the mode runs, in order.
  std::vector<std::string_view> Roles() const;

  // Takes the turn of `role` that has ended. After the worker's: judges it
  // and, in a write run, lists the commits and checks the history. Returns
  // false when the run goes no further (the worker failed, or committed
  // nothing); `error()` says why. An error status is for what the owner
  // cannot go on after (a journal that cannot be written).
  absl::StatusOr<bool> TurnEnded(std::string_view role,
                                 const TurnResult &result);

  // Why the run failed, "" while it has not. A history check that failed is
  // an error only at the end, after the review (there is no fix round yet).
  std::string error() const;

  // Writes tokens.json and summary.md and adds the ledger row, journaling
  // each. A ledger row that cannot be added is reported, never fatal.
  absl::Status Finish();

  // Gives back the gate checkout the history checks made (ReleaseGate), once:
  // later calls do nothing, and so does a call when no check made one. A
  // release that fails is a line of the history check in summary.md, so it
  // comes before Finish, a warning in the owner's log, the event
  // `gate_not_released` in the journal and the file gate_release.out of the run
  // directory (a run that stops has no summary); it never changes the run's
  // verdict. An error status is for a journal or a file that cannot be written.
  absl::Status ReleaseGate();

  // `dashboard.py refresh`; a failure is only reported.
  void RefreshDashboard();

 private:
  absl::Status WriteRunFile(std::string_view name, std::string_view text);
  absl::Status CheckHistory();
  HistoryOptions HistoryOptionsOfRun() const;
  absl::StatusOr<std::string> Git(std::vector<std::string> args);
  std::vector<Session> Sessions() const;

  const LaunchSpec &launch_;
  std::string run_dir_;
  Journal &journal_;
  test_first::CommandRunner &runner_;
  std::map<std::string, TurnResult> turns_;
  std::string error_;
  std::string history_error_;
  bool checked_history_ = false;
  // The history checks may have made the gate checkout, which this run then
  // owes back: set before they run, since a check that fails or a stop in the
  // middle of one leaves the checkout behind.
  bool gate_made_ = false;
  std::vector<std::string> history_;
};

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_WRAPUP_H_
