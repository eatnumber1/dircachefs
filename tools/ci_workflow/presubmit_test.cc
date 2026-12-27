// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/presubmit.h"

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

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kPresubmit = "PRESUBMIT_WORKFLOW";
constexpr std::string_view kKeyAction = "KEY_ACTION";
constexpr std::string_view kMergify = "MERGIFY";
constexpr std::string_view kLabelWorkflow = "LABEL_WORKFLOW";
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
       {Edit{.old_text = "-coverage/external", .new_text = "-other/external"},
        Edit{.old_text = "cp -al ", .new_text = "ls "},
        Edit{.old_text = "- name: Give the coverage stages'",
             .new_text =
                 "- name: Early\n        run: bazel_gate.py bazel info\n"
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

TEST(KeyTest, NoWorkflowGivesTheKeyAway) {
  for (std::string_view workflow :
       {kPresubmit, kCi, std::string_view("ROTATION_WORKFLOW"),
        std::string_view("BACKFILL_WORKFLOW"), kLabelWorkflow}) {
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
        QueueProblems(Edited(mergify, {.old_text = std::string(kLimit),
                                       .new_text = std::string(other)})),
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
        QueueProblems(Edited(mergify, {.old_text = std::string(kLabel),
                                       .new_text = std::string(other)})),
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
  EXPECT_THAT(LabelProblems(WorkflowOf(kLabelWorkflow)), IsEmpty());
}

TEST(LabelTest, ABrokenLabelWorkflowIsRejected) {
  struct Case {
    Edit edit;
    std::string_view problem;
  };
  for (const Case &broken : {
           // GitHub does not start it in a public repository.
           Case{.edit = {.old_text = "  pull_request:\n",
                         .new_text = "  pull_request_target:\n"},
                .problem = "at each push"},
           Case{.edit = {.old_text = "[synchronize, reopened]",
                         .new_text = "[opened]"},
                .problem = "at each push"},
           // Nothing runs for a push while the pull request is closed.
           Case{.edit = {.old_text = ", reopened]", .new_text = "]"},
                .problem = "at each push"},
           Case{.edit = {.old_text = "  pull-requests: write\n",
                         .new_text =
                             "  pull-requests: write\n  contents: write\n"},
                .problem = "permission"},
           Case{
               .edit = {.old_text = "    runs-on:",
                        .new_text = "    permissions: write-all\n    runs-on:"},
               .problem = "permission"},
           Case{.edit = {.old_text = "    runs-on:",
                         .new_text =
                             "    if: ${{ github.token }}\n    runs-on:"},
                .problem = "condition"},
           Case{.edit = {.old_text = "        run: |",
                         .new_text = "        if: false\n        run: |"},
                .problem = "condition"},
           Case{.edit = {.old_text = "    steps:\n",
                         .new_text =
                             "    steps:\n      - uses: actions/checkout@v7\n"},
                .problem = "one step"},
           Case{.edit = {.old_text = "        env:\n",
                         .new_text = "        uses: a/b@v1\n        env:\n"},
                .problem = "one step"},
           Case{
               .edit = {.old_text = "  take-off:\n", .new_text = "  remove:\n"},
               .problem = "take-off"},
           Case{.edit = {.old_text = "jobs:\n",
                         .new_text = "jobs:\n  other:\n    runs-on: x\n"},
                .problem = "one step"},
           Case{.edit = {.old_text = "labels/submit",
                         .new_text = "labels/other"},
                .problem = "does not delete"},
           Case{.edit = {.old_text = "== 404 ]]",
                         .new_text = "== 404 ]] || true"},
                .problem = "does not delete"},
           Case{.edit = {.old_text = "        run: |",
                         .new_text =
                             "        continue-on-error: true\n        run: |"},
                .problem = "hides an error"},
           Case{.edit = {.old_text = "${{ github.event.pull_request.number }}",
                         .new_text = "${{ github.event.pull_request.title }}"},
                .problem = "pull_request.title"},
           Case{.edit = {.old_text = "${{ github.token }}",
                         .new_text = "${{secrets.BUILDBUDDY_API_KEY}}"},
                .problem = "secrets.BUILDBUDDY_API_KEY"},
       }) {
    EXPECT_THAT(LabelProblems(
                    ParseWorkflow(Edited(FileOf(kLabelWorkflow), broken.edit))),
                ElementsAre(HasSubstr(broken.problem)))
        << broken.edit.new_text;
  }
}

}  // namespace
}  // namespace dcfs
