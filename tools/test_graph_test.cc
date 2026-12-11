// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of the test graph (tools/test_graph.h) over snippets of the XML that
// `bazel query --output=xml` writes.
#include "tools/test_graph.h"

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::test_first {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// A rule as Bazel 9.2.0 writes it: its attributes at eight spaces, a list's
// labels at twelve, and the lines between that the graph does not read.
std::string Rule(const std::string &name, const std::string &generator,
                 const std::string &srcs, const std::string &inputs,
                 bool testonly = false) {
  return absl::StrCat(
      R"(    <rule class="x" location="l:1:1" name=")", name, "\">\n",
      R"(        <string name="name" value="n"/>)", "\n",
      R"(        <list name="visibility">)", "\n",
      R"(            <label value="//visibility:public"/>)", "\n",
      "        </list>\n", R"(        <string name="generator_name" value=")",
      generator, "\"/>\n",
      testonly ? R"(        <boolean name="testonly" value="true"/>)"
               : R"(        <boolean name="testonly" value="false"/>)",
      "\n", R"(        <list name="srcs">)", "\n", srcs, "        </list>\n",
      R"(        <list name="data">)", "\n",
      R"(            <label value="//dcfs:ignored_data"/>)", "\n",
      "        </list>\n", inputs, "    </rule>\n");
}

std::string Label(const std::string &name) {
  return absl::StrCat("            <label value=\"", name, "\"/>\n");
}

std::string Input(const std::string &name) {
  return absl::StrCat("        <rule-input name=\"", name, "\"/>\n");
}

// foo_test is a macro call (qemu_cc_test): the test and its binary
// foo_test_bin, which has the source. lint_test reads the source through a
// filegroup, as the lint-style tests read every source of tools/. other_test
// is in another package under the same macro name.
std::string Xml() {
  return absl::StrCat(
      R"(<?xml version="1.1" encoding="UTF-8" standalone="no"?>)", "\n",
      "<query version=\"2\">\n",
      R"(    <source-file location="x:1:1" name="//dcfs:foo_test.cc">)", "\n",
      R"(        <visibility-label name="//visibility:private"/>)", "\n",
      "    </source-file>\n",
      Rule("//dcfs:foo_test_bin", "foo_test", Label("//dcfs:foo_test.cc"),
           Input("//dcfs:foo_test.cc") + Input("//dcfs:lib"), true),
      Rule("//dcfs:foo_test", "foo_test", Label("//test/qemu:run.sh"),
           Input("//dcfs:foo_test_bin") + Input("//test/qemu:run.sh")),
      Rule("//dcfs:lib", "lib", Label("//dcfs:lib.cc"),
           Input("//dcfs:lib.cc") + Input("//dcfs:fixtures")),
      Rule("//dcfs:fixtures", "fixtures", Label("//dcfs:foo_test.cc"),
           Input("//dcfs:foo_test.cc")),
      Rule("//dcfs:lint_test", "lint_test", Label("//dcfs:lint_test.py"),
           Input("//dcfs:lint_test.py") + Input("//dcfs:fixtures")),
      Rule("//dcfs:user", "user", Label("//dcfs:user.cc"),
           Input("//dcfs:user.cc") + Input("//dcfs:fixtures")),
      Rule("//dcfs:testonly_user", "testonly_user", Label("//dcfs:t.cc"),
           Input("//dcfs:t.cc") + Input("//dcfs:fixtures"), true),
      Rule("//other:foo_test", "foo_test", Label("//other:foo_test.cc"),
           Input("//other:foo_test.cc")),
      Rule("//:root_test", "root_test", Label("//:root_test.py"),
           Input("//:root_test.py")),
      "</query>\n");
}

constexpr char kTests[] =
    "//dcfs:foo_test\n//dcfs:lint_test\n//other:foo_test\n//:root_test\n";

TEST(TestGraphTest, TestsReadingAFileAreThoseWithItAmongTheirInputsInTheEnd) {
  ASSERT_OK_AND_ASSIGN(TestGraph graph, TestGraph::Parse(Xml(), kTests));
  // foo_test through its binary, lint_test through the filegroup.
  EXPECT_THAT(graph.TestsReading({"//dcfs:foo_test.cc"}),
              ElementsAre("//dcfs:foo_test", "//dcfs:lint_test"));
  EXPECT_THAT(graph.TestsReading({"//dcfs:lint_test.py", "//:root_test.py"}),
              ElementsAre("//:root_test", "//dcfs:lint_test"));
  EXPECT_THAT(graph.TestsReading({"//dcfs:unknown.cc"}), IsEmpty());
  EXPECT_THAT(graph.TestsReading({}), IsEmpty());
}

TEST(TestGraphTest, ATestsOwnSourceIsInTheSrcsOfItsMacroCallNotItsData) {
  ASSERT_OK_AND_ASSIGN(TestGraph graph, TestGraph::Parse(Xml(), kTests));
  // foo_test_bin (the macro call's binary) has the file in srcs; lint_test
  // reads it only through the filegroup, and //other:foo_test is another
  // package's call of a macro with the same name.
  EXPECT_THAT(graph.TestsWithSource({"//dcfs:foo_test.cc"}),
              ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(graph.TestsWithSource({"//dcfs:lint_test.py"}),
              ElementsAre("//dcfs:lint_test"));
  EXPECT_THAT(graph.TestsWithSource({"//dcfs:lib.cc"}), IsEmpty());
  EXPECT_THAT(graph.TestsWithSource({"//dcfs:unknown.cc"}), IsEmpty());
}

TEST(TestGraphTest, ASiblingTestWithoutAnEdgeToTheHolderIsNotItsOwner) {
  // bar_test and its binary come from one macro call; lint_test, of the same
  // call name, only has the binary's source beside it, with no edge to it.
  std::string xml = absl::StrCat(
      Rule("//dcfs:bar_bin", "bar_test", Label("//dcfs:bar_test.cc"),
           Input("//dcfs:bar_test.cc"), true),
      Rule("//dcfs:bar_test", "bar_test", Label("//test/qemu:run.sh"),
           Input("//dcfs:bar_bin")),
      Rule("//dcfs:bar_lint_test", "bar_test", Label("//dcfs:lint.py"),
           Input("//dcfs:lint.py")));
  ASSERT_OK_AND_ASSIGN(
      TestGraph graph,
      TestGraph::Parse(xml, "//dcfs:bar_test\n//dcfs:bar_lint_test\n"));
  EXPECT_THAT(graph.TestsWithSource({"//dcfs:bar_test.cc"}),
              ElementsAre("//dcfs:bar_test"));
}

TEST(TestGraphTest, TestsOfPackagesIncludeTheRootPackage) {
  ASSERT_OK_AND_ASSIGN(TestGraph graph, TestGraph::Parse(Xml(), kTests));
  EXPECT_THAT(graph.TestsOfPackages({"dcfs"}),
              ElementsAre("//dcfs:foo_test", "//dcfs:lint_test"));
  EXPECT_THAT(graph.TestsOfPackages({"", "other"}),
              ElementsAre("//:root_test", "//other:foo_test"));
  EXPECT_THAT(graph.TestsOfPackages({}), IsEmpty());
}

TEST(TestGraphTest, TestsReachingPackagesReachARuleOfThemFromAnotherPackage) {
  // far_test is in another package and reaches //dcfs:lib, a rule of dcfs
  // that is no test.
  std::string xml = absl::StrCat(
      R"(<?xml version="1.1" encoding="UTF-8" standalone="no"?>)", "\n",
      "<query version=\"2\">\n",
      Rule("//dcfs:lib", "lib", Label("//dcfs:lib.cc"), Input("//dcfs:lib.cc")),
      Rule("//far:far_test", "far_test", Label("//far:far_test.cc"),
           Input("//far:far_test.cc") + Input("//dcfs:lib")),
      Rule("//near:near_test", "near_test", Label("//near:near_test.cc"),
           Input("//near:near_test.cc")),
      "</query>\n");
  ASSERT_OK_AND_ASSIGN(
      TestGraph graph,
      TestGraph::Parse(xml, "//far:far_test\n//near:near_test\n"));
  EXPECT_THAT(graph.TestsReachingPackages({"dcfs"}),
              ElementsAre("//far:far_test"));
  EXPECT_THAT(graph.TestsReachingPackages({"dcfs", "near"}),
              ElementsAre("//far:far_test", "//near:near_test"));
  EXPECT_THAT(graph.TestsReachingPackages({"unknown"}), IsEmpty());
}

TEST(TestGraphTest, TestsListingAFileAreTheOnesThatHoldItThemselves) {
  // foo_test_bin lists foo_test.cc and is from foo_test's macro call, whose
  // test depends on it, so foo_test is a direct reader; lint_test lists its
  // own source, and reaches foo_test.cc only through the filegroup. lib.cc is
  // listed by lib alone, which no macro call of a test defines.
  ASSERT_OK_AND_ASSIGN(TestGraph graph, TestGraph::Parse(Xml(), kTests));
  EXPECT_THAT(graph.TestsListing({"//dcfs:foo_test.cc"}),
              ElementsAre("//dcfs:foo_test"));
  EXPECT_THAT(graph.TestsListing({"//dcfs:lint_test.py"}),
              ElementsAre("//dcfs:lint_test"));
  EXPECT_THAT(graph.TestsListing({"//dcfs:lib.cc"}), IsEmpty());
  EXPECT_THAT(graph.TestsListing({}), IsEmpty());
}

TEST(TestGraphTest, TheUsersOfALabelThatAreNeitherTestsNorTestonly) {
  ASSERT_OK_AND_ASSIGN(TestGraph graph, TestGraph::Parse(Xml(), kTests));
  // lint_test is a test and testonly_user is testonly.
  EXPECT_THAT(graph.NonTestUsers("//dcfs:fixtures"),
              ElementsAre("//dcfs:lib", "//dcfs:user"));
  EXPECT_THAT(graph.NonTestUsers("//dcfs:user"), IsEmpty());
  EXPECT_THAT(graph.NonTestUsers("//dcfs:nothing"), IsEmpty());
}

TEST(TestGraphTest, TheEntitiesOfAnXmlValueAreUndone) {
  std::string xml =
      Rule("//dcfs:a&amp;b_test", "a&amp;b", Label("//dcfs:a&amp;b_test.cc"),
           Input("//dcfs:a&amp;b_test.cc"));
  ASSERT_OK_AND_ASSIGN(TestGraph graph,
                       TestGraph::Parse(xml, "//dcfs:a&b_test\n"));
  EXPECT_THAT(graph.TestsWithSource({"//dcfs:a&b_test.cc"}),
              ElementsAre("//dcfs:a&b_test"));
}

TEST(TestGraphTest, NativeRulesHaveNoGeneratorAndSelfInputsAreNotUsers) {
  // Bazel query emits native filegroups without generator_name, including
  // self-input edges (query does not analyze the resulting dependency cycle).
  std::string xml =
      "    <rule class=\"filegroup\" name=\"//dcfs:self\">\n"
      "        <list name=\"srcs\">\n" +
      Label("//dcfs:self") + "        </list>\n" + Input("//dcfs:self") +
      "    </rule>\n" + Rule("//dcfs:t", "t", "", Input("//dcfs:self"));
  ASSERT_OK_AND_ASSIGN(TestGraph graph, TestGraph::Parse(xml, "//dcfs:t\n"));
  EXPECT_THAT(graph.NonTestUsers("//dcfs:self"), IsEmpty());
  EXPECT_THAT(graph.TestsWithSource({"//dcfs:self"}), IsEmpty());
}

TEST(TestGraphTest, AStringListNamedSrcsDoesNotNameSourceLabels) {
  // A Starlark rule may declare srcs as attr.string_list, not attr.label_list.
  std::string xml = Rule("//dcfs:t", "t",
                         "            <string value=\"not-a-label\"/>\n", "");
  ASSERT_OK_AND_ASSIGN(TestGraph graph, TestGraph::Parse(xml, "//dcfs:t\n"));
  EXPECT_THAT(graph.TestsWithSource({"not-a-label"}), IsEmpty());
}

TEST(TestGraphTest, ARuleWithoutANameIsAnError) {
  EXPECT_THAT(TestGraph::Parse(R"(    <rule class="x">)", kTests),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no name")));
}

TEST(TestGraphTest, AListedTestTheGraphLacksIsAnError) {
  EXPECT_THAT(TestGraph::Parse(Xml(), "//dcfs:ghost_test\n"),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("ghost_test")));
}

TEST(TestGraphTest, ANoTestListIsAnError) {
  EXPECT_THAT(TestGraph::Parse(Xml(), "\n"),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no test")));
}

TEST(TestGraphTest, LinesOutsideARuleAndOfUnreadAttributesAreSkipped) {
  // The <rule> line with no closing quote of its name is an error, text
  // between rules and other lists are not.
  std::string xml = absl::StrCat("garbage\n", Rule("//dcfs:t", "t", "", ""),
                                 "more garbage\n");
  ASSERT_OK_AND_ASSIGN(TestGraph graph, TestGraph::Parse(xml, "//dcfs:t\n"));
  EXPECT_THAT(graph.TestsWithSource({"//dcfs:ignored_data"}), IsEmpty());
}

}  // namespace
}  // namespace dcfs::test_first
