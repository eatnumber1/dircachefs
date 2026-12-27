// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The commit a CI step judges from: the last commit of a branch whose own run
// passed that step, not the previous push (`github.event.before`). CI runs one
// push at a time and a newer push cancels the pending one, so the range of a
// cancelled run was never judged, and a red check was forgotten by the next
// push. A step that passes uploads an artifact named for it (`marker`); the
// base of a later run is the head of the newest such run of `branch` that is
// an ancestor of the commit being judged. The lookup is `gh api` (the job's
// GH_TOKEN, which this never reads or prints) and git; one implementation for
// the coverage job's diff check and the history job's presubmit.
#ifndef DCFS_TOOLS_LAST_JUDGED_H_
#define DCFS_TOOLS_LAST_JUDGED_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/command_runner.h"

namespace dcfs {

struct LastJudgedRequest {
  std::string repository;  // OWNER/NAME, as GITHUB_REPOSITORY
  std::string branch;      // the branch whose runs count, `main`
  std::string marker;      // the artifact a passing step uploads
  std::string head;        // the commit being judged
  std::string fallback;    // the oldest unjudged point, when no run has one
  std::string workspace;   // the checkout, where git runs
};

struct LastJudged {
  std::string base;  // a commit that is an ancestor of the request's head
  std::string how;   // a line saying where it came from
};

// The base to judge from, or why there is none: a lookup that fails (gh or git
// cannot run, or answer badly) is an error, never a shorter range, and with no
// run that has the marker the base is `fallback` (an error when it is empty or
// not an ancestor of the head), never the previous push.
absl::StatusOr<LastJudged> FindLastJudged(const LastJudgedRequest &request,
                                          CommandRunner &runner);

// The history job judges each submit since the base as a range of its own, as
// the merge queue did: russ's approval has to be on main before the range that
// cites it, and a longer range can hold both.
struct Submits {
  // The commit of the branch after each of its moves, oldest first; the last
  // is the request's head.
  std::vector<std::string> tips;
  std::string how;  // a line saying where they came from
};

// The moves of the branch from `base` to the request's head, by GitHub's
// record of them. The commits do not tell where a submit ends, and two halves
// of one submit must not pass as two. If the record cannot be read, or does
// not lead from the head back to `base` without a gap, the only tip is the
// head: one range, the strictest.
Submits SubmitsSince(const LastJudgedRequest &request, std::string_view base,
                     CommandRunner &runner);

}  // namespace dcfs

#endif  // DCFS_TOOLS_LAST_JUDGED_H_
