// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_OWNER_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_OWNER_H_

// The run owner: the only process that spawns a run's children. Its states
// and steps are those of formal/foreman.tla (design note section 3):
//
//   Admit -> (Reserve -> Spawn -> ChildExit)* -> Complete -> Release
//   RequestStop -> Signal* -> ChildExit* -> EndStop -> Release
//
// each step journaled (foreman_journal.h) before the next. The owner ends
// only when every child it recorded has been reaped: it blocks in poll(2) on
// the children's pidfds and on the run's control directory, with no timer.

#include <string>
#include <string_view>

#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_claim.h"

namespace dcfs::foreman {

// The names in a run directory.
inline constexpr std::string_view kLaunchFile = "launch.json";
inline constexpr std::string_view kJournalFile = "journal.jsonl";
inline constexpr std::string_view kChildrenFile = "children.json";
inline constexpr std::string_view kOwnerLog = "owner.log";
// The directory the owner watches, and the file in it that asks for a stop.
inline constexpr std::string_view kControlDir = "control";
inline constexpr std::string_view kStopFile = "stop";

// Turns the calling process, a fork of the launcher, into the run's owner:
// its own session, no terminal, standard output and error in owner.log. Runs
// the run to its end and returns the process's exit status (0 for a run that
// completed or stopped). `claim` is the lane's claim, which the owner holds
// until it returns.
int RunOwnerProcess(const LaunchSpec &launch, std::string_view run_dir,
                    Claim claim);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_OWNER_H_
