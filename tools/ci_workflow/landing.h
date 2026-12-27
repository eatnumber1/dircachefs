// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of landing.yml, the one check that decides whether a pull request
// may land, of who may use the BuildBuddy key, and of Mergify's queue, which
// waits for that check.
#ifndef DCFS_TOOLS_CI_WORKFLOW_LANDING_H_
#define DCFS_TOOLS_CI_WORKFLOW_LANDING_H_

#include <string_view>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// What is wrong with the job `landing`. It must run for each pull request and
// each merge group, without a condition, since GitHub counts a skipped job as
// passed. It must fail first for a pull request from a fork, and run the whole
// gate for the others: with a mode of CI (--pull-request) or with
// --before-tests the gate leaves out the tests, and --local would run them all
// on the runner.
Problems LandingProblems(const Workflow &landing);

// What in a workflow could give the BuildBuddy key away: a run of a fork's
// code with this repository's secrets (`pull_request_target`), the key
// anywhere but in the one input of the action that writes it to ~/.bazelrc,
// or a Bazel flag that prints the headers it is sent in.
Problems KeyProblems(const Workflow &workflow);

// The same for the text of that action.
Problems KeyActionProblems(std::string_view action);

// What is wrong with the text of .mergify.yml: each queue must wait for the
// job `landing` before a pull request enters and before it lands, and land each
// commit as it is, in one line.
Problems QueueProblems(std::string_view mergify);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_LANDING_H_
