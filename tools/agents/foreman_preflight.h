// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_PREFLIGHT_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_PREFLIGHT_H_

// Preflight reads before it writes (design note section 4): Decide only reads
// the lane's repository, and refuses a lane that formal/foreman.tla marks
// Unsafe; Apply is the write, after the decision. `git checkout -B branch
// FETCH_HEAD`, which tools/agents/foreman.py runs and which resets the branch
// (the model's `checkout` bug) and carries a dirty tree (`dirty`), is not
// ported.

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/test_first.h"

namespace dcfs::foreman {

// What to do with an existing branch.
enum class Existing {
  kContinue,  // check it out as it is, whatever commits it has
  kRefuse,    // refuse a branch that has commits the base lacks
};

struct PreflightPlan {
  enum class Kind {
    kCreate,    // the branch does not exist: start it at the base
    kContinue,  // the branch exists: check it out, never move it
  };
  Kind kind = Kind::kCreate;
  std::string branch;
  std::string base;
  // For kContinue: the commits of the branch that the base lacks.
  int ahead = 0;
};

// Reads the repository of `lane` and decides, or refuses with
// kFailedPrecondition (a tracked file with uncommitted changes, an existing
// branch the policy refuses) or kInvalidArgument (no such base, not a branch
// name). Writes nothing: not a ref, not the work tree, not the index.
absl::StatusOr<PreflightPlan> Decide(test_first::CommandRunner &git,
                                     std::string_view lane,
                                     std::string_view branch,
                                     std::string_view base, Existing existing);

// Checks the planned branch out in the lane.
absl::Status Apply(test_first::CommandRunner &git, std::string_view lane,
                   const PreflightPlan &plan);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_PREFLIGHT_H_
