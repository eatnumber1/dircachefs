// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of the two checks that decide whether a pull request may be
// submitted, `//:presubmit` and `//:redundant_tests` (presubmit.yml and
// redundant_tests.yml in .github/workflows), of who may use the BuildBuddy key,
// and of Mergify's queue, which waits for both.
#ifndef DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_
#define DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_

#include <string_view>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// What is wrong with the workflow of the check `//:presubmit`. It must run for
// each pull request to main, with a token that may only read, and fail for one
// from a fork, which has no key. For the others it must run the whole
// presubmit, built from the base, over the commits as they will be submitted:
// with a mode of CI (--pull-request) or with --before-tests the presubmit
// leaves out the tests, and --local would run them all on the runner.
Problems PresubmitProblems(const Workflow &presubmit);

// What the check would unpack twice. The presubmit's coverage stages have a
// Bazel server, and so an output base, of their own beside the tests'
// (BothHalves in tools/history_gate_main.cc). It shares the repositories
// through Bazel's repo contents cache, and LLVM, which that cache does not
// hold, by hard links.
Problems UnpacksTwice(const Workflow &presubmit);

// What is wrong with the step that analyzes the module of test/non_root_module,
// which depends on this repository. No test can: Bazel runs none in another
// module. The step comes after the checkout of the tip, and before the
// presubmit, whose failure ends the check.
Problems DependentProblems(const Workflow &presubmit);

// What is wrong with the workflow of the check //:redundant_tests, which runs
// the target of that name, bedrock's tool, to refuse new duplicate unit tests.
// It must start as //:presubmit does. It is built at refs/presubmit/base with
// its own
// --config=remote rc file and runs at refs/presubmit/tip, on the commits that
// //:presubmit judges, which does not run it as well.
Problems RedundantTestsProblems(const Workflow &presubmit,
                                const Workflow &redundant_tests);

// What in a workflow could give the BuildBuddy key away: a run of a fork's
// code with this repository's secrets (`pull_request_target`), the key
// anywhere but in the one input of the action that writes it to ~/.bazelrc,
// or a Bazel flag that prints the headers it is sent in.
Problems KeyProblems(const Workflow &workflow);

// The same for the text of that action.
Problems KeyActionProblems(std::string_view action);

// What is wrong with the text of .mergify.yml: each queue must wait for the
// checks `//:presubmit` and `//:redundant_tests` (or, by its old name,
// `//:own_mistakes`) before a pull request enters and before it is submitted,
// and submit each commit as it is, in one line. Only a
// request may let one in, since nobody asks for a pull request that no reviewer
// read: the keys `auto_merge_conditions`, `autoqueue` and `pull_request_rules`
// would queue one without, so none may be there.
Problems QueueProblems(std::string_view mergify);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_
