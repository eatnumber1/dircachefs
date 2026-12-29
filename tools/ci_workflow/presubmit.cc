// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/presubmit.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/ci_workflow/workflow.h"

namespace dcfs {
namespace {

constexpr std::string_view kLabelJob = "take-off";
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
constexpr std::string_view kChecksOutTheBase =
    "git checkout -q --detach refs/presubmit/base";
constexpr std::string_view kChecksOutTheTip =
    "git checkout -q --detach refs/presubmit/tip";
constexpr std::string_view kBuildsThePresubmit =
    R"re(tools/bazel run --config=remote --script_path="$HOME/history_gate" //tools:history_gate -- "$(git rev-parse refs/presubmit/base)" "$(git rev-parse refs/presubmit/tip)")re";
constexpr std::string_view kRunsThePresubmit = R"('"$HOME/history_gate"')";
constexpr std::string_view kWritesOwnMistakesRc =
    R"re(printf '%s\n' "common --config=remote" >"$HOME/own_mistakes.bazelrc")re";
constexpr std::string_view kBuildsOwnMistakes =
    R"re(tools/bazel run --config=remote --script_path="$HOME/own_mistakes" @bedrock//tools/own_mistakes -- --base=refs/presubmit/base -- tools/bazel --bazelrc="$HOME/own_mistakes.bazelrc")re";
constexpr std::string_view kRunsOwnMistakes = R"('"$HOME/own_mistakes"')";
// The step that needs the key, and the one place that names it. `:?` fails
// without one.
constexpr std::string_view kWritesTheKey =
    R"re(printf '%s\n' "common:remote --remote_header=x-buildbuddy-api-key=${BUILDBUDDY_API_KEY:?this is a fork; to submit it, push its commits to a branch of this repository}" "common:remote --bes_header=x-buildbuddy-api-key=$BUILDBUDDY_API_KEY" >"$HOME/.bazelrc")re";
constexpr std::string_view kEachPullRequest =
    "\n    triggers:\n      pull_request:\n        branches: [\"main\"]\n"
    "        merge_with_base: false\n      schedule:\n";
constexpr std::string_view kDailySchedule =
    "\n      schedule:\n        crons: [\"0 8 * * *\"]\n";
constexpr std::string_view kChecksTheRebase =
    R"(git diff --exit-code --stat "${GIT_COMMIT:-HEAD}" HEAD)";
// The whole script of the step that takes the label `submit` off, and what the
// step is given. A missing label is no error.
constexpr std::string_view kTakesTheLabelOff = R"( |
          status=$(curl -sS -o "$RUNNER_TEMP/response.json" -w '%{http_code}' -X DELETE \
            -H "Authorization: Bearer $TOKEN" \
            "$GITHUB_API_URL/repos/$GITHUB_REPOSITORY/issues/$NUMBER/labels/submit")
          cat "$RUNNER_TEMP/response.json"
          [[ $status == 200 || $status == 404 ]])";
constexpr std::string_view kLabelStepEnv =
    "\n        env:\n"
    "          NUMBER: ${{ github.event.pull_request.number }}\n"
    "          TOKEN: ${{ github.token }}\n";
// When submit-label.yml starts, and all that its token may do.
constexpr std::string_view kAtEachPush =
    "\non:\n  pull_request:\n    types: [opened, synchronize, reopened]\n\n"
    "permissions:\n  pull-requests: write\n\n";

// The queue's own pull requests have no label to take off.
constexpr std::string_view kNotOnADraft =
    "!startsWith(github.head_ref, 'mergify/merge-queue/')";

Problems PrintingProblems(std::string_view text) {
  std::string code = CodeLines(text);
  Problems problems;
  for (std::string_view flag : kPrintingFlags) {
    Require(!absl::StrContains(code, flag),
            absl::StrCat(flag, " prints the BuildBuddy key"), problems);
  }
  return problems;
}

// Where the step whose whole script is `script` stands, or the number of steps.
size_t PlaceOf(const std::vector<WorkflowStep> &steps,
               std::string_view script) {
  auto step = absl::c_find_if(steps, [script](const WorkflowStep &s) {
    return absl::StripAsciiWhitespace(s.script) == script;
  });
  return static_cast<size_t>(step - steps.begin());
}

}  // namespace

Problems PresubmitProblems(std::string_view buildbuddy) {
  std::string code = CodeLines(buildbuddy);
  Problems problems;
  std::vector<std::string_view> actions = absl::StrSplit(code, "\n  - ");
  Require(actions.size() == 2 &&
              absl::StartsWith(actions.back(), "name: //:presubmit\n"),
          "there is not one action, named //:presubmit", problems);
  Require(absl::StrContains(code, kEachPullRequest),
          "the action does not run on every pull request to main, as it was "
          "pushed",
          problems);
  std::vector<WorkflowStep> steps = ParseBuildBuddySteps(buildbuddy);
  Require(PlaceOf(steps, kWritesTheKey) == 0,
          "the first step does not fail for a pull request from a fork",
          problems);
  size_t base = PlaceOf(steps, kChecksOutTheBase);
  size_t built = PlaceOf(steps, kBuildsThePresubmit);
  size_t tip = PlaceOf(steps, kChecksOutTheTip);
  size_t run = PlaceOf(steps, kRunsThePresubmit);
  // Under .bazelrc's --run_under the script of --script_path drops its own
  // arguments, so the build has to put the range into it.
  Require(built < steps.size() && base + 1 == built,
          "the base's presubmit is not built with the range", problems);
  Require(built < tip && tip < run && run + 1 == steps.size(),
          "the last step does not run the presubmit at the tip", problems);
  for (std::string_view flag : kPartialGate) {
    Require(!absl::StrContains(code, flag),
            absl::StrCat("with ", flag, " the presubmit is not whole"),
            problems);
  }
  return problems;
}

Problems MachineProblems(std::string_view buildbuddy) {
  Problems problems;
  Require(absl::StrContains(CodeLines(buildbuddy),
                            "\n      allow-universal-snapshot: \"false\"\n"),
          "a check may start from the machine of another branch", problems);
  return problems;
}

Problems ScheduleProblems(std::string_view buildbuddy) {
  Problems problems;
  Require(absl::StrContains(CodeLines(buildbuddy), kDailySchedule),
          "the scheduled run is not once a day at 08:00 UTC", problems);
  std::vector<WorkflowStep> steps = ParseBuildBuddySteps(buildbuddy);
  Require(PlaceOf(steps, kChecksTheRebase) < PlaceOf(steps, kChecksOutTheBase),
          "the rebase check is missing or fails when GIT_COMMIT is empty",
          problems);
  return problems;
}

Problems UnpacksTwice(std::string_view buildbuddy) {
  Problems problems;
  bool contents = false;
  for (const WorkflowStep &step : ParseBuildBuddySteps(buildbuddy)) {
    if (absl::StrContains(step.script, "bazel ")) break;
    contents = contents ||
               (absl::StrContains(step.script, "\"common --") &&
                absl::StrContains(step.script, " --repo_contents_cache=~/") &&
                absl::EndsWith(step.script, ">user.bazelrc"));
  }
  Require(contents,
          "the coverage server unpacks each repository again: the repo "
          "contents cache is off",
          problems);
  return problems;
}

Problems DependentProblems(std::string_view buildbuddy) {
  std::vector<WorkflowStep> steps = ParseBuildBuddySteps(buildbuddy);
  size_t run = PlaceOf(steps, kRunsThePresubmit);
  for (size_t at = PlaceOf(steps, kChecksOutTheTip); at < run; ++at) {
    std::string_view script = steps[at].script;
    if (absl::StrContains(script,
                          "env -C test/non_root_module ../../tools/bazel build "
                          "--nobuild ") &&
        absl::StrContains(script, " --target_pattern_file=targets.txt")) {
      return {};
    }
  }
  return {
      "no step analyzes the targets of test/non_root_module at the tip, "
      "whether or not the tests pass"};
}

Problems OwnMistakesProblems(std::string_view buildbuddy) {
  std::vector<WorkflowStep> steps = ParseBuildBuddySteps(buildbuddy);
  size_t base = PlaceOf(steps, kChecksOutTheBase);
  size_t rc = PlaceOf(steps, kWritesOwnMistakesRc);
  size_t built = PlaceOf(steps, kBuildsOwnMistakes);
  size_t tip = PlaceOf(steps, kChecksOutTheTip);
  size_t own = PlaceOf(steps, kRunsOwnMistakes);
  size_t run = PlaceOf(steps, kRunsThePresubmit);
  Problems problems;
  Require(base < built && built < tip && rc < built,
          "own_mistakes is not built at the base with its remote rc file",
          problems);
  Require(tip < own && own < run,
          "own_mistakes does not run at the tip before the presubmit",
          problems);
  return problems;
}

Problems BuildBuddyKeyProblems(std::string_view buildbuddy) {
  Problems problems = PrintingProblems(buildbuddy);
  for (const WorkflowStep &step : ParseBuildBuddySteps(buildbuddy)) {
    std::string_view script = absl::StripAsciiWhitespace(step.script);
    Require(
        !absl::StrContains(script, "API_KEY") || script == kWritesTheKey,
        absl::StrCat("the BuildBuddy key is used outside its step: ", script),
        problems);
  }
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
  std::string code = absl::StrCat("\n", CodeLines(mergify));
  std::vector<std::string_view> queues = absl::StrSplit(code, "\n  - name: ");
  if (queues.size() < 2) return {"no queue"};
  queues.erase(queues.begin());
  Problems problems;
  // Mergify joins the list's entries with "and", so more of them only narrow
  // it. After a push the label is wrong until the job take-off has run, and
  // stays if the job fails or never starts. The presubmit may have passed on
  // the same commit before, so it must not be running again.
  Require(absl::StrContains(code,
                            "\nmerge_protections_settings:\n"
                            "  auto_merge_conditions:\n    - label = submit\n"
                            "    - check-success = take-off\n"
                            "    - -check-pending = //:presubmit\n"),
          "auto_merge_conditions does not ask for label = submit, for "
          "take-off to have passed, and for //:presubmit not to be pending",
          problems);
  for (std::string_view key : {"autoqueue", "pull_request_rules"}) {
    Require(!absl::StrContains(code, key),
            absl::StrCat(key, " may queue a pull request nobody labelled"),
            problems);
  }
  for (std::string_view queue : queues) {
    std::string_view name = queue.substr(0, queue.find('\n'));
    std::string text = absl::StrCat(queue, "\n");
    Require(absl::StrContains(text, "\n    merge_method: rebase\n"),
            absl::StrCat("the queue ", name, " lacks merge_method: rebase"),
            problems);
    Require(RE2::PartialMatch(text, R"(\n    checks_timeout: [0-9]+ hours\n)"),
            absl::StrCat("the queue ", name,
                         " lacks a checks_timeout in hours: Mergify's own "
                         "counts the wait for a runner"),
            problems);
    // The first list lets a pull request in, the second lets it be submitted.
    // Without the second only GitHub's settings would ask for the check before
    // the merge, and no test reads those. Neither takes a fork, whose code
    // would run on a branch here, with our secrets.
    for (std::string_view list : {"queue_conditions", "merge_conditions"}) {
      Require(
          absl::StrContains(
              text, absl::StrCat("\n    ", list,
                                 ":\n      - base = main\n      - -draft\n"
                                 "      - -from-fork\n"
                                 "      - check-success = //:presubmit\n")),
          absl::StrCat("the queue ", name,
                       " does not ask for //:presubmit and no fork in ", list),
          problems);
    }
  }
  return problems;
}

Problems LabelProblems(const Workflow &label) {
  std::vector<const WorkflowStep *> steps = JobSteps(label, kLabelJob);
  if (label.jobs.size() != 1 || steps.size() != 1) {
    return {"there is not one job, take-off, of one step"};
  }
  const WorkflowStep &step = *steps.front();
  Problems problems;
  Require(absl::StrContains(CodeLines(label.text), kAtEachPush) &&
              label.jobs.front().condition == kNotOnADraft &&
              step.condition.empty(),
          "the label is not taken off at each push and reopening", problems);
  Require(step.script == kTakesTheLabelOff,
          "the script does not delete the label submit, or hides an error",
          problems);
  Require(absl::EndsWith(step.body, kLabelStepEnv),
          "the step is given something else than the pull request's number and "
          "the token",
          problems);
  return problems;
}

}  // namespace dcfs
