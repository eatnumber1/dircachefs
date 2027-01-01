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
#include "absl/types/span.h"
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
// How each check starts, what its token may do, and its one job. Without a
// condition, as GitHub counts a job that is skipped as passed.
constexpr std::string_view kEachPullRequest =
    "\non:\n  pull_request:\n    branches: [main]\n\n";
constexpr std::string_view kMayOnlyRead =
    "\npermissions:\n  contents: read\n\n";
constexpr std::string_view kJobOfPullRequest =
    "    env:\n"
    "      HEAD_SHA: ${{ github.event.pull_request.head.sha }}\n"
    "    steps:\n";
constexpr std::string_view kItsOwnCommits =
    "          ref: ${{ github.event.pull_request.head.sha }}\n";
// The one step that may be skipped: after a miss there is nothing to link.
constexpr std::string_view kLinksTheToolchain =
    "Give the coverage stages' Bazel the toolchain too";
constexpr std::string_view kFetchesMain = "git fetch origin main";
constexpr std::string_view kChecksTheRebase =
    R"(git diff --exit-code --stat "$HEAD_SHA" HEAD)";
// Only to end a hang: ten times the 18 minutes of a presubmit without the
// caches (2027-01-01).
constexpr int kPresubmitMinutes = 180;
// The most that GitHub gives a job.
constexpr int kRedundantTestsMinutes = 360;
// The steps of //:redundant_tests before the first that the presubmit has too:
// the checkout, the key and the settings of Bazel.
constexpr size_t kOwnSteps = 3;
// The output base of the coverage stages' Bazel (tools/bazel).
constexpr std::string_view kCoverageExternal =
    R"("${DCFS_BAZEL_EXTERNAL%/external}-coverage/external/")";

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

// What is wrong with how the workflow of the check `name` starts: it must run
// for each pull request to main, with a token that may only read, always, over
// the pull request's own commits, and fail for one from a fork, which gets no
// key. Only a step that `may_skip` names may have a condition.
Problems StartProblems(const Workflow &workflow, std::string_view name,
                       int minutes, std::string_view may_skip) {
  std::string code = CodeLines(workflow.text);
  Problems problems;
  Require(absl::StrContains(code, kEachPullRequest),
          absl::StrCat(name, " does not run on every pull request to main"),
          problems);
  bool one_job = workflow.jobs.size() == 1;
  Require(absl::StrContains(code, kMayOnlyRead) && one_job &&
              !absl::StrContains(workflow.jobs[0].block, "permissions:"),
          absl::StrCat("the token of ", name, " may do more than read"),
          problems);
  Require(one_job &&
              absl::StartsWith(CodeLines(workflow.jobs[0].block),
                               absl::StrCat("    name: ", name,
                                            "\n    runs-on: ubuntu-24.04"
                                            "\n    timeout-minutes: ",
                                            minutes, "\n", kJobOfPullRequest)),
          absl::StrCat("the one job is not ", name, ", which always runs"),
          problems);
  const std::vector<WorkflowStep> &steps = workflow.steps;
  Require(steps.size() > 1 &&
              absl::StartsWith(steps[0].uses, "actions/checkout@") &&
              absl::StrContains(steps[0].body, kItsOwnCommits) &&
              steps[1].uses == kKeyAction,
          absl::StrCat(name,
                       " does not check out the pull request's commits and "
                       "then fail for one from a fork"),
          problems);
  for (const WorkflowStep &step : steps) {
    Require((step.condition.empty() ||
             (!may_skip.empty() && step.name == may_skip)) &&
                !absl::StrContains(step.body, "continue-on-error"),
            absl::StrCat("a step of ", name, " may be skipped or may fail"),
            problems);
  }
  return problems;
}

}  // namespace

Problems PresubmitProblems(const Workflow &presubmit) {
  Problems problems = StartProblems(presubmit, "//:presubmit",
                                    kPresubmitMinutes, kLinksTheToolchain);
  const std::vector<WorkflowStep> &steps = presubmit.steps;
  size_t base = PlaceOf(steps, kChecksOutTheBase);
  size_t built = PlaceOf(steps, kBuildsThePresubmit);
  size_t tip = PlaceOf(steps, kChecksOutTheTip);
  size_t run = PlaceOf(steps, kRunsThePresubmit);
  Require(PlaceOf(steps, kChecksTheRebase) < base,
          "nothing checks that the rebase changed no file", problems);
  // Under .bazelrc's --run_under the script of --script_path drops its own
  // arguments, so the build has to put the range into it.
  Require(built < steps.size() && base + 1 == built,
          "the base's presubmit is not built with the range", problems);
  Require(built < tip && tip < run && run + 1 == steps.size(),
          "the last step does not run the presubmit at the tip", problems);
  for (std::string_view flag : kPartialGate) {
    Require(!absl::StrContains(CodeLines(presubmit.text), flag),
            absl::StrCat("with ", flag, " the presubmit is not whole"),
            problems);
  }
  return problems;
}

Problems UnpacksTwice(const Workflow &presubmit) {
  bool toolchain = false;
  bool contents = false;
  for (const WorkflowStep &step : presubmit.steps) {
    if (absl::StrContains(step.script, "bazel ")) break;
    toolchain = toolchain || (absl::StrContains(step.script, "cp -al ") &&
                              absl::EndsWith(step.script, kCoverageExternal));
    contents =
        contents || (absl::StrContains(step.script, "prepare.sh") &&
                     absl::StrContains(step.body, ": \"common --") &&
                     absl::StrContains(step.body, " --repo_contents_cache=~/"));
  }
  Problems problems;
  Require(toolchain,
          "the coverage server unpacks LLVM again: no step before the first "
          "Bazel links the restored one into its output base",
          problems);
  Require(contents,
          "the coverage server unpacks each repository again: the repo "
          "contents cache is off",
          problems);
  return problems;
}

Problems DependentProblems(const Workflow &presubmit) {
  const std::vector<WorkflowStep> &steps = presubmit.steps;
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

Problems RedundantTestsProblems(const Workflow &presubmit,
                                const Workflow &redundant_tests) {
  Problems problems = StartProblems(redundant_tests, "//:redundant_tests",
                                    kRedundantTestsMinutes, "");
  const std::vector<WorkflowStep> &steps = presubmit.steps;
  Require(absl::c_none_of(steps,
                          [](const WorkflowStep &step) {
                            return absl::StrContains(step.script,
                                                     "redundant_tests");
                          }),
          "//:presubmit runs redundant_tests too", problems);
  // After the settings of Bazel come the presubmit's steps from the fetch to
  // the checkout of the base, so it judges the same commits, and then
  // redundant_tests and nothing else.
  std::vector<std::string_view> expected;
  size_t base = PlaceOf(steps, kChecksOutTheBase);
  for (size_t at = PlaceOf(steps, kFetchesMain);
       at <= base && at < steps.size(); ++at) {
    expected.push_back(steps[at].script);
  }
  for (std::string_view step : {kWritesRedundantTestsRc, kBuildsRedundantTests,
                                kChecksOutTheTip, kRunsRedundantTests}) {
    expected.push_back(step);
  }
  const std::vector<WorkflowStep> &own = redundant_tests.steps;
  Require(
      own.size() == kOwnSteps + expected.size() &&
          absl::EndsWith(own[kOwnSteps - 1].script, " >user.bazelrc") &&
          absl::c_equal(absl::MakeConstSpan(own).subspan(kOwnSteps), expected,
                        [](const WorkflowStep &step, std::string_view want) {
                          return absl::StripAsciiWhitespace(step.script) ==
                                 absl::StripAsciiWhitespace(want);
                        }),
      "//:redundant_tests does not run redundant_tests alone on the commits "
      "the "
      "presubmit judges",
      problems);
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
