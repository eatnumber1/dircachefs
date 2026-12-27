// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/build_cache.h"

#include <array>
#include <string>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow_edits.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

// The jobs whose builds were made on BuildBuddy: the presubmit's, and the
// sanitizers', which the daily sweep makes. `history` runs its gate with
// --config=local.
TEST(TakeBuildsTest, EachJobWhoseBuildsWereMadeThereTakesThem) {
  EXPECT_THAT(
      JobsThatTakeBuilds(WorkflowOf(kCi)),
      UnorderedElementsAre(
          "kernels", "presubmit", "coverage", "static-analyzer", "clang-tidy",
          "full", "asan", "ubsan", "msan", "xfstests", "kernels-push", "noisy",
          "sibylfs-weekly", "kernels-nightly", "kernels-sanitizers-nightly",
          "manual-nightly", "formal-nightly", "sanitizers-weekly",
          "xfstests-sanitizers-weekly"));
  EXPECT_THAT(TakeBuildsProblems(WorkflowOf(kCi)), IsEmpty());
}

// The presubmit has the key too, and builds on BuildBuddy.
TEST(TakeBuildsTest, AJobThatBuildsOnBuildBuddyIsNotOne) {
  EXPECT_THAT(JobsThatTakeBuilds(WorkflowOf("PRESUBMIT_WORKFLOW")), IsEmpty());
}

TEST(TakeBuildsTest, AJobThatCannotDoWithoutBuildBuddyIsRejected) {
  struct BadStep {
    Edit edit;
    std::string_view problem;
  };
  constexpr std::string_view kStep =
      "      - name: Take builds from BuildBuddy's cache\n";
  for (const BadStep &bad : std::to_array<BadStep>({
           {.edit = {.old_text = "inputs.cold != true && github.event_name != "
                                 "'pull_request'",
                     .new_text = "github.event_name != 'pull_request'"},
            .problem = "a `cold` run takes builds"},
           {.edit = {.old_text = " && github.event_name != 'pull_request' }}",
                     .new_text = " }}"},
            .problem = "a pull request asks for the key"},
           {.edit = {.old_text = "        continue-on-error: true\n",
                     .new_text = ""},
            .problem = "a missing key fails the job"},
           {.edit = {.old_text = "        run: ./.github/ci/prepare.sh\n",
                     .new_text = "        run: true\n"},
            .problem = "prepare.sh runs after the key"},
           {.edit = {.old_text = kStep,
                     .new_text = "      - name: Early\n"
                                 "        run: python3 -I "
                                 "tools/agents/bazel_gate.py bazel info\n"
                                 "      - name: Take builds from BuildBuddy's "
                                 "cache\n"},
            .problem = "Bazel runs before it can take builds"},
       })) {
    EXPECT_THAT(TakeBuildsProblems(CiEditedFrom("full", bad.edit)),
                ElementsAre(HasSubstr(bad.problem)))
        << bad.edit.old_text;
  }
}

TEST(SharedCacheTest, ADiskCacheFilledFromBuildBuddyServesEveryJob) {
  std::string bazelrc = FileOf(kBazelrc);
  EXPECT_THAT(SharedCacheProblems(bazelrc), IsEmpty());
  for (const Edit &edit : std::to_array<Edit>({
           {.old_text = "\ncommon --remote_default_exec_properties=",
            .new_text = "\ncommon:remote --remote_default_exec_properties="},
           {.old_text = "\ncommon:remote_cache --remote_download_outputs=all",
            .new_text = ""},
           {.old_text =
                "\ncommon:remote_cache --noexperimental_inmemory_dotd_files",
            .new_text = ""},
       })) {
    EXPECT_THAT(SharedCacheProblems(Edited(bazelrc, edit)),
                ElementsAre(HasSubstr("no `common")))
        << edit.old_text;
  }
}

TEST(SharedCacheTest, AJobBuildsItselfWhenBuildBuddyDoesNotAnswer) {
  std::string bazelrc = FileOf(kBazelrc);
  EXPECT_THAT(OutageProblems(bazelrc), IsEmpty());
  for (std::string_view line : std::to_array<std::string_view>({
           "\ncommon:remote_cache --remote_local_fallback",
           "\ncommon:remote_cache "
           "--incompatible_remote_local_fallback_for_remote_cache",
           "\ncommon:remote_cache --bes_backend=\n",
       })) {
    EXPECT_THAT(
        OutageProblems(Edited(bazelrc, {.old_text = line, .new_text = "\n"})),
        ElementsAre(HasSubstr("no `common")))
        << line;
  }
}

}  // namespace
}  // namespace dcfs
