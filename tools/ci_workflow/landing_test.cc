// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/landing.h"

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

constexpr std::string_view kLanding = "LANDING_WORKFLOW";
constexpr std::string_view kKeyAction = "KEY_ACTION";
constexpr std::string_view kMergify = "MERGIFY";
constexpr std::string_view kRunsTheGate = R"(exec "$RUNNER_TEMP/history_gate")";
constexpr std::string_view kGivesTheRange =
    R"(//tools:history_gate -- "$BASE" "$TIP")";

Workflow LandingEdited(const Edit &edit) {
  return ParseWorkflow(Edited(FileOf(kLanding), edit));
}

TEST(LandingTest, TheWholeGateJudgesEachPullRequestOfOurBranches) {
  EXPECT_THAT(LandingProblems(WorkflowOf(kLanding)), IsEmpty());
}

TEST(LandingTest, AForkThatDoesNotFailIsRejected) {
  for (const Edit &edit :
       {Edit{.old_text = "full_name != github.repository",
             .new_text = "full_name == github.repository"},
        Edit{.old_text = "run: exit 1", .new_text = "run: exit 0"},
        Edit{.old_text = "    steps:\n",
             .new_text =
                 "    steps:\n      - name: First\n        run: ls\n"}}) {
    EXPECT_THAT(LandingProblems(LandingEdited(edit)),
                ElementsAre(HasSubstr("fail for a pull request from a fork")))
        << edit.new_text;
  }
}

TEST(LandingTest, AJobThatMayNotRunIsRejected) {
  EXPECT_THAT(
      LandingProblems(LandingEdited(
          {.old_text = "    runs-on:",
           .new_text = "    if: ${{ github.event_name == 'merge_group' }}\n"
                       "    runs-on:"})),
      ElementsAre(HasSubstr("skipped job as passed")));
  EXPECT_THAT(LandingProblems(LandingEdited(
                  {.old_text = "\n  pull_request:\n",
                   .new_text = "\n  pull_request:\n    paths: [dcfs]\n"})),
              ElementsAre(HasSubstr("on every pull request")));
}

TEST(LandingTest, AGateThatIsNotWholeIsRejected) {
  for (std::string_view flag :
       {"--local", "--pull-request", "--pushed", "--before-tests"}) {
    std::string build =
        absl::StrCat("//tools:history_gate -- ", flag, R"( "$BASE" "$TIP")");
    EXPECT_THAT(LandingProblems(LandingEdited(
                    {.old_text = kGivesTheRange, .new_text = build})),
                ElementsAre(HasSubstr("the range"), HasSubstr(flag)));
  }
}

TEST(LandingTest, AGateWithoutTheRangeIsRejected) {
  EXPECT_THAT(
      LandingProblems(LandingEdited(
          {.old_text = kGivesTheRange, .new_text = "//tools:history_gate"})),
      ElementsAre(HasSubstr("not built with the range")));
  EXPECT_THAT(LandingProblems(LandingEdited(
                  {.old_text = kRunsTheGate,
                   .new_text = absl::StrCat(kRunsTheGate, R"( "$BASE")")})),
              ElementsAre(HasSubstr("which it drops")));
}

TEST(LandingTest, AGateThatNeedNotRunOrPassIsRejected) {
  EXPECT_THAT(LandingProblems(
                  LandingEdited({.old_text = kRunsTheGate, .new_text = "ls"})),
              ElementsAre(HasSubstr("one step that runs the gate")));
  EXPECT_THAT(
      LandingProblems(LandingEdited(
          {.old_text = "        run: exec",
           .new_text = "        if: ${{ failure() }}\n        run: exec"})),
      ElementsAre(HasSubstr("skipped")));
  EXPECT_THAT(
      LandingProblems(LandingEdited({.old_text = "    timeout-minutes:",
                                     .new_text = "    continue-on-error: true\n"
                                                 "    timeout-minutes:"})),
      ElementsAre(HasSubstr("fail and pass")));
  EXPECT_THAT(LandingProblems(ParseWorkflow("jobs:\n")),
              ElementsAre("no job landing"));
  EXPECT_THAT(LandingProblems(ParseWorkflow("jobs:\n  landing:\n")),
              ElementsAre(HasSubstr("on every pull request"),
                          HasSubstr("fail for a pull request from a fork"),
                          HasSubstr("one step that runs the gate")));
}

TEST(KeyTest, NoWorkflowGivesTheKeyAway) {
  for (std::string_view workflow :
       {kLanding, kCi, std::string_view("ROTATION_WORKFLOW"),
        std::string_view("BACKFILL_WORKFLOW")}) {
    EXPECT_THAT(KeyProblems(WorkflowOf(workflow)), IsEmpty()) << workflow;
  }
  EXPECT_THAT(KeyActionProblems(FileOf(kKeyAction)), IsEmpty());
}

TEST(KeyTest, AWorkflowThatGivesTheKeyAwayIsRejected) {
  EXPECT_THAT(
      KeyProblems(LandingEdited({.old_text = "\n  pull_request:\n",
                                 .new_text = "\n  pull_request_target:\n"})),
      ElementsAre(HasSubstr("pull_request_target")));
  EXPECT_THAT(KeyProblems(LandingEdited(
                  {.old_text = "      HEAD_SHA:",
                   .new_text = "      KEY: ${{ secrets.BUILDBUDDY_API_KEY }}\n"
                               "      HEAD_SHA:"})),
              ElementsAre(HasSubstr("outside its action")));
  EXPECT_THAT(KeyProblems(LandingEdited(
                  {.old_text = "uses: ./.github/actions/buildbuddy-key",
                   .new_text = "uses: somebody/else@v1"})),
              ElementsAre(HasSubstr("gets the BuildBuddy key")));
  EXPECT_THAT(
      KeyProblems(LandingEdited({.old_text = "--config=remote",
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

TEST(QueueTest, TheQueueWaitsForTheGateAndKeepsEachCommit) {
  EXPECT_THAT(QueueProblems(FileOf(kMergify)), IsEmpty());
}

TEST(QueueTest, ABrokenQueueIsRejected) {
  std::string mergify = FileOf(kMergify);
  EXPECT_THAT(QueueProblems(Edited(mergify, {.old_text = "method: rebase",
                                             .new_text = "method: squash"})),
              ElementsAre(HasSubstr("merge_method: rebase")));
  // The first list lets a pull request in, the second lets it land: what has
  // to pass there is the check of what main will hold.
  for (std::string_view list : {"queue_conditions", "merge_conditions"}) {
    std::string conditions =
        absl::StrCat("    ", list,
                     ":\n      - base = main\n      - -draft\n"
                     "      - check-success = landing\n");
    EXPECT_THAT(QueueProblems(
                    Edited(mergify, {.old_text = conditions, .new_text = ""})),
                ElementsAre(HasSubstr(list)));
    EXPECT_THAT(QueueProblems(Edited(
                    mergify, {.old_text = conditions,
                              .new_text = absl::StrReplaceAll(
                                  conditions, {{"= landing", "= osv"}})})),
                ElementsAre(HasSubstr(list)));
  }
  EXPECT_THAT(QueueProblems("queue_rules:\n"), ElementsAre("no queue"));
}

}  // namespace
}  // namespace dcfs
