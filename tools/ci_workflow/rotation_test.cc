// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/rotation.h"

#include <string>
#include <string_view>
#include <vector>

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

class RotationTest : public testing::Test {
 protected:
  Problems ProblemsOf(std::string_view text) const {
    return RotationProblems(ParseWorkflow(text), ci_);
  }
  Problems With(const Edit &edit) const {
    return ProblemsOf(Edited(text_, edit));
  }

  std::string text_ = FileOf(kRotation);
  Workflow ci_ = WorkflowOf(kCi);
};

TEST_F(RotationTest, TheWorkflowIsTheRotation) {
  EXPECT_THAT(ProblemsOf(text_), IsEmpty());
}

struct BadRotation {
  Edit edit;
  std::string_view problem;
};

TEST_F(RotationTest, AChoiceByChanceOrByAClockIsRejected) {
  constexpr std::string_view kGroup =
      R"(--group="$GROUP/7" --out=mutants.json)";
  constexpr std::string_view kSeeded =
      R"(--group="$GROUP/7" --seed=${{ github.run_number }} --out=mutants.json)";
  EXPECT_THAT(With({kGroup, kSeeded}), Contains(HasSubstr("uses --seed")));
  EXPECT_THAT(With({kGroup, kSeeded}), Contains(HasSubstr("uses run_number")));
  for (std::string_view flag :
       {"--max_mutants", "--per_function", "--sample", "--all"}) {
    std::string generate = absl::StrCat("generate --lang=tla ", flag, "=9 ");
    EXPECT_THAT(With({"generate --lang=tla ", generate}),
                Contains(HasSubstr(absl::StrCat("uses ", flag))));
  }
  EXPECT_THAT(With({"run --tier=small", "run --tier=small --time_budget=300"}),
              Contains(HasSubstr("uses --time_budget")));
}

TEST_F(RotationTest, ABadWorkflowIsRejected) {
  std::vector<BadRotation> bad = {
      {.edit = {.old_text = ".created_at | fromdate",
                .new_text = ".run_started_at | fromdate"},
       .problem = "created_at"},
      {.edit = {.old_text = "%u", .new_text = "%j"}, .problem = "weekday"},
      {.edit = {.old_text = "if: ${{ !inputs.group || inputs",
                .new_text = "if: ${{ inputs"},
       .problem = "without one"},
      {.edit = {.old_text = "      group: ${{ steps.weekday.outputs.group || "
                            "inputs.group }}",
                .new_text = "      group: ${{ inputs.group }}"},
       .problem = "without one"},
      {.edit = {.old_text = "options: [weekday, ", .new_text = "options: ["},
       .problem = "other than weekday"},
      {.edit = {.old_text = R"(- cron: "23 3 * * *")",
                .new_text = R"(- cron: "23 3 * * 0")"},
       .problem = "every day"},
      {.edit = {.old_text = "        default: weekday",
                .new_text = "        default: \"1\""},
       .problem = "no group input"},
      {.edit = {.old_text = "          - {lang: tla, shard: 23, shards: 23}\n",
                .new_text = ""},
       .problem = "tla shards are not 1..N"},
      {.edit = {.old_text = "tla, shard: 23, shards: 23",
                .new_text = "tla, shard: 0, shards: 23"},
       .problem = "tla shards are not 1..N"},
      {.edit = {.old_text = "tla, shard: 23, shards: 23",
                .new_text = "tla, shard: 24, shards: 23"},
       .problem = "tla shards are not 1..N"},
      {.edit = {.old_text = "tla, shard: 23, shards: 23",
                .new_text = "tla, shard: 22, shards: 23"},
       .problem = "tla shards are not 1..N"},
      {.edit = {.old_text = "\n    needs: group\n", .new_text = "\n"},
       .problem = "take the group from the first job"},
      {.edit = {.old_text =
                    "id: kernels\n        if: ${{ matrix.lang == 'cpp' }}",
                .new_text = "id: kernels"},
       .problem = "no step 'Restore the kernel cache'"},
      {.edit = {.old_text = "            bazel-kernels-v2-plain-\n",
                .new_text = "            bazel-kernels-v2-other-\n"},
       .problem = "newest plain kernels"},
      {.edit = {.old_text =
                    R"(--trim_disk_cache="$HOME/.cache/bazel-disk-cache")",
                .new_text = ""},
       .problem = "leaves what its mutants built"},
      {.edit = {.old_text = "--manifest_out=rotation-cpp",
                .new_text = "--summary_out=rotation-cpp"},
       .problem = "manifest"},
      {.edit = {.old_text = "max-parallel: 5", .new_text = "max-parallel: 8"},
       .problem = "max-parallel"},
      {.edit = {.old_text = "max-parallel: 5", .new_text = "max-parallel: 4"},
       .problem = "hours"},
      {.edit = {.old_text = "timeout-minutes: 350",
                .new_text = "timeout-minutes: 360"},
       .problem = "timeout-minutes"},
      {.edit = {.old_text = "GROUP: ${{ needs.group.outputs.group }}",
                .new_text = "GROUP: 1"},
       .problem = "take the group from the first job"},
      {.edit = {.old_text = "- name: Link the kernel cache into the disk cache",
                .new_text = "- name: Link the kernels"},
       .problem = "Link the kernel cache"},
      {.edit = {.old_text = "build --experimental_disk_cache_gc_max_size=0",
                .new_text = ""},
       .problem = "trim the disk cache"},
      {.edit = {.old_text = "uses: ./.github/actions/buildbuddy-key",
                .new_text = "uses: ./.github/actions/disk-cache-restore"},
       .problem = "do not take builds"},
      {.edit = {.old_text = "          cache-only: true\n", .new_text = ""},
       .problem = "do not take builds"},
      {.edit = {.old_text =
                    "      - name: Take the results of the model tests too",
                .new_text = "      - name: Take the results"},
       .problem = "run again in every shard"},
      {.edit = {.old_text = "TestRunner=-no-remote-cache",
                .new_text = "TestRunner=+no-remote-cache"},
       .problem = "run again in every shard"},
      {.edit = {.old_text = "        # Not for C++: its tests boot guests, "
                            "which BuildBuddy runs without KVM.\n"
                            "        if: ${{ matrix.lang == 'tla' }}\n",
                .new_text = ""},
       .problem = "without KVM"},
      {.edit = {.old_text = "Disk left after the mutants", .new_text = "Disk"},
       .problem = "how much disk"},
      {.edit = {.old_text = "earlier-groups --group=\"$GROUP\" "
                            "--groups_dir=groups >>",
                .new_text = "--group=\"$GROUP\" --groups_dir=groups >>"},
       .problem = "`workflow_steps earlier-groups`"},
      {.edit = {.old_text = "earlier-groups --group=\"$GROUP\" "
                            "--groups_dir=groups\n      - name: Run C++",
                .new_text = "--group=\"$GROUP\" "
                            "--groups_dir=groups\n      - name: Run C++"},
       .problem = "the killers of the last run first"},
      {.edit = {.old_text = "- name: Fetch the killers", .new_text = "- name:"},
       .problem = "the killers of the last run first"},
      {.edit = {.old_text = "run --tier=small --jobs=4 --mutants=mutants.json\n"
                            "          --group=\"$GROUP/7\" ",
                .new_text = "run --tier=small --jobs=4 "
                            "--mutants=mutants.json\n          "},
       .problem = "the killers of the last run first"},
      {.edit = {.old_text = "costs minutes, no verdict.\n"
                            "        continue-on-error: true\n",
                .new_text = "costs minutes, no verdict.\n"},
       .problem = "a shard is lost"},
      {.edit = {.old_text = "--groups_dir=groups >>\"$GITHUB_OUTPUT\"",
                .new_text = "--groups_dir=groups >>\"$GITHUB_OUTPUT\" || true"},
       .problem = "swallows"},
      {.edit = {.old_text = "        id: earlier\n",
                .new_text =
                    "        id: earlier\n        continue-on-error: true\n"},
       .problem = "swallows"},
      {.edit = {.old_text = "PREVIOUS: ${{ steps.earlier.outputs",
                .new_text = "PREVIOUS: ${{ steps.other.outputs"},
       .problem = "does not name the run"},
      {.edit = {.old_text = "--previous_label=\"$PREVIOUS\"\n",
                .new_text = "\n"},
       .problem = "does not name the run"},
      {.edit = {.old_text =
                    "- name: Fetch the latest earlier result of each group",
                .new_text = "- name: Fetch"},
       .problem = "no step that fetches"},
      {.edit = {.old_text = "needs: [group, mutate]",
                .new_text = "needs: group"},
       .problem = "does not wait"},
      {.edit = {.old_text = "\n  report:\n", .new_text = "\n  reports:\n"},
       .problem = "no job report"},
  };
  for (const BadRotation &rotation : bad) {
    EXPECT_THAT(With(rotation.edit), Contains(HasSubstr(rotation.problem)))
        << rotation.edit.old_text;
  }
}

TEST_F(RotationTest, AShardThatWouldPassFourHoursIsRejected) {
  EXPECT_THAT(
      ProblemsOf(absl::StrReplaceAll(text_, {{"shards: 23}", "shards: 22}"}})),
      Contains(HasSubstr("tla shards are not 1..N")));
  std::string fewer = Edited(
      text_, {.old_text = "          - {lang: tla, shard: 23, shards: 23}\n",
              .new_text = ""});
  EXPECT_THAT(
      ProblemsOf(absl::StrReplaceAll(fewer, {{"shards: 23}", "shards: 22}"}})),
      Contains(HasSubstr("a tla shard of 22 takes")));
}

TEST_F(RotationTest, ALanguageWithNoShardIsRejected) {
  EXPECT_THAT(
      ProblemsOf(absl::StrReplaceAll(text_, {{"{lang: tla", "{lang: x"}})),
      Contains(HasSubstr("tla shards are not 1..N")));
}

TEST_F(RotationTest, AReportThatDoesNotCompareIsRejected) {
  EXPECT_THAT(With({.old_text = "          rotation --group=",
                    .new_text = "          report --group="}),
              Contains(HasSubstr("`mutate rotation`")));
}

TEST_F(RotationTest, APresubmitShardThatIsNotRestoredIsRejected) {
  ci_ = CiEditedFrom("presubmit", {.old_text = "shard: [0, 1, 2]",
                                   .new_text = "shard: [0, 1, 2, 3]"});
  EXPECT_THAT(ProblemsOf(text_),
              ElementsAre("the rotation does not restore the disk cache of "
                          "presubmit shard 3"));
  ci_ = CiEditedFrom("presubmit",
                     {.old_text = "shard: [0, 1, 2]", .new_text = "shard: x"});
  EXPECT_THAT(ProblemsOf(text_), ElementsAre(HasSubstr("no `shard: [...]`")));
}

}  // namespace
}  // namespace dcfs
