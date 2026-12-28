// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of presubmit.yml, the one check that decides whether a pull request
// may be submitted, of who may use the BuildBuddy key, of Mergify's queue,
// which waits for that check, and of the label that lets a pull request into
// it.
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

// What the job `presubmit` would unpack twice. Its coverage stages have a Bazel
// server, and so an output base, of their own beside the tests' (BothHalves in
// tools/history_gate_main.cc). That base needs the restored LLVM toolchain too,
// before any Bazel runs, and shares the other repositories through Bazel's repo
// contents cache, which prepare.sh turns off.
Problems UnpacksTwice(const Workflow &presubmit);

// What is wrong with the step of the job `presubmit` that analyzes the module
// of test/non_root_module, which depends on this repository. No test can: Bazel
// runs none in another module. The step comes after the checkout of the tip and
// runs whether or not the tests pass.
Problems DependentProblems(const Workflow &presubmit);

// What in a workflow could give the BuildBuddy key away: a run of a fork's
// code with this repository's secrets (`pull_request_target`), the key
// anywhere but in the one input of the action that writes it to ~/.bazelrc,
// or a Bazel flag that prints the headers it is sent in.
Problems KeyProblems(const Workflow &workflow);

// The same for the text of that action.
Problems KeyActionProblems(std::string_view action);

// What is wrong with the text of .mergify.yml: each queue must wait for the
// check `//:presubmit` before a pull request enters and before it is submitted,
// and submit each commit as it is, in one line. Without a comment, only the
// label `submit` may let one in: `autoqueue` and a `queue` action of
// `pull_request_rules` would do it too, so neither key may be there.
Problems QueueProblems(std::string_view mergify);

// What is wrong with the step of the job `presubmit` that takes the label
// `submit` off at each push, without which the queue takes commits that no
// reviewer read. The job runs the branch's code after it, so the step comes
// before the checkout and no other step is given its token, which may write to
// pull requests.
Problems LabelProblems(const Workflow &presubmit);

// What is wrong with presubmit-closed.yml, whose run ends the presubmit of a
// pull request that is closed: it must share the presubmit's concurrency group,
// take no runner, and have no job that could pass for `//:presubmit`.
Problems ClosedProblems(const Workflow &closed, const Workflow &presubmit);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_
