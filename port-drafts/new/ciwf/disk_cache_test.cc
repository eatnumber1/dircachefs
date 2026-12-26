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
// presubmit, full and clang-tidy on a push, and manual-nightly at night.
struct SavingFile {
  std::string_view variable;
  size_t saves;
};
constexpr auto kFiles = std::to_array<SavingFile>({
    {.variable = kCi, .saves = 4},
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
        run: exec bazel run //tools:ci_test_driver -- --config=fast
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
    std::vector<std::string> names =
        DiskCacheNames(WorkflowOf(file.variable));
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
      {absl::StrCat(kGood, kCacheSave), kAsACache},
      // The combined action saves in its post step.
      {absl::StrCat(kGood, Edited(kCacheSave, {"actions/cache/save@",
                                               "actions/cache@"})),
       kAsACache},
      {absl::StrCat(kGood,
                    Edited(kCacheSave, {"      - name: Store it\n        uses:",
                                        "      - uses:"})),
       kAsACache},
      {absl::StrCat(kGood, kUpload), "uploads the disk cache untrimmed"},
      {Edited(kGood,
              {"save: ${{ github.event_name == 'push' }}", "save: false"}),
       "a restore that builds the trim"},
      {Edited(kGood, {"epoch: ${{ steps.cache.outputs.epoch }}",
                      "epoch: ${{ steps.other.outputs.epoch }}"}),
       "not the output of a restore that builds the trim program"},
      {WithStepAfter(kGood, "Restore the Bazel disk cache", "Test"),
       "built after the tests"},
      {Edited(kGood,
              {"name: bazel-disk-v2-presubmit-0", "name: presubmit-0"}),
       "does not start with"},
      {Edited(kGood, {"        id: test\n", ""}),
       "the test step has no `id: test`"},
      // A later step with the id does not tell the save whether the tests
      // began.
      {Edited(kGood, {"      - name: Test\n",
                      "      - name: Warm\n        run: bazel test //x:y\n"
                      "      - name: Test\n"}),
       "the test step has no `id: test`"},
      {Edited(kGood, {"always()", "!cancelled()"}),
       "does not run in a cancelled job"},
      {Edited(kGood, {" && steps.test.outcome != ''", ""}),
       "though the tests never began"},
      {Edited(kGood, {" && steps.test.outcome != 'skipped'", ""}),
       "though the tests never began"},
      // The restore builds the trim program on its `save:` and its `if`.
      {Edited(kGood, {"save: ${{ github.event_name == 'push' }}",
                      "save: ${{ github.event_name == 'push' && "
                      "github.ref == 'refs/heads/other' }}"}),
       "built no trim program"},
      {Edited(kGood, {"if: ${{ inputs.cold != true }}",
                      "if: ${{ inputs.cold != true && "
                      "github.ref == 'refs/heads/other' }}"}),
       "built no trim program"},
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
  constexpr std::string_view kShutdown =
      "python3 -I tools/agents/bazel_gate.py bazel shutdown || true";
  constexpr std::string_view kPin =
      "actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02";
  std::vector<BadAction> bad = {
      {{kShutdown, "bazel build //tools:trim_disk_cache\n"
                   "        bazel shutdown || true"},
       "the trim step builds"},
      {{R"(--used-since="$EPOCH")", ""}, kNotTold},
      {{R"(--used-since="$EPOCH")", R"(--used-since="$OTHER")"}, kNotTold},
      {{R"( "$DCFS_DISK_CACHE_MAX_BYTES")", ""}, kNotTold},
      {{R"("$DCFS_DISK_CACHE_MAX_BYTES")", "1"}, kNotTold},
      {{R"("$HOME/.cache/bazel-disk-cache" "$DCFS)",
        R"("$HOME/.cache" "$DCFS)"},
       kNotTold},
      {{kShutdown, "true"}, "does not shut Bazel down"},
      {{"bazel shutdown || true", "bazel shutdown"},
       "shutdown must be allowed to fail"},
      {{" && steps.trim.outcome == 'success'", ""},
       "ignores the trim's outcome"},
      // `!cancelled()` is false after a cancel or a timeout.
      {{"if: ${{ always() }}", "if: ${{ !cancelled() }}"},
       "does not run in a cancelled job"},
      {{"if: ${{ always() && steps.trim",
        "if: ${{ !cancelled() && steps.trim"},
       "does not run in a cancelled job"},
      {{"if: ${{ always() && steps.trim", "if: ${{ success() && steps.trim"},
       "asks how the run went"},
      {{"overwrite: true", ""}, "cannot replace"},
      {{"name: ${{ inputs.name }}", "name: x"}, "the caller's name"},
      {{"compression-level: 1", ""}, "no compression-level"},
      {{"retention-days: 2", "retention-days: 90"}, "retention is not"},
      {{"retention-days: 2\n", ""}, "retention is not"},
      {{kPin, "actions/upload-artifact@v4"}, "is not pinned to a commit"},
      {{R"(--used-since="$EPOCH")", "--used-since=${{ inputs.epoch }}"},
       "a `run:` holds a ${{ }}"},
      {{"steps.trim.outcome == 'success' }}\n      continue-on-error: true\n",
        "steps.trim.outcome == 'success' }}\n"},
       "a failed upload can fail the job"},
      {{"id: trim\n", "id: other\n"}, "not one trim step and one upload"},
  };
  for (const BadAction &action : bad) {
    EXPECT_THAT(WithSave(action.edit), Contains(HasSubstr(action.problem)))
        << action.edit.old_text;
  }
}

TEST_F(DiskCacheActionsTest, AnUploadBeforeTheTrimIsRejected) {
  size_t trim = save_.find("    - name: Trim the Bazel disk cache\n");
  size_t upload = save_.find("    - name: Upload the disk cache\n");
  size_t rest = save_.find("    - name: Say what was saved\n");
  ASSERT_TRUE(trim < upload && upload < rest && rest != std::string::npos);
  std::string swapped =
      absl::StrCat(save_.substr(0, trim), save_.substr(upload, rest - upload),
                   save_.substr(trim, upload - trim), save_.substr(rest));
  EXPECT_THAT(DiskCacheActionProblems(swapped, restore_),
              Contains(HasSubstr("uploads before it trims")));
}

TEST_F(DiskCacheActionsTest, ABadRestoreIsRejected) {
  constexpr std::string_view kPin =
      "actions/download-artifact@d3f86a106a0bac45b974a628896c90dbdf5c8093";
  std::string upload = absl::StrCat(
      absl::StrReplaceAll(kUpload, {{"      - name", "    - name"},
                                    {"\n        ", "\n      "}}),
      "    - name: Download the artifact\n");
  std::vector<BadAction> bad = {
      {{R"(cp bazel-bin/tools/trim_disk_cache "$RUNNER_TEMP/trim_disk_cache")",
        "true"},
       "not copied out of bazel-bin"},
      {{R"re(echo "epoch=$(date +%s)" >>"$GITHUB_OUTPUT")re", "true"},
       "does not record first"},
      {{"id: trimtool", "id: other"}, "has not one `trimtool` step"},
      {{"inputs.save == 'true'", "true"}, "by a run that saves nothing"},
      {{kPin, "actions/download-artifact@v4"}, "is not pinned to a commit"},
      {{"artifact-id != '' }}\n      continue-on-error: true\n",
        "artifact-id != '' }}\n"},
       "a failed download can fail the job"},
      {{"steps.download.outcome == 'success' }}\n"
        "      continue-on-error: true\n",
        "steps.download.outcome == 'success' }}\n"},
       "the install can fail the job"},
      {{"id: download\n", "id: other\n"}, "has not one `download` step"},
      {{"artifact-ids: ${{ steps.choose.outputs.artifact-id }}",
        "artifact-ids: 1"},
       "takes something but the tool's id"},
      {{"run-id: ${{ steps.choose.outputs.run-id }}",
        "run-id: ${{ github.run_id }}"},
       "takes the run of something but the tool's id"},
      {{"bazel run //tools:disk_cache_artifact", "bazel run //tools:other"},
       "does not choose its artifact with the tool"},
      {{"id: choose\n", "id: other\n"},
       "does not choose its artifact with the tool"},
      {{"        mkdir -p ~/.cache/bazel-disk-cache\n",
        "        gh api repos/o/r/actions/artifacts?name=x\n"},
       "decides what to take itself (artifacts?name)"},
      {{R"(>>"$GITHUB_OUTPUT" || true)", R"(>>"$GITHUB_OUTPUT")"},
       "a failed lookup can fail the job"},
      {{"grep -E '^(artifact-id|run-id|name)=[A-Za-z0-9_-]+$'", "cat"},
       "not filtered to its three lines"},
      {{R"("Disk cache artifact $ARTIFACT_NAME)",
        R"("Disk cache artifact ${{ steps.choose.outputs.name }})"},
       "a `run:` holds a ${{ }}"},
      {{"    - name: Download the artifact\n", upload},
       "uploads the disk cache untrimmed"},
  };
  for (const BadAction &action : bad) {
    EXPECT_THAT(WithRestore(action.edit), Contains(HasSubstr(action.problem)))
        << action.edit.old_text;
  }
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
           {"      actions: read\n", "      actions: write\n"},
           {"      actions: read\n", ""},
           {"      contents: read\n      actions: read\n",
            "      actions: read\n"},
           {"        if: ${{ inputs.cold != true }}\n"
            "        uses: ./.github/actions/disk-cache-restore\n",
            "        uses: ./.github/actions/disk-cache-restore\n"},
           {"always() && inputs.cold != true && github.event_name == 'push' "
            "&& steps.test.outcome != ''",
            "always() && github.event_name == 'push' && "
            "steps.test.outcome != ''"},
           {"        uses: ./.github/actions/disk-cache-restore\n",
            "        continue-on-error: true\n"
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

// Against a job that quietly keeps the old restore.
TEST(DiskCacheRightsTest, EveryJobThatRestoresOrSavesIsListed) {
  Workflow ci = WorkflowOf(kCi);
  EXPECT_THAT(
      JobsOf(DiskCacheRestores(ci)),
      UnorderedElementsAre(
          "presubmit", "full", "coverage", "history", "xfstests", "asan",
          "ubsan", "msan", "noisy", "sibylfs-weekly", "kernels-push",
          "kernels-nightly", "kernels-sanitizers-nightly", "manual-nightly",
          "formal-nightly", "sanitizers-weekly", "xfstests-sanitizers-weekly",
          "clang-tidy"));
  EXPECT_THAT(JobsOf(DiskCacheSaves(ci)),
              UnorderedElementsAre("clang-tidy", "full", "manual-nightly",
                                   "presubmit"));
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
