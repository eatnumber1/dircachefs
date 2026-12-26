// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/nightly.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kOnNightly = "github.event.schedule == '11 8 * * *'";
constexpr std::string_view kOnWeekly = "github.event.schedule == '17 5 * * 1'";
constexpr std::string_view kProfile =
    "      - name: Upload the Bazel profile\n";
constexpr std::string_view kSaveBeforeProfile =
    "      - name: Save\n        uses: actions/cache/save@x\n"
    "      - name: Upload the Bazel profile\n";
// Between these two lines a job may be allowed to fail.
constexpr std::string_view kTimeout = "    timeout-minutes:";
constexpr std::string_view kMayFail =
    "    continue-on-error: true\n    timeout-minutes:";

using Check = Problems (*)(const Workflow &);

// `check` finds nothing in ci.yml, and something in a copy with each of
// `edits` made in `job`, and in one without the job.
void ExpectHolds(Check check, std::string_view job,
                 const std::vector<Edit> &edits) {
  EXPECT_THAT(check(WorkflowOf(kCi)), IsEmpty()) << job;
  for (const Edit &edit : edits) {
    EXPECT_THAT(check(CiEditedFrom(job, edit)), Not(IsEmpty()))
        << job << ": " << edit.old_text;
  }
  std::string gone = Edited(FileOf(kCi), {absl::StrCat("\n  ", job, ":\n"),
                                          "\n  other-job:\n"});
  EXPECT_THAT(check(ParseWorkflow(gone)),
              Contains(HasSubstr(absl::StrCat("no job ", job))));
}

TEST(JobOrderTest, EachJobWaitsForTheKernelsOrForNothing) {
  Workflow ci = WorkflowOf(kCi);
  EXPECT_THAT(JobOrderProblems(ci), IsEmpty());
  for (const WorkflowJob &job : ci.jobs) EXPECT_NE(job.needs, "fast");
  EXPECT_THAT(ci.text, Not(HasSubstr("needs.fast.")));
}

TEST(JobOrderTest, AJobWithoutTheConditionIsRejected) {
  EXPECT_THAT(JobOrderProblems(ParseWorkflow(
                  "jobs:\n  asan:\n    needs: kernels\n    steps:\n")),
              Contains(HasSubstr("job asan: if is ``")));
  EXPECT_THAT(
      JobOrderProblems(ParseWorkflow(Edited(
          FileOf(kCi), {"\n  coverage:\n",
                        "\n  coverage:\n    needs: fast\n"}))),
      ElementsAre("job coverage waits for fast"));
}

TEST(JobOrderTest, AJobAfterTheKernelsRunsWhateverTheyDid) {
  for (std::string_view event :
       {"push", "pull_request", "schedule", "workflow_dispatch"}) {
    EXPECT_THAT(JobRuns(kAfterKernels, "success", event), IsOkAndHolds(true));
    EXPECT_THAT(JobRuns(kAfterKernels, "failure", event), IsOkAndHolds(true));
    EXPECT_THAT(JobRuns(kAfterKernels, "skipped", event), IsOkAndHolds(false));
    EXPECT_THAT(JobRuns(kAfterKernels, "cancelled", event),
                IsOkAndHolds(false));
  }
}

// The job `kernels` is skipped on the weekly schedule, by its own `if:`.
TEST(JobOrderTest, TheWeeklyScheduleSkipsTheJobsOfAPush) {
  Workflow ci = WorkflowOf(kCi);
  std::vector<std::string> after = JobsAfterKernels(ci);
  EXPECT_THAT(after, Not(IsEmpty()));
  for (const std::string &job : after) {
    std::string condition = FindJob(ci, job)->condition;
    EXPECT_THAT(JobRuns(condition, "skipped", "schedule"), IsOkAndHolds(false))
        << job;
  }
  for (std::string_view job : {"kernels", "coverage", "reproducible",
                               "static-analyzer", "history", "clang-tidy"}) {
    std::string condition = FindJob(ci, job)->condition;
    EXPECT_THAT(JobRuns(condition, "skipped", "schedule"), IsOkAndHolds(false))
        << job;
    EXPECT_THAT(JobRuns(condition, "skipped", "push"), IsOkAndHolds(true))
        << job;
  }
}

TEST(JobOrderTest, HistoryRunsForAPushAndAPullRequestOnly) {
  Workflow ci = WorkflowOf(kCi);
  std::string condition = FindJob(ci, "history")->condition;
  EXPECT_THAT(JobRuns(condition, "skipped", "pull_request"),
              IsOkAndHolds(true));
  EXPECT_THAT(JobRuns(condition, "skipped", "workflow_dispatch"),
              IsOkAndHolds(false));
}

TEST(ConcurrencyTest, NoKindOfRunCancelsAnother) {
  EXPECT_THAT(ConcurrencyProblems(WorkflowOf(kCi)), IsEmpty());
  std::string text = FileOf(kCi);
  std::optional<std::string> group = FirstGroup(
      text, R"((?m)^concurrency:\n(?:  #.*\n)*(  group: .*)$)");
  ASSERT_TRUE(group.has_value());
  EXPECT_THAT(
      ConcurrencyProblems(ParseWorkflow(Edited(
          text, {*group, "  group: ci-${{ github.workflow }}-"
                         "${{ github.ref }}"}))),
      SizeIs(3));
  EXPECT_THAT(ConcurrencyProblems(ParseWorkflow(
                  Edited(text, {"'17 5 * * 1' && '-weekly'",
                                "'17 5 * * 1' && '-nightly'"}))),
              ElementsAre("two crons share a concurrency group suffix"));
  EXPECT_THAT(ConcurrencyProblems(ParseWorkflow("jobs:\n")),
              ElementsAre("the workflow has no concurrency group"));
}

TEST(ScheduleTest, TheWorkflowHasItsNightlyAndWeeklyJobs) {
  EXPECT_THAT(ScheduleProblems(WorkflowOf(kCi)), IsEmpty());
}

TEST(ScheduleTest, AMutationJobIsRejected) {
  for (std::string_view job : {"mutation-nightly", "mutation-changed"}) {
    Workflow ci = ParseWorkflow(Edited(
        FileOf(kCi), {"\n  manual-nightly:\n",
                      absl::StrCat("\n  ", job, ":\n    x: 1\n\n"
                                   "  manual-nightly:\n")}));
    EXPECT_THAT(ScheduleProblems(ci), Contains(HasSubstr("runs mutants")));
  }
}

TEST(ScheduleTest, AJobOffItsScheduleIsRejected) {
  std::string text = FileOf(kCi);
  EXPECT_THAT(
      ScheduleProblems(ParseWorkflow(
          Edited(text, {"\n  manual-nightly:\n", "\n  manual-weekly:\n"}))),
      ElementsAre("job manual-nightly does not run on the nightly cron"));
  EXPECT_THAT(ScheduleProblems(ParseWorkflow(absl::StrReplaceAll(
                  text, {{kOnWeekly, "github.event_name == 'schedule'"}}))),
              Contains(HasSubstr("does not test for the weekly cron")));
  EXPECT_THAT(
      ScheduleProblems(CiEditedFrom(
          "osv", {"github.event.schedule != '11 8 * * *'", "always()"})),
      ElementsAre("job osv would run on the nightly"));
  EXPECT_THAT(ScheduleProblems(ParseWorkflow(Edited(
                  text, {R"(    - cron: "17 5 * * 1")", ""}))),
              Contains(HasSubstr("the schedule is 11 8 * * *, not")));
}

TEST(SibylfsTest, TheJobIsWeeklyShardedByTagAndSavesNothing) {
  ExpectHolds(SibylfsProblems, "sibylfs-weekly",
              {
                  {kOnWeekly, "github.event_name == 'schedule'"},
                  {kOnWeekly, "github.event.schedule != '11 8 * * *'"},
                  {"&& inputs.sibylfs", "&& inputs.other"},
                  {"--tag=sibylfs_full", "--sizes=enormous"},
                  {"--include-manual ", ""},
                  {"--shard=${{ matrix.shard }}/", "--shard=0/"},
                  {"timeout-minutes: ", "timeout-minutes: 3"},
                  {kProfile, kSaveBeforeProfile},
                  {kProfile, "      - run: trim_disk_cache\n"
                             "      - name: Upload the Bazel profile\n"},
                  {"ci_test_driver", "other_driver"},
              });
  // A job of every push that named the tag would run 32 enormous guests.
  std::vector<std::string> named;
  for (const WorkflowJob &job : WorkflowOf(kCi).jobs) {
    if (absl::StrContains(job.block, "sibylfs_full")) named.push_back(job.name);
  }
  EXPECT_THAT(named, ElementsAre("sibylfs-weekly"));
}

TEST(OtherKernelsTest, TheJobIsNightlyLiteralInItsTagsAndSavesNothing) {
  ExpectHolds(OtherKernelsProblems, "kernels-nightly",
              {
                  {kOnNightly, "github.event_name == 'schedule'"},
                  {"--tag=dcfs-kernel-6-12 ",
                   "--tag=dcfs-kernel-${{ matrix.kernel }} "},
                  {"--tag=dcfs-kernel-7-3 ", "--tag=dcfs-kernel-6-12 "},
                  {"--include-manual", "--sizes=small"},
                  {"--local_test_jobs=4", "--local_test_jobs=1"},
                  {"--shard=${{ matrix.shard }}/", "--shard=0/"},
                  {"max-parallel: 2", "max-parallel: 4"},
                  {"timeout-minutes: ", "timeout-minutes: 3"},
                  {"matrix.kernel == '7-3'", "matrix.kernel == '6-12'"},
                  {"kernel: ['6-12', '7-3']", "kernel: ['6-12']"},
                  {kProfile, kSaveBeforeProfile},
              });
  EXPECT_THAT(OtherKernelsProblems(CiEditedFrom(
                  "asan", {"--config=asan", "--tag=dcfs-kernel-7-3"})),
              Contains("job asan names a kernel tag"));
}

TEST(PushKernelsTest, EveryPushRunsTheWholePushSet) {
  ExpectHolds(PushKernelsProblems, "kernels-push",
              {
                  {"    needs: kernels\n", ""},
                  {"--tag=dcfs-kernel-push ", "--tag=dcfs-kernel-6-12 "},
                  {" --include-manual", ""},
                  {"--local_test_jobs=4", "--local_test_jobs=1"},
                  {"--local_test_jobs=4", "--local_test_jobs=4 --shard=0/2"},
                  {kTimeout, kMayFail},
                  {"ci_test_driver", "other_driver"},
              });
}

TEST(SanitizedKernelsTest, ThePushSetRunsUnderBothSanitizersNightly) {
  ExpectHolds(SanitizedKernelsProblems, "kernels-sanitizers-nightly",
              {
                  {"config: [asan, ubsan]", "config: [asan]"},
                  {"--config=${{ matrix.config }} --tag=", "--tag="},
                  {"--tag=dcfs-kernel-push", "--weekly"},
                  {" --include-manual", ""},
                  {"--include-manual", "--include-manual --shard=0/2"},
                  {kTimeout, kMayFail},
              });
}

TEST(ManualTestsTest, TheDailySuiteRunsEveryNight) {
  ExpectHolds(
      ManualTestsProblems, "manual-nightly",
      {
          {"build: [plain, asan, ubsan, msan]", "build: [plain, asan, ubsan]"},
          {"format('--config={0}', matrix.build)", "''"},
          {"//test/qemu:daily_manual_tests", "//test/qemu:postsubmit_tests"},
          {R"(exit "$status")", "true"},
          {"--keep_going $BUILD_CONFIG", "--keep_going"},
      });
}

TEST(ModelsTest, TheDailyModelsRunEveryNight) {
  ExpectHolds(ModelsProblems, "formal-nightly",
              {
                  {"          - others\n", ""},
                  {"          - atime_view_epoch_w16_test\n", ""},
                  {"-- //formal:daily_manual_tests", "-- //formal:every_test"},
                  {" -//formal:atime_view_unfolded_w16_test", ""},
                  {R"("//formal:$MODELS")", R"("//formal:$OTHER")"},
                  {"--keep_going", "--nokeep_going"},
                  {R"(exit "$status")", "true"},
              });
}

TEST(ShardTest, EveryShardedJobRunsEveryShard) {
  for (std::string_view variable : {kCi, kRotation, kBackfill}) {
    EXPECT_THAT(ShardProblems(WorkflowOf(variable)), IsEmpty()) << variable;
  }
  std::vector<std::string> sharded;
  for (const WorkflowJob &job : WorkflowOf(kCi).jobs) {
    if (IsSharded(job)) sharded.push_back(job.name);
  }
  EXPECT_THAT(sharded,
              IsSupersetOf({"presubmit", "full", "asan", "ubsan", "msan",
                            "noisy", "sibylfs-weekly", "kernels-nightly"}));
}

// Each sharded job has one of the two forms of a matrix; each edit that
// finds its text breaks the job.
TEST(ShardTest, AMissingShardIsRejectedInEveryJob) {
  Workflow ci = WorkflowOf(kCi);
  for (const WorkflowJob &job : ci.jobs) {
    if (!IsSharded(job)) continue;
    int broken = 0;
    for (const Edit &edit : std::to_array<Edit>({
             {"--shard=${{ matrix.shard }}/", "--shard=${{ matrix.shard }}/9"},
             {"shard: [0, ", "shard: ["},
             {"shard: 0", "shard: 1"},
         })) {
      if (!absl::StrContains(job.block, edit.old_text)) continue;
      EXPECT_THAT(ShardProblems(CiEditedFrom(job.name, edit)), Not(IsEmpty()))
          << job.name << ": " << edit.old_text;
      ++broken;
    }
    EXPECT_GE(broken, 2) << job.name;
  }
}

TEST(ShardTest, AMatrixThatCannotBeReadIsRejected) {
  constexpr std::string_view kJob = R"(jobs:
  a:
    strategy:
      matrix:
        shard: [0, 1]
    steps:
      - run: x --shard=${{ matrix.shard }}/2
)";
  EXPECT_THAT(ShardProblems(ParseWorkflow(kJob)), IsEmpty());
  EXPECT_THAT(ShardProblems(ParseWorkflow(Edited(kJob, {"}}/2", "}}/N"}))),
              ElementsAre(HasSubstr("not over one number of them")));
  EXPECT_THAT(ShardProblems(ParseWorkflow(Edited(
                  kJob, {"        shard: [0, 1]\n", ""}))),
              ElementsAre(HasSubstr("no shard matrix")));
  EXPECT_THAT(
      ShardProblems(ParseWorkflow(Edited(
          kJob, {"    steps:\n", "        exclude:\n    steps:\n"}))),
      ElementsAre(HasSubstr("excludes legs")));
}

}  // namespace
}  // namespace dcfs
