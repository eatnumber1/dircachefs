// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/presubmit.h"

#include <array>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kPresubmit = "PRESUBMIT_WORKFLOW";
constexpr std::string_view kClosed = "CLOSED_WORKFLOW";
constexpr std::string_view kKeyAction = "KEY_ACTION";
constexpr std::string_view kMergify = "MERGIFY";
constexpr std::string_view kRunsThePresubmit =
    R"(exec "$RUNNER_TEMP/history_gate")";
constexpr std::string_view kGivesTheRange =
    R"(//tools:history_gate -- "$BASE" "$TIP")";

Workflow PresubmitEdited(const Edit &edit) {
  return ParseWorkflow(Edited(FileOf(kPresubmit), edit));
}

TEST(PresubmitTest, TheWholePresubmitJudgesEachPullRequestOfOurBranches) {
  EXPECT_THAT(PresubmitProblems(WorkflowOf(kPresubmit)), IsEmpty());
}

TEST(PresubmitTest, AForkThatDoesNotFailIsRejected) {
  for (const Edit &edit :
       {Edit{.old_text = "full_name != github.repository",
             .new_text = "full_name == github.repository"},
        Edit{.old_text = "run: exit 1", .new_text = "run: exit 0"},
        Edit{.old_text = "    steps:\n",
             .new_text =
                 "    steps:\n      - name: First\n        run: ls\n"}}) {
    EXPECT_THAT(PresubmitProblems(PresubmitEdited(edit)),
                ElementsAre(HasSubstr("fail for a pull request from a fork")))
        << edit.new_text;
  }
}

TEST(PresubmitTest, ACheckWithTheNameOfASkippedJobIsRejected) {
  EXPECT_THAT(PresubmitProblems(PresubmitEdited(
                  {.old_text = "    name: //:presubmit\n", .new_text = ""})),
              ElementsAre(HasSubstr("is not named //:presubmit")));
}

TEST(PresubmitTest, AJobThatMayNotRunIsRejected) {
  EXPECT_THAT(
      PresubmitProblems(PresubmitEdited(
          {.old_text = "    runs-on:",
           .new_text = "    if: ${{ github.event_name == 'merge_group' }}\n"
                       "    runs-on:"})),
      ElementsAre(HasSubstr("skipped job as passed")));
  EXPECT_THAT(PresubmitProblems(PresubmitEdited(
                  {.old_text = "\n  pull_request:\n",
                   .new_text = "\n  pull_request:\n    paths: [dcfs]\n"})),
              ElementsAre(HasSubstr("on every pull request")));
}

TEST(PresubmitTest, TheCoverageServerUnpacksNothingAgain) {
  EXPECT_THAT(UnpacksTwice(WorkflowOf(kPresubmit)), IsEmpty());
}

TEST(PresubmitTest, ACoverageServerThatUnpacksAgainIsRejected) {
  for (const Edit &edit :
       {Edit{.old_text = R"(-coverage/external/")",
             .new_text = R"(-other/external/")"},
        Edit{.old_text = "cp -al ", .new_text = "ls "},
        Edit{.old_text = "- name: Give the coverage stages'",
             .new_text = "- name: Early\n        run: tools/bazel info\n"
                         "      - name: Give the coverage stages'"}}) {
    EXPECT_THAT(UnpacksTwice(PresubmitEdited(edit)),
                ElementsAre(HasSubstr("LLVM")))
        << edit.new_text;
  }
  EXPECT_THAT(UnpacksTwice(
                  PresubmitEdited({.old_text = "build --repo_contents_cache=~/",
                                   .new_text = "build --other=~/"})),
              ElementsAre(HasSubstr("repo contents cache")));
  EXPECT_THAT(UnpacksTwice(ParseWorkflow("jobs:\n")),
              ElementsAre(HasSubstr("LLVM"), HasSubstr("contents cache")));
}

TEST(PresubmitTest, APresubmitThatIsNotWholeIsRejected) {
  for (std::string_view flag :
       {"--local", "--pull-request", "--pushed", "--before-tests"}) {
    std::string build =
        absl::StrCat("//tools:history_gate -- ", flag, R"( "$BASE" "$TIP")");
    EXPECT_THAT(PresubmitProblems(PresubmitEdited(
                    {.old_text = kGivesTheRange, .new_text = build})),
                ElementsAre(HasSubstr("the range"), HasSubstr(flag)));
  }
}

TEST(PresubmitTest, APresubmitWithoutTheRangeIsRejected) {
  EXPECT_THAT(
      PresubmitProblems(PresubmitEdited(
          {.old_text = kGivesTheRange, .new_text = "//tools:history_gate"})),
      ElementsAre(HasSubstr("not built with the range")));
  EXPECT_THAT(
      PresubmitProblems(PresubmitEdited(
          {.old_text = kRunsThePresubmit,
           .new_text = absl::StrCat(kRunsThePresubmit, R"( "$BASE")")})),
      ElementsAre(HasSubstr("which it drops")));
}

TEST(PresubmitTest, APresubmitThatNeedNotRunOrPassIsRejected) {
  EXPECT_THAT(PresubmitProblems(PresubmitEdited(
                  {.old_text = kRunsThePresubmit, .new_text = "ls"})),
              ElementsAre(HasSubstr("one step that runs the presubmit")));
  EXPECT_THAT(
      PresubmitProblems(PresubmitEdited(
          {.old_text = "        run: exec",
           .new_text = "        if: ${{ failure() }}\n        run: exec"})),
      ElementsAre(HasSubstr("skipped")));
  EXPECT_THAT(PresubmitProblems(
                  PresubmitEdited({.old_text = "    timeout-minutes:",
                                   .new_text = "    continue-on-error: true\n"
                                               "    timeout-minutes:"})),
              ElementsAre(HasSubstr("fail and pass")));
  EXPECT_THAT(PresubmitProblems(ParseWorkflow("jobs:\n")),
              ElementsAre("no job presubmit"));
  EXPECT_THAT(PresubmitProblems(ParseWorkflow("jobs:\n  presubmit:\n")),
              ElementsAre(HasSubstr("is not named //:presubmit"),
                          HasSubstr("on every pull request"),
                          HasSubstr("fail for a pull request from a fork"),
                          HasSubstr("one step that runs the presubmit")));
}

TEST(PresubmitTest, AModuleThatDependsOnTheTipIsAnalyzed) {
  EXPECT_THAT(DependentProblems(WorkflowOf(kPresubmit)), IsEmpty());
}

TEST(PresubmitTest, ADependentModuleThatIsNotAnalyzedAtTheTipIsRejected) {
  for (const Edit &edit :
       {Edit{.old_text = "working-directory: test/non_root_module",
             .new_text = "working-directory: test"},
        Edit{.old_text = " --target_pattern_file=targets.txt", .new_text = ""},
        Edit{.old_text = "bazel build --nobuild", .new_text = "bazel build"},
        Edit{.old_text = "        if: ${{ !cancelled() }}\n",
             .new_text = "        if: ${{ failure() }}\n"},
        Edit{.old_text = R"(run: git checkout -q --detach "$TIP")",
             .new_text = "run: ls"}}) {
    EXPECT_THAT(DependentProblems(PresubmitEdited(edit)),
                ElementsAre(HasSubstr("test/non_root_module")))
        << edit.old_text;
  }
}

TEST(ClosedTest, AClosedPullRequestsPresubmitEnds) {
  EXPECT_THAT(ClosedProblems(WorkflowOf(kClosed), WorkflowOf(kPresubmit)),
              IsEmpty());
}

TEST(ClosedTest, ARunThatEndsNothingOrPassesForThePresubmitIsRejected) {
  struct BadWorkflow {
    Edit edit;
    std::string_view problem;
  };
  for (const BadWorkflow &bad : std::to_array<BadWorkflow>({
           {.edit = {.old_text = "[closed]", .new_text = "[closed, opened]"},
            .problem = "closed pull requests alone"},
           {.edit = {.old_text = "group: presubmit-", .new_text = "group: x-"},
            .problem = "concurrency group"},
           {.edit = {.old_text = "in-progress: true",
                     .new_text = "in-progress: false"},
            .problem = "concurrency group"},
           {.edit = {.old_text = "${{ false }}", .new_text = "${{ true }}"},
            .problem = "takes a runner"},
           {.edit = {.old_text = "  nothing:\n", .new_text = "  presubmit:\n"},
            .problem = "may pass for the presubmit"},
           {.edit = {.old_text = "    runs-on:",
                     .new_text = "    name: //:presubmit\n    runs-on:"},
            .problem = "may pass for the presubmit"},
       })) {
    EXPECT_THAT(ClosedProblems(ParseWorkflow(Edited(FileOf(kClosed), bad.edit)),
                               WorkflowOf(kPresubmit)),
                ElementsAre(HasSubstr(bad.problem)))
        << bad.edit.new_text;
  }
}

TEST(KeyTest, NoWorkflowGivesTheKeyAway) {
  for (std::string_view workflow :
       {kPresubmit, kClosed, kCi, std::string_view("ROTATION_WORKFLOW"),
        std::string_view("BACKFILL_WORKFLOW")}) {
    EXPECT_THAT(KeyProblems(WorkflowOf(workflow)), IsEmpty()) << workflow;
  }
  EXPECT_THAT(KeyActionProblems(FileOf(kKeyAction)), IsEmpty());
}

TEST(KeyTest, AWorkflowThatGivesTheKeyAwayIsRejected) {
  EXPECT_THAT(
      KeyProblems(PresubmitEdited({.old_text = "\n  pull_request:\n",
                                   .new_text = "\n  pull_request_target:\n"})),
      ElementsAre(HasSubstr("pull_request_target")));
  EXPECT_THAT(KeyProblems(PresubmitEdited(
                  {.old_text = "      HEAD_SHA:",
                   .new_text = "      KEY: ${{ secrets.BUILDBUDDY_API_KEY }}\n"
                               "      HEAD_SHA:"})),
              ElementsAre(HasSubstr("outside its action")));
  EXPECT_THAT(KeyProblems(PresubmitEdited(
                  {.old_text = "uses: ./.github/actions/buildbuddy-key",
                   .new_text = "uses: somebody/else@v1"})),
              ElementsAre(HasSubstr("gets the BuildBuddy key")));
  EXPECT_THAT(KeyProblems(PresubmitEdited(
                  {.old_text = "--config=remote",
                   .new_text = "--config=remote --announce_rc"})),
              ElementsAre(HasSubstr("--announce_rc")));
}

TEST(KeyTest, AnActionThatPrintsTheKeyIsRejected) {
  std::string action = FileOf(kKeyAction);
  EXPECT_THAT(
      KeyActionProblems(Edited(
          action, {.old_text = R"($KEY")", .new_text = R"(${{ inputs.k }}")"})),
      ElementsAre(HasSubstr("expression")));
  EXPECT_THAT(KeyActionProblems(Edited(action, {.old_text = "        printf",
                                                .new_text = "        set -x\n"
                                                            "        printf"})),
              ElementsAre(HasSubstr("prints its commands")));
  EXPECT_THAT(
      KeyActionProblems(
          Edited(action, {.old_text = R"(>"$HOME/.bazelrc")", .new_text = ""})),
      ElementsAre(HasSubstr("~/.bazelrc")));
}

TEST(QueueTest, TheQueueWaitsForThePresubmitAndKeepsEachCommit) {
  EXPECT_THAT(QueueProblems(FileOf(kMergify)), IsEmpty());
}

TEST(QueueTest, ABrokenQueueIsRejected) {
  std::string mergify = FileOf(kMergify);
  EXPECT_THAT(QueueProblems(Edited(mergify, {.old_text = "method: rebase",
                                             .new_text = "method: squash"})),
              ElementsAre(HasSubstr("merge_method: rebase")));
  // The first list lets a pull request in, the second lets it be submitted:
  // what has to pass there is the check of what main will hold.
  for (std::string_view list : {"queue_conditions", "merge_conditions"}) {
    std::string conditions =
        absl::StrCat("    ", list,
                     ":\n      - base = main\n      - -draft\n"
                     "      - -from-fork\n"
                     "      - check-success = //:presubmit\n");
    EXPECT_THAT(QueueProblems(
                    Edited(mergify, {.old_text = conditions, .new_text = ""})),
                ElementsAre(HasSubstr(list)));
    EXPECT_THAT(QueueProblems(Edited(
                    mergify, {.old_text = conditions,
                              .new_text = absl::StrReplaceAll(
                                  conditions, {{"= //:presubmit", "= osv"}})})),
                ElementsAre(HasSubstr(list)));
    // The queue would test a fork's code on a branch here, with our secrets.
    EXPECT_THAT(
        QueueProblems(
            Edited(mergify, {.old_text = conditions,
                             .new_text = absl::StrReplaceAll(
                                 conditions, {{"      - -from-fork\n", ""}})})),
        ElementsAre(HasSubstr(list)));
  }
  EXPECT_THAT(QueueProblems("queue_rules:\n"), ElementsAre("no queue"));
}

// Mergify's own limit is the time that the last checks ran, and it counts the
// wait for a runner.
TEST(QueueTest, AQueueWithoutALimitOfItsOwnIsRejected) {
  std::string mergify = FileOf(kMergify);
  constexpr std::string_view kLimit = "    checks_timeout: 6 hours\n";
  for (std::string_view other : {"", "    checks_timeout: auto\n"}) {
    EXPECT_THAT(
        QueueProblems(Edited(mergify, {.old_text = kLimit, .new_text = other})),
        ElementsAre(HasSubstr("checks_timeout")))
        << other;
  }
}

TEST(QueueTest, AQueueThatTakesAPullRequestNobodyLabelledIsRejected) {
  std::string mergify = FileOf(kMergify);
  constexpr std::string_view kLabel =
      "  auto_merge_conditions:\n    - label = submit\n"
      "    - -check-pending = take-off\n    - -check-failure = take-off\n"
      "    - -check-pending = //:presubmit\n";
  for (
      std::string_view other :
      {"", "  auto_merge_conditions: true\n", "  auto_merge_conditions: []\n",
       "  auto_merge_conditions:\n    - base = main\n",
       "  auto_merge_conditions:\n    - label = submit-later\n",
       "  auto_merge_conditions:\n    - or:\n      - label = submit\n",
       // While the label is still to be taken off after a push, or could not
       // be.
       "  auto_merge_conditions:\n    - label = submit\n"
       "    - -check-pending = take-off\n    - -check-pending = //:presubmit\n",
       "  auto_merge_conditions:\n    - label = submit\n"
       "    - -check-failure = take-off\n    - -check-pending = //:presubmit\n",
       // While a commit that passed before is tested again.
       "  auto_merge_conditions:\n    - label = submit\n"
       "    - -check-pending = take-off\n    - -check-failure = take-off\n"}) {
    EXPECT_THAT(
        QueueProblems(Edited(mergify, {.old_text = kLabel, .new_text = other})),
        ElementsAre(HasSubstr("label = submit")))
        << other;
  }
}

TEST(QueueTest, AnotherWayIntoTheQueueIsRejected) {
  std::string mergify = FileOf(kMergify);
  EXPECT_THAT(
      QueueProblems(Edited(
          mergify,
          {.old_text = "    merge_method: rebase\n",
           .new_text = "    merge_method: rebase\n    autoqueue: true\n"})),
      ElementsAre(HasSubstr("autoqueue")));
  EXPECT_THAT(
      QueueProblems(Edited(
          mergify,
          {.old_text = "queue_rules:\n",
           .new_text = "pull_request_rules:\n  - actions:\n"
                       "      queue:\n    name: all\n\nqueue_rules:\n"})),
      ElementsAre(HasSubstr("pull_request_rules")));
}

TEST(LabelTest, APushTakesTheLabelOff) {
  EXPECT_THAT(LabelProblems(WorkflowOf(kPresubmit)), IsEmpty());
}

TEST(LabelTest, APresubmitThatMayLeaveTheLabelIsRejected) {
  struct Case {
    Edit edit;
    std::string_view problem;
  };
  constexpr std::string_view kStep =
      "      - name: Take the label `submit` off after a push\n";
  for (const Case &broken : {
           // Nothing runs for a push while the pull request is closed.
           Case{.edit = {.old_text = " || github.event.action == 'reopened'",
                         .new_text = ""},
                .problem = "at each push and reopening"},
           Case{
               .edit = {.old_text = kStep,
                        .new_text = "      - name: Early\n        run: ls\n"
                                    "      - name: Take the label `submit` off "
                                    "after a push\n"},
               .problem = "is not the second step"},
           Case{.edit = {.old_text = "labels/submit",
                         .new_text = "labels/other"},
                .problem = "does not delete"},
           Case{.edit = {.old_text = "== 404 ]]",
                         .new_text = "== 404 ]] || true"},
                .problem = "does not delete"},
           Case{.edit = {.old_text = "          NUMBER: ${{ "
                                     "github.event.pull_request.number }}\n",
                         .new_text = "          NUMBER: ${{ "
                                     "github.event.pull_request.title }}\n"},
                .problem = "is given something else"},
       }) {
    EXPECT_THAT(LabelProblems(PresubmitEdited(broken.edit)),
                ElementsAre(HasSubstr(broken.problem)))
        << broken.edit.new_text;
  }
  EXPECT_THAT(LabelProblems(ParseWorkflow("jobs:\n")),
              Contains(HasSubstr("is not the second step")));
}

// The rest of the job runs the branch's code.
TEST(LabelTest, ATokenThatTheBranchsCodeCouldUseIsRejected) {
  for (const Edit &edit :
       {Edit{.old_text = "      pull-requests: write\n",
             .new_text = "      pull-requests: write\n      actions: write\n"},
        Edit{.old_text = "\npermissions:\n  contents: read\n",
             .new_text = "\npermissions: write-all\n"},
        Edit{.old_text = "\njobs:\n",
             .new_text = "\njobs:\n  other:\n    permissions: write-all\n"},
        Edit{.old_text = "          persist-credentials: false\n",
             .new_text = ""},
        Edit{.old_text = "      HEAD_SHA:",
             .new_text = "      TOKEN: ${{ github.token }}\n      HEAD_SHA:"},
        Edit{
            .old_text = "      HEAD_SHA:",
            .new_text =
                "      TOKEN: ${{ secrets.GITHUB_TOKEN }}\n      HEAD_SHA:"}}) {
    EXPECT_THAT(LabelProblems(PresubmitEdited(edit)),
                ElementsAre(HasSubstr("token")))
        << edit.new_text;
  }
}

}  // namespace
}  // namespace dcfs
