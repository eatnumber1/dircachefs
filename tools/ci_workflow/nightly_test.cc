// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/nightly.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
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

using Check = absl::FunctionRef<Problems(const Workflow &)>;

// `check` finds nothing in ci.yml, and something in a copy with each of
// `edits` made in `job`, and in one without the job.
void ExpectHolds(Check check, std::string_view job,
                 const std::vector<Edit> &edits) {
  EXPECT_THAT(check(WorkflowOf(kCi)), IsEmpty()) << job;
  for (const Edit &edit : edits) {
    EXPECT_THAT(check(CiEditedFrom(job, edit)), Not(IsEmpty()))
        << job << ": " << edit.old_text;
  }
  std::string gone =
      Edited(FileOf(kCi), {.old_text = absl::StrCat("\n  ", job, ":\n"),
                           .new_text = "\n  other-job:\n"});
  EXPECT_THAT(check(ParseWorkflow(gone)),
              Contains(HasSubstr(absl::StrCat("no job ", job))));
}

TEST(JobOrderTest, NoJobWaitsForMoreThanItsTurn) {
  Workflow ci = WorkflowOf(kCi);
  EXPECT_THAT(JobOrderProblems(ci), IsEmpty());
  for (const WorkflowJob &job : ci.jobs) {
    EXPECT_THAT(job.needs, Not(Contains("fast")));
  }
  EXPECT_THAT(ci.text, Not(HasSubstr("needs.fast.")));
}

TEST(JobOrderTest, AJobWithoutTheConditionIsRejected) {
  EXPECT_THAT(JobOrderProblems(ParseWorkflow(
                  "jobs:\n  asan:\n    needs: kernels\n    steps:\n")),
              Contains(HasSubstr("job asan: if is ``")));
  EXPECT_THAT(JobOrderProblems(ParseWorkflow(Edited(
                  FileOf(kCi),
                  {"\n  coverage:\n", "\n  coverage:\n    needs: fast\n"}))),
              ElementsAre("job coverage waits for fast"));
}

TEST(JobOrderTest, AJobAfterTheKernelsRunsWhateverTheyDid) {
  for (std::string_view event :
       {"push", "pull_request", "schedule", "workflow_dispatch"}) {
    for (const auto &[condition, without] :
         std::to_array<std::pair<std::string_view, std::string_view>>({
             {kAfterKernelsOfAPush, "schedule"},
             {kAfterKernelsOfANight, "push"},
         })) {
      for (std::string_view result : {"success", "failure"}) {
        EXPECT_THAT(JobRuns(condition, result, event),
                    IsOkAndHolds(event != without));
      }
      for (std::string_view result : {"skipped", "cancelled"}) {
        EXPECT_THAT(JobRuns(condition, result, event), IsOkAndHolds(false));
      }
    }
  }
}

// Whether ci.yml runs `job` on `event` after the kernels were built; `cron` is
// the schedule of a "schedule".
absl::StatusOr<bool> CiRuns(std::string_view job, std::string_view event,
                            std::string_view cron = "") {
  std::string condition = absl::StrReplaceAll(
      FindJob(WorkflowOf(kCi), job)->condition,
      {{"github.event.schedule", absl::StrCat("'", cron, "'")}});
  return JobRuns(condition, "success", event);
}

// The merge queue ran the same tests over the same commits before the push.
// No proof: tried PROVED_TEST; reads ci.yml from disk via WorkflowOf and checks
// its conditions with absl's strings and RE2.
TEST(JobOrderTest, WhatTheMergeQueueRanRunsAtNightAndNotOnAPush) {
  for (std::string_view job : {"presubmit", "full", "xfstests"}) {
    EXPECT_THAT(CiRuns(job, "push"), IsOkAndHolds(false)) << job;
    EXPECT_THAT(CiRuns(job, "schedule", kNightlyCron), IsOkAndHolds(true))
        << job;
    EXPECT_THAT(CiRuns(job, kForkPullRequest), IsOkAndHolds(true)) << job;
    EXPECT_THAT(CiRuns(job, "workflow_dispatch"), IsOkAndHolds(true)) << job;
  }
  EXPECT_THAT(CiRuns("history", "push"), IsOkAndHolds(false));
  EXPECT_THAT(CiRuns("history", "workflow_dispatch"), IsOkAndHolds(false));
  EXPECT_THAT(CiRuns("history", kForkPullRequest), IsOkAndHolds(true));
  EXPECT_THAT(CiRuns("kernels", "schedule", kNightlyCron), IsOkAndHolds(true));
  EXPECT_THAT(CiRuns("kernels", "schedule", kWeeklyCron), IsOkAndHolds(false));
  for (std::string_view job : {"asan", "ubsan", "msan", "kernels-push"}) {
    EXPECT_THAT(CiRuns(job, "push"), IsOkAndHolds(true)) << job;
    EXPECT_THAT(CiRuns(job, "schedule", kNightlyCron), IsOkAndHolds(false))
        << job;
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
                               "static-analyzer", "clang-tidy"}) {
    EXPECT_THAT(CiRuns(job, "schedule", kWeeklyCron), IsOkAndHolds(false))
        << job;
    EXPECT_THAT(CiRuns(job, "push"), IsOkAndHolds(true)) << job;
  }
}

// buildbuddy.yaml judges a pull request from a branch of this repository. One
// from a fork gets no BuildBuddy key, so it is tested here.
TEST(JobOrderTest, APullRequestRunsTheJobsOfAPushOnlyFromAFork) {
  for (std::string_view job : {"kernels", "coverage", "reproducible",
                               "static-analyzer", "history", "clang-tidy"}) {
    EXPECT_THAT(CiRuns(job, kForkPullRequest), IsOkAndHolds(true)) << job;
    EXPECT_THAT(CiRuns(job, "pull_request"), IsOkAndHolds(false)) << job;
  }
}

TEST(ConcurrencyTest, NoKindOfRunCancelsAnother) {
  EXPECT_THAT(ConcurrencyProblems(WorkflowOf(kCi)), IsEmpty());
  std::string text = FileOf(kCi);
  std::optional<std::string> group =
      FirstGroup(text, R"((?m)^concurrency:\n(?:  #.*\n)*(  group: .*)$)");
  if (!group.has_value()) FAIL() << "no concurrency group";
  EXPECT_THAT(ConcurrencyProblems(ParseWorkflow(
                  Edited(text, {*group,
                                "  group: ci-${{ github.workflow }}-"
                                "${{ github.ref }}"}))),
              SizeIs(3));
  EXPECT_THAT(
      ConcurrencyProblems(ParseWorkflow(Edited(
          text, {"'17 5 * * 1' && '-weekly'", "'17 5 * * 1' && '-nightly'"}))),
      ElementsAre("two crons share a concurrency group suffix"));
  EXPECT_THAT(ConcurrencyProblems(ParseWorkflow("jobs:\n")),
              ElementsAre("the workflow has no concurrency group"));
}

TEST(ScheduleTest, TheWorkflowHasItsNightlyAndWeeklyJobs) {
  EXPECT_THAT(ScheduleProblems(WorkflowOf(kCi)), IsEmpty());
}

TEST(ScheduleTest, AMutationJobIsRejected) {
  for (std::string_view job : {"mutation-nightly", "mutation-changed"}) {
    Workflow ci = ParseWorkflow(
        Edited(FileOf(kCi), {.old_text = "\n  manual-nightly:\n",
                             .new_text = absl::StrCat("\n  ", job,
                                                      ":\n    x: 1\n\n"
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
  EXPECT_THAT(ScheduleProblems(ParseWorkflow(
                  Edited(text, {R"(    - cron: "17 5 * * 1")", ""}))),
              Contains(HasSubstr("the schedule is 11 8 * * *, not")));
}

TEST(SibylfsTest, TheJobIsWeeklyShardedByTagAndSavesNothing) {
  ExpectHolds(
      SibylfsProblems, "sibylfs-weekly",
      {
          {.old_text = kOnWeekly,
           .new_text = "github.event_name == 'schedule'"},
          {.old_text = kOnWeekly,
           .new_text = "github.event.schedule != '11 8 * * *'"},
          {.old_text = kOnWeekly,
           .new_text =
               "github.event.schedule == '17 5 * * 1' || github.event_name == "
               "'push'"},
          {.old_text = kOnWeekly,
           .new_text =
               "github.event.schedule == '17 5 * * 1' || github.event_name == "
               "'pull_request'"},
          {.old_text = "&& inputs.sibylfs", .new_text = "&& inputs.other"},
          {.old_text = "--tag=sibylfs_full", .new_text = "--sizes=enormous"},
          {.old_text = "--include-manual ", .new_text = ""},
          {.old_text = "--shard=${{ matrix.shard }}/",
           .new_text = "--shard=0/"},
          {.old_text = "timeout-minutes: ", .new_text = "timeout-minutes: 3"},
          {.old_text = kProfile, .new_text = kSaveBeforeProfile},
          {.old_text = kProfile,
           .new_text = "      - run: trim_disk_cache\n"
                       "      - name: Upload the Bazel profile\n"},
          {.old_text = "\" //tools:ci_test_driver", .new_text = "\" //x"},
      });
  EXPECT_THAT(SibylfsProblems(ParseWorkflow(
                  Edited(FileOf(kCi), {.old_text = "\n      sibylfs:\n",
                                       .new_text = "\n      other:\n"}))),
              ElementsAre("workflow_dispatch has no sibylfs input"));
  // A job of every push that named the tag would run 32 enormous guests.
  std::vector<std::string> named;
  for (const WorkflowJob &job : WorkflowOf(kCi).jobs) {
    if (absl::StrContains(job.block, "sibylfs_full")) named.push_back(job.name);
  }
  EXPECT_THAT(named, ElementsAre("sibylfs-weekly"));
}

// No proof, and none was tried: it is a fact about the text of a workflow
// file, which no prover reads.
TEST(ThreadSanitizerTest, TheWholeSuiteRunsWeeklyInThreeShards) {
  ExpectHolds(ThreadSanitizerProblems, "sanitizers-weekly",
              {
                  {.old_text = "part: tsan-0, run: --shard=0/3",
                   .new_text = "part: tsan-0, run: --weekly"},
                  {.old_text = "          - {config: tsan, part: tsan-2, run: "
                               "--shard=2/3}\n",
                   .new_text = ""},
                  {.old_text = "${{ matrix.run }}", .new_text = "--weekly"},
              });
}

TEST(OtherKernelsTest, TheJobIsNightlyLiteralInItsTagsAndSavesNothing) {
  ExpectHolds(
      OtherKernelsProblems, "kernels-nightly",
      {
          {.old_text = kOnNightly,
           .new_text = "github.event_name == 'schedule'"},
          {.old_text = "--tag=dcfs-kernel-7-3 ",
           .new_text = "--tag=dcfs-kernel-${{ matrix.kernel }} "},
          {.old_text = "--tag=dcfs-kernel-7-3 ",
           .new_text = "--tag=dcfs-kernel-6-12 "},
          {.old_text = "--include-manual", .new_text = "--sizes=small"},
          {.old_text = "--local_test_jobs=4",
           .new_text = "--local_test_jobs=1"},
          {.old_text = "--shard=${{ matrix.shard }}/",
           .new_text = "--shard=0/"},
          {.old_text = "max-parallel: 1", .new_text = "max-parallel: 4"},
          {.old_text = "timeout-minutes: ", .new_text = "timeout-minutes: 3"},
          {.old_text = "matrix.kernel == '7-3'",
           .new_text = "matrix.kernel == '6-12'"},
          {.old_text = "kernel: ['7-3']", .new_text = "kernel: ['6-12']"},
          {.old_text = kProfile, .new_text = kSaveBeforeProfile},
      });
  EXPECT_THAT(OtherKernelsProblems(CiEditedFrom(
                  "asan", {"--config=asan", "--tag=dcfs-kernel-7-3"})),
              Contains("job asan names a kernel tag"));
}

TEST(PushKernelsTest, EveryPushRunsTheWholePushSet) {
  ExpectHolds(
      PushKernelsProblems, "kernels-push",
      {
          {.old_text = "    needs: [kernels, static-analyzer]\n",
           .new_text = ""},
          {.old_text = "--tag=dcfs-kernel-push ",
           .new_text = "--tag=dcfs-kernel-6-12 "},
          {.old_text = " --include-manual", .new_text = ""},
          {.old_text = "--local_test_jobs=4",
           .new_text = "--local_test_jobs=1"},
          {.old_text = "--local_test_jobs=4",
           .new_text = "--local_test_jobs=4 --shard=0/2"},
          {.old_text = kTimeout, .new_text = kMayFail},
          {.old_text = "      - name: Test\n",
           .new_text = "      - name: Test\n"
                       "        continue-on-error: true\n"},
          {.old_text = "\" //tools:ci_test_driver", .new_text = "\" //x"},
      });
}

TEST(SanitizedKernelsTest, ThePushSetRunsUnderBothSanitizersNightly) {
  ExpectHolds(
      SanitizedKernelsProblems, "kernels-sanitizers-nightly",
      {
          {.old_text = "config: [asan, ubsan]", .new_text = "config: [asan]"},
          {.old_text = "--config=${{ matrix.config }} --tag=",
           .new_text = "--tag="},
          {.old_text = "--tag=dcfs-kernel-push", .new_text = "--weekly"},
          {.old_text = " --include-manual", .new_text = ""},
          {.old_text = "--include-manual",
           .new_text = "--include-manual --shard=0/2"},
          {.old_text = kTimeout, .new_text = kMayFail},
      });
}

TEST(ManualTestsTest, TheDailySuiteRunsEveryNight) {
  ExpectHolds(
      ManualTestsProblems, "manual-nightly",
      {
          {.old_text = "build: [plain, asan, ubsan, msan]",
           .new_text = "build: [plain, asan, ubsan]"},
          {.old_text = "format('--config={0}', matrix.build)",
           .new_text = "''"},
          {.old_text = "//test/qemu:daily_manual_tests",
           .new_text = "//test/qemu:postsubmit_tests"},
          {.old_text = "tools/bazel run --script_path",
           .new_text = "true || tools/bazel run --script_path"},
          {.old_text = "--local_test_jobs=4 --test_output=errors",
           .new_text = "--local_test_jobs=4 --test_output=errors || true"},
          {.old_text = "daily_manual_tests $BUILD_CONFIG",
           .new_text = "daily_manual_tests"},
      });
}

TEST(ModelsTest, TheDailyModelsRunEveryNight) {
  ExpectHolds(
      ModelsProblems, "formal-nightly",
      {
          {.old_text = "          - others\n", .new_text = ""},
          {.old_text = "          - atime_view_epoch_w16_test\n",
           .new_text = ""},
          {.old_text = "--targets=//formal:daily_manual_tests",
           .new_text = "--targets=//formal:every_test"},
          {.old_text = ",-//formal:atime_view_unfolded_w16_test",
           .new_text = ""},
          {.old_text = "//formal:$MODELS", .new_text = "//formal:$OTHER"},
          {.old_text = "//formal:$MODELS",
           .new_text = "//formal:$MODELS || true"},
          {.old_text = "matrix.models != 'others'",
           .new_text = "matrix.models == 'none'"},
          {.old_text = "matrix.models == 'others'",
           .new_text = "matrix.models == 'none'"},
          {.old_text = "run.sh\" //tools", .new_text = "other.sh\" //tools"},
      });
}

// No proof: none was tried, because the claim is about the text of ci.yml,
// which the check matches as strings.
TEST(ReleasedTest, EveryGuestTestRunsOnTheReleasesDaemonEveryNight) {
  ExpectHolds(
      ReleasedProblems, "released-nightly",
      {
          {.old_text = " --//test/qemu:release_daemon", .new_text = ""},
          {.old_text = "//test/qemu/...", .new_text = "//test/qemu:all"},
          {.old_text = "//test/qemu/...",
           .new_text = "//test/qemu/... || true"},
          {.old_text = "common --config=remote ", .new_text = "common "},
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
             {.old_text = "--shard=${{ matrix.shard }}/",
              .new_text = "--shard=${{ matrix.shard }}/9"},
             {.old_text = "shard: [0, ", .new_text = "shard: ["},
             {.old_text = "shard: 0", .new_text = "shard: 1"},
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
  EXPECT_THAT(ShardProblems(
                  ParseWorkflow(Edited(kJob, {"        shard: [0, 1]\n", ""}))),
              ElementsAre(HasSubstr("no shard matrix")));
  EXPECT_THAT(ShardProblems(ParseWorkflow(Edited(
                  kJob, {"    steps:\n", "        exclude:\n    steps:\n"}))),
              ElementsAre(HasSubstr("excludes legs")));
  for (std::string_view leg : {"{shard: 0}", "{suite: a}"}) {
    std::string include =
        absl::StrCat("        include:\n          - ", leg, "\n");
    EXPECT_THAT(ShardProblems(ParseWorkflow(
                    Edited(kJob, {.old_text = "        shard: [0, 1]\n",
                                  .new_text = include}))),
                ElementsAre(HasSubstr("no shard matrix")))
        << leg;
  }
}

}  // namespace
}  // namespace dcfs
