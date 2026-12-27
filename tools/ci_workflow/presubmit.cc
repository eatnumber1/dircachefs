// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/presubmit.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

constexpr std::string_view kJob = "presubmit";
constexpr std::string_view kKeyAction = "./.github/actions/buildbuddy-key";
constexpr std::string_view kKeyInput =
    "          api-key: ${{ secrets.BUILDBUDDY_API_KEY }}";
// Bazel prints the headers of its remote connections, the key among them, in
// the first, and a command line with them in the second.
constexpr auto kPrintingFlags =
    std::to_array<std::string_view>({"--announce_rc", "--subcommands"});
// The flags with which the presubmit does not run every test on BuildBuddy.
constexpr auto kPartialGate = std::to_array<std::string_view>(
    {"--local", "--pull-request", "--pushed", "--before-tests"});

Problems PrintingProblems(std::string_view text) {
  std::string code = CodeLines(text);
  Problems problems;
  for (std::string_view flag : kPrintingFlags) {
    Require(!absl::StrContains(code, flag),
            absl::StrCat(flag, " prints the BuildBuddy key"), problems);
  }
  return problems;
}

bool RefusesForks(const WorkflowStep &step) {
  return step.condition ==
             absl::StrCat("${{ github.event_name == 'pull_request' && ",
                          kFromAFork, " }}") &&
         absl::StripAsciiWhitespace(step.script) == "exit 1";
}

}  // namespace

Problems PresubmitProblems(const Workflow &presubmit) {
  const WorkflowJob *job = FindJob(presubmit, kJob);
  if (job == nullptr) return {"no job presubmit"};
  Problems problems;
  // ci.yml's job `presubmit` is skipped for our own branches, and its check has
  // that name.
  Require(absl::StrContains(job->block, "\n    name: //:presubmit\n"),
          "the job's check is not named //:presubmit", problems);
  Require(job->condition.empty(),
          "the job has a condition, and GitHub counts a skipped job as passed",
          problems);
  Require(absl::StrContains(CodeLines(presubmit.text),
                            "\non:\n  pull_request:\n  merge_group:\n\n"),
          "the workflow does not run on every pull request and merge group, "
          "and on nothing else",
          problems);
  std::vector<const WorkflowStep *> steps = JobSteps(presubmit, kJob);
  Require(!steps.empty() && RefusesForks(*steps.front()),
          "the first step does not fail for a pull request from a fork",
          problems);
  std::erase_if(steps, [](const WorkflowStep *absl_nonnull step) {
    return !absl::StrContains(step->script,
                              R"(exec "$RUNNER_TEMP/history_gate")");
  });
  if (steps.size() != 1) {
    problems.emplace_back("the job has not one step that runs the presubmit");
    return problems;
  }
  // Under .bazelrc's --run_under the script of --script_path drops its own
  // arguments, so the build has to put the range into it.
  Require(
      absl::StrContains(job->block, R"(//tools:history_gate -- "$BASE" "$TIP")"
                                    "\n"),
      "the presubmit is not built with the range", problems);
  Require(absl::StripAsciiWhitespace(steps.front()->script) ==
              R"(exec "$RUNNER_TEMP/history_gate")",
          "the presubmit's script is given arguments, which it drops",
          problems);
  for (std::string_view flag : kPartialGate) {
    Require(!absl::StrContains(CodeLines(job->block), flag),
            absl::StrCat("with ", flag, " the presubmit is not whole"),
            problems);
  }
  Require(steps.front()->condition.empty(), "the presubmit may be skipped",
          problems);
  Require(!absl::StrContains(job->block, "continue-on-error"),
          "the job may fail and pass", problems);
  return problems;
}

Problems KeyProblems(const Workflow &workflow) {
  std::string code = CodeLines(workflow.text);
  Problems problems = PrintingProblems(code);
  Require(!absl::StrContains(code, "pull_request_target"),
          "pull_request_target runs a stranger's code with our secrets",
          problems);
  for (std::string_view line : absl::StrSplit(code, '\n')) {
    Require(
        !absl::StrContains(line, "BUILDBUDDY") || line == kKeyInput,
        absl::StrCat("the BuildBuddy key is used outside its action: ", line),
        problems);
  }
  for (const WorkflowStep &step : workflow.steps) {
    Require(!absl::StrContains(step.body, kKeyInput) || step.uses == kKeyAction,
            absl::StrCat("step ", step.name, " gets the BuildBuddy key"),
            problems);
  }
  return problems;
}

Problems KeyActionProblems(std::string_view action) {
  Problems problems = PrintingProblems(action);
  std::vector<WorkflowStep> steps = ParseActionSteps(action);
  Require(steps.size() == 1, "the action has not one step", problems);
  for (const WorkflowStep &step : steps) {
    Require(absl::StrContains(step.script, R"(>"$HOME/.bazelrc")"),
            "the key does not go to ~/.bazelrc", problems);
    // `${{ }}` in a script would put the key in the script's text.
    Require(!absl::StrContains(step.script, "${{"),
            "the script holds an expression", problems);
    Require(!absl::StrContains(step.script, "set -x"),
            "the script prints its commands", problems);
  }
  return problems;
}

Problems QueueProblems(std::string_view mergify) {
  std::string code = CodeLines(mergify);
  std::vector<std::string_view> queues = absl::StrSplit(code, "\n  - name: ");
  if (queues.size() < 2) return {"no queue"};
  queues.erase(queues.begin());
  Problems problems;
  for (std::string_view queue : queues) {
    std::string_view name = queue.substr(0, queue.find('\n'));
    std::string text = absl::StrCat(queue, "\n");
    Require(absl::StrContains(text, "\n    merge_method: rebase\n"),
            absl::StrCat("the queue ", name, " lacks merge_method: rebase"),
            problems);
    // The first list lets a pull request in, the second lets it be submitted.
    // Without the second only GitHub's settings would ask for the check before
    // the merge, and no test reads those.
    for (std::string_view list : {"queue_conditions", "merge_conditions"}) {
      Require(absl::StrContains(
                  text, absl::StrCat("\n    ", list,
                                     ":\n      - base = main\n      - -draft\n"
                                     "      - check-success = //:presubmit\n")),
              absl::StrCat("the queue ", name,
                           " does not ask for //:presubmit in ", list),
              problems);
    }
  }
  return problems;
}

}  // namespace dcfs
