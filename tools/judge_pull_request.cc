// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/judge_pull_request.h"

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "tools/ci_test_driver.h"

namespace dcfs {
namespace {

absl::Status Run(const std::vector<std::string> &argv, CiHost &host) {
  ASSIGN_OR_RETURN(CiProcessResult ran, host.Run(argv, false));
  if (ran.exit_code == 0) return absl::OkStatus();
  return InternalErrorBuilder()
         << absl::StrJoin(argv, " ") << " ended with " << ran.exit_code;
}

absl::Status CheckOut(const std::string &commit, CiHost &host) {
  return Run({"git", "checkout", "-q", "--detach", commit}, host);
}

// Where the range starts: where the tip left main, if this clone lacks the
// base.
absl::StatusOr<std::string> Start(const PullRequestRange &range, CiHost &host) {
  std::vector<std::string> find = {"git", "rev-parse", "-q", "--verify",
                                   absl::StrCat(range.base, "^{commit}")};
  ASSIGN_OR_RETURN(CiProcessResult found, host.Run(find, true));
  if (found.exit_code == 0) return range.base;
  std::vector<std::string> fork = {"git", "merge-base", "origin/main",
                                   range.tip};
  ASSIGN_OR_RETURN(CiProcessResult base, host.Run(fork, true));
  if (base.exit_code != 0) {
    return FailedPreconditionErrorBuilder()
           << range.tip << " has no commit in common with main";
  }
  return std::string(absl::StripAsciiWhitespace(base.output));
}

// Whether the gate built at the start passes the range. GitHub's runner has
// KVM and no BuildBuddy key (russ, 2026-12-11), so the gate runs --local.
absl::StatusOr<bool> Passes(const PullRequestRange &range, CiHost &host) {
  ASSIGN_OR_RETURN(std::string start, Start(range, host));
  if (start == range.tip) {
    return FailedPreconditionErrorBuilder() << "the range starts at its tip";
  }
  host.Out(absl::StrCat("history: judging ", start, "..", range.tip, "\n"));
  std::string gate = absl::StrCat(range.temporary, "/history_gate");
  RETURN_IF_ERROR(CheckOut(start, host));
  // Built and not run by this command, which would hold Bazel's lock, and the
  // gate runs Bazel.
  std::vector<std::string> build = {"run", absl::StrCat("--script_path=", gate),
                                    "//tools:history_gate"};
  RETURN_IF_ERROR(Run(CiBazelArgv(build), host));
  RETURN_IF_ERROR(CheckOut(range.tip, host));
  std::vector<std::string> judge = {gate, "--local", "--pull-request", start,
                                    range.tip};
  ASSIGN_OR_RETURN(CiProcessResult judged, host.Run(judge, false));
  return judged.exit_code == 0;
}

}  // namespace

int JudgePullRequest(const PullRequestRange &range, CiHost &host) {
  absl::StatusOr<bool> passes = Passes(range, host);
  if (!passes.ok()) {
    host.Err(absl::StrCat("history: ", passes.status(), "\n"));
    return 1;
  }
  return *passes ? 0 : 1;
}

}  // namespace dcfs
