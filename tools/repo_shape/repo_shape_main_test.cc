// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program itself, $REPO_SHAPE. What its checks do is in their own tests.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/test_repository.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// The lists that the checks compare the tree with, all empty.
absl::btree_map<std::string, std::string> EmptyLists() {
  absl::btree_map<std::string, std::string> files;
  for (std::string_view list :
       {"absl_macros",        "comment_blocks",    "errno",
        "filesystem_choices", "first_person",      "fixed_arrays",
        "guest_shell",        "guest_shell_lines", "kernel_citations",
        "kernel_pins",        "line_citations",    "long_lines",
        "markdown_form",      "non_ascii",         "shell_absent_defaults",
        "shell_files",        "shell_shebangs",    "sleeps",
        "split_spans",        "step_numbers",      "unseeded"}) {
    files[absl::StrCat("tools/repo_shape_", list, ".txt")] = "# none\n";
  }
  return files;
}

absl::StatusOr<ScriptOutcome> RunIn(std::string_view directory) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKSPACE_DIRECTORY", std::string(directory)}};
  return RunScript(ScriptPathFromEnv("REPO_SHAPE"), {},
                   {.environment = environment});
}

TEST(RepoShapeMain, PassesACheckoutWithoutProblems) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("good"));
  ASSERT_THAT(repository.Commit(EmptyLists()), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(repository.path()));
  EXPECT_THAT(outcome.output, IsEmpty());
  EXPECT_EQ(outcome.exit_code, 0);
}

TEST(RepoShapeMain, PrintsTheProblemsOfBothKindsOfCheck) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("bad"));
  absl::btree_map<std::string, std::string> files = EmptyLists();
  files["docs/a.md"] = "* a\n";
  files["tools/a.sh"] = "true\n";
  ASSERT_THAT(repository.Commit(files), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(repository.path()));
  EXPECT_THAT(outcome.output, HasSubstr("docs/a.md: has 1 Markdown form"));
  EXPECT_THAT(outcome.output, HasSubstr("tools/a.sh: is a new shell file"));
  EXPECT_EQ(outcome.exit_code, 1);
}

TEST(RepoShapeMain, HasNoVerdictWithoutACheckout) {
  for (std::string_view directory : {"", "/nonesuch"}) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, RunIn(directory));
    EXPECT_THAT(outcome.output, HasSubstr("repo_shape: "));
    EXPECT_EQ(outcome.exit_code, 2);
  }
}

}  // namespace
}  // namespace dcfs
