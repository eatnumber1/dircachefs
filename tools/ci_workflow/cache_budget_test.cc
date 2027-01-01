// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/cache_budget.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr int64_t kGibibyte = int64_t{1024} * 1024 * 1024;

TEST(QuotaTest, OnePushLeavesTheFixedCachesInTheQuota) {
  EXPECT_THAT(QuotaProblems(WorkflowOf(kCi), FileOf(kPrepare)), IsEmpty());
}

// At half their size: clang-tidy's 1 GiB on a push; presubmit's 3 legs of 2
// GiB, full's 3 legs of 1 GiB and one leg of prepare.sh's 4 at night.
TEST(QuotaTest, EachSavingStepCountsOnceForEachLeg) {
  Workflow ci = WorkflowOf(kCi);
  std::string prepare = FileOf(kPrepare);
  // Ten legs of a push and one of a night save up to 256 MiB of tests' results
  // each.
  EXPECT_EQ(ArtifactBytes(ci, prepare, /*of_pushes=*/true),
            (kGibibyte / 2) + (10 * kGibibyte / 8));
  EXPECT_EQ(ArtifactBytes(ci, prepare, /*of_pushes=*/false),
            (13 * kGibibyte / 2) + (kGibibyte / 8));
}

TEST(QuotaTest, ADiskCacheSavedAsACacheIsOverTheQuota) {
  constexpr std::string_view kSave =
      "      - name: Save the Bazel disk cache\n";
  std::string with = absl::StrCat(
      "      - uses: actions/cache/save@0\n        with:\n"
      "          path: ~/.cache/bazel-disk-cache\n",
      kSave);
  EXPECT_THAT(
      QuotaProblems(CiEditedFrom("presubmit", {kSave, with}), FileOf(kPrepare)),
      ElementsAre(HasSubstr("counts against the quota")));
}

TEST(QuotaTest, APushThatSavesMoreArtifactsThanDeclaredIsRejected) {
  Workflow ci = ParseWorkflow(absl::StrReplaceAll(
      FileOf(kCi),
      {{"DCFS_SAVED_DISK_CACHE_GIB: 1", "DCFS_SAVED_DISK_CACHE_GIB: 4"}}));
  EXPECT_THAT(QuotaProblems(ci, FileOf(kPrepare)),
              ElementsAre(HasSubstr("a push's artifacts can take")));
}

TEST(DiskCacheRestoreTest, AJobThatDoesNotSaveRestoresPresubmitsCache) {
  Workflow ci = WorkflowOf(kCi);
  EXPECT_THAT(JobBlock(ci, "coverage"),
              HasSubstr("artifacts: bazel-disk-v2-presubmit-"));
  // Those that save their tests' results, for a first run.
  for (std::string_view job : {"xfstests", "asan", "ubsan", "msan"}) {
    EXPECT_THAT(JobBlock(ci, job), HasSubstr(" bazel-disk-v2-presubmit-0\n"))
        << job;
  }
}

// The jobs without a disk cache have one of their own or run no test:
// `kernels` builds the kernels only, `static-analyzer` and `reproducible`
// build in output bases of their own, and BuildBuddy builds and tests for
// `released-nightly`.
TEST(DiskCacheRestoreTest, EveryJobThatRunsBazelTestsRestoresTheDiskCache) {
  absl::btree_set<std::string> own = {
      "kernels", "static-analyzer", "reproducible",    "osv",
      "badges",  "reports",         "released-nightly"};
  constexpr std::string_view kRestore =
      "uses: ./.github/actions/disk-cache-restore";
  std::vector<std::string> restoring;
  for (const WorkflowJob &job : WorkflowOf(kCi).jobs) {
    if (absl::StrContains(job.block, kRestore)) restoring.push_back(job.name);
    if (own.contains(job.name) ||
        !Matches(job.block, "ci_test_driver|bazel test|bazel coverage")) {
      continue;
    }
    EXPECT_THAT(job.block, HasSubstr(kRestore)) << job.name;
  }
  EXPECT_THAT(restoring, SizeIs(Ge(17)));
}

TEST(FixedCachesTest, EveryPushRestoresEach) {
  EXPECT_THAT(UntouchedCaches(WorkflowOf(kCi)), IsEmpty());
  std::string text = FileOf(kCi);
  for (const auto &[key, other] :
       std::to_array<std::pair<std::string_view, std::string_view>>({
           {"key: bazel-llvm-", "key: bazel-llvmx-"},
           {"key: bazel-kernels-v2-", "key: bazel-kernels-v0-"},
           {"key: bazel-analyzer-v2-", "key: bazel-analyzerx-v1-"},
           {"key: bazel-clang-cov-v2-", "key: bazel-clang-cov-v0-"},
       })) {
    Workflow broken = ParseWorkflow(absl::StrReplaceAll(text, {{key, other}}));
    EXPECT_THAT(UntouchedCaches(broken), Not(IsEmpty())) << key;
  }
}

// No proof: tried PROVED_TEST; reads ci.yml from disk via WorkflowOf and checks
// absl string matching against its text.
TEST(FixedCachesTest, NoPullRequestSavesADiskCache) {
  EXPECT_THAT(SavesOnAPullRequest(WorkflowOf(kCi)), IsEmpty());
  std::string text = FileOf(kCi);
  std::string save = StepText(text, "Save the Bazel disk cache");
  Workflow broken = ParseWorkflow(
      Edited(text, {.old_text = save,
                    .new_text = Edited(save, {.old_text = " && github.ref == "
                                                          "'refs/heads/main'",
                                              .new_text = ""})}));
  EXPECT_THAT(SavesOnAPullRequest(broken),
              ElementsAre(HasSubstr("runs on pull requests")));
}

// A pull request's entry is scoped to its ref, so main never restores it, yet
// it counts against the shared quota, and it is saved just when the request
// changes a key: the case that evicts main's caches.
TEST(FixedCachesTest, NoCacheSaveRunsOnAPullRequest) {
  int saves = 0;
  for (const WorkflowStep &step : WorkflowOf(kCi).steps) {
    if (!absl::StartsWith(step.uses, "actions/cache/save@")) continue;
    ++saves;
    EXPECT_THAT(step.condition, HasSubstr("github.event_name == 'push'"))
        << step.job << ": " << step.name;
  }
  EXPECT_GT(saves, 10);
}

TEST(LlvmRestoreTest, AChangedKeyRestoresTheNewestOlderToolchain) {
  for (std::string_view variable : {kCi, kRotation, kBackfill}) {
    EXPECT_THAT(LlvmRestoresOfOneKey(WorkflowOf(variable)), IsEmpty())
        << variable;
  }
  Workflow broken = ParseWorkflow(Edited(
      FileOf(kCi),
      {.old_text = "          restore-keys: |\n            bazel-llvm-\n",
       .new_text = ""}));
  EXPECT_THAT(LlvmRestoresOfOneKey(broken), SizeIs(1));
}

TEST(RepositoryCacheTest, TheArchiveIsDroppedAndTheKeyIsNew) {
  for (std::string_view variable : {kCi, kRotation, kBackfill}) {
    EXPECT_THAT(RepositoryCacheProblems(WorkflowOf(variable),
                                        /*saves=*/variable == kCi),
                IsEmpty())
        << variable;
  }
}

TEST(RepositoryCacheTest, ABadWorkflowIsRejected) {
  std::string text = FileOf(kCi);
  constexpr std::string_view kDrop =
      "Leave the LLVM release archive out of the repository cache";
  constexpr std::string_view kLoad = "Load every package of the tree";
  for (const std::string &broken : {
           // A save that ignores a failed drop.
           Edited(text, {.old_text = " && steps.repodrop.outcome == 'success'",
                         .new_text = ""}),
           WithoutStep(text, kDrop),
           Edited(text, {.old_text = "        id: repodrop\n", .new_text = ""}),
           // A save of what the job happened to download.
           WithoutStep(text, kLoad),
           Edited(text, {.old_text = " && steps.repoload.outcome == 'success'",
                         .new_text = ""}),
           Edited(text, {.old_text = "        id: repoload\n", .new_text = ""}),
           Edited(text, {.old_text = StepText(text, kLoad),
                         .new_text = Edited(
                             StepText(text, kLoad),
                             {.old_text = "        continue-on-error: true\n",
                              .new_text = ""})}),
           // A key that a new archive does not change.
           Edited(text, {.old_text = "hashFiles('MODULE.bazel', "
                                     "'MODULE.bazel.lock') }}\n",
                         .new_text = "hashFiles('MODULE.bazel.lock') }}\n"}),
           Edited(text, {.old_text = R"(exec "$RUNNER_TEMP/drop_llvm_archive")",
                         .new_text = "true"}),
           Edited(text, {.old_text = "bazel-repo-v2-${{",
                         .new_text = "bazel-repo-${{"}),
           Edited(text, {.old_text = "            bazel-repo-v2-\n",
                         .new_text = "            bazel-repo-\n"}),
           absl::StrReplaceAll(text,
                               {{"key: bazel-llvm-", "key: bazel-llvmx-"}}),
           absl::StrReplaceAll(text, {{"- name: Save the repository cache",
                                       "- name: Save it"}}),
       }) {
    EXPECT_THAT(RepositoryCacheProblems(ParseWorkflow(broken), /*saves=*/true),
                Not(IsEmpty()));
  }
}

TEST(RepositoryCacheTest, OnlyTheJobThatLoadsTheTreeSavesIt) {
  std::string text = FileOf(kCi);
  std::string save = StepText(text, "Save the repository cache");
  Workflow broken = CiEditedFrom(
      "coverage",
      {.old_text = "      - name: Upload test logs\n",
       .new_text = absl::StrCat(save, "      - name: Upload test logs\n")});
  EXPECT_THAT(RepositoryCacheProblems(broken, /*saves=*/true),
              Contains(HasSubstr("job coverage saves the repository cache")));
}

TEST(RepositoryCacheTest, EveryCommandOfBazelUsesTheCache) {
  std::string prepare = FileOf(kPrepare);
  EXPECT_THAT(RepositoryOptionProblems(prepare), IsEmpty());
  for (std::string_view option :
       {"--repository_cache", "--repo_contents_cache"}) {
    EXPECT_THAT(RepositoryOptionProblems(Edited(
                    prepare, {.old_text = absl::StrCat("common ", option),
                              .new_text = absl::StrCat("build ", option)})),
                ElementsAre(HasSubstr(option)));
  }
}

// At the end of a job the runner may be too full for a build, so the drop runs
// a program that is there already.
TEST(RepositoryCacheTest, TheProgramOfTheDropIsBuiltBeforeTheTests) {
  std::string text = FileOf(kCi);
  constexpr std::string_view kBuild = "Build the drop of the LLVM archive";
  constexpr std::string_view kProblem =
      "does not build the program of the drop before its tests";
  std::string built = StepText(text, kBuild);
  std::string without = WithoutStep(text, kBuild);
  std::string late = Edited(
      text, {.old_text = built,
             .new_text = absl::StrCat(
                 "      - name: Test\n"
                 "        run: tools/bazel run //tools:ci_test_driver -- x\n",
                 built)});
  for (const std::string &broken : {
           without,
           late,
           Edited(text, {.old_text = built,
                         .new_text = Edited(
                             built, {.old_text = "github.event_name == 'push'",
                                     .new_text = "inputs.cold == true"})}),
       }) {
    EXPECT_THAT(RepositoryCacheProblems(ParseWorkflow(broken), /*saves=*/true),
                Contains(HasSubstr(kProblem)));
  }
}

TEST(RepositoryCacheTest, TheActionBuildsTheProgramAndKeepsIt) {
  std::string action = FileOf("DROP_ACTION");
  EXPECT_THAT(DropActionProblems(action), IsEmpty());
  for (const Edit &edit : std::to_array<Edit>({
           {.old_text = "//tools:drop_llvm_archive", .new_text = "//tools"},
           {.old_text = "--remote_download_outputs=all ", .new_text = ""},
           {.old_text = "cp bazel-bin/tools/drop_llvm_archive",
            .new_text = "true"},
       })) {
    EXPECT_THAT(DropActionProblems(Edited(action, edit)), SizeIs(1));
  }
}

TEST(RepositoryCacheTest, ASaveWithNoStepBeforeItIsRejected) {
  Workflow workflow = ParseWorkflow(R"(jobs:
  a:
    steps:
      - name: Save the repository cache
        uses: actions/cache/save@x
        with:
          path: ~/.cache/bazel-repo-cache
)");
  EXPECT_THAT(RepositoryCacheProblems(workflow, /*saves=*/true),
              AllOf(Contains(HasSubstr("no save of the repository cache")),
                    Not(Contains(HasSubstr("job a restores bazel-repo-")))));
}

}  // namespace
}  // namespace dcfs
