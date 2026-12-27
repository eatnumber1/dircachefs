// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/scope_graph.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

std::vector<CppRule> Rules() {
  return {
      {.name = "//dcfs:a",
       .kind = "cc_library",
       .files = {"dcfs/a.cc", "dcfs/a.h"}},
      {.name = "//dcfs:main", .kind = "cc_binary", .files = {"dcfs/main.cc"}},
      {.name = "//dcfs:a_test_bin",
       .kind = "cc_binary",
       .testonly = true,
       .files = {"dcfs/a_test.cc"}},
      {.name = "//dcfs:b_test", .kind = "cc_test", .files = {"dcfs/b_test.cc"}},
      {.name = "//dcfs/testonly:t",
       .kind = "cc_library",
       .testonly = true,
       .files = {"dcfs/testonly/t.cc"}},
      {.name = "//dcfs:only_headers",
       .kind = "cc_library",
       .files = {"dcfs/inline.h", "dcfs/lonely.h"}},
      {.name = "//dcfs:gen", .kind = "cc_library", .files = {"dcfs/a.cc"}}};
}

GraphFiles Find(std::span<const CppRule> rules, std::string_view prefix) {
  std::vector<std::string> files = {"dcfs/README.md",   "dcfs/a.cc",
                                    "dcfs/a.h",         "dcfs/a_test.cc",
                                    "dcfs/b_test.cc",   "dcfs/inline.h",
                                    "dcfs/lonely.h",    "dcfs/main.cc",
                                    "dcfs/new_file.cc", "dcfs/testonly/t.cc"};
  absl::btree_map<std::string, std::string> tree = {
      {"dcfs/a.cc", "#include \"dcfs/a.h\"\n"},
      {"dcfs/a.h", "#include \"dcfs/inline.h\"\n"},
      {"dcfs/main.cc", "#include \"dcfs/inline.h\"\n#include \"dcfs/a.h\"\n"}};
  return FilesToMutate(
      rules, files, prefix,
      [&](std::string_view file) -> std::optional<std::string> {
        auto found = tree.find(file);
        if (found == tree.end()) return std::nullopt;
        return found->second;
      });
}

TEST(FilesToMutateTest, TakesWhatIsShippedWithItsRule) {
  GraphFiles found = Find(Rules(), "");
  EXPECT_THAT(found.files,
              ElementsAre(GraphFile{.file = "dcfs/a.cc",
                                    .owner = "//dcfs:a",
                                    .compile_source = "dcfs/a.cc",
                                    .target = "//dcfs:a"},
                          GraphFile{.file = "dcfs/a.h",
                                    .owner = "//dcfs:a",
                                    .compile_source = "dcfs/a.cc",
                                    .target = "//dcfs:a"},
                          // Its own library compiles nothing, so
                          // the first that includes it does.
                          GraphFile{.file = "dcfs/inline.h",
                                    .owner = "//dcfs:only_headers",
                                    .compile_source = "dcfs/a.cc",
                                    .target = "//dcfs:a"},
                          GraphFile{.file = "dcfs/main.cc",
                                    .owner = "//dcfs:main",
                                    .compile_source = "dcfs/main.cc",
                                    .target = "//dcfs:main"}));
  // Those of tests alone are neither.
  EXPECT_THAT(
      found.problems,
      ElementsAre(AllOf(Field(&FileProblem::file, "dcfs/lonely.h"),
                        Field(&FileProblem::why, HasSubstr("no source"))),
                  AllOf(Field(&FileProblem::file, "dcfs/new_file.cc"),
                        Field(&FileProblem::why, HasSubstr("no rule owns")))));
}

TEST(FilesToMutateTest, DoesNotDependOnTheOrderOfTheRules) {
  std::vector<CppRule> reversed = Rules();
  absl::c_reverse(reversed);
  EXPECT_EQ(Find(reversed, "").files, Find(Rules(), "").files);
}

TEST(FilesToMutateTest, KeepsTheFilesOfThePrefix) {
  GraphFiles found = Find(Rules(), "dcfs/a.");
  EXPECT_THAT(found.files, ElementsAre(Field(&GraphFile::file, "dcfs/a.cc"),
                                       Field(&GraphFile::file, "dcfs/a.h")));
  EXPECT_THAT(found.problems, IsEmpty());
}

TEST(ParseCppRulesTest, ReadsTheFilesOfThisRepository) {
  // Bazel prints each rule on a line of its own.
  std::string library = OneSpaced(
      R"js({"type": "RULE", "rule": {"name": "//dcfs:a",
          "ruleClass": "cc_library", "attribute": [
          {"name": "srcs",
           "stringListValue": ["@absl//absl:x.cc", "//dcfs/sub:a.cc"]},
          {"name": "hdrs", "stringListValue": ["//dcfs:a.h"]},
          {"name": "testonly", "booleanValue": true}]}})js");
  std::string binary = OneSpaced(
      R"js({"type": "RULE", "rule": {"name": "//dcfs:b",
          "ruleClass": "cc_binary", "attribute": []}})js");
  ASSERT_OK_AND_ASSIGN(std::vector<CppRule> rules,
                       ParseCppRules(absl::StrCat(library, "\n", binary)));
  ASSERT_THAT(rules, SizeIs(2));
  EXPECT_EQ(rules[0].name, "//dcfs:a");
  EXPECT_EQ(rules[0].kind, "cc_library");
  EXPECT_TRUE(rules[0].testonly);
  EXPECT_FALSE(rules[0].shipped());
  EXPECT_THAT(rules[0].files, ElementsAre("dcfs/sub/a.cc", "dcfs/a.h"));
  EXPECT_TRUE(rules[1].shipped());
  EXPECT_THAT(ParseCppRules("no json\n"),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(ParseCppRulesTest, LeavesOutWhatIsNotOfItsKind) {
  std::string lines;
  for (std::string_view target :
       {R"js({"type": "SOURCE_FILE"})js", R"js({"rule": {"name": "//a:b"}})js",
        R"js({"rule": {"name": "//a:none", "ruleClass": "cc_library"}})js",
        R"js({"rule": {"name": "//a:odd", "ruleClass": "cc_library",
              "attribute": [
              {"stringListValue": ["//a:no_name.cc"]}, {"name": "testonly"},
              {"name": "srcs"},
              {"name": "hdrs", "stringListValue": [1, "//:top.h"]}]}})js"}) {
    absl::StrAppend(&lines, OneSpaced(target), "\n");
  }
  ASSERT_OK_AND_ASSIGN(std::vector<CppRule> rules, ParseCppRules(lines));
  ASSERT_THAT(rules, SizeIs(2));
  EXPECT_THAT(rules[0].files, IsEmpty());
  EXPECT_FALSE(rules[1].testonly);
  EXPECT_THAT(rules[1].files, ElementsAre("top.h"));
}

}  // namespace
}  // namespace dcfs
