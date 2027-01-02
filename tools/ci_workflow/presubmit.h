// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of the two checks that decide whether a pull request may be
// submitted, `//:presubmit` (buildbuddy.yaml) and `//:redundant_tests`
// (.github/workflows/redundant_tests.yml), of who may use the BuildBuddy key,
// and
// of Mergify's queue, which waits for both.
#ifndef DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_
#define DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_

#include <string_view>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// What is wrong with the text of buildbuddy.yaml. BuildBuddy must report the
// check `//:presubmit` and no other for each pull request, and it must fail
// first for a pull request from a fork, which has no key. For the others it
// must run the whole presubmit, built from the base: with a mode of CI
// (--pull-request) or with --before-tests the presubmit leaves out the tests,
// and --local would run them all on the check's own machine.
Problems PresubmitProblems(std::string_view buildbuddy);

// What is wrong with the machine that a pull request's check starts from. A
// saved machine holds what the code of its last run left there, so one of
// another branch could decide a check that nobody read it for.
Problems MachineProblems(std::string_view buildbuddy);

// What is wrong with the scheduled run of buildbuddy.yaml. It runs once a day
// at 08:00 UTC to refresh main's saved machine, with GIT_COMMIT empty, so the
// rebase check must fall back to HEAD instead of failing on an empty argument.
Problems ScheduleProblems(std::string_view buildbuddy);

// What the check would unpack twice. The presubmit's coverage stages have a
// Bazel server, and so an output base, of their own beside the tests'
// (BothHalves in tools/history_gate_main.cc), which shares the repositories
// through Bazel's repo contents cache.
Problems UnpacksTwice(std::string_view buildbuddy);

// What makes the saved machine useless to Bazel. A server ends once it was idle
// for 3 hours, and to one that wakes in a machine saved this morning, that time
// has passed: it ends, and the next one reads and analyzes the tree anew.
Problems ServerProblems(std::string_view buildbuddy);

// What is wrong with the step that analyzes the module of test/non_root_module,
// which depends on this repository. No test can: Bazel runs none in another
// module. The step comes after the checkout of the tip, and before the
// presubmit, whose failure ends the check.
Problems DependentProblems(std::string_view buildbuddy);

// What is wrong with the workflow of the check //:redundant_tests, which runs
// the target of that name, bedrock's tool, to refuse new duplicate unit tests.
// It must run for each pull request to main, with a token that may only read,
// and fail for one from a fork. It is built at refs/presubmit/base with its own
// --config=remote rc file and runs at refs/presubmit/tip, on the commits that
// `buildbuddy`, the text of buildbuddy.yaml, makes //:presubmit judge, which
// does not run it as well.
Problems RedundantTestsProblems(std::string_view buildbuddy,
                                const Workflow &workflow);

// What in the text of buildbuddy.yaml could give the BuildBuddy key away.
// BuildBuddy hands it to every step, and shows the log to everyone.
Problems BuildBuddyKeyProblems(std::string_view buildbuddy);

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
