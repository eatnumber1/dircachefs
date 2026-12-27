// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// //tools:tree_checks names every test that judges the whole tree. MATCHING
// is the genquery :tree_check_candidates (the criterion beside TREE_CHECKS in
// tools/BUILD.bazel), SUITE the labels of TREE_CHECKS, which the suite is made
// from. A new test of that kind fails here until it is listed.
//
// The second criterion reads the build graph, where no name can hide:
// TREE_TEST_INPUTS is the graph :test_graph, and a test whose srcs and
// data reach the source files of three or more packages (tools/tree_checks.h)
// is in the suite or has a row, with a reason, in WIDE_LIST
// (tools/tree_wide_tests.txt).
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "tools/tree_checks.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;

std::vector<std::string> Lines(const std::string &variable) {
  std::string path = RequiredVariable(variable);
  absl::StatusOr<std::string> contents = ReadFileToString(path);
  EXPECT_TRUE(contents.ok())
      << "cannot read " << path << ": " << contents.status();
  return absl::StrSplit(contents.value_or(""), '\n', absl::SkipEmpty());
}

std::string Contents(const std::string &variable) {
  std::string path = RequiredVariable(variable);
  absl::StatusOr<std::string> contents = ReadFileToString(path);
  EXPECT_TRUE(contents.ok())
      << "cannot read " << path << ": " << contents.status();
  return contents.value_or("");
}

TEST(TreeChecks, TheSuiteIsEveryWholeTreeTest) {
  std::vector<std::string> matching = Lines("MATCHING");
  std::vector<std::string> suite = Lines("SUITE");
  // A test of the suite that reaches the line's packages is a whole-tree test
  // whatever its inputs are named.
  absl::btree_set<std::string> wide =
      TreeWideTests(ReadTreeInputs(Contents("TREE_TEST_INPUTS")));
  size_t named = matching.size();
  for (const std::string &label : suite) {
    if (wide.contains(label) && !absl::c_linear_search(matching, label)) {
      matching.push_back(label);
    }
  }
  std::vector<Refusal> problems = CheckTreeChecksList(matching, suite);
  EXPECT_THAT(problems, IsEmpty()) << Report(problems);
  EXPECT_GT(named, 10u);
}

// The graph's XML names the checkout: generator_location is the absolute
// path of a BUILD file with the line of the macro call. The build cuts it to
// the file's name and the line, and drops each rule's location, so that this
// test's input is the same in every lane and its pass a cache hit in each.
TEST(TreeChecks, TheInputsDoNotNameTheCheckout) {
  std::string xml = Contents("TREE_TEST_INPUTS");
  // The graph keeps generator_location's file name and line, with no
  // directory: a value with a `/` has the checkout's path in it.
  for (std::string_view raw : absl::StrSplit(xml, '\n')) {
    if (!absl::StrContains(raw, "name=\"generator_location\"")) continue;
    constexpr std::string_view kValue = "value=\"";
    size_t at = raw.find(kValue);
    ASSERT_NE(at, std::string_view::npos) << raw;
    std::string_view value = raw.substr(at + kValue.size());
    value = value.substr(0, value.find('"'));
    ASSERT_EQ(value.find('/'), std::string_view::npos)
        << "the graph's XML names the checkout (generator_location " << value
        << "); fix: the genrule that writes test_graph in tools/BUILD.bazel "
           "(GRAPH_WITHOUT_CHECKOUT) must cut the directory of each one";
  }
  // By position: a failed matcher would print the whole file.
  EXPECT_EQ(xml.find(" location=\""), std::string::npos)
      << "the graph's XML names the checkout (a rule's location); fix: the "
         "genrule that writes test_graph in tools/BUILD.bazel must strip "
         "each rule's location";
}

TEST(TreeChecks, ATestOfThreePackagesIsInTheSuiteOrListedWithAReason) {
  TreeInputs tree = ReadTreeInputs(Contents("TREE_TEST_INPUTS"));
  std::vector<Refusal> problems;
  absl::btree_map<std::string, std::string> listed =
      ReadTreeWideList(Contents("WIDE_LIST"), &problems);
  absl::c_copy(CheckTreeWideTests(tree, Lines("SUITE"), listed),
               std::back_inserter(problems));
  EXPECT_THAT(problems, IsEmpty()) << Report(problems);
  // The tree is read: its tests are in the graph, and so are the wide ones.
  EXPECT_GT(TestsReaching(tree).size(), 1000u);
  EXPECT_GT(TreeWideTests(tree).size(), 10u);
}

}  // namespace
}  // namespace dcfs
