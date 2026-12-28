// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/clang_caches.h"

#include <array>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;

TEST(AnalyzerTest, TheJobIsRight) {
  EXPECT_THAT(AnalyzerProblems(WorkflowOf(kCi)), IsEmpty());
  EXPECT_THAT(AnalyzerProblems(ParseWorkflow("jobs:\n  fast:\n")),
              ElementsAre("no job static-analyzer"));
}

TEST(AnalyzerTest, BadJobsAreRejected) {
  constexpr std::string_view kCondition =
      "    if: ${{ github.event_name != 'schedule' && (";
  for (const Edit &edit : std::to_array<Edit>({
           {.old_text = kCondition,
            .new_text = "    needs: kernels\n"
                        "    if: ${{ github.event_name != 'schedule' && ("},
           {.old_text = "outputs.epoch }} $HOME/.cache/bazel-analyzer-cache",
            .new_text = "outputs.epoch }} $HOME/bazel-analyzer-cache"},
           {.old_text = "timeout-minutes: 300",
            .new_text = "timeout-minutes: 400"},
           {.old_text = "tools/bazel build "
                        "--disk_cache=$HOME/.cache/bazel-analyzer-cache",
            .new_text = "tools/bazel info"},
           {.old_text = "--tag=llvm_static_analyzer "
                        "--disk_cache=$HOME/.cache/bazel-analyzer-"
                        "cache",
            .new_text = "--tag=llvm_static_analyzer"},
           {.old_text = "timeout-minutes: 300",
            .new_text = "timeout-minutes: 120"},
           {.old_text = "prepare.sh", .new_text = "other.sh"},
           {.old_text = "key: bazel-repo-", .new_text = "key: bazel-other-"},
           {.old_text = "bazel-analyzer-v2-${{",
            .new_text = "bazel-analyzer-v0-${{"},
           {.old_text = "'third_party/llvm/*.bazel'",
            .new_text = "'third_party/llvm/x'"},
           {.old_text = "'tools/fuse_extract/*.bazel', ", .new_text = ""},
           {.old_text = "'tools/fuse_extract/*.bzl', ", .new_text = ""},
           {.old_text =
                "          restore-keys: |\n            bazel-analyzer-v2-\n",
            .new_text = ""},
           {.old_text =
                "          restore-keys: |\n            bazel-analyzer-v2-\n",
            .new_text =
                "          restore-keys: |\n            bazel-disk-v2-\n"},
           {.old_text = "--older-than=${{ steps.analyzerstart",
            .new_text = "--x=${{ steps.analyzerstart"},
           {.old_text = " && steps.analyzertrim.outcome == 'success' }}",
            .new_text = " }}"},
           {.old_text = "analyzerbuild.outcome == 'success' && steps",
            .new_text = "analyzerbuild.outcome != 'success' && steps"},
           {.old_text = "--build_tag_filters=llvm_static_analyzer",
            .new_text = "--nobuild"},
           {.old_text = "tools/bazel run --script_path",
            .new_text = "tools/bazel build --script_path"},
           {.old_text = "steps.analyzer.outputs.cache-hit != 'true' && "
                        "steps.analyzerbuild",
            .new_text = "steps.analyzerbuild"},
           {.old_text = "github.event_name == 'push' && steps.analyzer.outputs",
            .new_text = "steps.analyzer.outputs"},
           {.old_text = "--tag=llvm_static_analyzer --disk_cache",
            .new_text = "--disk_cache"},
           {.old_text = "\" //tools:ci_test_driver", .new_text = "\" //x"},
       })) {
    EXPECT_THAT(AnalyzerProblems(CiEditedFrom("static-analyzer", edit)),
                Not(IsEmpty()))
        << edit.old_text;
  }
}

TEST(AnalyzerTest, AnotherJobThatNamesTheTagIsRejected) {
  EXPECT_THAT(
      AnalyzerProblems(CiEditedFrom("asan", {"ci_test_driver -- --config=asan",
                                             "ci_test_driver -- --config=asan "
                                             "--tag=llvm_static_analyzer"})),
      ElementsAre("job asan names the analyzer's tag or cache"));
}

TEST(CoverageClangTest, TheJobHasTheCacheAndTheStep) {
  EXPECT_THAT(CoverageClangProblems(WorkflowOf(kCi)), IsEmpty());
  EXPECT_THAT(
      CoverageClangProblems(ParseWorkflow("jobs:\n  coverage:\n    steps:\n")),
      ElementsAre("the job coverage has no restore of "
                  "bazel-clang-cache"));
}

TEST(AnalyzerTest, AnotherJobThatNamesTheCacheIsRejected) {
  EXPECT_THAT(AnalyzerProblems(CiEditedFrom(
                  "asan", {.old_text = "ci_test_driver -- --config=asan",
                           .new_text = "ci_test_driver -- --config=asan "
                                       "--disk_cache=bazel-analyzer-cache"})),
              Contains("job asan names the analyzer's tag or cache"));
}

TEST(CoverageClangTest, TheRunMayNameTheBuildsConfigItself) {
  EXPECT_THAT(CoverageClangProblems(CiEditedFrom(
                  "coverage",
                  {.old_text = "--coverage --test_size_filters=small,medium",
                   .new_text = "--coverage --config=coverage_build"})),
              IsEmpty());
}

TEST(CoverageClangTest, BadJobsAreRejected) {
  for (const Edit &edit : std::to_array<Edit>({
           {.old_text = "bazel-clang-cov-v2-${{",
            .new_text = "bazel-clang-cov-v0-${{"},
           {.old_text = "'tools/fuse_extract/*.bzl', ", .new_text = ""},
           {.old_text = "'.bazelrc'", .new_text = "'.bazelversion'"},
           {.old_text =
                "          restore-keys: |\n            bazel-clang-cov-v2-\n",
            .new_text = ""},
           {.old_text = "--older-than=${{ steps.clangstart",
            .new_text = "--x=${{ steps.clangstart"},
           {.old_text = "--config=coverage_build --build_tests_only",
            .new_text = "--build_tests_only"},
           {.old_text =
                "--build_tests_only --test_tag_filters=llvm_static_analyzer",
            .new_text = "--build_tests_only"},
           {.old_text = "--test_size_filters=small,medium -- //...",
            .new_text = "--build_tag_filters=llvm_static_analyzer -- //..."},
           {.old_text = "--remote_download_outputs=all "
                        "--disk_cache=$HOME/.cache/bazel-clang-cache",
            .new_text = "--disk_cache=$HOME/.cache/bazel-clang-cache"},
           {.old_text = " && steps.clangtrim.outcome == 'success'",
            .new_text = ""},
           {.old_text = " && steps.clangcache.outputs.cache-hit != 'true' && "
                        "steps.clangbuild",
            .new_text = " && steps.clangbuild"},
           {.old_text = "--coverage --test_size_filters=small,medium",
            .new_text = "--coverage --keep_going"},
       })) {
    EXPECT_THAT(CoverageClangProblems(CiEditedFrom("coverage", edit)),
                Not(IsEmpty()))
        << edit.old_text;
  }
}

TEST(CoverageClangTest, AnotherJobThatNamesTheCacheIsRejected) {
  EXPECT_THAT(
      CoverageClangProblems(CiEditedFrom(
          "presubmit", {"ci_test_driver -- --sizes=small,medium",
                        "ci_test_driver -- --sizes=small,medium "
                        "--disk_cache=$HOME/.cache/bazel-clang-cache"})),
      Contains("job presubmit names the Clang cache"));
}

}  // namespace
}  // namespace dcfs
