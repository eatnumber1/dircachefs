// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/foreman_preflight.h"

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/status.h"
#include "tools/test_first.h"

namespace dcfs::foreman {
namespace {

// `git -C lane args...`: the exit code and the output are the caller's to
// read, an error Status means git could not be run.
absl::StatusOr<test_first::CommandResult> RunGit(
    test_first::CommandRunner &git, std::string_view lane,
    std::initializer_list<std::string_view> args) {
  std::vector<std::string> argv = {"git", "-C", std::string(lane)};
  for (std::string_view arg : args) argv.emplace_back(arg);
  return git.Run(argv);
}

// Runs git where only success matters; a failure is an internal error that
// quotes git's output.
absl::Status MustGit(test_first::CommandRunner &git, std::string_view lane,
                     std::initializer_list<std::string_view> args) {
  ASSIGN_OR_RETURN(test_first::CommandResult result, RunGit(git, lane, args));
  if (result.exit_code != 0) {
    return InternalErrorBuilder()
           << "git " << *args.begin() << " failed with exit code "
           << result.exit_code << ": " << result.output;
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<PreflightPlan> Decide(test_first::CommandRunner &git,
                                     std::string_view lane,
                                     std::string_view branch,
                                     std::string_view base, Existing existing) {
  ASSIGN_OR_RETURN(test_first::CommandResult name,
                   RunGit(git, lane, {"check-ref-format", "--branch", branch}));
  if (name.exit_code != 0) {
    return InvalidArgumentErrorBuilder()
           << branch << " is not a branch name git accepts";
  }
  ASSIGN_OR_RETURN(test_first::CommandResult commit,
                   RunGit(git, lane,
                          {"rev-parse", "--verify", "--quiet",
                           absl::StrCat(base, "^{commit}")}));
  if (commit.exit_code != 0) {
    return InvalidArgumentErrorBuilder()
           << "the base " << base << " is not a commit of the lane";
  }
  // --no-optional-locks: status would refresh the index, which is a write.
  // --untracked-files=no: git carries no untracked file across a checkout.
  ASSIGN_OR_RETURN(test_first::CommandResult status,
                   RunGit(git, lane,
                          {"--no-optional-locks", "status", "--porcelain",
                           "--untracked-files=no"}));
  if (status.exit_code != 0) {
    return InternalErrorBuilder() << "git status failed with exit code "
                                  << status.exit_code << ": " << status.output;
  }
  if (!status.output.empty()) {
    return FailedPreconditionErrorBuilder()
           << "the lane has uncommitted changes:\n"
           << status.output;
  }

  PreflightPlan plan{.branch = std::string(branch), .base = std::string(base)};
  std::string ref = absl::StrCat("refs/heads/", branch);
  ASSIGN_OR_RETURN(
      test_first::CommandResult exists,
      RunGit(git, lane, {"rev-parse", "--verify", "--quiet", ref}));
  if (exists.exit_code != 0) {
    return plan;
  }
  ASSIGN_OR_RETURN(
      test_first::CommandResult count,
      RunGit(git, lane,
             {"rev-list", "--count", absl::StrCat(base, "..", ref)}));
  if (count.exit_code != 0 ||
      !absl::SimpleAtoi(absl::StripAsciiWhitespace(count.output),
                        &plan.ahead)) {
    return InternalErrorBuilder()
           << "git rev-list --count failed: " << count.output;
  }
  if (existing == Existing::kRefuse && plan.ahead > 0) {
    return FailedPreconditionErrorBuilder()
           << "the branch " << branch << " has " << plan.ahead
           << " commits that " << base << " lacks";
  }
  plan.kind = PreflightPlan::Kind::kContinue;
  return plan;
}

absl::Status Apply(test_first::CommandRunner &git, std::string_view lane,
                   const PreflightPlan &plan) {
  if (plan.kind == PreflightPlan::Kind::kCreate) {
    return MustGit(git, lane, {"switch", "-q", "-c", plan.branch, plan.base});
  }
  return MustGit(git, lane, {"switch", "-q", plan.branch});
}

}  // namespace dcfs::foreman
