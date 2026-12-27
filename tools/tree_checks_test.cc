// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The completeness check of tools/tree_checks.h over fixture lists.
#include "tools/tree_checks.h"

#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

TEST(CheckTreeChecksList, ACompleteSuiteIsClean) {
  EXPECT_THAT(CheckTreeChecksList({"//tools:a_test", "//tools:b_test"},
                                  {"//tools:b_test", "//tools:a_test"}),
              IsEmpty());
}

TEST(CheckTreeChecksList, ATreeWideTestMissingFromTheSuiteIsNamed) {
  EXPECT_THAT(
      TextsOfRealRules(CheckTreeChecksList(
          {"//tools:a_test", "//dcfs:new_users_test"}, {"//tools:a_test"})),
      ElementsAre(
          "test //dcfs:new_users_test judges the whole tree and is not in "
          "TREE_CHECKS (tools/BUILD.bazel), so //tools:tree_checks skips it; "
          "fix: add //dcfs:new_users_test to TREE_CHECKS in "
          "tools/BUILD.bazel; see tools/BUILD.bazel"));
}

TEST(CheckTreeChecksList, ASuiteEntryThatDoesNotMatchIsNamed) {
  EXPECT_THAT(
      TextsOfRealRules(CheckTreeChecksList(
          {"//tools:a_test"}, {"//tools:a_test", "//tools:unit_test"})),
      ElementsAre(
          "TREE_CHECKS lists //tools:unit_test, which does not meet the "
          "criterion (it reads no genquery and no tree-wide filegroup, or is "
          "no test of the tree); fix: remove //tools:unit_test from "
          "TREE_CHECKS in tools/BUILD.bazel; see "
          "tools/BUILD.bazel"));
}

TEST(CheckTreeChecksList, AnEntryNamedTwiceIsNamed) {
  EXPECT_THAT(
      TextsOfRealRules(CheckTreeChecksList(
          {"//tools:a_test"}, {"//tools:a_test", "//tools:a_test"})),
      ElementsAre("TREE_CHECKS lists //tools:a_test twice; fix: remove one of "
                  "the two entries from TREE_CHECKS in tools/BUILD.bazel; see "
                  "tools/BUILD.bazel"));
}

TEST(CheckTreeChecksList, AnEmptyTreeAndSuiteAreClean) {
  EXPECT_THAT(CheckTreeChecksList({}, {}), IsEmpty());
}

// The XML of a rule of //tools:tree_test_inputs: `lists` is attribute name to
// the labels it holds.
std::string RuleXml(
    const std::string &kind, const std::string &name,
    const absl::btree_map<std::string, std::vector<std::string>> &lists) {
  std::string xml = absl::StrCat(R"(<rule class=")", kind,
                                 R"(" location="/x/BUILD" name=")", name, R"(">
<string name="name" value="x"/>
)");
  for (const auto &[attribute, labels] : lists) {
    absl::StrAppend(&xml, R"(<list name=")", attribute, "\">\n");
    for (const std::string &label : labels) {
      absl::StrAppend(&xml, R"(<label value=")", label, "\"/>\n");
    }
    absl::StrAppend(&xml, "</list>\n");
  }
  return absl::StrCat(xml, "</rule>\n");
}

std::string SourceXml(const std::string &name) {
  return absl::StrCat(R"(<source-file location="/x/f" name=")", name,
                      R"(">
<visibility-label name="//visibility:public"/>
</source-file>
)");
}

// Four packages of files, two filegroups that chain them, and a test of
// `kind` that holds `data`.
std::string Tree(const std::string &test, const std::string &kind,
                 const std::vector<std::string> &data,
                 const std::string &extra = "") {
  return absl::StrCat(
      SourceXml("//a:f"), SourceXml("//b:f"), SourceXml("//c:f"),
      SourceXml("//d:f"), SourceXml("//:root_file"),
      RuleXml("filegroup", "//a:inner", {{"srcs", {"//a:f", "//b:f"}}}),
      RuleXml("filegroup", "//a:outer",
              {{"srcs", {"//a:inner"}}, {"data", {"//c:f"}}}),
      extra, RuleXml(kind, test, {{"data", data}}));
}

TEST(ReachedPackages, AFilegroupChainCountsEveryFileItReaches) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:chain_test", "py_test", {"//a:outer"}));
  EXPECT_THAT(ReachedPackages(tree, "//t:chain_test"),
              UnorderedElementsAre("//a", "//b", "//c"));
}

TEST(ReachedPackages, ASourceFileOfTheRootPackageIsPackageRoot) {
  TreeInputs tree = ReadTreeInputs(
      Tree("//t:root_test", "py_test", {"//:root_file", "//a:f"}));
  EXPECT_THAT(ReachedPackages(tree, "//t:root_test"),
              UnorderedElementsAre("//", "//a"));
}

TEST(ReachedPackages, AFileOfAnotherRepositoryIsNotCounted) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:ext_test", "py_test", {"@other//x:f", "//a:f"}));
  EXPECT_THAT(ReachedPackages(tree, "//t:ext_test"),
              UnorderedElementsAre("//a"));
}

TEST(ReachedPackages, ADepsEntryIsCodeAndDoesNotCount) {
  std::string library =
      RuleXml("cc_library", "//d:lib", {{"srcs", {"//d:f", "//c:f"}}});
  TreeInputs tree = ReadTreeInputs(absl::StrCat(
      Tree("//t:code_test", "cc_test", {"//a:f"}, library),
      // The test links the library and (artificially) lists a file in deps.
      RuleXml("cc_test", "//t:linking_test",
              {{"deps", {"//d:lib", "//b:f"}}, {"srcs", {"//a:f"}}})));
  EXPECT_THAT(ReachedPackages(tree, "//t:linking_test"),
              UnorderedElementsAre("//a"));
}

TEST(ReachedPackages, AChainThroughAGenruleDoesNotCount) {
  std::string genrule = RuleXml("genrule", "//t:collected",
                                {{"srcs", {"//a:f", "//b:f", "//c:f"}}});
  TreeInputs tree = ReadTreeInputs(
      Tree("//t:gen_test", "py_test", {"//t:collected", "//d:f"}, genrule));
  EXPECT_THAT(ReachedPackages(tree, "//t:gen_test"),
              UnorderedElementsAre("//d"));
}

TEST(ReachedPackages, AnAliasOfAFilegroupIsFollowed) {
  std::string alias =
      "<rule class=\"alias\" name=\"//t:w\">\n"
      "<label name=\"actual\" value=\"//a:outer\"/>\n</rule>\n";
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:alias_test", "py_test", {"//t:w"}, alias));
  EXPECT_THAT(ReachedPackages(tree, "//t:alias_test"),
              UnorderedElementsAre("//a", "//b", "//c"));
}

TEST(ReachedPackages, TheDataOfALinkedLibraryCountsAndItsSourcesDoNot) {
  // The test links //t:lib, by an alias, which links //t:inner_lib.
  std::string libraries = absl::StrCat(
      "<rule class=\"alias\" name=\"//t:lib_alias\">\n"
      "<label name=\"actual\" value=\"//t:lib\"/>\n</rule>\n",
      RuleXml("py_library", "//t:lib",
              {{"data", {"//a:inner"}},
               {"deps", {"//t:inner_lib"}},
               {"srcs", {"//d:f"}}}),
      RuleXml("py_library", "//t:inner_lib", {{"data", {"//c:f"}}}));
  TreeInputs tree = ReadTreeInputs(absl::StrCat(
      Tree("//t:unused_test", "py_test", {}, libraries),
      RuleXml("py_test", "//t:lib_test", {{"deps", {"//t:lib_alias"}}})));
  EXPECT_THAT(ReachedPackages(tree, "//t:lib_test"),
              UnorderedElementsAre("//a", "//b", "//c"));
}

TEST(ReachedPackages, ALibraryHeldAsDataIsNotFollowed) {
  std::string library =
      RuleXml("py_library", "//t:lib", {{"data", {"//a:outer"}}});
  TreeInputs tree = ReadTreeInputs(
      Tree("//t:holder_test", "py_test", {"//t:lib", "//d:f"}, library));
  EXPECT_THAT(ReachedPackages(tree, "//t:holder_test"),
              UnorderedElementsAre("//d"));
}

TEST(ReachedPackages, ABinaryInDepsIsNotFollowed) {
  std::string binary =
      RuleXml("py_binary", "//t:tool", {{"data", {"//a:outer"}}});
  TreeInputs tree = ReadTreeInputs(absl::StrCat(
      Tree("//t:unused_test", "py_test", {}, binary),
      RuleXml("py_test", "//t:bin_test", {{"deps", {"//t:tool"}}})));
  EXPECT_THAT(ReachedPackages(tree, "//t:bin_test"), IsEmpty());
}

TEST(ReachedPackages, ACycleOfFilegroupsEnds) {
  TreeInputs tree = ReadTreeInputs(absl::StrCat(
      SourceXml("//a:f"), SourceXml("//b:f"),
      RuleXml("filegroup", "//a:one", {{"srcs", {"//a:f", "//a:two"}}}),
      RuleXml("filegroup", "//a:two", {{"srcs", {"//b:f", "//a:one"}}}),
      RuleXml("py_test", "//t:loop_test", {{"data", {"//a:one"}}})));
  EXPECT_THAT(ReachedPackages(tree, "//t:loop_test"),
              UnorderedElementsAre("//a", "//b"));
}

TEST(ReachedPackages, ASingleLabelAttributeCounts) {
  TreeInputs tree = ReadTreeInputs(absl::StrCat(
      SourceXml("//a:spec.tla"), SourceXml("//b:spec.cfg"),
      "<rule class=\"_tlc_test\" name=\"//t:model_test\">\n"
      "<label name=\"spec\" value=\"//a:spec.tla\"/>\n"
      "<label name=\"config\" value=\"//b:spec.cfg\"/>\n</rule>\n"));
  EXPECT_THAT(ReachedPackages(tree, "//t:model_test"),
              UnorderedElementsAre("//a", "//b"));
}

TEST(ReadTreeInputs, ARuleLineWithNoNameIsAnUnnamedRule) {
  TreeInputs tree = ReadTreeInputs("<rule class=\"py_test\">\n</rule>\n");
  EXPECT_THAT(tree.rules, UnorderedElementsAre(Pair("", testing::_)));
}

TEST(ReachedPackages, ALabelThatIsNoRuleReachesNothing) {
  EXPECT_THAT(ReachedPackages(ReadTreeInputs(""), "//t:none_test"), IsEmpty());
}

TEST(TreeWideTests, ThreePackagesAreWideTwoAreNot) {
  TreeInputs tree = ReadTreeInputs(absl::StrCat(
      Tree("//t:three_test", "py_test", {"//a:outer"}),
      RuleXml("py_test", "//t:two_test", {{"data", {"//a:inner"}}}),
      RuleXml("py_library", "//t:lib", {{"data", {"//a:outer", "//d:f"}}})));
  EXPECT_THAT(TreeWideTests(tree), UnorderedElementsAre("//t:three_test"));
}

TEST(CheckTreeWideTests, AWideTestInNeitherPlaceIsNamed) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:chain_test", "py_test", {"//a:outer"}));
  EXPECT_THAT(
      TextsOfRealRules(CheckTreeWideTests(tree, {}, {})),
      ElementsAre(
          "test //t:chain_test reaches the source files of 3 packages (//a, "
          "//b, //c) and is not in TREE_CHECKS; fix: if its result depends on "
          "files across the tree, add //t:chain_test to TREE_CHECKS "
          "(tools/BUILD.bazel); if it reads only the files it names, narrow "
          "its srcs and data to fewer than 3 packages; see "
          "tools/BUILD.bazel"));
}

TEST(CheckTreeWideTests, AWideTestInTheSuiteIsClean) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:chain_test", "py_test", {"//a:outer"}));
  EXPECT_THAT(CheckTreeWideTests(tree, {"//t:chain_test"}, {}), IsEmpty());
}

TEST(CheckTreeWideTests, AWideTestOnTheListIsClean) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:chain_test", "py_test", {"//a:outer"}));
  EXPECT_THAT(CheckTreeWideTests(tree, {}, {{"//t:chain_test", "named files"}}),
              IsEmpty());
}

TEST(CheckTreeWideTests, ATestAtTwoPackagesNeedsNoPlace) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:two_test", "py_test", {"//a:inner"}));
  EXPECT_THAT(CheckTreeWideTests(tree, {}, {}), IsEmpty());
}

TEST(CheckTreeWideTests, ARowForATestBelowTheLineIsStale) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:two_test", "py_test", {"//a:inner"}));
  EXPECT_THAT(
      TextsOfRealRules(CheckTreeWideTests(tree, {}, {{"//t:two_test", "why"}})),
      ElementsAre("tools/tree_wide_tests.txt lists //t:two_test, which "
                  "reaches 2 package(s), fewer than 3; fix: remove the row of "
                  "//t:two_test from tools/tree_wide_tests.txt; see "
                  "tools/tree_wide_tests.txt"));
}

TEST(CheckTreeWideTests, ARowForNoTestIsStale) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:chain_test", "py_test", {"//a:outer"}));
  EXPECT_THAT(
      TextsOfRealRules(CheckTreeWideTests(tree, {"//t:chain_test"},
                                          {{"//t:gone_test", "why"}})),
      ElementsAre("tools/tree_wide_tests.txt lists //t:gone_test, which is no "
                  "test of the tree; fix: remove the row of //t:gone_test "
                  "from tools/tree_wide_tests.txt; see "
                  "tools/tree_wide_tests.txt"));
}

TEST(CheckTreeWideTests, ARowForATestInTheSuiteIsStale) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:chain_test", "py_test", {"//a:outer"}));
  EXPECT_THAT(
      TextsOfRealRules(CheckTreeWideTests(tree, {"//t:chain_test"},
                                          {{"//t:chain_test", "why"}})),
      ElementsAre("tools/tree_wide_tests.txt lists //t:chain_test, which is "
                  "in TREE_CHECKS; fix: remove the row of //t:chain_test from "
                  "tools/tree_wide_tests.txt; see "
                  "tools/tree_wide_tests.txt"));
}

TEST(CheckTreeWideTests, AFilegroupIsNotATestWhateverItReaches) {
  TreeInputs tree =
      ReadTreeInputs(Tree("//t:two_test", "py_test", {"//a:inner"}));
  EXPECT_THAT(
      TextsOfRealRules(CheckTreeWideTests(tree, {}, {{"//a:outer", "why"}})),
      ElementsAre("tools/tree_wide_tests.txt lists //a:outer, which is no "
                  "test of the tree; fix: remove the row of //a:outer from "
                  "tools/tree_wide_tests.txt; see "
                  "tools/tree_wide_tests.txt"));
}

TEST(ReadTreeWideList, RowsAreLabelsWithReasonsAndCommentsAreSkipped) {
  std::vector<Refusal> problems;
  absl::btree_map<std::string, std::string> rows = ReadTreeWideList(
      "# header\n# shrink-only: bars:1\n   \n//a:x_test | reads two files\n"
      "//b:y_test|no space | and a bar\n",
      &problems);
  EXPECT_THAT(problems, IsEmpty());
  EXPECT_THAT(rows,
              UnorderedElementsAre(Pair("//a:x_test", "reads two files"),
                                   Pair("//b:y_test", "no space | and a bar")));
}

TEST(ReadTreeWideList, ARowWithoutAReasonAndARowTwiceAreProblems) {
  std::vector<Refusal> problems;
  absl::btree_map<std::string, std::string> rows = ReadTreeWideList(
      "//a:x_test\n//b:y_test | why\n//b:y_test | again\n", &problems);
  EXPECT_THAT(
      TextsOfRealRules(problems),
      ElementsAre("tools/tree_wide_tests.txt: //a:x_test has no reason; fix: "
                  "write `//a:x_test | what it reads instead of the tree`; "
                  "see tools/tree_wide_tests.txt",
                  "tools/tree_wide_tests.txt lists //b:y_test twice; fix: "
                  "remove one of the two rows; see "
                  "tools/tree_wide_tests.txt"));
  EXPECT_THAT(rows, UnorderedElementsAre(Pair("//b:y_test", "why")));
}

}  // namespace
}  // namespace dcfs
