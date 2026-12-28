// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program itself, $REPO_SHAPE. What its checks do is in their own tests.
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

TEST(RepoShapeMain, PrintsTheProblemsOfBothKindsOfCheck) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("bad"));
  absl::btree_map<std::string, std::string> files = CleanTree();
  files["docs/a.md"] = "* a\n";
  files["tools/a.sh"] = "true\n";
  ASSERT_THAT(repository.Commit(files), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(repository.path()));
  EXPECT_THAT(outcome.output, HasSubstr("docs/a.md: has 1 Markdown form"));
  EXPECT_THAT(outcome.output, HasSubstr("tools/a.sh: is a new shell file"));
  EXPECT_EQ(outcome.exit_code, 1);
}

// As //tools:all_files_manifest does, while the checks that read every file
// that git tracks do read them.
TEST(RepoShapeMain, LeavesOutANestedModuleWhereTheDeclaredFilesDo) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("nested"));
  absl::btree_map<std::string, std::string> files = CleanTree();
  files["MODULE.bazel"] = "";
  files["test/nested/MODULE.bazel"] = "";
  files["test/nested/a.md"] = "* a\n";
  files["test/nested/a.sh"] = "true\n";
  files["test/nested_not/a.md"] = "* a\n";
  ASSERT_THAT(repository.Commit(files), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(repository.path()));
  EXPECT_THAT(outcome.output, HasSubstr("test/nested_not/a.md: "));
  EXPECT_THAT(outcome.output, Not(HasSubstr("test/nested/a.md: ")));
  EXPECT_THAT(outcome.output, HasSubstr("test/nested/a.sh: "));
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
  // No list, one that is not there, and one that names a directory.
  ASSERT_OK_AND_ASSIGN(std::string scratch, ScriptNewDirectory("shared"));
  std::string unreadable = absl::StrCat(scratch, "/rules.txt");
  ASSERT_THAT(ScriptWriteFile(unreadable, ".\n"), IsOk());
  for (const std::string &listing :
       std::vector<std::string>{"", "/nonesuch", unreadable}) {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"BUILD_WORKSPACE_DIRECTORY", std::string(repository.path())},
        {"SHARED_RULES", listing}};
    ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                         RunScript(ScriptPathFromEnv("REPO_SHAPE"), {},
                                   {.environment = environment}));
    EXPECT_THAT(outcome.output, HasSubstr("repo_shape: "));
    EXPECT_EQ(outcome.exit_code, 2);
  }
}

}  // namespace
}  // namespace dcfs
