// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/kernel_cache.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kCompute = "Compute the kernel cache key";
constexpr std::string_view kRestore = "Restore the kernel cache";
constexpr std::string_view kStart = "Record when the kernel build starts";
constexpr std::string_view kBuild = "Build the kernels";
constexpr std::string_view kTrim =
    "Trim the kernel cache to what the build used";
constexpr std::string_view kSave = "Save the kernel cache";
constexpr std::string_view kSharedKey =
    "${{ needs.kernels.outputs.kernel_key }}";
constexpr std::string_view kHitOnly =
    "        if: ${{ steps.kernels.outputs.cache-hit == 'true' }}\n";

// A job that computes its key, builds the kernels, saves them and tests.
// FLAGS, PREFIX and TESTS are to be replaced.
constexpr std::string_view kSavingJob = R"re(  JOB:
    steps:
      - name: Compute the kernel cache key
        id: kernelkey
        run: tools/bazel run //tools:ci_kernel_key --FLAGS >>"$GITHUB_OUTPUT"
      - name: Restore the kernel cache
        id: kernels
        uses: actions/cache/restore@0000000000000000000000000000000000000000
        with:
          path: ~/.cache/bazel-kernel-cache
          key: bazel-kernels-v2-PREFIX-${{ steps.kernelkey.outputs.hash }}
          restore-keys: |
            bazel-kernels-v2-PREFIX-
      - name: Record when the kernel build starts
        id: kernelstart
        run: echo "epoch=$(date +%s)" >>"$GITHUB_OUTPUT"
      - name: Build the kernels
        id: kernelbuild
        run: tools/bazel build --remote_download_outputs=all --disk_cache=$HOME/.cache/bazel-kernel-cacheFLAGS $DCFS_KERNEL_TARGETS
      - name: Trim the kernel cache to what the build used
        id: kerneltrim
        if: ${{ steps.kernels.outputs.cache-hit != 'true' && steps.kernelbuild.outcome == 'success' }}
        run: tools/bazel run //tools:trim_disk_cache -- --older-than=${{ steps.kernelstart.outputs.epoch }} $HOME/.cache/bazel-kernel-cache
      - name: Save the kernel cache
        if: ${{ steps.kernels.outputs.cache-hit != 'true' && steps.kernelbuild.outcome == 'success' && steps.kerneltrim.outcome == 'success' }}
        uses: actions/cache/save@0000000000000000000000000000000000000000
        with:
          path: ~/.cache/bazel-kernel-cache
          key: ${{ steps.kernels.outputs.cache-primary-key }}
      - name: Test
        run: TESTS
)re";

constexpr std::string_view kKernelsJob = R"re(  kernels:
    outputs:
      kernel_key: ${{ steps.kernelkey.outputs.hash }}
    steps:
      - name: Compute the plain key
        id: kernelkey
        run: tools/bazel run //tools:ci_kernel_key -- >>"$GITHUB_OUTPUT"
)re";

constexpr std::string_view kEnv =
    "env:\n  DCFS_KERNEL_TARGETS: //k:a //k:b\njobs:\n";

constexpr std::string_view kBazelrcGood = R"(test:fast --test_size_filters=small
build:asan --strip=never
coverage:asan --config=asan
coverage --config=coverage_build
build:coverage_build --collect_code_coverage
)";

std::string SavingJob(std::string_view name, std::string_view flags,
                      std::string_view prefix, std::string_view tests) {
  return absl::StrReplaceAll(
      kSavingJob,
      {{"JOB", name}, {"FLAGS", flags}, {"PREFIX", prefix}, {"TESTS", tests}});
}

// A saving job of the plain key turned into one that only restores: it
// builds on a hit only.
std::string RestoringJob(std::string_view name) {
  std::string job = SavingJob(
      name, absl::StrCat(" --config=", name), "plain",
      absl::StrCat("tools/bazel run //tools:ci_test_driver -- --config=",
                   name));
  for (std::string_view step : {kStart, kTrim, kSave}) {
    job = WithoutStep(job, step);
  }
  return Edited(
      job, {.old_text = "        id: kernelbuild\n",
            .new_text = absl::StrCat("        id: kernelbuild\n", kHitOnly)});
}

// A restoring job that waits for `kernels` and takes its key.
std::string SharingJob(std::string_view name) {
  std::string job = WithoutStep(RestoringJob(name), kCompute);
  job = Edited(job, {.old_text = "    steps:\n",
                     .new_text = "    needs: kernels\n    steps:\n"});
  return Edited(job, {.old_text = "${{ steps.kernelkey.outputs.hash }}",
                      .new_text = kSharedKey});
}

std::string FastJob() {
  return SavingJob("fast", "", "plain",
                   "tools/bazel run //tools:ci_test_driver -- --config=fast");
}

std::string CoverageJob() {
  return SavingJob("coverage", " --config=coverage_build", "coverage",
                   "tools/bazel run //tools:ci_test_driver -- --coverage "
                   "--test_size_filters=small,medium");
}

std::string GoodWorkflow() {
  return absl::StrCat(kEnv, FastJob(), RestoringJob("asan"), CoverageJob(),
                      SharingJob("ubsan"), kKernelsJob);
}

// `text` with `edit` made in the first step that saves the kernel cache (the
// trim before it has the same conditions).
std::string WithSave(std::string_view text, const Edit &edit) {
  std::string save = StepText(text, kSave);
  return Edited(text, {.old_text = save, .new_text = Edited(save, edit)});
}

Problems ProblemsOf(std::string_view text) {
  return KernelCacheProblems(ParseWorkflow(text), kBazelrcGood,
                             {"//k:a", "//k:b"});
}

TEST(KernelCacheTest, EveryTestJobIsSeen) {
  absl::btree_set<std::string> jobs;
  Workflow ci = WorkflowOf(kCi);
  for (const WorkflowStep *step : TestSteps(ci)) jobs.insert(step->job);
  EXPECT_THAT(
      jobs, UnorderedElementsAre(
                "presubmit", "coverage", "full", "xfstests", "asan", "ubsan",
                "msan", "noisy", "sanitizers-weekly",
                "xfstests-sanitizers-weekly", "sibylfs-weekly", "kernels-push",
                "kernels-nightly", "kernels-sanitizers-nightly",
                "manual-nightly", "formal-nightly", "released-nightly"));
}

TEST(KernelCacheTest, TheKernelTargetsAreListed) {
  std::vector<std::string> kernels =
      absl::StrSplit(RequiredVariable("CACHED_KERNELS"), ' ');
  EXPECT_THAT(kernels, IsSupersetOf({"//third_party/linux:uml_6_18",
                                     "//third_party/linux:qemu_6_18"}));
}

// The workflow builds the one target of them all (bedrock's
// test/env/BUILD.bazel).
TEST(KernelCacheTest, TheWorkflowCachesTheKernels) {
  EXPECT_THAT(KernelCacheProblems(WorkflowOf(kCi), FileOf(kBazelrc),
                                  {"@bedrock//test/env:cached_kernels"}),
              IsEmpty());
}

TEST(KernelCacheTest, TheTestOnlyConfigsAreReadFromBazelrc) {
  absl::btree_set<std::string> only = TestOnlyConfigs(FileOf(kBazelrc));
  EXPECT_THAT(only, IsSupersetOf({"fast", "presubmit"}));
  EXPECT_THAT(only, Not(Contains("asan")));
  EXPECT_THAT(only, Not(Contains("ubsan")));
}

TEST(KernelCacheTest, TheCoverageOptionsAreOneConfig) {
  EXPECT_THAT(CoverageOptionProblems(FileOf(kBazelrc)), IsEmpty());
  EXPECT_THAT(CoverageOptionProblems(kBazelrcGood), IsEmpty());
  EXPECT_THAT(CoverageOptionProblems(
                  absl::StrCat(kBazelrcGood, "coverage --copt=-O0\n")),
              ElementsAre(HasSubstr("--copt=-O0")));
  EXPECT_THAT(CoverageOptionProblems(Edited(
                  kBazelrcGood, {"coverage --config=coverage_build\n", ""})),
              ElementsAre(HasSubstr("does not use")));
  EXPECT_THAT(CoverageOptionProblems(Edited(
                  kBazelrcGood,
                  {"build:coverage_build --collect_code_coverage\n", ""})),
              ElementsAre(HasSubstr("does not collect")));
}

// The jobs of the good workflow that run tests.
constexpr size_t kTestJobs = 4;
// The steps that must stand before the first test.
constexpr size_t kStepsBeforeATest = 4;
// The problems of a save that stands before the build: the build, the start
// and the trim no longer come first.
constexpr size_t kStepsBeforeASave = 3;

struct BadWorkflow {
  std::string_view what;
  std::string text;
  std::string_view problem;
  // How many problems the one defect causes.
  size_t count = 1;
};

void ExpectRejected(const std::vector<BadWorkflow> &bad) {
  for (const BadWorkflow &workflow : bad) {
    Problems problems = ProblemsOf(workflow.text);
    EXPECT_THAT(problems, Contains(HasSubstr(workflow.problem)))
        << workflow.what;
    EXPECT_THAT(problems, SizeIs(workflow.count)) << workflow.what;
  }
}

TEST(KernelCacheTest, TheGoodWorkflowIsAccepted) {
  EXPECT_THAT(ProblemsOf(GoodWorkflow()), IsEmpty());
}

TEST(KernelCacheTest, ABadKernelBuildIsRejected) {
  std::string good = GoodWorkflow();
  ExpectRejected({
      {.what = "a Test step before the kernel build",
       .text = Edited(
           good, {.old_text = "  fast:\n    steps:\n",
                  .new_text = "  fast:\n    steps:\n      - name: Test early\n"
                              "        run: tools/bazel test //x\n"}),
       .problem = "the kernel build step is not before the Test step",
       .count = kStepsBeforeATest},
      {.what = "no kernel build",
       .text = WithoutStep(good, kBuild),
       .problem = "job fast: the kernel build step is not before the Test step",
       .count = kStepsBeforeASave},
      {.what = "a config that is only for tests",
       .text = Edited(good, {.old_text = "--disk_cache",
                             .new_text = "--config=fast --disk_cache"}),
       .problem = "which .bazelrc defines only for test"},
      {.what = "another sanitizer than the tests'",
       .text = Edited(good, {.old_text = "bazel-kernel-cache --config=asan",
                             .new_text = "bazel-kernel-cache"}),
       .problem = "is not the Test step's",
       .count = 2},
      {.what = "outputs left remote-only",
       .text = Edited(good, {.old_text = "--remote_download_outputs=all ",
                             .new_text = ""}),
       .problem = "does not pass --remote_download_outputs=all"},
      {.what = "the wrong targets",
       .text = Edited(good, {.old_text = "//k:a //k:b", .new_text = "//k:a"}),
       .problem = "the kernel build's targets are not",
       .count = kTestJobs},
      {.what = "coverage without its config",
       .text = Edited(good,
                      {.old_text = "bazel-kernel-cache --config=coverage_build",
                       .new_text = "bazel-kernel-cache"}),
       .problem = "the kernel build's sanitizer config",
       .count = 2},
      {.what = "a job that does not save and builds on a miss",
       .text = Edited(good, {.old_text = kHitOnly, .new_text = ""}),
       .problem = "job asan: the kernel build does not run on a hit only"},
      {.what = "a saving job that builds on a hit only",
       .text = Edited(good, {.old_text = "        id: kernelbuild\n",
                             .new_text = absl::StrCat(
                                 "        id: kernelbuild\n", kHitOnly)}),
       .problem = "job fast: the kernel build runs on a hit only"},
  });
}

TEST(KernelCacheTest, ABadRestoreIsRejected) {
  std::string good = GoodWorkflow();
  ExpectRejected({
      {.what = "no restore",
       .text = WithoutStep(good, kRestore),
       .problem = "job fast: no kernel cache restore before"},
      {.what = "a restore with no id",
       .text =
           Edited(good, {.old_text = "        id: kernels\n", .new_text = ""}),
       .problem = "job fast: the kernel cache restore has no id"},
      {.what = "no restore-keys",
       .text =
           Edited(good, {.old_text = "          restore-keys: |\n"
                                     "            bazel-kernels-v2-plain-\n",
                         .new_text = ""}),
       .problem = "job fast: the kernel cache restore has no restore-keys"},
      {.what = "another prefix than the key's",
       .text =
           Edited(good, {.old_text = "            bazel-kernels-v2-plain-\n",
                         .new_text = "            bazel-kernels-v2-\n"}),
       .problem = "job fast: the kernel cache restore-keys is not its key's "
                  "prefix"},
      {.what = "a key without a hash",
       .text = Edited(good, {.old_text = "bazel-kernels-v2-plain-${{ "
                                         "steps.kernelkey.outputs.hash }}",
                             .new_text = "bazel-kernels-v2-plain-"}),
       .problem = "job fast: the kernel cache restore-keys is not its key's "
                  "prefix",
       // Nor does it come from the step that computes it.
       .count = 2},
      {.what = "coverage restores the plain entries",
       .text = absl::StrReplaceAll(
           good, {{"bazel-kernels-v2-coverage-", "bazel-kernels-v2-plain-"}}),
       .problem = "kernel caches of different builds share a prefix"},
      {.what = "a prefix of coverage's that takes in the plain entries",
       .text = absl::StrReplaceAll(
           good, {{"bazel-kernels-v2-coverage-", "bazel-kernels-v2-"}}),
       .problem = "kernel caches of different builds share a prefix"},
  });
}

TEST(KernelCacheTest, ABadKeyIsRejected) {
  std::string good = GoodWorkflow();
  std::string plain_key = StepText(good, "Compute the plain key");
  constexpr std::string_view kWaits =
      "  ubsan:\n    needs: kernels\n    steps:\n";
  ExpectRejected({
      {.what = "a key that is not the key step's",
       .text = Edited(good, {.old_text = "steps.kernelkey.outputs.hash",
                             .new_text = "github.sha"}),
       .problem = "does not come from the key step"},
      {.what = "no key step",
       .text = Edited(good, {.old_text = "//tools:ci_kernel_key",
                             .new_text = "//tools:other"}),
       .problem = "no step before the Test step computes the key with"},
      {.what = "a key step with no id",
       .text = Edited(good,
                      {.old_text = "        id: kernelkey\n", .new_text = ""}),
       .problem = "does not come from the key step"},
      {.what = "a `kernels` that computes no key",
       .text = WithoutStep(good, "Compute the plain key"),
       .problem = "job ubsan: `kernels` computes no plain key to share"},
      {.what = "a key step that is not one line",
       .text = Edited(good, {.old_text = R"( >>"$GITHUB_OUTPUT")",
                             .new_text = " >/dev/null"}),
       .problem = "the key step is not the one line"},
      {.what = "a key computed twice",
       .text = Edited(good, {.old_text = kWaits,
                             .new_text = absl::StrCat(kWaits, plain_key)}),
       .problem = "job ubsan: computes the key that `kernels` has computed"},
      {.what = "a job that waits and takes another key",
       .text = Edited(
           good, {.old_text = kSharedKey, .new_text = "${{ github.sha }}"}),
       .problem = "job ubsan: the kernel cache key is not that of `kernels`"},
      {.what = "a shared key of another build",
       .text = EditedFrom(good, kKernelsJob,
                          {.old_text = "ci_kernel_key --",
                           .new_text = "ci_kernel_key -- --config=asan"}),
       .problem = "job ubsan: `kernels` computes no plain key to share"},
      {.what = "a key that `kernels` keeps to itself",
       .text =
           Edited(good, {.old_text = "    outputs:\n      kernel_key: "
                                     "${{ steps.kernelkey.outputs.hash }}\n",
                         .new_text = ""}),
       .problem = "job ubsan: `kernels` does not give its key as an output"},
      {.what = "coverage's key without its config",
       .text =
           Edited(good, {.old_text = "ci_kernel_key -- --config=coverage_build",
                         .new_text = "ci_kernel_key --"}),
       .problem = "the key step's config is not the build's"},
      {.what = "a config that is only for tests",
       .text = Edited(good, {.old_text = "ci_kernel_key -- >>",
                             .new_text = "ci_kernel_key -- --config=fast >>"}),
       .problem = "the key step passes --config=fast"},
  });
}

TEST(KernelCacheTest, StepsOutOfOrderAreRejected) {
  std::string good = GoodWorkflow();
  ExpectRejected({
      {.what = "a key step after the restore",
       .text = WithStepAfter(good, kCompute, kRestore),
       .problem = "job fast: the key step is not before the kernel cache "
                  "restore"},
      {.what = "a restore after the build",
       .text = WithStepAfter(good, kRestore, kBuild),
       .problem = "job fast: the kernel cache restore is not before the kernel "
                  "build"},
      {.what = "a save before the build",
       .text = WithStepAfter(good, kBuild, kSave),
       .problem = "job fast: the kernel build step is not before the kernel "
                  "cache save",
       .count = kStepsBeforeASave},
      {.what = "a save after the tests",
       .text = WithStepAfter(good, kSave, "Test"),
       .problem = "job fast: the kernel cache save is not before the first "
                  "Test step"},
  });
}

TEST(KernelCacheTest, ABadSaveIsRejected) {
  std::string good = GoodWorkflow();
  constexpr std::string_view kNoBuild =
      "does not require its build step to have succeeded";
  ExpectRejected({
      {.what = "no save",
       .text = WithoutStep(good, kSave),
       .problem = "job fast: no kernel cache save"},
      {.what = "no job that saves",
       .text = absl::StrReplaceAll(good,
                                   {{"actions/cache/save@", "actions/other@"}}),
       .problem = "no kernel cache save",
       .count = 2},
      {.what = "a job that saves and must not",
       .text = Edited(good, {.old_text = RestoringJob("asan"),
                             .new_text = SavingJob(
                                 "asan", " --config=asan", "plain",
                                 "tools/bazel run //tools:ci_test_driver -- "
                                 "--config=asan")}),
       .problem = "job asan: saves the kernel cache, which only fast, coverage "
                  "do",
       .count = 2},
      {.what = "a save on a hit",
       .text = WithSave(
           good, {.old_text = "steps.kernels.outputs.cache-hit != 'true' && ",
                  .new_text = ""}),
       .problem = "does not require a key miss"},
      {.what = "a save after a failed build",
       .text =
           WithSave(good, {.old_text = "steps.kernelbuild.outcome == 'success'",
                           .new_text = "true"}),
       .problem = kNoBuild},
      {.what = "a save after another step",
       .text = WithSave(good, {.old_text = "steps.kernelbuild.outcome",
                               .new_text = "steps.kernels.outcome"}),
       .problem = kNoBuild},
  });
}

TEST(KernelCacheTest, TheCombinedActionSavesToo) {
  EXPECT_THAT(
      ProblemsOf(Edited(GoodWorkflow(), {.old_text = "actions/cache/save@",
                                         .new_text = "actions/cache@"})),
      IsEmpty());
}

TEST(KernelCacheTest, ABadTrimIsRejected) {
  std::string good = GoodWorkflow();
  ExpectRejected({
      {.what = "no trim",
       .text = WithoutStep(good, kTrim),
       .problem = "job fast: the kernel cache save has no trim"},
      {.what = "a trim without the build's start",
       .text = Edited(
           good,
           {.old_text = "--older-than=${{ steps.kernelstart.outputs.epoch }}",
            .new_text = "--older-than=0"}),
       .problem = "job fast: the kernel cache trim does not pass the build's "
                  "start"},
      {.what = "a trim of another directory",
       .text = Edited(good, {.old_text = "$HOME/.cache/bazel-kernel-cache\n",
                             .new_text = "$HOME/x\n"}),
       .problem = "job fast: the kernel cache trim is not of the kernel cache"},
      {.what = "a start recorded after the build",
       .text = WithStepAfter(good, kStart, kBuild),
       .problem = "job fast: the kernel build's start is not recorded before "
                  "it"},
      {.what = "no record of the start",
       .text = WithoutStep(good, kStart),
       .problem = "job fast: the kernel build's start is not recorded"},
      {.what = "a start that is no time",
       .text = Edited(good,
                      {.old_text = "epoch=$(date +%s)", .new_text = "epoch=0"}),
       .problem = "job fast: the kernel build's start is not recorded"},
      {.what = "a trim before the build",
       .text = WithStepAfter(good, kBuild, kTrim),
       .problem = "job fast: the kernel cache save has no trim"},
      {.what = "a trim with no id",
       .text = Edited(good,
                      {.old_text = "        id: kerneltrim\n", .new_text = ""}),
       .problem = "job fast: the kernel cache save does not require its trim"},
      {.what = "a save after a failed trim",
       .text = WithSave(
           good, {.old_text = " && steps.kerneltrim.outcome == 'success'",
                  .new_text = ""}),
       .problem = "job fast: the kernel cache save does not require its trim"},
  });
}

TEST(KernelKeyTest, EveryWorkflowThatRunsTheToolNamesTheKernels) {
  for (std::string_view variable : {kCi, kRotation, kBackfill}) {
    EXPECT_THAT(KernelKeysWithoutTargets(WorkflowOf(variable)), IsEmpty())
        << variable;
  }
  Workflow without = ParseWorkflow(Edited(
      FileOf(kCi),
      {.old_text = "\n  DCFS_KERNEL_TARGETS: ", .new_text = "\n  OTHER: "}));
  EXPECT_THAT(KernelKeysWithoutTargets(without), Contains("kernels"));
}

}  // namespace
}  // namespace dcfs
