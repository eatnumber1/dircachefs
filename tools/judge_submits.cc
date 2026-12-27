// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/judge_submits.h"

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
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
// base of a pull request. On main a lost start means that main was created or
// rewritten.
absl::StatusOr<std::string> Start(const PushedRange &range, CiHost &host) {
  std::vector<std::string> find = {"git", "rev-parse", "-q", "--verify",
                                   absl::StrCat(range.start, "^{commit}")};
  ASSIGN_OR_RETURN(CiProcessResult found, host.Run(find, true));
  if (found.exit_code == 0) return range.start;
  if (!range.pull_request) {
    return FailedPreconditionErrorBuilder()
           << "main was created or rewritten: no commit " << range.start;
  }
  std::vector<std::string> fork = {"git", "merge-base", "origin/main",
                                   range.tip};
  ASSIGN_OR_RETURN(CiProcessResult base, host.Run(fork, true));
  if (base.exit_code != 0) {
    return FailedPreconditionErrorBuilder()
           << range.tip << " has no commit in common with main";
  }
  return std::string(absl::StripAsciiWhitespace(base.output));
}

// The last commit of each submit, oldest first.
absl::StatusOr<std::vector<std::string>> Tips(const PushedRange &range) {
  if (range.pull_request) return std::vector<std::string>{range.tip};
  std::vector<std::string> tips =
      absl::StrSplit(range.submits, ' ', absl::SkipEmpty());
  if (tips.empty() || tips.back() != range.tip) {
    return FailedPreconditionErrorBuilder()
           << "the submits do not end at the tip";
  }
  return tips;
}

// Whether the gate built at `start` passes start..tip, which is checked out.
// GitHub's runner has KVM and no BuildBuddy key (russ, 2026-12-11), so the
// gate runs --local.
absl::StatusOr<bool> Passes(const PushedRange &range, const std::string &start,
                            const std::string &tip, CiHost &host) {
  std::string gate = absl::StrCat(range.temporary, "/history_gate");
  RETURN_IF_ERROR(CheckOut(start, host));
  // Built and not run by this command, which would hold Bazel's lock, and the
  // gate runs Bazel.
  std::vector<std::string> build = {"run", absl::StrCat("--script_path=", gate),
                                    "//tools:history_gate"};
  RETURN_IF_ERROR(Run(CiBazelArgv(build), host));
  RETURN_IF_ERROR(CheckOut(tip, host));
  std::vector<std::string> judge = {
      gate, "--local", range.pull_request ? "--pull-request" : "--pushed",
      start, tip};
  ASSIGN_OR_RETURN(CiProcessResult judged, host.Run(judge, false));
  return judged.exit_code == 0;
}

absl::StatusOr<bool> AllPass(const PushedRange &range, CiHost &host) {
  ASSIGN_OR_RETURN(std::string start, Start(range, host));
  ASSIGN_OR_RETURN(std::vector<std::string> tips, Tips(range));
  if (start == range.tip) {
    return FailedPreconditionErrorBuilder() << "the range starts at its tip";
  }
  bool all = true;
  for (const std::string &tip : tips) {
    host.Out(absl::StrCat("history: judging ", start, "..", tip, "\n"));
    ASSIGN_OR_RETURN(bool passes, Passes(range, start, tip, host));
    all = all && passes;
    start = tip;
  }
  return all;
}

}  // namespace

int JudgeSubmits(const PushedRange &range, CiHost &host) {
  absl::StatusOr<bool> all = AllPass(range, host);
  if (!all.ok()) {
    host.Err(absl::StrCat("history: ", all.status(), "\n"));
    return 1;
  }
  return *all ? 0 : 1;
}

}  // namespace dcfs
