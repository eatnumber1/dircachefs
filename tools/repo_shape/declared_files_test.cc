// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the checks of the repository's shape over its files, which are the data
// of this test, so that Bazel caches the result and an executor can run it.
// ALL_FILES names the list of them.
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/carried_copies.h"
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
using ::testing::StartsWith;
using ::testing::UnorderedElementsAre;

TEST(RepoShape, EveryCheckOfTheDeclaredFilesHolds) {
  ASSERT_OK_AND_ASSIGN(std::string manifest,
                       ReadTextFile(RequiredVariable("ALL_FILES")));
  std::vector<std::string> paths =
      absl::StrSplit(manifest, '\n', absl::SkipEmpty());
  ASSERT_THAT(paths, Not(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(std::string shared,
                       ReadTextFile(RequiredVariable("SHARED_RULES")));
  for (std::string_view path :
       absl::StrSplit(shared, '\n', absl::SkipEmpty())) {
    paths.emplace_back(path);
  }
  ASSERT_OK_AND_ASSIGN(SourceTree tree, ReadSourceTree(".", paths));
  ASSERT_TRUE(tree.IsFile("docs/rules/style/test-first.md"));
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

// What the survey of docs/plan/notes/llvm-from-source-2026-10-24.md found.
TEST(RepoShape, TheLibrariesListHasTheSecondCopies) {
  constexpr std::string_view kList = "tools/repo_shape_libraries.txt";
  ASSERT_OK_AND_ASSIGN(SourceTree tree,
                       ReadSourceTree(".", {std::string(kList)}));
  absl::btree_map<std::string, std::vector<std::string>> rows;
  for (const std::vector<std::string> &row : TableRows(tree, kList)) {
    rows[row[1]].push_back(absl::StrCat(row[0], " ", row[2]));
  }
  EXPECT_THAT(rows["c++-stdlib"],
              UnorderedElementsAre("toolchain:llvm-project linked",
                                   "toolchain-deb:gcc-12 outside"));
  EXPECT_THAT(rows["unwinder"],
              UnorderedElementsAre(StartsWith("toolchain:llvm-project "),
                                   StartsWith("toolchain-deb:gcc-12 ")));
  EXPECT_THAT(rows["zlib"],
              UnorderedElementsAre(StartsWith("module:zlib "),
                                   StartsWith("repository:tcl "),
                                   StartsWith("toolchain-deb:zlib ")));
  EXPECT_THAT(rows["sqlite"],
              UnorderedElementsAre(StartsWith("module:sqlite3 "),
                                   StartsWith("repository:sqlite_src ")));
  // Support is linked into a guest test, so the rule holds for LLVM; the
  // prebuilt tools stay outside.
  EXPECT_THAT(rows["llvm-clang"],
              UnorderedElementsAre("repository:llvm-raw linked",
                                   "toolchain:llvm-project outside"));
  EXPECT_THAT(rows["-"], IsSupersetOf({"repository:llvm-project outside",
                                       "repository:llvm_zlib outside",
                                       "repository:llvm_zstd outside",
                                       "repository:pfm outside"}));
}

}  // namespace
}  // namespace dcfs
