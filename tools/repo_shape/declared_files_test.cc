// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the checks of the repository's shape over its files, which are the data
// of this test, so that Bazel caches the result and an executor can run it.
// ALL_FILES names the list of them.
#include <string>
#include <vector>

#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/refusal.h"
#include "tools/repo_shape/checks.h"
#include "tools/repo_shape/list_checks.h"
#include "tools/repo_shape/model_checks.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/rule_tree.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::Not;
using ::testing::Optional;

TEST(RepoShape, EveryCheckOfTheDeclaredFilesHolds) {
  ASSERT_OK_AND_ASSIGN(std::string manifest,
                       ReadTextFile(RequiredVariable("ALL_FILES")));
  std::vector<std::string> paths =
      absl::StrSplit(manifest, '\n', absl::SkipEmpty());
  ASSERT_THAT(paths, Not(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(SourceTree tree, ReadSourceTree(".", paths));
  for (const CheckResult &check : DeclaredFileChecks(tree)) {
    EXPECT_EQ(Report(check.refusals), "") << check.name;
  }
}

// A name whose file is gone would hide a list that comes back under it.
TEST(RepoShape, EveryFileWithoutACommentIsThere) {
  ASSERT_OK_AND_ASSIGN(std::string manifest,
                       ReadTextFile(RequiredVariable("ALL_FILES")));
  std::vector<std::string> paths =
      absl::StrSplit(manifest, '\n', absl::SkipEmpty());
  EXPECT_THAT(paths, IsSupersetOf(FilesWithoutComment()));
}

TEST(RepoShape, TheModelsListHasTheProtocol) {
  ASSERT_OK_AND_ASSIGN(SourceTree tree,
                       ReadSourceTree(".", {std::string(kModelsList)}));
  EXPECT_THAT(tree.Text(kModelsList), Optional(HasSubstr("\ndcfs_protocol |")));
}

}  // namespace
}  // namespace dcfs
