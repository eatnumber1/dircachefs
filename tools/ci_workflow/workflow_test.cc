// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/workflow.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::string_view kWorkflow = R"(on:
  push:
    - name: not a step
jobs:
  first:
    needs: other
    if: ${{ a && b }}
    steps:
      - name: One
        id: one
        if: ${{ always() }}
        run: |
          # a comment
          echo 1
          if: not a key
        env:
          A: b
      - uses: x/y@z
  second-job:
    needs: [first, other]
    if: always()
    steps:
      - run: exec two
)";

TEST(ParseWorkflowTest, ReadsJobsAndSteps) {
  Workflow workflow = ParseWorkflow(kWorkflow);
  ASSERT_EQ(workflow.jobs.size(), 2);
  EXPECT_EQ(workflow.jobs[0].name, "first");
  EXPECT_THAT(workflow.jobs[0].needs, ElementsAre("other"));
  EXPECT_THAT(workflow.jobs[1].needs, ElementsAre("first", "other"));
  EXPECT_EQ(workflow.jobs[0].condition, "a && b");
  EXPECT_EQ(workflow.jobs[1].condition, "always()");
  ASSERT_EQ(workflow.steps.size(), 3);
  const WorkflowStep &one = workflow.steps[0];
  EXPECT_EQ(one.job, "first");
  EXPECT_EQ(one.name, "One");
  EXPECT_EQ(one.id, "one");
  EXPECT_EQ(one.condition, "${{ always() }}");
  EXPECT_EQ(one.script, " |\n          echo 1\n          if: not a key");
  EXPECT_EQ(workflow.steps[1].uses, "x/y@z");
  EXPECT_EQ(workflow.steps[1].name, "");
  EXPECT_EQ(workflow.steps[2].index, 2);
  EXPECT_EQ(workflow.steps[2].job, "second-job");
  EXPECT_EQ(workflow.steps[2].script, " exec two");
  EXPECT_EQ(JobSteps(workflow, "first").size(), 2);
  EXPECT_EQ(FindJob(workflow, "push"), nullptr);
  EXPECT_EQ(JobBlock(workflow, "push"), "");
}

TEST(ParseWorkflowTest, ALineOfSpacesEndsNoScript) {
  Workflow workflow = ParseWorkflow(
      "jobs:\n  a:\n    steps:\n      - run: |\n          b\n"
      "        \n          c\n");
  ASSERT_EQ(workflow.steps.size(), 1);
  EXPECT_EQ(workflow.steps[0].script, " |\n          b\n        \n          c");
}

TEST(ParseWorkflowTest, KeepsAConditionThatIsNotOneExpression) {
  Workflow workflow = ParseWorkflow("jobs:\n  a:\n    if: ${{ b }} && c\n");
  ASSERT_EQ(workflow.jobs.size(), 1);
  EXPECT_EQ(workflow.jobs[0].condition, "${{ b }} && c");
}

TEST(ParseActionStepsTest, ReadsTheStepsOfAnAction) {
  std::vector<WorkflowStep> steps = ParseActionSteps(
      "runs:\n  using: composite\n  steps:\n    - id: a\n"
      "      run: |\n        true\n      shell: bash\n    - id: b\n");
  ASSERT_EQ(steps.size(), 2);
  EXPECT_EQ(steps[0].id, "a");
  EXPECT_EQ(steps[0].script, " |\n        true");
  EXPECT_EQ(steps[1].index, 1);
  EXPECT_THAT(ParseActionSteps("name: x\n"), IsEmpty());
}

TEST(CodeLinesTest, LeavesOutComments) {
  EXPECT_EQ(CodeLines("a\n  # b\nc # d\n"), "a\nc # d");
}

TEST(ConjunctsTest, SortsTheTerms) {
  EXPECT_THAT(Conjuncts("${{ b && a == 'c' }}"), ElementsAre("a == 'c'", "b"));
  EXPECT_THAT(Conjuncts("false"), IsEmpty());
}

TEST(JobRunsTest, DecidesByTheEventAndTheKernels) {
  constexpr std::string_view kEither =
      "!cancelled() && (needs.kernels.result == 'success' || "
      "needs.kernels.result == 'failure')";
  EXPECT_THAT(JobRuns(kEither, "success", "push"), IsOkAndHolds(true));
  EXPECT_THAT(JobRuns(kEither, "failure", "push"), IsOkAndHolds(true));
  EXPECT_THAT(JobRuns(kEither, "skipped", "push"), IsOkAndHolds(false));
  EXPECT_THAT(JobRuns("github.event_name != 'schedule'", "", "push"),
              IsOkAndHolds(true));
  EXPECT_THAT(JobRuns("github.event_name != 'schedule'", "", "schedule"),
              IsOkAndHolds(false));
}

TEST(JobRunsTest, TellsAPullRequestOfAForkApart) {
  std::string condition =
      absl::StrCat("github.event_name == 'pull_request' && ", kFromAFork);
  EXPECT_THAT(JobRuns(condition, "", kForkPullRequest), IsOkAndHolds(true));
  EXPECT_THAT(JobRuns(condition, "", "pull_request"), IsOkAndHolds(false));
  EXPECT_THAT(JobRuns(condition, "", "push"), IsOkAndHolds(false));
}

TEST(JobRunsTest, BindsAndTighterThanOr) {
  constexpr std::string_view kYes = "'a' == 'a'";
  EXPECT_THAT(JobRuns("'a' == 'a' || 'a' == 'a' && 'a' == 'b'", "", ""),
              IsOkAndHolds(true));
  EXPECT_THAT(JobRuns("('a' == 'a' || 'a' == 'a') && 'a' == 'b'", "", ""),
              IsOkAndHolds(false));
  EXPECT_THAT(JobRuns(kYes, "", ""), IsOkAndHolds(true));
}

TEST(JobRunsTest, RefusesWhatItCannotRead) {
  for (std::string_view condition : {"", "inputs.x", "!cancelled() && x"}) {
    EXPECT_THAT(JobRuns(condition, "", ""),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << condition;
  }
}

TEST(GroupsTest, FindEachMatch) {
  EXPECT_THAT(AllGroups("a1 b2", R"((\d))"), ElementsAre("1", "2"));
  EXPECT_EQ(FirstGroup("a1 b2", R"((\d))"), "1");
  EXPECT_EQ(FirstGroup("a", R"((\d))"), std::nullopt);
  EXPECT_EQ(FirstNumber("a17", R"((\d+))"), 17);
  EXPECT_EQ(FirstNumber("a99999999999", R"((\d+))"), std::nullopt);
}

}  // namespace
}  // namespace dcfs
