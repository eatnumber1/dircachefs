// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The style checks over all of our C++: a finding of the style lint
// (style_checks.bzl) that no list has fails, and so does a listed one that is
// gone, so that the lists only shrink (tools/style/verdict.h).
//
// Arguments: the lists, .clang-tidy, the matcher files, and of each package
// what its style_findings gives: the lint's outputs, the sources, and
// `*.expected.txt`, the files that every C++ target needs analysed.
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/style/query_files.h"
#include "tools/style/test_arguments.h"
#include "tools/style/verdict.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;
using ::testing::Not;

constexpr std::array<std::string_view, 2> kOutputs = {".tidy.txt",
                                                      ".parse.txt"};

absl::StatusOr<StyleLists> ReadLists() {
  StyleLists lists;
  ASSIGN_OR_RETURN(lists.allowlist, ArgumentText("/style_checks_allow.txt"));
  ASSIGN_OR_RETURN(lists.thin_allowlist,
                   ArgumentText("/thin_syscall_twin_sites.txt"));
  ASSIGN_OR_RETURN(lists.walk_allowlist,
                   ArgumentText("/unordered_walk_sites.txt"));
  ASSIGN_OR_RETURN(lists.tidy_config, ArgumentText(".clang-tidy"));
  ASSIGN_OR_RETURN(lists.macros, ArgumentText("/approved_macros.txt"));
  return lists;
}

struct Tree {
  StyleLists lists;
  Sources sources;
  LintFindings found;
};

absl::StatusOr<Tree> ReadTree() {
  static constexpr std::array<std::string_view, 2> kSources = {".cc", ".h"};
  Tree tree;
  ASSIGN_OR_RETURN(tree.lists, ReadLists());
  ASSIGN_OR_RETURN(tree.sources, ArgumentTexts(kSources));
  ASSIGN_OR_RETURN(tree.found,
                   ReadLintFindings(ArgumentsWithSuffix(kOutputs),
                                    tree.lists.macros, tree.sources));
  return tree;
}

// Read once: the outputs are thousands of files.
const absl::StatusOr<Tree> &OurTree() {
  static const absl::NoDestructor<absl::StatusOr<Tree>> kTree(ReadTree());
  return *kTree;
}

TEST(StyleChecksTest, NoNewFindingAndNoStaleLine) {
  ASSERT_OK_AND_ASSIGN(const Tree &tree, OurTree());
  ASSERT_THAT(tree.found.findings, Not(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(StyleVerdict verdict,
                       JudgeTree(tree.found, tree.lists, tree.sources));
  absl::PrintF("%s\n", absl::StrJoin(verdict.report, "\n"));
  EXPECT_THAT(verdict.problems, IsEmpty())
      << absl::StrJoin(verdict.problems, "\n");
}

TEST(StyleChecksTest, EveryTargetIsAnalysed) {
  static constexpr std::array<std::string_view, 1> kExpected = {
      ".expected.txt"};
  absl::btree_map<std::string, std::string> texts;
  ASSERT_OK_AND_ASSIGN(texts, ArgumentTexts(kExpected));
  std::string expected;
  for (const auto &[path, text] : texts) {
    absl::StrAppend(&expected, text);
  }
  ASSERT_THAT(expected, Not(IsEmpty()));
  std::vector<std::string> problems =
      UnanalysedProblems(expected, ArgumentsWithSuffix(kOutputs));
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

TEST(StyleChecksTest, TheTwinMatcherListsWhatTheBackingLayerCalls) {
  ASSERT_OK_AND_ASSIGN(const Tree &tree, OurTree());
  ASSERT_OK_AND_ASSIGN(std::string query,
                       ArgumentText("/thin_syscall_twin.query"));
  std::vector<std::string> problems =
      TwinListProblems(query, tree.found.findings);
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

TEST(StyleChecksTest, TheRawCallMatcherHasTheNamesOfItsList) {
  ASSERT_OK_AND_ASSIGN(std::string query, ArgumentText("/raw_syscall.query"));
  ASSERT_OK_AND_ASSIGN(std::string names,
                       ArgumentText("/raw_syscalls_names.txt"));
  std::vector<std::string> problems = RawNameProblems(query, names);
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

}  // namespace
}  // namespace dcfs

// The standard library throws only on allocation failure, which this test does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  ::testing::InitGoogleTest(&argc, argv);
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  dcfs::SetTestArguments({argv_span.begin() + 1, argv_span.end()});
  return RUN_ALL_TESTS();
}
