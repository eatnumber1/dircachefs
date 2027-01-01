// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/presubmit.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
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
constexpr std::string_view kWritesRedundantTestsRc =
    R"re(printf '%s\n' "common --config=remote" >"$HOME/redundant_tests.bazelrc")re";
constexpr std::string_view kBuildsRedundantTests =
    R"re(tools/bazel run --config=remote --script_path="$HOME/redundant_tests" //:redundant_tests -- --base=refs/presubmit/base -- tools/bazel --bazelrc="$HOME/redundant_tests.bazelrc")re";
constexpr std::string_view kRunsRedundantTests = R"('"$HOME/redundant_tests"')";
// The check was //:own_mistakes before it was //:redundant_tests, so the queue
// takes it under either name. The way in without it is for the pull requests
// from before it: their branches never report it, and their //:presubmit ran
// the tool itself.
constexpr std::string_view kQueueConditions =
    ":\n      - base = main\n      - -draft\n"
    "      - -from-fork\n"
    "      - check-success = //:presubmit\n"
    "      - or:\n"
    "          - check-success = //:own_mistakes\n"
    "          - check-success = //:redundant_tests\n"
    "          - and:\n"
    "              - number <= 800\n"
    "              - -check-pending = //:own_mistakes\n"
    "              - -check-failure = //:own_mistakes\n"
    "              - -check-pending = //:redundant_tests\n"
    "              - -check-failure = //:redundant_tests\n";
// The step that needs the key, and the one place that names it. `:?` fails
// without one.
constexpr std::string_view kWritesTheKey =
    R"re(printf '%s\n' "common:remote --remote_header=x-buildbuddy-api-key=${BUILDBUDDY_API_KEY:?this is a fork; to submit it, push its commits to a branch of this repository}" "common:remote --bes_header=x-buildbuddy-api-key=$BUILDBUDDY_API_KEY" >"$HOME/.bazelrc")re";
// How //:redundant_tests starts, what its token may do, and its one job.
// Without a condition, as GitHub counts a job that is skipped as passed.
constexpr std::string_view kRedundantTestsStarts =
    "\non:\n  pull_request:\n    branches: [main]\n\n";
constexpr std::string_view kMayOnlyRead =
    "\npermissions:\n  contents: read\n\n";
constexpr std::string_view kRedundantTestsJob =
    "    name: //:redundant_tests\n"
    "    runs-on: ubuntu-24.04\n"
    "    timeout-minutes: 360\n"
    "    env:\n"
    "      GIT_COMMIT: ${{ github.event.pull_request.head.sha }}\n"
    "    steps:\n";
constexpr std::string_view kItsOwnCommits =
    "          ref: ${{ github.event.pull_request.head.sha }}\n";
constexpr std::string_view kEachPullRequest =
    "\n    triggers:\n      pull_request:\n        branches: [\"main\"]\n"
    "        merge_with_base: false\n      schedule:\n";
constexpr std::string_view kDailySchedule =
    "\n      schedule:\n        crons: [\"0 8 * * *\"]\n";
constexpr std::string_view kServersStay =
    R"re(echo "startup --max_idle_secs=0" >>"$HOME/.bazelrc")re";
constexpr std::string_view kChecksTheRebase =
    R"(git diff --exit-code --stat "${GIT_COMMIT:-HEAD}" HEAD)";

Problems PrintingProblems(std::string_view text) {
  std::string code = CodeLines(text);
  Problems problems;
  for (std::string_view flag : kPrintingFlags) {
    Require(!absl::StrContains(code, flag),
            absl::StrCat(flag, " prints the BuildBuddy key"), problems);
  }
  return problems;
}

constexpr std::string_view kPresubmit = "//:presubmit";

// The action `name` of a buildbuddy.yaml, or an empty one.
BuildBuddyAction ActionNamed(std::string_view buildbuddy,
                             std::string_view name) {
  for (BuildBuddyAction &action : ParseBuildBuddyActions(buildbuddy)) {
    if (action.name == name) return std::move(action);
  }
  return {};
}

std::vector<WorkflowStep> PresubmitSteps(std::string_view buildbuddy) {
  return ActionNamed(buildbuddy, kPresubmit).steps;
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
  std::vector<BuildBuddyAction> actions = ParseBuildBuddyActions(buildbuddy);
  Require(actions.size() == 1 && actions[0].name == kPresubmit,
          "the one action is not //:presubmit", problems);
  BuildBuddyAction presubmit = ActionNamed(buildbuddy, kPresubmit);
  Require(absl::StrContains(CodeLines(presubmit.text), kEachPullRequest),
          "the action does not run on every pull request to main, as it was "
          "pushed",
          problems);
  const std::vector<WorkflowStep> &steps = presubmit.steps;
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
  for (const BuildBuddyAction &action : ParseBuildBuddyActions(buildbuddy)) {
    Require(absl::StrContains(CodeLines(action.text),
                              "\n      allow-universal-snapshot: \"false\"\n"),
            absl::StrCat("the check ", action.name,
                         " may start from the machine of another branch"),
            problems);
  }
  return problems;
}

Problems ScheduleProblems(std::string_view buildbuddy) {
  Problems problems;
  for (const BuildBuddyAction &action : ParseBuildBuddyActions(buildbuddy)) {
    Require(absl::StrContains(CodeLines(action.text), kDailySchedule),
            "the scheduled run is not once a day at 08:00 UTC", problems);
    Require(PlaceOf(action.steps, kChecksTheRebase) <
                PlaceOf(action.steps, kChecksOutTheBase),
            "the rebase check is missing or fails when GIT_COMMIT is empty",
            problems);
  }
  return problems;
}

Problems UnpacksTwice(std::string_view buildbuddy) {
  Problems problems;
  bool contents = false;
  for (const WorkflowStep &step : PresubmitSteps(buildbuddy)) {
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

Problems ServerProblems(std::string_view buildbuddy) {
  Problems problems;
  bool stay = false;
  for (const WorkflowStep &step : PresubmitSteps(buildbuddy)) {
    if (absl::StrContains(step.script, "bazel ")) break;
    stay = stay || absl::StripAsciiWhitespace(step.script) == kServersStay;
  }
  Require(stay,
          "the Bazel servers of the saved machine end before a pull request "
          "can use them",
          problems);
  return problems;
}

Problems DependentProblems(std::string_view buildbuddy) {
  std::vector<WorkflowStep> steps = PresubmitSteps(buildbuddy);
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

Problems RedundantTestsProblems(std::string_view buildbuddy,
                                const Workflow &workflow) {
  std::vector<WorkflowStep> steps = PresubmitSteps(buildbuddy);
  Problems problems;
  Require(absl::c_none_of(steps,
                          [](const WorkflowStep &step) {
                            return absl::StrContains(step.script,
                                                     "redundant_tests");
                          }),
          "//:presubmit runs redundant_tests too: one run's hour does not hold "
          "both",
          problems);
  std::string code = CodeLines(workflow.text);
  Require(absl::StrContains(code, kRedundantTestsStarts),
          "//:redundant_tests does not run on every pull request to main",
          problems);
  Require(absl::StrContains(code, kMayOnlyRead) && !workflow.jobs.empty() &&
              !absl::StrContains(workflow.jobs[0].block, "permissions:"),
          "the token of //:redundant_tests may do more than read", problems);
  Require(workflow.jobs.size() == 1 &&
              absl::StartsWith(CodeLines(workflow.jobs[0].block),
                               kRedundantTestsJob),
          "the one job is not //:redundant_tests, which always runs", problems);
  // First the pull request's own commits and the key, which fails for a fork.
  // Then the presubmit's steps after its key up to the checkout of the base, so
  // it judges the same commits, and then redundant_tests and nothing else. It
  // leaves out the step for the servers, as GitHub's machines are not saved.
  std::vector<std::string_view> expected = {"", ""};
  size_t base = PlaceOf(steps, kChecksOutTheBase);
  size_t servers = PlaceOf(steps, kServersStay);
  for (size_t at = 1; at <= base && at < steps.size(); ++at) {
    if (at != servers) expected.push_back(steps[at].script);
  }
  for (std::string_view step : {kWritesRedundantTestsRc, kBuildsRedundantTests,
                                kChecksOutTheTip, kRunsRedundantTests}) {
    expected.push_back(step);
  }
  const std::vector<WorkflowStep> &own = workflow.steps;
  Require(absl::c_equal(own, expected,
                        [](const WorkflowStep &step, std::string_view want) {
                          return absl::StripAsciiWhitespace(step.script) ==
                                 absl::StripAsciiWhitespace(want);
                        }) &&
              absl::StartsWith(own[0].uses, "actions/checkout@") &&
              absl::StrContains(own[0].body, kItsOwnCommits) &&
              own[1].uses == kKeyAction && !absl::StrContains(code, " if: ") &&
              !absl::StrContains(code, "continue-on-error"),
          "//:redundant_tests does not run redundant_tests alone on the "
          "commits the presubmit judges",
          problems);
  return problems;
}

Problems BuildBuddyKeyProblems(std::string_view buildbuddy) {
  Problems problems = PrintingProblems(buildbuddy);
  for (const BuildBuddyAction &action : ParseBuildBuddyActions(buildbuddy)) {
    for (const WorkflowStep &step : action.steps) {
      std::string_view script = absl::StripAsciiWhitespace(step.script);
      Require(
          !absl::StrContains(script, "API_KEY") || script == kWritesTheKey,
          absl::StrCat("the BuildBuddy key is used outside its step: ", script),
          problems);
    }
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
  for (std::string_view key :
       {"auto_merge_conditions", "autoqueue", "pull_request_rules"}) {
    Require(
        !absl::StrContains(code, key),
        absl::StrCat(key, " may queue a pull request nobody asked to queue"),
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
      Require(absl::StrContains(text,
                                absl::StrCat("\n    ", list, kQueueConditions)),
              absl::StrCat("the queue ", name,
                           " does not ask for //:presubmit, //:own_mistakes or "
                           "//:redundant_tests, and no fork in ",
                           list),
              problems);
    }
  }
  return problems;
}

}  // namespace dcfs
