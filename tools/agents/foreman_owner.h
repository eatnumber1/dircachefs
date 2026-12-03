// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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

#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/syscalls_process.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_claim.h"
#include "tools/agents/foreman_journal.h"

namespace dcfs::foreman {

// The names in a run directory.
inline constexpr std::string_view kLaunchFile = "launch.json";
inline constexpr std::string_view kJournalFile = "journal.jsonl";
inline constexpr std::string_view kChildrenFile = "children.json";
inline constexpr std::string_view kOwnerLog = "owner.log";
inline constexpr std::string_view kOwnerPidFile = "owner.pid";
// The directory the owner watches, and the file in it that asks for a stop.
inline constexpr std::string_view kControlDir = "control";
inline constexpr std::string_view kStopFile = "stop";

// What reaps a child: syscalls::waitid in production. The owner takes it so
// that a test can make the reap fail, which no child of the owner can be made
// to do from outside (an ignored SIGCHLD is not passed through exec by sh or
// env, and the launcher's own git runs would fail first).
using WaitFn = absl::StatusOr<syscalls::WaitIdResult> (*)(pid_t pid,
                                                          int options);

// Runs the run in the calling process to its end: the owner without the
// process work of RunOwnerProcess. `environment` (NAME=value each) is what
// the roles inherit; RunOwnerProcess passes the launcher's. When a step fails
// it stops what it started and returns the first error.
absl::Status RunOwner(const LaunchSpec &launch, std::string_view run_dir,
                      Journal journal, WaitFn wait,
                      std::vector<std::string> environment);

// Turns the calling process, a fork of the launcher, into the run's owner:
// its own session, no terminal, standard output and error in owner.log. Runs
// the run to its end and returns the process's exit status (0 for a run that
// completed or stopped). `claim` is the lane's claim, which the owner holds
// until it returns.
int RunOwnerProcess(const LaunchSpec &launch, std::string_view run_dir,
                    Claim claim);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_OWNER_H_
