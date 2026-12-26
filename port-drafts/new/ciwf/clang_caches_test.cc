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
      "    if: ${{ github.event_name != 'schedule' }}\n";
  for (const Edit &edit : std::to_array<Edit>({
           {kCondition,
            "    needs: kernels\n"
            "    if: ${{ github.event_name != 'schedule' }}\n"},
           {"timeout-minutes: 300", "timeout-minutes: 120"},
           {"prepare.sh", "other.sh"},
           {"key: bazel-repo-", "key: bazel-other-"},
           {"bazel-analyzer-v1-${{", "bazel-analyzer-v0-${{"},
           {"'third_party/llvm/*.bazel'", "'third_party/llvm/x'"},
           {"'tools/fuse_extract/*.bazel', ", ""},
           {"'tools/fuse_extract/*.bzl', ", ""},
           {"          restore-keys: |\n            bazel-analyzer-v1-\n", ""},
           {"          restore-keys: |\n            bazel-analyzer-v1-\n",
            "          restore-keys: |\n            bazel-disk-v2-\n"},
           {"--older-than=${{ steps.analyzerstart",
            "--x=${{ steps.analyzerstart"},
           {" && steps.analyzertrim.outcome == 'success' }}", " }}"},
           {"--build_tag_filters=llvm_static_analyzer", "--nobuild"},
           {"steps.analyzer.outputs.cache-hit != 'true' && "
            "steps.analyzerbuild",
            "steps.analyzerbuild"},
           {"github.event_name == 'push' && steps.analyzer.outputs",
            "steps.analyzer.outputs"},
           {"--tag=llvm_static_analyzer --disk_cache", "--disk_cache"},
           {"ci_test_driver", "other_driver"},
       })) {
    EXPECT_THAT(AnalyzerProblems(CiEditedFrom("static-analyzer", edit)),
                Not(IsEmpty()))
        << edit.old_text;
  }
}

TEST(AnalyzerTest, AnotherJobThatNamesTheTagIsRejected) {
  EXPECT_THAT(AnalyzerProblems(CiEditedFrom(
                  "asan", {"ci_test_driver -- --config=asan",
                           "ci_test_driver -- --config=asan "
                           "--tag=llvm_static_analyzer"})),
              ElementsAre("job asan names the analyzer's tag or cache"));
}

TEST(CoverageClangTest, TheJobHasTheCacheAndTheStep) {
  EXPECT_THAT(CoverageClangProblems(WorkflowOf(kCi)), IsEmpty());
  EXPECT_THAT(CoverageClangProblems(
                  ParseWorkflow("jobs:\n  coverage:\n    steps:\n")),
              ElementsAre("the job coverage has no restore of "
                          "bazel-clang-cache"));
}

TEST(CoverageClangTest, BadJobsAreRejected) {
  for (const Edit &edit : std::to_array<Edit>({
           {"bazel-clang-cov-v1-${{", "bazel-clang-cov-v0-${{"},
           {"'tools/fuse_extract/*.bzl', ", ""},
           {"'.bazelrc'", "'.bazelversion'"},
           {"          restore-keys: |\n            bazel-clang-cov-v1-\n", ""},
           {"--older-than=${{ steps.clangstart", "--x=${{ steps.clangstart"},
           {"--config=coverage_build --build_tests_only",
            "--build_tests_only"},
           {"--build_tests_only --test_tag_filters=llvm_static_analyzer",
            "--build_tests_only"},
           {"--test_size_filters=small,medium -- //...",
            "--build_tag_filters=llvm_static_analyzer -- //..."},
           {"--remote_download_outputs=all "
            "--disk_cache=$HOME/.cache/bazel-clang-cache",
            "--disk_cache=$HOME/.cache/bazel-clang-cache"},
           {" && steps.clangtrim.outcome == 'success'", ""},
           {" && steps.clangcache.outputs.cache-hit != 'true' && "
            "steps.clangbuild",
            " && steps.clangbuild"},
           {"coverage.sh --config=presubmit", "coverage.sh"},
       })) {
    EXPECT_THAT(CoverageClangProblems(CiEditedFrom("coverage", edit)),
                Not(IsEmpty()))
        << edit.old_text;
  }
}

TEST(CoverageClangTest, AnotherJobThatNamesTheCacheIsRejected) {
  EXPECT_THAT(CoverageClangProblems(CiEditedFrom(
                  "presubmit",
                  {"ci_test_driver -- --config=presubmit",
                   "ci_test_driver -- --config=presubmit "
                   "--disk_cache=$HOME/.cache/bazel-clang-cache"})),
              Contains("job presubmit names the Clang cache"));
}

}  // namespace
}  // namespace dcfs
