// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the GitHub workflows of this repository for the checks beside it.
//
// The files are read as lines, not as YAML: they are regular (a job is a
// key at two spaces under `jobs:`, a step a `- ` at six, a step's key at
// eight), and what the checks hold is mostly the text of a script.
#ifndef DCFS_TOOLS_CI_WORKFLOW_WORKFLOW_H_
#define DCFS_TOOLS_CI_WORKFLOW_WORKFLOW_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "re2/re2.h"

namespace dcfs {

// One step of a job or of a composite action. A key it does not have is
// empty.
struct WorkflowStep {
  // Its place among all the steps of the file.
  size_t index = 0;
  // Empty in a composite action.
  std::string job = {};
  std::string name = {};
  std::string id = {};
  std::string uses = {};
  std::string condition = {};
  // The `run` script without its comment lines. Its first line is what
  // follows `run:`, so a script of several lines starts with " |".
  std::string script = {};
  // All of its lines, and those up to the next step.
  std::string body = {};
};

struct WorkflowJob {
  std::string name = {};
  // Its lines after its name.
  std::string block = {};
  // The jobs of `needs:`, if it is on one line.
  std::vector<std::string> needs = {};
  // `if:`, without the `${{ }}` around it.
  std::string condition = {};
};

struct Workflow {
  std::string text = {};
  std::vector<WorkflowJob> jobs = {};
  std::vector<WorkflowStep> steps = {};
};

Workflow ParseWorkflow(std::string_view text);

// The steps of a composite action (.github/actions/*/action.yml).
std::vector<WorkflowStep> ParseActionSteps(std::string_view text);

// One action of a buildbuddy.yaml: BuildBuddy reports each as a check of its
// own, and gives it a machine of its own.
struct BuildBuddyAction {
  std::string name = {};
  // Its lines after its name.
  std::string text = {};
  std::vector<WorkflowStep> steps = {};
};

std::vector<BuildBuddyAction> ParseBuildBuddyActions(std::string_view text);

// The job `name`, or null.
const WorkflowJob *absl_nullable FindJob(const Workflow &workflow,
                                         std::string_view name);

// The lines of the job `name`, or "" if there is no such job.
std::string_view JobBlock(const Workflow &workflow, std::string_view name);

// The steps of the job `name`, in order. They point into `workflow`.
std::vector<const WorkflowStep *> JobSteps(const Workflow &workflow,
                                           std::string_view name);

// `text` without its comment lines.
std::string CodeLines(std::string_view text);

// The `&&` terms of a `${{ }}` expression, sorted; none for no expression.
std::vector<std::string> Conjuncts(std::string_view expression);

// The term of a condition that holds for a pull request from a fork, which
// gets no secret.
inline constexpr std::string_view kFromAFork =
    "github.event.pull_request.head.repo.full_name != github.repository";
// What JobRuns calls such a pull request. "pull_request" is one from a branch
// of this repository.
inline constexpr std::string_view kForkPullRequest = "pull_request of a fork";

// Whether a job with the condition `condition` runs in a workflow started by
// `event` that nobody cancelled, after a job `kernels` that ended with
// `kernels_result`. An error if the condition asks for anything else.
absl::StatusOr<bool> JobRuns(std::string_view condition,
                             std::string_view kernels_result,
                             std::string_view event);

// What the script of a step gives `bazel run`, if the script builds one program
// and then becomes it. A signal to such a step reaches the program, and the
// step has its exit status; the client of `bazel run` forwards neither while it
// ends a build.
std::optional<std::string_view> ProgramRunAlone(std::string_view script);

// Whether `pattern` matches somewhere in `text`.
bool Matches(std::string_view text, const RE2 &pattern);

// What the one group of `pattern` holds at its first match in `text`.
std::optional<std::string> FirstGroup(std::string_view text,
                                      const RE2 &pattern);

// What the one group of `pattern` holds at each match in `text`.
std::vector<std::string> AllGroups(std::string_view text, const RE2 &pattern);

// The number that the one group of `pattern` holds at its first match.
std::optional<int> FirstNumber(std::string_view text, const RE2 &pattern);

// What a check found wrong, one line for each.
using Problems = std::vector<std::string>;

// Adds `problem` unless `holds`.
void Require(bool holds, std::string_view problem, Problems &problems);

// Adds `more` to `problems`.
void Append(const Problems &more, Problems &problems);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_WORKFLOW_H_
