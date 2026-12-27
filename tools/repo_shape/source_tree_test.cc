// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/source_tree.h"

#include <optional>
#include <string>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/rule_tree.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::IsEmpty;
using ::testing::Optional;

TEST(SourceTree, KnowsItsFilesAndDirectories) {
  SourceTree tree({{"a/b/c.txt", "text\n"}, {"a/d.log", std::nullopt}});
  EXPECT_TRUE(tree.IsFile("a/d.log"));
  EXPECT_FALSE(tree.IsFile("a/b"));
  EXPECT_TRUE(tree.IsDirectory("a/b"));
  EXPECT_FALSE(tree.IsDirectory("a/b/c"));
  EXPECT_FALSE(tree.IsDirectory("a/d.log"));
}

TEST(SourceTree, HasNoTextForAFileThatIsNotUtf8) {
  SourceTree tree({{"a", "text\n"}, {"b", "\xff"}, {"c", std::nullopt}});
  EXPECT_THAT(tree.Text("a"), Optional(Eq("text\n")));
  EXPECT_THAT(tree.Text("b"), Eq(std::nullopt));
  EXPECT_THAT(tree.Text("c"), Eq(std::nullopt));
  EXPECT_THAT(tree.Text("d"), Eq(std::nullopt));
}

TEST(ReadSourceTree, ReadsTheFilesThatAreThere) {
  std::string root = testing::TempDir();
  ASSERT_THAT(WriteTextFile(absl::StrCat(root, "/a.txt"), "text\n"),
              absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(SourceTree tree,
                       ReadSourceTree(root, {"a.txt", "gone.txt"}));
  EXPECT_THAT(tree.Text("a.txt"), Optional(Eq("text\n")));
  EXPECT_TRUE(tree.IsFile("gone.txt"));
  EXPECT_THAT(tree.Text("gone.txt"), Eq(std::nullopt));
}

TEST(TextLines, LeavesOutTheEmptyLineAtTheEnd) {
  EXPECT_THAT(TextLines("a\n\nb\n"), ElementsAre("a", "", "b"));
  EXPECT_THAT(TextLines("a"), ElementsAre("a"));
  EXPECT_THAT(TextLines(""), IsEmpty());
  EXPECT_THAT(TextLines(std::string_view()), IsEmpty());
}

TEST(NearestPackage, IsTheOneThatHoldsTheFile) {
  SourceTree tree({{"a/BUILD.bazel", ""}, {"a/b/c.cc", ""}});
  EXPECT_THAT(NearestPackage(tree, "a/b/c.cc"), Optional(Eq("a")));
  EXPECT_THAT(NearestPackage(tree, "a/BUILD.bazel"), Optional(Eq("a")));
  EXPECT_EQ(NearestPackage(tree, "d.cc"), std::nullopt);
  EXPECT_THAT(NearestPackage(SourceTree({{"BUILD.bazel", ""}}), "a/d.cc"),
              Optional(Eq("")));
}

TEST(BaseName, IsTheLastComponent) {
  EXPECT_EQ(BaseName("a/b.txt"), "b.txt");
  EXPECT_EQ(BaseName("b.txt"), "b.txt");
}

TEST(WithoutNestedModules, KeepsTheRootAndDropsWhatIsBelowAModule) {
  SourceTree tree({{"MODULE.bazel", ""},
                   {"a/MODULE.bazel", ""},
                   {"a/b/c.bin", std::nullopt},
                   {"a.bin", std::nullopt},
                   {"ab/MODULE.bazel.md", ""}},
                  {"a.bin", "a/b/c.bin"});
  SourceTree root = WithoutNestedModules(tree);
  EXPECT_EQ(root.files(), (SourceTree::Files{{"MODULE.bazel", ""},
                                             {"a.bin", std::nullopt},
                                             {"ab/MODULE.bazel.md", ""}}));
  EXPECT_THAT(root.binaries(), ElementsAre("a.bin"));
}

}  // namespace
}  // namespace dcfs
