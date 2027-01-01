// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/disk_cache.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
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

using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kSaveAction = "SAVE_ACTION";
constexpr std::string_view kRestoreAction = "RESTORE_ACTION";

// The files with the disk-cache steps, and how many of them save: ci.yml's
// presubmit, full, clang-tidy and the five that keep their tests' results on a
// push, and manual-nightly at night.
struct SavingFile {
  std::string_view variable;
  size_t saves;
};
constexpr auto kFiles = std::to_array<SavingFile>({
    {.variable = kCi, .saves = 9},
    {.variable = kRotation, .saves = 0},
    {.variable = kBackfill, .saves = 0},
});

constexpr std::string_view kGood = R"(jobs:
  presubmit:
    permissions:
      contents: read
      actions: read
    steps:
      - name: Restore the Bazel disk cache
        id: cache
        if: ${{ inputs.cold != true }}
        uses: ./.github/actions/disk-cache-restore
        with:
          artifacts: bazel-disk-v2-presubmit-0
          save: ${{ github.event_name == 'push' }}
      - name: Test
        id: test
        run: exec tools/bazel run //tools:ci_test_driver -- --config=fast
      - name: Save the Bazel disk cache
        if: ${{ always() && inputs.cold != true && github.event_name == 'push' && steps.test.outcome != '' && steps.test.outcome != 'skipped' }}
        uses: ./.github/actions/disk-cache-save
        with:
          name: bazel-disk-v2-presubmit-0
          epoch: ${{ steps.cache.outputs.epoch }}
)";

constexpr std::string_view kCacheSave = R"(      - name: Store it
        uses: actions/cache/save@0000000000000000000000000000000000000000
        with:
          path: ~/.cache/bazel-disk-cache
          key: bazel-disk-v2-x
)";

constexpr std::string_view kUpload = R"(      - name: Upload it
        uses: actions/upload-artifact@0000000000000000000000000000000000000000
        with:
          path: ~/.cache/bazel-disk-cache
)";

Problems JobProblemsOf(std::string_view text) {
  return DiskCacheJobProblems(ParseWorkflow(text));
}

TEST(DiskCacheTest, EveryNameIsUnderTheVersionedPrefix) {
  for (const SavingFile &file : kFiles) {
    std::vector<std::string> names = DiskCacheNames(WorkflowOf(file.variable));
    EXPECT_THAT(names, Not(IsEmpty())) << file.variable;
    EXPECT_THAT(names, Each(StartsWith(kDiskCachePrefix))) << file.variable;
  }
}

TEST(DiskCacheTest, EverySavingJobIsSeenAndRight) {
  for (const SavingFile &file : kFiles) {
    Workflow workflow = WorkflowOf(file.variable);
    EXPECT_EQ(DiskCacheSaves(workflow).size(), file.saves) << file.variable;
    EXPECT_THAT(DiskCacheJobProblems(workflow), IsEmpty()) << file.variable;
  }
}

TEST(DiskCacheTest, TheGoodJobIsAccepted) {
  EXPECT_THAT(JobProblemsOf(kGood), IsEmpty());
}

// The one problem of each text, which is the one that the text is to have.
TEST(DiskCacheTest, EachBadJobIsRejectedForItsReason) {
  struct BadJob {
    std::string text;
    std::string_view problem;
  };
  constexpr std::string_view kAsACache = "a disk cache saved as a cache";
  std::vector<BadJob> bad = {
      {.text = absl::StrCat(kGood, kCacheSave), .problem = kAsACache},
      // The combined action saves in its post step.
      {.text = absl::StrCat(
           kGood, Edited(kCacheSave, {.old_text = "actions/cache/save@",
                                      .new_text = "actions/cache@"})),
       .problem = kAsACache},
      {.text = absl::StrCat(
           kGood, Edited(kCacheSave,
                         {.old_text = "      - name: Store it\n        uses:",
                          .new_text = "      - uses:"})),
       .problem = kAsACache},
      {.text = absl::StrCat(kGood, kUpload),
       .problem = "uploads the disk cache untrimmed"},
      {.text = Edited(kGood,
                      {.old_text = "save: ${{ github.event_name == 'push' }}",
                       .new_text = "save: false"}),
       .problem = "a restore that builds the trim"},
      {.text = Edited(kGood,
                      {.old_text = "epoch: ${{ steps.cache.outputs.epoch }}",
                       .new_text = "epoch: ${{ steps.other.outputs.epoch }}"}),
       .problem = "not the output of a restore that builds the trim program"},
      {.text = Edited(
           kGood,
           {.old_text = "          epoch: ${{ steps.cache.outputs.epoch }}\n",
            .new_text = ""}),
       .problem = "a restore that builds the trim"},
      {.text = Edited(kGood, {.old_text = "steps.cache.outputs.epoch",
                              .new_text = "steps.test.outputs.epoch"}),
       .problem = "a restore that builds the trim"},
      {.text = Edited(
           kGood,
           {.old_text = "          save: ${{ github.event_name == 'push' }}\n",
            .new_text = ""}),
       .problem = "a restore that builds the trim"},
      {.text = Edited(
           kGood, {.old_text = "//tools:ci_test_driver", .new_text = "//x:y"}),
       .problem = "the test step has no `id: test`"},
      {.text = Edited(kGood, {.old_text = "always()",
                              .new_text = "always() && !cancelled()"}),
       .problem = "does not run in a cancelled job"},
      {.text = WithStepAfter(kGood, "Restore the Bazel disk cache",
                             "Save the Bazel disk cache"),
       .problem = "a restore that builds the trim"},
      {.text = WithStepAfter(kGood, "Restore the Bazel disk cache", "Test"),
       .problem = "built after the tests"},
      {.text = Edited(kGood, {.old_text = "name: bazel-disk-v2-presubmit-0",
                              .new_text = "name: presubmit-0"}),
       .problem = "does not start with"},
      {.text =
           Edited(kGood, {.old_text = "        id: test\n", .new_text = ""}),
       .problem = "the test step has no `id: test`"},
      // A later step with the id does not tell the save whether the tests
      // began.
      {.text = Edited(
           kGood,
           {.old_text = "      - name: Test\n",
            .new_text =
                "      - name: Warm\n        run: tools/bazel test //x:y\n"
                "      - name: Test\n"}),
       .problem = "the test step has no `id: test`"},
      {.text =
           Edited(kGood, {.old_text = "always()", .new_text = "!cancelled()"}),
       .problem = "does not run in a cancelled job"},
      {.text = Edited(
           kGood, {.old_text = " && steps.test.outcome != ''", .new_text = ""}),
       .problem = "though the tests never began"},
      {.text = Edited(kGood, {.old_text = " && steps.test.outcome != 'skipped'",
                              .new_text = ""}),
       .problem = "though the tests never began"},
      // The restore builds the trim program on its `save:` and its `if`.
      {.text = Edited(kGood,
                      {.old_text = "save: ${{ github.event_name == 'push' }}",
                       .new_text = "save: ${{ github.event_name == 'push' && "
                                   "github.ref == 'refs/heads/other' }}"}),
       .problem = "built no trim program"},
      {.text =
           Edited(kGood, {.old_text = "if: ${{ inputs.cold != true }}",
                          .new_text = "if: ${{ inputs.cold != true && "
                                      "github.ref == 'refs/heads/other' }}"}),
       .problem = "built no trim program"},
  };
  for (const BadJob &job : bad) {
    EXPECT_THAT(JobProblemsOf(job.text), ElementsAre(HasSubstr(job.problem)));
  }
}

TEST(DiskCacheTest, ASaveThatRunsTooOftenIsRejected) {
  EXPECT_THAT(JobProblemsOf(Edited(
                  kGood, {" && inputs.cold != true && github", " && github"})),
              Contains(HasSubstr("runs on `cold`")));
  EXPECT_THAT(
      JobProblemsOf(Edited(
          kGood, {" && github.event_name == 'push' && steps", " && steps"})),
      Contains(HasSubstr("may run in a pull request")));
  std::string condition = StepText(kGood, "Save the Bazel disk cache");
  condition = condition.substr(condition.find("        if: "));
  condition = condition.substr(0, condition.find('\n') + 1);
  EXPECT_THAT(JobProblemsOf(Edited(kGood, {condition, ""})),
              Contains(HasSubstr("the save has no if:")));
}

class DiskCacheActionsTest : public testing::Test {
 protected:
  // The problems of the actions with `edit` made in the save action.
  Problems WithSave(const Edit &edit) const {
    return DiskCacheActionProblems(Edited(save_, edit), restore_);
  }
  Problems WithRestore(const Edit &edit) const {
    return DiskCacheActionProblems(save_, Edited(restore_, edit));
  }

  std::string save_ = FileOf(kSaveAction);
  std::string restore_ = FileOf(kRestoreAction);
};

TEST_F(DiskCacheActionsTest, AreRight) {
  EXPECT_THAT(DiskCacheActionProblems(save_, restore_), IsEmpty());
}

struct BadAction {
  Edit edit;
  std::string_view problem;
};

TEST_F(DiskCacheActionsTest, ABadTrimOrUploadIsRejected) {
  constexpr std::string_view kNotTold = "does not pass when the run began";
  constexpr std::string_view kShutdown = "tools/bazel shutdown";
  constexpr std::string_view kPin =
      "actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02";
  std::vector<BadAction> bad = {
      {.edit = {.old_text = kShutdown,
                .new_text = "tools/bazel build //tools:trim_disk_cache"},
       .problem = "the save builds"},
      {.edit = {.old_text = R"(--used-since="$EPOCH")", .new_text = ""},
       .problem = kNotTold},
      {.edit = {.old_text = R"(--used-since="$EPOCH")",
                .new_text = R"(--used-since="$OTHER")"},
       .problem = kNotTold},
      {.edit = {.old_text = " : ${DCFS_DISK_CACHE_MAX_BYTES:?}",
                .new_text = ""},
       .problem = kNotTold},
      {.edit = {.old_text = "${DCFS_DISK_CACHE_MAX_BYTES:?}", .new_text = "1"},
       .problem = kNotTold},
      {.edit = {.old_text = R"("$HOME/.cache/bazel-disk-cache")",
                .new_text = R"("$HOME/.cache")"},
       .problem = kNotTold},
      {.edit = {.old_text = " ${TEST_RESULTS_MIB:+--test-results}",
                .new_text = ""},
       .problem = "does not keep the tests' results alone"},
      {.edit = {.old_text = kShutdown, .new_text = "true"},
       .problem = "does not shut Bazel down"},
      {.edit = {.old_text = "id: shutdown\n", .new_text = "id: other\n"},
       .problem = "does not shut Bazel down"},
      {.edit = {.old_text = "id: shutdown\n      if: ${{ always() }}\n",
                .new_text = "id: shutdown\n"},
       .problem = "does not run in a cancelled job"},
      {.edit = {.old_text = "id: shutdown\n      if: ${{ always() }}\n      "
                            "continue-on-error: true\n",
                .new_text = "id: shutdown\n      if: ${{ always() }}\n"},
       .problem = "shutdown must be allowed to fail"},
      {.edit = {.old_text = "path: ~/.cache/bazel-disk-cache",
                .new_text = "path: ~/.cache"},
       .problem = "does not take the disk cache"},
      {.edit = {.old_text = " && steps.trim.outcome == 'success'",
                .new_text = ""},
       .problem = "ignores the trim's outcome"},
      // `!cancelled()` is false after a cancel or a timeout.
      {.edit = {.old_text = "id: trim\n      if: ${{ always() }}",
                .new_text = "id: trim\n      if: ${{ !cancelled() }}"},
       .problem = "does not run in a cancelled job"},
      {.edit = {.old_text = "if: ${{ always() && steps.trim",
                .new_text = "if: ${{ !cancelled() && steps.trim"},
       .problem = "does not run in a cancelled job"},
      {.edit = {.old_text = "if: ${{ always() && steps.trim",
                .new_text = "if: ${{ success() && steps.trim"},
       .problem = "asks how the run went"},
      {.edit = {.old_text = "overwrite: true", .new_text = ""},
       .problem = "cannot replace"},
      {.edit = {.old_text = "name: ${{ inputs.name }}", .new_text = "name: x"},
       .problem = "the caller's name"},
      {.edit = {.old_text = "compression-level: 1", .new_text = ""},
       .problem = "no compression-level"},
      {.edit = {.old_text = "retention-days: 3",
                .new_text = "retention-days: 90"},
       .problem = "retention is not"},
      {.edit = {.old_text = "retention-days: 3\n", .new_text = ""},
       .problem = "retention is not"},
      {.edit = {.old_text = kPin, .new_text = "actions/upload-artifact@v4"},
       .problem = "is not pinned to a commit"},
      {.edit = {.old_text = R"(--used-since="$EPOCH")",
                .new_text = "--used-since=${{ inputs.epoch }}"},
       .problem = "a `run:` holds a ${{ }}"},
      {.edit = {.old_text = "steps.trim.outcome == 'success' }}\n      "
                            "continue-on-error: true\n",
                .new_text = "steps.trim.outcome == 'success' }}\n"},
       .problem = "a failed upload can fail the job"},
      {.edit = {.old_text = "id: trim\n", .new_text = "id: other\n"},
       .problem = "not one trim step and one upload"},
      {.edit = {.old_text = kPin, .new_text = "actions/other@v4"},
       .problem = "not one trim step and one upload"},
  };
  for (const BadAction &action : bad) {
    EXPECT_THAT(WithSave(action.edit), Contains(HasSubstr(action.problem)))
        << action.edit.old_text;
  }
}

TEST_F(DiskCacheActionsTest, AnUploadBeforeTheTrimIsRejected) {
  size_t trim = save_.find("    - name: Trim the Bazel disk cache\n");
  size_t upload = save_.find("    - name: Upload the disk cache\n");
  size_t rest = save_.find("    - name: Ask for the artifact's size\n");
  ASSERT_TRUE(trim < upload && upload < rest && rest != std::string::npos);
  std::string swapped =
      absl::StrCat(save_.substr(0, trim), save_.substr(upload, rest - upload),
                   save_.substr(trim, upload - trim), save_.substr(rest));
  EXPECT_THAT(DiskCacheActionProblems(swapped, restore_),
              Contains(HasSubstr("uploads before it trims")));
}

TEST_F(DiskCacheActionsTest, AShutdownThatWaitsForARunIsRejected) {
  std::string waits = absl::StrReplaceAll(
      save_, {{"timeout 5m tools/bazel shutdown", "tools/bazel shutdown"}});
  EXPECT_THAT(DiskCacheActionProblems(waits, restore_),
              Contains(HasSubstr("waits for a run that goes on")));
}

TEST_F(DiskCacheActionsTest, AShutdownAfterTheTrimIsRejected) {
  size_t shutdown = save_.find("    - name: Shut Bazel down\n");
  size_t trim = save_.find("    - name: Trim the Bazel disk cache\n");
  size_t upload = save_.find("    - name: Upload the disk cache\n");
  ASSERT_TRUE(shutdown < trim && trim < upload && upload != std::string::npos);
  std::string swapped = absl::StrCat(
      save_.substr(0, shutdown), save_.substr(trim, upload - trim),
      save_.substr(shutdown, trim - shutdown), save_.substr(upload));
  EXPECT_THAT(DiskCacheActionProblems(swapped, restore_),
              Contains(HasSubstr("trims under a running Bazel")));
}

TEST_F(DiskCacheActionsTest, AnEpochAfterTheTrimProgramIsRejected) {
  size_t epoch = restore_.find("    - name: Record when the run began\n");
  size_t build = restore_.find("    - name: Build the disk-cache trim\n");
  size_t copy = restore_.find("    - name: Keep the disk-cache trim\n");
  ASSERT_TRUE(epoch < build && build < copy && copy != std::string::npos);
  std::string swapped = absl::StrCat(
      restore_.substr(0, epoch), restore_.substr(build, copy - build),
      restore_.substr(epoch, build - epoch), restore_.substr(copy));
  EXPECT_THAT(DiskCacheActionProblems(save_, swapped),
              Contains(HasSubstr("does not record first")));
}

TEST_F(DiskCacheActionsTest, ACopyBeforeTheBuildIsRejected) {
  size_t build = restore_.find("    - name: Build the disk-cache trim\n");
  size_t copy = restore_.find("    - name: Keep the disk-cache trim\n");
  ASSERT_TRUE(build < copy && copy != std::string::npos);
  std::string swapped =
      absl::StrCat(restore_.substr(0, build), restore_.substr(copy),
                   restore_.substr(build, copy - build));
  EXPECT_THAT(DiskCacheActionProblems(save_, swapped),
              Contains(HasSubstr("not copied out of bazel-bin")));
}

TEST_F(DiskCacheActionsTest, ABadRestoreIsRejected) {
  constexpr std::string_view kPin =
      "actions/download-artifact@d3f86a106a0bac45b974a628896c90dbdf5c8093";
  std::string upload =
      absl::StrCat(absl::StrReplaceAll(kUpload, {{"      - name", "    - name"},
                                                 {"\n        ", "\n      "}}),
                   "    - name: Download the artifact\n");
  std::vector<BadAction> bad = {
      {.edit =
           {.old_text =
                R"(cp bazel-bin/tools/trim_disk_cache "$RUNNER_TEMP/trim_disk_cache")",
            .new_text = "true"},
       .problem = "not copied out of bazel-bin"},
      {.edit = {.old_text =
                    R"re(echo "epoch=$(date +%s)" >>"$GITHUB_OUTPUT")re",
                .new_text = "true"},
       .problem = "does not record first"},
      {.edit = {.old_text = "//tools:trim_disk_cache", .new_text = "//x"},
       .problem = "does not record first"},
      {.edit = {.old_text = "--remote_download_outputs=all ", .new_text = ""},
       .problem = "may stay in the remote cache"},
      {.edit = {.old_text = "id: epoch\n", .new_text = "id: other\n"},
       .problem = "has not one `epoch` step"},
      {.edit = {.old_text = "steps.epoch.outputs.epoch",
                .new_text = "steps.trimtool.outputs.epoch"},
       .problem = "does not give out when the run began"},
      {.edit = {.old_text = "id: keep\n", .new_text = "id: other\n"},
       .problem = "not copied out of bazel-bin"},
      {.edit = {.old_text = "GH_TOKEN: ${{ github.token }}",
                .new_text = "OTHER: 1"},
       .problem = "does not choose its artifact with the tool"},
      {.edit = {.old_text = "id: install\n", .new_text = "id: other\n"},
       .problem = "the install can fail the job"},
      {.edit = {.old_text = "steps.download.outcome == 'success'",
                .new_text = "always()"},
       .problem = "runs after a failed download"},
      {.edit = {.old_text = "id: trimtool", .new_text = "id: other"},
       .problem = "has not one `trimtool` step"},
      {.edit = {.old_text = "id: epoch\n      if: ${{ inputs.save == 'true' }}",
                .new_text = "id: epoch\n      if: ${{ true }}"},
       .problem = "not built by just the runs that save"},
      {.edit = {.old_text =
                    "id: trimtool\n      if: ${{ inputs.save == 'true' }}",
                .new_text = "id: trimtool\n      if: ${{ true }}"},
       .problem = "not built by just the runs that save"},
      {.edit = {.old_text = "id: keep\n      if: ${{ inputs.save == 'true' }}",
                .new_text = "id: keep\n      if: ${{ true }}"},
       .problem = "not built by just the runs that save"},
      {.edit = {.old_text = kPin, .new_text = "actions/download-artifact@v4"},
       .problem = "is not pinned to a commit"},
      {.edit = {.old_text =
                    "artifact-id != '' }}\n      continue-on-error: true\n",
                .new_text = "artifact-id != '' }}\n"},
       .problem = "a failed download can fail the job"},
      {.edit = {.old_text = "steps.download.outcome == 'success' }}\n"
                            "      continue-on-error: true\n",
                .new_text = "steps.download.outcome == 'success' }}\n"},
       .problem = "the install can fail the job"},
      {.edit = {.old_text = "id: download\n", .new_text = "id: other\n"},
       .problem = "has not one `download` step"},
      {.edit = {.old_text =
                    "artifact-ids: ${{ steps.choose.outputs.artifact-id }}",
                .new_text = "artifact-ids: 1"},
       .problem = "takes something but the tool's id"},
      {.edit = {.old_text = "run-id: ${{ steps.choose.outputs.run-id }}",
                .new_text = "run-id: ${{ github.run_id }}"},
       .problem = "takes the run of something but the tool's id"},
      {.edit = {.old_text = "tools/bazel run //tools:disk_cache_artifact",
                .new_text = "tools/bazel run //tools:other"},
       .problem = "does not choose its artifact with the tool"},
      {.edit = {.old_text = "id: choose\n", .new_text = "id: other\n"},
       .problem = "does not choose its artifact with the tool"},
      {.edit = {.old_text = "run: mkdir -p ~/.cache/bazel-disk-cache\n",
                .new_text = "run: gh api repos/o/r/actions/artifacts?name=x\n"},
       .problem = "decides what to take itself (artifacts?name)"},
      {.edit = {.old_text = "id: choose\n      continue-on-error: true\n",
                .new_text = "id: choose\n"},
       .problem = "a failed lookup can fail the job"},
      {.edit = {.old_text = R"(disk_cache_artifact >>"$GITHUB_OUTPUT")",
                .new_text = "disk_cache_artifact"},
       .problem = "does not choose its artifact with the tool"},
      {.edit = {.old_text = R"("Disk cache artifact $ARTIFACT_NAME)",
                .new_text =
                    R"("Disk cache artifact ${{ steps.choose.outputs.name }})"},
       .problem = "a `run:` holds a ${{ }}"},
      {.edit = {.old_text = "    - name: Download the artifact\n",
                .new_text = upload},
       .problem = "uploads the disk cache untrimmed"},
  };
  for (const BadAction &action : bad) {
    EXPECT_THAT(WithRestore(action.edit), Contains(HasSubstr(action.problem)))
        << action.edit.old_text;
  }
}

TEST_F(DiskCacheActionsTest, AnActionOfTheRepositoryNeedsNoPin) {
  EXPECT_THAT(WithRestore({.old_text = "    - name: Download the artifact\n",
                           .new_text = "    - uses: ./x\n"
                                       "    - name: Download the artifact\n"}),
              IsEmpty());
}

TEST(DiskCacheRightsTest, TheWorkflowsHoldTheRules) {
  for (const SavingFile &file : kFiles) {
    EXPECT_THAT(DiskCacheRightsProblems(WorkflowOf(file.variable),
                                        /*has_cold=*/file.variable == kCi),
                IsEmpty())
        << file.variable;
  }
}

TEST(DiskCacheRightsTest, PlantedViolationsAreRejected) {
  for (const Edit &edit : std::to_array<Edit>({
           {.old_text = "      actions: read\n",
            .new_text = "      actions: write\n"},
           {.old_text = "      actions: read\n", .new_text = ""},
           {.old_text = "      contents: read\n      actions: read\n",
            .new_text = "      actions: read\n"},
           {.old_text = "        if: ${{ inputs.cold != true }}\n"
                        "        uses: ./.github/actions/disk-cache-restore\n",
            .new_text = "        uses: ./.github/actions/disk-cache-restore\n"},
           {.old_text = "always() && inputs.cold != true && github.event_name "
                        "== 'push' "
                        "&& steps.test.outcome != ''",
            .new_text = "always() && github.event_name == 'push' && "
                        "steps.test.outcome != ''"},
           {.old_text = "        uses: ./.github/actions/disk-cache-restore\n",
            .new_text = "        continue-on-error: true\n"
                        "        uses: ./.github/actions/disk-cache-restore\n"},
       })) {
    EXPECT_THAT(DiskCacheRightsProblems(CiEditedFrom("presubmit", edit),
                                        /*has_cold=*/true),
                Not(IsEmpty()))
        << edit.old_text;
  }
}

absl::btree_set<std::string> JobsOf(
    const std::vector<const WorkflowStep *> &steps) {
  absl::btree_set<std::string> jobs;
  for (const WorkflowStep *step : steps) jobs.insert(step->job);
  return jobs;
}

TEST(TestResultsTest, EveryJobThatKeepsTestResultsIsRight) {
  Workflow ci = WorkflowOf(kCi);
  EXPECT_THAT(TestResultJobs(ci),
              UnorderedElementsAre("asan", "ubsan", "msan", "kernels-push",
                                   "xfstests"));
  EXPECT_THAT(TestResultProblems(ci), IsEmpty());
}

TEST(TestResultsTest, AJobWhoseResultsDoNotServeIsRejected) {
  struct BadJob {
    Edit edit;
    std::string_view problem;
  };
  for (const BadJob &bad : std::to_array<BadJob>({
           {.edit = {.old_text = "          cache-only: true\n",
                     .new_text = ""},
            .problem = "saves no builds and takes none"},
           {.edit = {.old_text = "endsWith(github.run_number, '0') && "
                                 "'presubmit-0' || ",
                     .new_text = ""},
            .problem = "never runs every test"},
           {.edit = {.old_text = "|| format('asan-{0}'",
                     .new_text = "|| format('ubsan-{0}'"},
            .problem = "does not restore the results it saves"},
       })) {
    EXPECT_THAT(TestResultProblems(CiEditedFrom("asan", bad.edit)),
                ElementsAre(HasSubstr(bad.problem)))
        << bad.edit.old_text;
  }
}

// Against a job that quietly keeps the old restore.
TEST(DiskCacheRightsTest, EveryJobThatRestoresOrSavesIsListed) {
  Workflow ci = WorkflowOf(kCi);
  EXPECT_THAT(
      JobsOf(DiskCacheRestores(ci)),
      UnorderedElementsAre("presubmit", "full", "coverage", "history",
                           "xfstests", "asan", "ubsan", "msan", "noisy",
                           "sibylfs-weekly", "kernels-push", "kernels-nightly",
                           "kernels-sanitizers-nightly", "manual-nightly",
                           "formal-nightly", "sanitizers-weekly",
                           "xfstests-sanitizers-weekly", "clang-tidy"));
  EXPECT_THAT(JobsOf(DiskCacheSaves(ci)),
              UnorderedElementsAre("asan", "clang-tidy", "full", "kernels-push",
                                   "manual-nightly", "msan", "presubmit",
                                   "ubsan", "xfstests"));
  for (std::string_view variable : {kRotation, kBackfill}) {
    for (const WorkflowStep &step : WorkflowOf(variable).steps) {
      EXPECT_FALSE(absl::StartsWith(step.uses, "actions/cache") &&
                   absl::StrContains(step.body, "bazel-disk-cache"))
          << variable << ": " << step.name;
    }
  }
}

}  // namespace
}  // namespace dcfs
