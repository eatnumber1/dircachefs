// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/cache_budget.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"
#include "tools/script_test.h"
#include "tools/test_environment.h"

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

// At half their size: presubmit's 3 legs of 2 GiB, full's 3 legs of 1 GiB
// and clang-tidy's 1 GiB on a push; the nightly's one leg of prepare.sh's 4.
TEST(QuotaTest, EachSavingStepCountsOnceForEachLeg) {
  Workflow ci = WorkflowOf(kCi);
  std::string prepare = FileOf(kPrepare);
  // Eleven legs save up to 256 MiB of tests' results each.
  EXPECT_EQ(ArtifactBytes(ci, prepare, /*of_pushes=*/true),
            (5 * kGibibyte) + (11 * kGibibyte / 8));
  EXPECT_EQ(ArtifactBytes(ci, prepare, /*of_pushes=*/false), 2 * kGibibyte);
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
// build in output bases of their own.
TEST(DiskCacheRestoreTest, EveryJobThatRunsBazelTestsRestoresTheDiskCache) {
  absl::btree_set<std::string> own = {
      "kernels", "static-analyzer", "reproducible", "osv", "badges", "reports"};
  constexpr std::string_view kRestore =
      "uses: ./.github/actions/disk-cache-restore";
  std::vector<std::string> restoring;
  for (const WorkflowJob &job : WorkflowOf(kCi).jobs) {
    if (absl::StrContains(job.block, kRestore)) restoring.push_back(job.name);
    if (own.contains(job.name) ||
        !Matches(job.block,
                 "ci_test_driver|bazel test|bazel coverage|bazel_gate")) {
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

TEST(FixedCachesTest, OnlyAPushSavesADiskCache) {
  EXPECT_THAT(SavesOnAPullRequest(WorkflowOf(kCi)), IsEmpty());
  std::string text = FileOf(kCi);
  std::string save = StepText(text, "Save the Bazel disk cache");
  Workflow broken = ParseWorkflow(Edited(
      text,
      {.old_text = save,
       .new_text = Edited(save, {.old_text = " && github.event_name == 'push'",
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
  EXPECT_GT(saves, 20);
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
  for (const std::string &broken : {
           // A save that ignores a failed drop.
           Edited(text, {.old_text = " && steps.repodrop.outcome == 'success'",
                         .new_text = ""}),
           WithoutStep(text, kDrop),
           Edited(text, {.old_text = "        id: repodrop\n", .new_text = ""}),
           Edited(text, {.old_text = R"("${#hash}" = 64)", .new_text = "true"}),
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

// The shape of MODULE.bazel's llvm_distribution call that the drop step
// reads. The step itself fails when the pin has another.
constexpr std::string_view kModuleShape = R"(llvm_distribution(
    name = "dcfs_llvm",
    llvm_major_version = "22",
    runtime_debs = {
        "https://x/y.deb": [
            "3333333333333333333333333333333333333333333333333333333333333333",
            "lib",
        ],
    },
    sha256 = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",
    url = "https://x/LLVM-22.1.8-Linux-X64.tar.xz",
)
)";

// Runs the drop step's own script on a repository cache with two archives.
class DropStepTest : public testing::Test {
 protected:
  struct Result {
    int exit_code = 0;
    // The archives that are left.
    std::vector<std::string> left = {};
  };

  // The script of the drop steps, which every job has alike.
  static std::string Script() {
    absl::btree_set<std::string> scripts;
    for (const WorkflowStep &step : WorkflowOf(kCi).steps) {
      if (DropsTheLlvmArchive(step)) scripts.insert(step.script);
    }
    EXPECT_THAT(scripts, SizeIs(1));
    if (scripts.empty()) return "";
    std::string script = *scripts.begin();
    // Past the `|`.
    return script.substr(script.find('\n') + 1);
  }

  absl::StatusOr<Result> Run(std::string_view module_text,
                             const std::string &script) const {
    ASSIGN_OR_RETURN(std::string home, ScriptNewDirectory("home"));
    RETURN_IF_ERROR(
        ScriptWriteFile(absl::StrCat(home, "/MODULE.bazel"), module_text));
    std::string top = absl::StrCat(
        home, "/.cache/bazel-repo-cache/content_addressable/sha256");
    for (const std::string &hash : {pinned_, other_}) {
      RETURN_IF_ERROR(
          ScriptWriteFile(absl::StrCat(top, "/", hash, "/file"), "x"));
    }
    std::vector<std::pair<std::string, std::string>> environment = {
        {"HOME", home}, {"PATH", RequiredVariable("PATH")}};
    ASSIGN_OR_RETURN(ScriptOutcome outcome,
                     RunScript("/bin/bash", {"-e", "-c", script},
                               {.capture = ScriptCapture::kOutput,
                                .stdin_file = {},
                                .directory = home,
                                .environment = environment,
                                .replace_environment = true}));
    Result result = {.exit_code = outcome.exit_code};
    for (const std::string &hash : {pinned_, other_}) {
      ASSIGN_OR_RETURN(std::vector<std::string> names,
                       ListDirectory(absl::StrCat(top, "/", hash)));
      if (!names.empty()) result.left.push_back(hash);
    }
    RemoveAll(home);
    return result;
  }

  std::string pinned_ = std::string(64, 'd');
  std::string other_ = std::string(64, 'e');
};

TEST_F(DropStepTest, RemovesThePinnedArchiveAndNothingElse) {
  ASSERT_OK_AND_ASSIGN(Result result, Run(kModuleShape, Script()));
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_THAT(result.left, ElementsAre(other_));
}

TEST_F(DropStepTest, FailsAndRemovesNothingWithoutAPin) {
  std::string unpinned =
      Edited(kModuleShape,
             {.old_text = absl::StrCat("    sha256 = \"", pinned_, "\",\n"),
              .new_text = ""});
  ASSERT_OK_AND_ASSIGN(Result result, Run(unpinned, Script()));
  EXPECT_NE(result.exit_code, 0);
  EXPECT_THAT(result.left, ElementsAre(pinned_, other_));
}

TEST_F(DropStepTest, FailsAndRemovesNothingWithABrokenPattern) {
  std::string broken =
      Edited(Script(), {.old_text = "sha256 = ", .new_text = "sha257 = "});
  ASSERT_OK_AND_ASSIGN(Result result, Run(kModuleShape, broken));
  EXPECT_NE(result.exit_code, 0);
  EXPECT_THAT(result.left, ElementsAre(pinned_, other_));
}

}  // namespace
}  // namespace dcfs
