// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of presubmit.yml, the one check that decides whether a pull request
// may be submitted, of who may use the BuildBuddy key, and of Mergify's queue,
// which waits for that check.
#ifndef DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_
#define DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_

#include <string_view>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// What is wrong with the job `presubmit`. It must run for each pull request and
// each merge group, without a condition, since GitHub counts a skipped job as
// passed. It must fail first for a pull request from a fork, and run the whole
// presubmit for the others: with a mode of CI (--pull-request) or with
// --before-tests the presubmit leaves out the tests, and --local would run them
// all on the runner.
Problems PresubmitProblems(const Workflow &presubmit);

// What in a workflow could give the BuildBuddy key away: a run of a fork's
// code with this repository's secrets (`pull_request_target`), the key
// anywhere but in the one input of the action that writes it to ~/.bazelrc,
// or a Bazel flag that prints the headers it is sent in.
Problems KeyProblems(const Workflow &workflow);

// The same for the text of that action.
Problems KeyActionProblems(std::string_view action);

// What is wrong with the text of .mergify.yml: each queue must wait for the
// check `//:presubmit` before a pull request enters and before it is submitted,
// and submit each commit as it is, in one line.
Problems QueueProblems(std::string_view mergify);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_
