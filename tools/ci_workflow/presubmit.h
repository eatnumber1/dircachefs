// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules of buildbuddy.yaml, the one check that decides whether a pull
// request may be submitted, of who may use the BuildBuddy key, of Mergify's
// queue, which waits for that check, and of the label that lets a pull request
// into it.
#ifndef DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_
#define DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_

#include <string_view>

#include "tools/ci_workflow/workflow.h"

namespace dcfs {

// What is wrong with the text of buildbuddy.yaml. BuildBuddy must report the
// check `//:presubmit` for each pull request. The check must fail first for a
// pull request from a fork, which has no key, and run the whole presubmit,
// built from the base, for the others: with a mode of CI (--pull-request) or
// with
// --before-tests the presubmit leaves out the tests, and --local would run them
// all on the check's own machine.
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

// What is wrong with the step that analyzes the module of test/non_root_module,
// which depends on this repository. No test can: Bazel runs none in another
// module. The step comes after the checkout of the tip, and before the
// presubmit, whose failure ends the check.
Problems DependentProblems(std::string_view buildbuddy);

// What is wrong with the step that runs @bedrock//tools/own_mistakes to refuse
// new duplicate unit tests. It is built at refs/presubmit/base with its own
// --config=remote rc file and runs at refs/presubmit/tip before history_gate.
Problems OwnMistakesProblems(std::string_view buildbuddy);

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
// check `//:presubmit` before a pull request enters and before it is submitted,
// and submit each commit as it is, in one line. Without a comment, only the
// label `submit` may let one in: `autoqueue` and a `queue` action of
// `pull_request_rules` would do it too, so neither key may be there.
Problems QueueProblems(std::string_view mergify);

// What is wrong with submit-label.yml, which takes the label `submit` off at
// each push, without which the queue takes commits that no reviewer read. Its
// job is the `take-off` that .mergify.yml waits for, and its token, which may
// write to pull requests, does nothing else: no code of the branch runs there.
Problems LabelProblems(const Workflow &label);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_WORKFLOW_PRESUBMIT_H_
