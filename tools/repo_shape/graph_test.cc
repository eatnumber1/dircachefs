// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the checks that read the build graph of the tests, TEST_GRAPH, over the
// files that ALL_FILES names, and those of bedrock that BEDROCK_FILES names.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/repo_shape/checks.h"
#include "tools/repo_shape/graph_checks.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/rule_tree.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::Each;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::Not;

// The files of ALL_FILES, with the content of those that the test has, and the
// matchers of bedrock's lint, which a rule may name, and the shared rules.
absl::StatusOr<SourceTree> TreeOfThisRepository() {
  ASSIGN_OR_RETURN(std::string manifest,
                   ReadTextFile(RequiredVariable("ALL_FILES")));
  std::vector<std::string> paths =
      absl::StrSplit(manifest, '\n', absl::SkipEmpty());
  ASSIGN_OR_RETURN(std::string bedrock,
                   ReadTextFile(RequiredVariable("BEDROCK_FILES")));
  for (std::string_view path :
       absl::StrSplit(bedrock, '\n', absl::SkipEmpty())) {
    if (path.starts_with("tools/style_matchers/")) paths.emplace_back(path);
  }
  ASSIGN_OR_RETURN(std::string shared,
                   ReadTextFile(RequiredVariable("SHARED_RULES")));
  for (std::string_view path :
       absl::StrSplit(shared, '\n', absl::SkipEmpty())) {
    paths.emplace_back(path);
  }
  return ReadSourceTree(".", paths);
}

TEST(RepoShape, EveryCheckOfTheTestGraphHolds) {
  ASSERT_OK_AND_ASSIGN(SourceTree tree, TreeOfThisRepository());
  ASSERT_OK_AND_ASSIGN(std::string xml,
                       ReadTextFile(RequiredVariable("TEST_GRAPH")));
  TestGraph graph = ReadGuestGraph(xml);
  EXPECT_THAT(graph, Contains(Key("//tools/repo_shape:graph_test")));
  // The kernel layer that no host test links: under another name, the check
  // would pass them all.
  EXPECT_TRUE(tree.IsFile("dcfs/main.cc"));
  for (const CheckResult &check : TestGraphChecks(tree, graph)) {
    EXPECT_EQ(Report(check.refusals), "") << check.name;
  }
}

// The check passes over a file whose content the test does not have, so this
// fails when the rule files are there by name only.
TEST(RepoShape, TheRuleFilesNameTestsThatAnEmptyGraphLacks) {
  ASSERT_OK_AND_ASSIGN(SourceTree tree, TreeOfThisRepository());
  std::vector<std::string> texts;
  for (const CheckResult &check : TestGraphChecks(tree, /*graph=*/{})) {
    if (check.name == "mechanized_labels") {
      texts = TextsOfRealRules(check.refusals);
    }
  }
  EXPECT_THAT(texts, Not(IsEmpty()));
  EXPECT_THAT(texts, Each(HasSubstr("which is no test of //tools:test_graph")));
}

}  // namespace
}  // namespace dcfs
