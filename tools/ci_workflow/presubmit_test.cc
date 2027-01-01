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

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kKeyAction = "KEY_ACTION";
constexpr std::string_view kMergify = "MERGIFY";
constexpr std::string_view kRunsThePresubmit =
    "      - run: '\"$HOME/history_gate\"'\n";
constexpr std::string_view kGivesTheRange =
    "//tools:history_gate -- \"$(git rev-parse refs/presubmit/base)\" "
    "\"$(git rev-parse refs/presubmit/tip)\"";

Workflow PresubmitEdited(const Edit &edit) {
  return ParseWorkflow(Edited(FileOf(kPresubmit), edit));
}

TEST(PresubmitTest, TheWholePresubmitJudgesEachPullRequestOfOurBranches) {
  EXPECT_THAT(PresubmitProblems(WorkflowOf(kPresubmit)), IsEmpty());
}

// No proof: tried PROVED_TEST; reads both files from disk via FileOf and checks
// absl string matching against their text.
TEST(PresubmitTest, ACheckThatMayNotRunOrNotFailIsRejected) {
  struct Case {
    Edit edit;
    std::string_view problem;
  };
  constexpr std::string_view kFork = "then fail for one from a fork";
  constexpr std::string_view kSkipped = "may be skipped or may fail";
  constexpr std::string_view kEach = "on every pull request";
  constexpr std::string_view kToken = "may do more than read";
  constexpr std::string_view kOneJob = "which always runs";
  for (std::string_view workflow : {kPresubmit, kRedundantTests}) {
    for (const Case &broken : {
             Case{
                 .edit = {.old_text = "          ref: ${{ "
                                      "github.event.pull_request.head.sha }}\n",
                          .new_text = ""},
                 .problem = kFork},
             Case{.edit = {.old_text = "./.github/actions/buildbuddy-key",
                           .new_text = "./other"},
                  .problem = kFork},
             Case{.edit = {.old_text = "actions/checkout@",
                           .new_text = "other/checkout@"},
                  .problem = kFork},
             Case{.edit = {.old_text = "\njobs:\n", .new_text = "\nother:\n"},
                  .problem = kToken},
             Case{.edit = {.old_text = "\njobs:\n", .new_text = "\nother:\n"},
                  .problem = kOneJob},
             Case{.edit = {.old_text = "\njobs:\n", .new_text = "\nother:\n"},
                  .problem = kFork},
             Case{.edit = {.old_text = "    steps:\n",
                           .new_text = "    steps:\n      - run: ls\n"},
                  .problem = kFork},
             Case{.edit = {.old_text = "      - run: git fetch",
                           .new_text =
                               "      - if: false\n        run: git fetch"},
                  .problem = kSkipped},
             Case{.edit = {.old_text = "        with:\n          api-key",
                           .new_text = "        continue-on-error: true\n"
                                       "        with:\n          api-key"},
                  .problem = kSkipped},
             Case{.edit = {.old_text = "    branches: [main]\n",
                           .new_text =
                               "    branches: [main]\n    paths: [dcfs]\n"},
                  .problem = kEach},
             Case{.edit = {.old_text = "  pull_request:\n",
                           .new_text = "  push:\n"},
                  .problem = kEach},
             Case{.edit = {.old_text = "  contents: read\n",
                           .new_text = "  contents: write\n"},
                  .problem = kToken},
             Case{.edit = {.old_text = "    runs-on: ubuntu-24.04\n",
                           .new_text = "    permissions: write-all\n"
                                       "    runs-on: ubuntu-24.04\n"},
                  .problem = kToken},
             Case{.edit = {.old_text = "    name: //:",
                           .new_text = "    name: other"},
                  .problem = kOneJob},
             Case{.edit = {.old_text = "    runs-on: ubuntu-24.04\n",
                           .new_text = "    if: github.actor == 'a'\n"
                                       "    runs-on: ubuntu-24.04\n"},
                  .problem = kOneJob},
         }) {
      Workflow edited = ParseWorkflow(Edited(FileOf(workflow), broken.edit));
      EXPECT_THAT(workflow == kPresubmit
                      ? PresubmitProblems(edited)
                      : RedundantTestsProblems(WorkflowOf(kPresubmit), edited),
                  Contains(HasSubstr(broken.problem)))
          << workflow << ": " << broken.edit.old_text;
    }
  }
}

// No proof: tried PROVED_TEST; reads presubmit.yml from disk via FileOf and
// checks it with regular expressions, which no proof can run.
TEST(PresubmitTest, ARebaseThatNobodyChecksIsRejected) {
  EXPECT_THAT(PresubmitProblems(PresubmitEdited(
                  {.old_text = "git diff --exit-code --stat \"$HEAD_SHA\" HEAD",
                   .new_text = "ls"})),
              ElementsAre(HasSubstr("the rebase changed no file")));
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
  for (const Edit &edit :
       {Edit{.old_text = " --repo_contents_cache=~/", .new_text = " --x=~/"},
        Edit{.old_text = "\"common --repository",
             .new_text = "\"build --repository"}}) {
    EXPECT_THAT(UnpacksTwice(PresubmitEdited(edit)),
                ElementsAre(HasSubstr("repo contents cache")))
        << edit.new_text;
  }
  EXPECT_THAT(UnpacksTwice(ParseWorkflow("jobs:\n")),
              ElementsAre(HasSubstr("LLVM"), HasSubstr("contents cache")));
}

TEST(PresubmitTest, APresubmitThatIsNotWholeIsRejected) {
  for (std::string_view flag :
       {"--local", "--pull-request", "--pushed", "--before-tests"}) {
    EXPECT_THAT(
        PresubmitProblems(PresubmitEdited(
            {.old_text = "//tools:history_gate -- ",
             .new_text = absl::StrCat("//tools:history_gate -- ", flag, " ")})),
        ElementsAre(HasSubstr("the range"), HasSubstr("last step"),
                    HasSubstr(flag)));
  }
}

TEST(PresubmitTest, APresubmitWithoutTheRangeOrOfTheTipIsRejected) {
  for (const Edit &edit :
       {Edit{.old_text = kGivesTheRange, .new_text = "//tools:history_gate"},
        Edit{.old_text = "git checkout -q --detach refs/presubmit/base",
             .new_text = "ls"}}) {
    EXPECT_THAT(PresubmitProblems(PresubmitEdited(edit)),
                Contains(HasSubstr("not built with the range")))
        << edit.new_text;
  }
}

TEST(PresubmitTest, APresubmitThatNeedNotRunOrPassIsRejected) {
  for (const Edit &edit :
       {Edit{.old_text = kRunsThePresubmit, .new_text = "      - run: ls\n"},
        Edit{.old_text = "history_gate\"'", .new_text = "history_gate\" x'"},
        Edit{.old_text = "history_gate\"'",
             .new_text = "history_gate\" || true'"},
        Edit{.old_text = "git checkout -q --detach refs/presubmit/tip",
             .new_text = "ls"}}) {
    EXPECT_THAT(PresubmitProblems(PresubmitEdited(edit)),
                ElementsAre(HasSubstr("the presubmit at the tip")))
        << edit.new_text;
  }
}

TEST(PresubmitTest, AModuleThatDependsOnTheTipIsAnalyzed) {
  EXPECT_THAT(DependentProblems(WorkflowOf(kPresubmit)), IsEmpty());
}

TEST(PresubmitTest, ADependentModuleThatIsNotAnalyzedAtTheTipIsRejected) {
  for (const Edit &edit :
       {Edit{.old_text = "env -C test/non_root_module",
             .new_text = "env -C test"},
        Edit{.old_text = " --target_pattern_file=targets.txt", .new_text = ""},
        Edit{.old_text = "bazel build --nobuild", .new_text = "bazel build"},
        // Then a failing test would end the check before it.
        Edit{.old_text = "      - run: env -C",
             .new_text = "      - run: '\"$HOME/history_gate\"'\n"
                         "      - run: env -C"},
        Edit{.old_text = "git checkout -q --detach refs/presubmit/tip",
             .new_text = "ls"}}) {
    EXPECT_THAT(DependentProblems(PresubmitEdited(edit)),
                ElementsAre(HasSubstr("test/non_root_module")))
        << edit.old_text;
  }
}

// redundant_tests runs as a check of its own, on a runner of GitHub's, beside
// the presubmit and not in it. It judges the commits that the presubmit judges.
// No proof: tried PROVED_TEST; reads both files from disk via FileOf and checks
// absl string matching against their text.
TEST(PresubmitTest, NewDuplicateUnitTestsAreRefused) {
  Workflow presubmit = WorkflowOf(kPresubmit);
  std::string redundant_tests = FileOf(kRedundantTests);
  constexpr std::string_view kCommits = "the commits the presubmit judges";
  EXPECT_THAT(RedundantTestsProblems(presubmit, ParseWorkflow(redundant_tests)),
              IsEmpty());
  for (const Edit &edit :
       {Edit{.old_text = "common --config=remote",
             .new_text = "common --config=local"},
        Edit{.old_text = "--base=refs/presubmit/base",
             .new_text = "--base=origin/main"},
        Edit{.old_text = R"( --bazelrc="$HOME/redundant_tests.bazelrc")",
             .new_text = ""},
        Edit{.old_text = "git fetch origin main",
             .new_text = "git fetch origin topic"},
        Edit{.old_text = "git checkout -q --detach refs/presubmit/base",
             .new_text = "ls"},
        Edit{.old_text = "git checkout -q --detach refs/presubmit/tip",
             .new_text = "ls"},
        Edit{.old_text = ">user.bazelrc", .new_text = ">other.bazelrc"},
        Edit{.old_text = "$HOME/redundant_tests\"'",
             .new_text = "$HOME/redundant_tests\" || true'"},
        Edit{.old_text = "      - run: '\"$HOME/redundant_tests\"'\n",
             .new_text = ""}}) {
    EXPECT_THAT(RedundantTestsProblems(
                    presubmit, ParseWorkflow(Edited(redundant_tests, edit))),
                ElementsAre(HasSubstr(kCommits)))
        << edit.old_text;
  }
  EXPECT_THAT(RedundantTestsProblems(
                  PresubmitEdited(
                      {.old_text = "      - run: env -C",
                       .new_text = "      - run: '\"$HOME/redundant_tests\"'\n"
                                   "      - run: env -C"}),
                  ParseWorkflow(redundant_tests)),
              ElementsAre(HasSubstr("//:presubmit runs redundant_tests")));
  // Without that step in the presubmit, the two share none to compare.
  EXPECT_THAT(RedundantTestsProblems(
                  PresubmitEdited({.old_text = "git checkout -q --detach "
                                               "refs/presubmit/base",
                                   .new_text = "ls"}),
                  ParseWorkflow(redundant_tests)),
              ElementsAre(HasSubstr(kCommits)));
}

TEST(KeyTest, NoWorkflowGivesTheKeyAway) {
  for (std::string_view workflow :
       {kCi, std::string_view("ROTATION_WORKFLOW"),
        std::string_view("BACKFILL_WORKFLOW"), kRedundantTests, kPresubmit}) {
    EXPECT_THAT(KeyProblems(WorkflowOf(workflow)), IsEmpty()) << workflow;
  }
  EXPECT_THAT(KeyActionProblems(FileOf(kKeyAction)), IsEmpty());
}

TEST(KeyTest, AWorkflowThatGivesTheKeyAwayIsRejected) {
  constexpr std::string_view kHarmless =
      "on:\n  pull_request:\n\njobs:\n  a:\n    steps:\n"
      "      - name: b\n        run: curl -sS\n"
      "        env:\n          NUMBER: 1\n";
  ASSERT_THAT(KeyProblems(ParseWorkflow(kHarmless)), IsEmpty());
  EXPECT_THAT(KeyProblems(ParseWorkflow(Edited(
                  kHarmless, {.old_text = "\n  pull_request:\n",
                              .new_text = "\n  pull_request_target:\n"}))),
              ElementsAre(HasSubstr("pull_request_target")));
  EXPECT_THAT(KeyProblems(ParseWorkflow(Edited(
                  kHarmless, {.old_text = "          NUMBER:",
                              .new_text = "          KEY: ${{ "
                                          "secrets.BUILDBUDDY_API_KEY }}\n"
                                          "          NUMBER:"}))),
              ElementsAre(HasSubstr("outside its action")));
  EXPECT_THAT(KeyProblems(ParseWorkflow(
                  "jobs:\n  a:\n    steps:\n      - name: b\n"
                  "        uses: somebody/else@v1\n        with:\n"
                  "          api-key: ${{ secrets.BUILDBUDDY_API_KEY }}\n")),
              ElementsAre(HasSubstr("gets the BuildBuddy key")));
  EXPECT_THAT(KeyProblems(ParseWorkflow(Edited(
                  kHarmless, {.old_text = "curl -sS",
                              .new_text = "tools/bazel --announce_rc"}))),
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
                     "      - check-success = //:presubmit\n"
                     "      - or:\n"
                     "          - check-success = //:own_mistakes\n"
                     "          - check-success = //:redundant_tests\n"
                     "          - and:\n"
                     "              - number <= 800\n"
                     "              - -check-pending = //:own_mistakes\n"
                     "              - -check-failure = //:own_mistakes\n"
                     "              - -check-pending = //:redundant_tests\n"
                     "              - -check-failure = //:redundant_tests\n");
    EXPECT_THAT(QueueProblems(
                    Edited(mergify, {.old_text = conditions, .new_text = ""})),
                ElementsAre(HasSubstr(list)));
    EXPECT_THAT(
        QueueProblems(Edited(
            mergify,
            {.old_text = conditions,
             .new_text = absl::StrReplaceAll(
                 conditions, {{"success = //:presubmit", "success = osv"}})})),
        ElementsAre(HasSubstr(list)));
    EXPECT_THAT(QueueProblems(Edited(
                    mergify, {.old_text = conditions,
                              .new_text = absl::StrReplaceAll(
                                  conditions, {{"//:own_mistakes", "osv"}})})),
                ElementsAre(HasSubstr(list)));
    // The way in without that check is for the pull requests from before its
    // action alone, and not while a run of it says otherwise, under either of
    // the names it has for the change of name.
    for (const Edit &wider :
         {Edit{.old_text = "number <= 800", .new_text = "number <= 8000"},
          Edit{.old_text = "              - number <= 800\n", .new_text = ""},
          Edit{.old_text = "              - -check-pending = //:own_mistakes\n",
               .new_text = ""},
          Edit{.old_text = "              - -check-failure = //:own_mistakes\n",
               .new_text = ""},
          Edit{.old_text =
                   "              - -check-pending = //:redundant_tests\n",
               .new_text = ""},
          Edit{.old_text =
                   "              - -check-failure = //:redundant_tests\n",
               .new_text = ""},
          Edit{.old_text = "          - check-success = //:redundant_tests\n",
               .new_text = ""},
          Edit{.old_text = "          - and:\n",
               .new_text = "          - or:\n"}}) {
      EXPECT_THAT(QueueProblems(
                      Edited(mergify, {.old_text = conditions,
                                       .new_text = Edited(conditions, wider)})),
                  ElementsAre(HasSubstr(list)))
          << wider.old_text;
    }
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

TEST(QueueTest, AnotherWayIntoTheQueueIsRejected) {
  std::string mergify = FileOf(kMergify);
  EXPECT_THAT(
      QueueProblems(Edited(
          mergify,
          {.old_text = "    merge_method: rebase\n",
           .new_text = "    merge_method: rebase\n    autoqueue: true\n"})),
      ElementsAre(HasSubstr("autoqueue")));
  EXPECT_THAT(QueueProblems(Edited(
                  mergify, {.old_text = "  post_comment: false\n",
                            .new_text = "  post_comment: false\n"
                                        "  auto_merge_conditions: true\n"})),
              ElementsAre(HasSubstr("auto_merge_conditions")));
  EXPECT_THAT(
      QueueProblems(Edited(
          mergify,
          {.old_text = "queue_rules:\n",
           .new_text = "pull_request_rules:\n  - actions:\n"
                       "      queue:\n    name: all\n\nqueue_rules:\n"})),
      ElementsAre(HasSubstr("pull_request_rules")));
}

}  // namespace
}  // namespace dcfs
