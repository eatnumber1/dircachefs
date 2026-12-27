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

// What is wrong with submit-label.yml. It must take the label `submit` off at
// each push, or the queue takes commits that no reviewer read. Its trigger must
// be `pull_request`, since GitHub does not start `pull_request_target` in a
// public repository. Its token may write to pull requests, so it may run
// nothing but its one script, put no text of the branch into it, and have no
// other permission and no secret.
Problems LabelProblems(const Workflow &label);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_
