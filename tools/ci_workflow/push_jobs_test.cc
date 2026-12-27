// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/push_jobs.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

TEST(UntestedBuildTest, PresubmitsFirstShardBuildsWhatNoTestNeeds) {
  EXPECT_THAT(UntestedBuildProblems(WorkflowOf(kCi)), IsEmpty());
  for (const Edit &edit : std::to_array<Edit>({
           {.old_text = "Build what no test needs (shard 0)",
            .new_text = "Build it"},
           {.old_text = "List what no test needs (shard 0)",
            .new_text = "List it"},
           {.old_text = "--skip_incompatible_explicit_targets ",
            .new_text = ""},
           {.old_text = " && steps.untested.outcome == 'success'",
            .new_text = ""},
           {.old_text = "if: ${{ !cancelled() && matrix.shard == 0 }}",
            .new_text = "if: ${{ matrix.shard == 0 }}"},
           {.old_text = "if: ${{ !cancelled() && matrix.shard == 0 }}",
            .new_text = "if: ${{ !cancelled() }}"},
       })) {
    EXPECT_THAT(UntestedBuildProblems(CiEditedFrom("presubmit", edit)),
                SizeIs(1))
        << edit.old_text;
  }
}

TEST(JudgedBaseTest, BothJobsJudgeFromTheLastRunThatPassed) {
  EXPECT_THAT(JudgedBaseProblems(WorkflowOf(kCi)), IsEmpty());
}

TEST(JudgedBaseTest, BadWorkflowsAreRejected) {
  // From the coverage job on: jobs before it have `actions: read` too.
  for (const Edit &edit : std::to_array<Edit>({
           {.old_text = "steps.diffbase.outputs.base }}",
            .new_text = "github.event.before }}"},
           {.old_text = "--marker=history-judged",
            .new_text = "--marker=diff-coverage-judged"},
           {.old_text = "--fallback=05d6d33c0c14520f6ef3b83e51ce41a3d5137937 "
                        "--submits >>",
            .new_text = "--fallback= >>"},
           {.old_text = "      actions: read\n    steps:",
            .new_text = "    steps:"},
           {.old_text = "          name: diff-coverage-judged\n",
            .new_text = "          name: other\n"},
           {.old_text =
                "if: ${{ github.event_name == 'push' && steps.gate.outcome == "
                "'success' }}\n        uses: actions/upload-artifact",
            .new_text =
                "if: ${{ always() }}\n        uses: actions/upload-artifact"},
           {.old_text = "          GH_TOKEN: ${{ github.token }}\n"
                        "        run: tools/bazel run "
                        "//tools:last_judged",
            .new_text = "        run: tools/bazel run "
                        "//tools:last_judged"},
           {.old_text = "//tools:last_judged --",
            .new_text = "//tools:last_judged -- $(echo $GH_TOKEN)"},
           {.old_text = " || steps.diffbase.outcome == 'success'",
            .new_text = ""},
           {.old_text =
                "(github.event_name == 'pull_request' || steps.diffbase",
            .new_text = "(github.event_name != 'push' || steps.diffbase"},
           {.old_text =
                "github.event_name == 'push' && steps.diffcov.outcome == "
                "'success' }}\n        uses:",
            .new_text = "steps.diffcov.outcome == 'success' }}\n        uses:"},
           {.old_text = "//tools:last_judged", .new_text = "//tools:other"},
           {.old_text = "id: diffcov\n", .new_text = "id: other\n"},
       })) {
    EXPECT_THAT(JudgedBaseProblems(CiEditedFrom("coverage", edit)),
                Not(IsEmpty()))
        << edit.old_text;
  }
}

TEST(JudgedBaseTest, HistoryJudgesEachSubmit) {
  struct BadHistory {
    Edit edit;
    std::string_view problem;
  };
  for (const BadHistory &bad : std::to_array<BadHistory>({
           {.edit = {.old_text = " --submits", .new_text = ""},
            .problem = "history: the lookup lacks --submits"},
           {.edit = {.old_text = "steps.base.outputs.submits", .new_text = "x"},
            .problem = "history: the submits are not the lookup's"},
           {.edit = {.old_text = "for tip in $SUBMITS; do",
                     .new_text = "for tip in $TIP; do"},
            .problem = "history: the gate does not run on each submit"},
           {.edit = {.old_text = R"("$start" "$tip" || failed=1)",
                     .new_text = R"("$start" "$tip" || true)"},
            .problem = "history: a refused submit does not fail the job"},
           {.edit = {.old_text = R"("$start" "$tip")",
                     .new_text = R"("$BEFORE" "$TIP")"},
            .problem = "history: a refused submit does not fail the job"},
           {.edit = {.old_text = R"(exit "$failed")", .new_text = "exit 0"},
            .problem = "history: a refused submit does not fail the job"},
           {.edit = {.old_text = R"([[ " $SUBMITS" == *" $TIP" ]])",
                     .new_text = "true"},
            .problem = "history: the last submit may end before the tip"},
       })) {
    EXPECT_THAT(JudgedBaseProblems(CiEditedFrom("history", bad.edit)),
                ElementsAre(bad.problem))
        << bad.edit.old_text;
  }
}

TEST(JudgedBaseTest, AnEchoWithoutTheTokenPrintsNothing) {
  EXPECT_THAT(JudgedBaseProblems(CiEditedFrom(
                  "coverage", {.old_text = "//tools:last_judged --",
                               .new_text = "//tools:last_judged -- $(echo)"})),
              IsEmpty());
}

TEST(JudgedBaseTest, CoverageJudgesEveryPushAndPullRequest) {
  EXPECT_THAT(EventsWithoutCoverage(WorkflowOf(kCi)), IsEmpty());
  EXPECT_THAT(EventsWithoutCoverage(
                  CiEditedFrom("coverage", {"github.event_name != 'schedule'",
                                            "github.event_name == 'push'"})),
              ElementsAre(kForkPullRequest));
  EXPECT_THAT(EventsWithoutCoverage(ParseWorkflow("jobs:\n")), SizeIs(2));
}

TEST(RunnersTest, APushLeavesRunnersToTheMergeQueue) {
  EXPECT_THAT(RunnerProblems(WorkflowOf(kCi)), IsEmpty());
}

TEST(RunnersTest, AJobThatTakesMoreIsRejected) {
  // Each job of a push counts, with its shards unless they wait in turn.
  EXPECT_THAT(
      RunnerProblems(ParseWorkflow(absl::StrCat(
          "jobs:\n  one:\n    runs-on: ubuntu-24.04\n  many:\n    strategy:\n"
          "      matrix:\n        shard: [",
          absl::StrJoin(std::vector<int>(kRunnersOfAPush, 0), ", "), "]\n"))),
      ElementsAre(HasSubstr(absl::StrCat("a push holds ", kRunnersOfAPush + 1,
                                         " runners at once"))));
  EXPECT_THAT(
      RunnerProblems(CiEditedFrom(
          "msan", {.old_text = "      max-parallel: 1\n", .new_text = ""})),
      ElementsAre(HasSubstr("msan 3")));
}

TEST(RunnersTest, JobsThatTakeTurnsCountOnce) {
  // `last` waits for `first` through `middle`; `beside` waits for neither. A
  // name that is no job takes no runner; GitHub refuses it.
  std::string jobs = absl::StrCat(
      "jobs:\n  first:\n    needs: no-job\n  middle:\n    needs: first\n"
      "  last:\n    needs: [middle]\n    strategy:\n      matrix:\n"
      "        shard: [",
      absl::StrJoin(std::vector<int>(kRunnersOfAPush, 0), ", "), "]\n");
  EXPECT_THAT(RunnerProblems(ParseWorkflow(jobs)), IsEmpty());
  EXPECT_THAT(RunnerProblems(ParseWorkflow(
                  absl::StrCat(jobs, "  beside:\n    runs-on: x\n"))),
              ElementsAre(HasSubstr(absl::StrCat("more than ", kRunnersOfAPush,
                                                 ": last ", kRunnersOfAPush,
                                                 ", beside 1"))));
}

TEST(RunnersTest, AJobOfAPushToMainAloneCounts) {
  std::string jobs = "jobs:\n";
  for (int n = 0; n <= kRunnersOfAPush; ++n) {
    absl::StrAppend(&jobs, "  job", n,
                    ":\n    if: ${{ github.event_name == 'push' && "
                    "github.ref == 'refs/heads/main' }}\n");
  }
  EXPECT_THAT(RunnerProblems(ParseWorkflow(jobs)),
              ElementsAre(HasSubstr(absl::StrCat(
                  "a push holds ", kRunnersOfAPush + 1, " runners at once"))));
}

TEST(RunnersTest, AScheduledRunLeavesRunnersToThePushes) {
  EXPECT_THAT(ScheduledRunnerProblems(WorkflowOf(kCi)), IsEmpty());
  EXPECT_THAT(ScheduledRunnerProblems(CiEditedFrom(
                  "manual-nightly", {.old_text = "      max-parallel: 1\n",
                                     .new_text = "      max-parallel: 2\n"})),
              ElementsAre(HasSubstr("the nightly run holds 5 runners")));
  EXPECT_THAT(ScheduledRunnerProblems(CiEditedFrom(
                  "sibylfs-weekly",
                  {.old_text = "      max-parallel: 1\n", .new_text = ""})),
              ElementsAre(HasSubstr("the weekly run holds 9 runners")));
  EXPECT_THAT(ScheduledRunnerProblems(CiEditedFrom(
                  "formal-nightly",
                  {.old_text = "      max-parallel: 1\n", .new_text = ""})),
              ElementsAre(HasSubstr("job formal-nightly has a matrix")));
  // A condition that it cannot read counts, on both schedules.
  std::string jobs = "jobs:\n";
  for (int n = 0; n <= kRunnersOfAWeek; ++n) {
    absl::StrAppend(&jobs, "  job", n,
                    ":\n    if: ${{ startsWith(github.sha, '0') }}\n");
  }
  EXPECT_THAT(ScheduledRunnerProblems(ParseWorkflow(jobs)),
              ElementsAre(HasSubstr("the nightly run holds 7 runners"),
                          HasSubstr("the weekly run holds 7 runners")));
}

TEST(RunnersTest, AMatrixItCannotCountIsRejected) {
  for (std::string_view matrix : std::to_array<std::string_view>({
           "        config: [asan, ubsan]\n",
           "        include:\n          - {shard: 0}\n",
           "        shard: [0, 1]\n        config: [asan, ubsan]\n",
           "        config: [asan, ubsan]\n        shard: [0, 1]\n",
       })) {
    EXPECT_THAT(
        RunnerProblems(ParseWorkflow(
            absl::StrCat("jobs:\n  many:\n    strategy:\n      matrix:\n",
                         matrix, "    timeout-minutes: 180\n"))),
        ElementsAre("job many has a matrix that is not one `shard: [...]`, "
                    "and no max-parallel"))
        << matrix;
  }
}

TEST(OwnPullRequestTest, ItRunsNothingButThePresubmit) {
  EXPECT_THAT(OwnPullRequestProblems(WorkflowOf(kCi)), IsEmpty());
  EXPECT_THAT(
      OwnPullRequestProblems(ParseWorkflow(
          "jobs:\n"
          "  osv:\n    if: ${{ !cancelled() }}\n"
          "  fork:\n    if: ${{ github.event_name == 'pull_request' && "
          "github.event.pull_request.head.repo.full_name != "
          "github.repository }}\n"
          "  always:\n    runs-on: ubuntu-24.04\n"
          "  odd:\n    if: ${{ startsWith(github.head_ref, 'x') }}\n")),
      ElementsAre("job osv runs on a pull request from a branch here",
                  "job always runs on a pull request from a branch here",
                  "job odd runs on a pull request from a branch here"));
}

// Nothing else judges a fork's pull request.
TEST(OwnPullRequestTest, AForksRunsTheScanAndTheReports) {
  Workflow ci = WorkflowOf(kCi);
  for (std::string_view name : {"osv", "reports"}) {
    const WorkflowJob *job = FindJob(ci, name);
    ASSERT_NE(job, nullptr) << name;
    std::string condition =
        absl::StrReplaceAll(job->condition, {{"github.event.schedule", "''"}});
    EXPECT_THAT(JobRuns(condition, "success", kForkPullRequest),
                IsOkAndHolds(true))
        << name;
    EXPECT_THAT(JobRuns(condition, "success", "push"), IsOkAndHolds(true))
        << name;
  }
}

TEST(ReportsTest, OneReadOnlyJobMakesEveryReport) {
  EXPECT_THAT(ReportsProblems(WorkflowOf(kCi)), IsEmpty());
}

TEST(ReportsTest, ABrokenJobIsRejected) {
  struct BadReports {
    Edit edit;
    std::string_view problem;
  };
  std::string text = FileOf(kCi);
  for (const BadReports &bad : std::to_array<BadReports>({
           {.edit = {.old_text = "      - asan\n", .new_text = ""},
            .problem = "reports does not wait for job asan"},
           {.edit = {.old_text = "\n  asan:\n",
                     .new_text = "\n  asan:\n        run: exec tools/bazel run "
                                 "//tools:ci_profile\n"},
            .problem = "job asan builds a report tool"},
           {.edit = {.old_text = "\n  badges:\n",
                     .new_text =
                         "\n  badges:\n        run: tools/bazel info\n"},
            .problem = "job badges, which may write, runs Bazel"},
           {.edit = {.old_text = "\n  reports:\n",
                     .new_text = "\n  reports:\n      contents: write\n"},
            .problem = "reports may write to the repository"},
           {.edit = {.old_text = "\n  reports:\n", .new_text = "\n  report:\n"},
            .problem = "no job reports"},
       })) {
    EXPECT_THAT(ReportsProblems(ParseWorkflow(Edited(text, bad.edit))),
                ElementsAre(bad.problem));
  }
}

TEST(BadgesTest, TheJobWithWriteAccessRunsNothingOfTheRepository) {
  EXPECT_THAT(BadgesProblems(WorkflowOf(kCi)), IsEmpty());
}

TEST(BadgesTest, ABrokenJobIsRejected) {
  struct BadBadges {
    Edit edit;
    std::string_view problem;
  };
  for (const BadBadges &bad : std::to_array<BadBadges>({
           {.edit = {.old_text = "          ref: badges\n", .new_text = ""},
            .problem = "checks out more than the branch badges"},
           {.edit = {.old_text = "cp badges-in/*.json",
                     .new_text = "cp -r badges-in/."},
            .problem = "copies more than the JSON files"},
           {.edit = {.old_text = "git add", .new_text = "./badges.sh"},
            .problem = "is not one line of cp, echo or git"},
           {.edit = {.old_text = "        if: steps.staged.outputs.changed "
                                 "!= ''\n",
                     .new_text = ""},
            .problem = "runs with nothing changed"},
           {.edit = {.old_text = "actions/checkout@", .new_text = "actions/x@"},
            .problem = "not one checkout, one copy, one commit and one push"},
           {.edit = {.old_text = "cp badges-in/", .new_text = "git add "},
            .problem = "not one checkout, one copy, one commit and one push"},
           {.edit = {.old_text = "git push", .new_text = "git fetch"},
            .problem = "not one checkout, one copy, one commit and one push"},
       })) {
    EXPECT_THAT(BadgesProblems(CiEditedFrom("badges", bad.edit)),
                ElementsAre(HasSubstr(bad.problem)));
  }
}

TEST(DriverExecTest, EveryTestDriverStepBecomesTheDriver) {
  for (std::string_view variable : {kCi, kRotation, kBackfill}) {
    EXPECT_THAT(DriverWithoutExec(WorkflowOf(variable)), IsEmpty()) << variable;
  }
  EXPECT_THAT(DriverWithoutExec(CiEditedFrom(
                  "presubmit", {"          exec \"$RUNNER_TEMP/run.sh\"\n",
                                "          \"$RUNNER_TEMP/run.sh\"\n"})),
              ElementsAre(HasSubstr("runs the driver without exec")));
}

TEST(GuardOrderTest, TheGuardRunsAfterTheRestoresItDownloadsFor) {
  EXPECT_THAT(GuardOrderProblems(WorkflowOf(kCi)), IsEmpty());
  std::string text = FileOf(kCi);
  std::string job = text.substr(text.find("\n  presubmit:\n"));
  constexpr std::string_view kGuard = "Guard against a host Android SDK";
  std::string moved =
      WithStepAfter(job, "Restore the repository cache", kGuard);
  EXPECT_THAT(
      GuardOrderProblems(ParseWorkflow(absl::StrCat("jobs:", moved))),
      ElementsAre("the guard runs before `Restore the repository cache`"));
  EXPECT_THAT(GuardOrderProblems(CiEditedFrom(
                  "presubmit", {.old_text = "Restore the repository cache",
                                .new_text = "Restore it"})),
              ElementsAre(HasSubstr("the guard runs before")));
  EXPECT_THAT(GuardOrderProblems(CiEditedFrom(
                  "presubmit", {.old_text = "tools/bazel build --nobuild",
                                .new_text = "tools/bazel info"})),
              ElementsAre(HasSubstr("the guard no longer runs")));
  EXPECT_THAT(GuardOrderProblems(CiEditedFrom(
                  "presubmit", {"Make an empty Android SDK", "Make it"})),
              ElementsAre(HasSubstr("nothing makes")));
  std::string late = WithStepAfter(job, "Make an empty Android SDK", kGuard);
  EXPECT_THAT(GuardOrderProblems(ParseWorkflow(absl::StrCat("jobs:", late))),
              ElementsAre(HasSubstr("nothing makes")));
  EXPECT_THAT(GuardOrderProblems(CiEditedFrom("presubmit", {kGuard, "Guard"})),
              ElementsAre("no guard step in presubmit"));
  EXPECT_THAT(GuardOrderProblems(
                  CiEditedFrom("presubmit", {"ANDROID_HOME=", "OTHER="})),
              ElementsAre(HasSubstr("the guard no longer runs")));
}

TEST(DebianTreesTest, AreFetchedWholeInEveryConfiguration) {
  std::string bazelrc = FileOf(kBazelrc);
  EXPECT_THAT(PartialTrees(bazelrc), IsEmpty());
  EXPECT_THAT(PartialTrees(absl::StrReplaceAll(
                  bazelrc, {{"common --remote_download_regex=",
                             "common:remote --remote_download_regex="}})),
              Not(IsEmpty()));
}

}  // namespace
}  // namespace dcfs
