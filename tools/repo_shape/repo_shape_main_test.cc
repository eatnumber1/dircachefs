// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program itself, $REPO_SHAPE. What its checks do is in their own tests.
// No proof, and none tried: the test starts a program, and crux-llvm starts no
// process.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/test_repository.h"
#include "tools/repo_shape/clean_tree_testonly.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

absl::StatusOr<ScriptOutcome> RunIn(std::string_view directory) {
  // These trees have no shared rules: the list of them is empty.
  ASSIGN_OR_RETURN(std::string scratch, ScriptNewDirectory("shared"));
  std::string shared = absl::StrCat(scratch, "/rules.txt");
  RETURN_IF_ERROR(ScriptWriteFile(shared, ""));
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKSPACE_DIRECTORY", std::string(directory)},
      {"SHARED_RULES", shared}};
  return RunScript(ScriptPathFromEnv("REPO_SHAPE"), {},
                   {.environment = environment});
}

TEST(RepoShapeMain, PassesACheckoutWithoutProblems) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("good"));
  ASSERT_THAT(repository.Commit(CleanTree()), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(repository.path()));
  EXPECT_THAT(outcome.output, IsEmpty());
  EXPECT_EQ(outcome.exit_code, 0);
}

TEST(RepoShapeMain, PrintsTheProblemsOfEachKindOfCheck) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("bad"));
  absl::btree_map<std::string, std::string> files = CleanTree();
  files["dcfs/a.h"] = "DcfsThing f();\n";
  files["blob/a.bin"] = std::string("\0", 1);
  files["docs/a.md"] = "* a\n";
  ASSERT_THAT(repository.Commit(files), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(repository.path()));
  EXPECT_THAT(outcome.output, HasSubstr("dcfs/a.h:1: has a name that "));
  EXPECT_THAT(outcome.output, HasSubstr("blob/a.bin: is a binary file"));
  EXPECT_THAT(outcome.output, HasSubstr("docs/a.md:1: "));
  EXPECT_EQ(outcome.exit_code, 1);
}

TEST(RepoShapeMain, LetsPassWhatTheListOfExceptionsHas) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("excepted"));
  absl::btree_map<std::string, std::string> files = CleanTree();
  files["docs/a.md"] = "* a\n";
  files["source_checks.txt"] =
      "# shrink-only: bar-count\ndocs/a.md | old | markdown_form | 1\n";
  ASSERT_THAT(repository.Commit(files), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(repository.path()));
  EXPECT_THAT(outcome.output, IsEmpty());
  EXPECT_EQ(outcome.exit_code, 0);
}

TEST(RepoShapeMain, HasNoVerdictWithAListOfExceptionsItCannotRead) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("misread"));
  absl::btree_map<std::string, std::string> files = CleanTree();
  files["source_checks.txt"] = "# shrink-only: bar-count\ndocs/a.md | old\n";
  ASSERT_THAT(repository.Commit(files), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(repository.path()));
  EXPECT_THAT(outcome.output, HasSubstr("source_checks.txt: line 2 "));
  EXPECT_EQ(outcome.exit_code, 2);
}

// As //tools:all_files_manifest does, while the shared checks do read them.
TEST(RepoShapeMain, LeavesOutANestedModuleWhereTheDeclaredFilesDo) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("nested"));
  absl::btree_map<std::string, std::string> files = CleanTree();
  files["MODULE.bazel"] = "";
  files["test/nested/MODULE.bazel"] = "";
  files["test/nested/BUILD.bazel"] = "# @alpine_qemu\n";
  files["test/nested/a.md"] = "* a\n";
  files["test/nested_not/BUILD.bazel"] = "# @alpine_qemu\n";
  ASSERT_THAT(repository.Commit(files), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(repository.path()));
  EXPECT_THAT(outcome.output, HasSubstr("test/nested_not/BUILD.bazel:1: "));
  EXPECT_THAT(outcome.output,
              Not(HasSubstr("test/nested/BUILD.bazel:1: names an Alpine")));
  EXPECT_THAT(outcome.output, HasSubstr("test/nested/a.md:1: "));
}

TEST(RepoShapeMain, HasNoVerdictWithoutACheckout) {
  for (std::string_view directory : {"", "/nonesuch"}) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(directory));
    EXPECT_THAT(outcome.output, HasSubstr("repo_shape: "));
    EXPECT_EQ(outcome.exit_code, 2);
  }
}

TEST(RepoShapeMain, HasNoVerdictWithoutTheSharedRules) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("unlisted"));
  ASSERT_THAT(repository.Commit(CleanTree()), IsOk());
  for (std::string_view listing : {"", "/nonesuch"}) {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"BUILD_WORKSPACE_DIRECTORY", std::string(repository.path())},
        {"SHARED_RULES", std::string(listing)}};
    ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                         RunScript(ScriptPathFromEnv("REPO_SHAPE"), {},
                                   {.environment = environment}));
    EXPECT_THAT(outcome.output, HasSubstr("repo_shape: "));
    EXPECT_EQ(outcome.exit_code, 2);
  }
}

}  // namespace
}  // namespace dcfs
