// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/graph_checks.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Property;
using ::testing::StartsWith;

constexpr std::string_view kMain = "int main(int argc, char **argv) {}\n";
constexpr std::string_view kFlag = "ABSL_FLAG(int, x, 0, \"x\");\n";

GuestRule RuleOf(std::string_view kind, std::vector<std::string> srcs = {},
                 std::vector<std::string> deps = {}) {
  GuestRule rule;
  rule.kind = kind;
  rule.srcs = std::move(srcs);
  rule.deps = std::move(deps);
  return rule;
}

// What the check says of a rule of the class `kind` with each file of `files`.
std::vector<std::string> Mains(std::string_view kind,
                               const SourceTree::Files &files) {
  GuestRule rule = RuleOf(kind);
  for (const auto &[path, unused] : files) {
    rule.srcs.push_back(absl::StrCat("//dcfs:", BaseName(path)));
  }
  return TextsOfRealRules(
      LibraryDefinesMain(SourceTree(files), {{"//dcfs:a", rule}}));
}

TEST(LibraryDefinesMain, RefusesAMainWithAFlag) {
  for (std::string_view flag :
       {"ABSL_FLAG(int, x, 0, \"x\");", "ABSL_RETIRED_FLAG(bool, x, 0, \"x\");",
        "ABSL_DECLARE_FLAG(int, x);", "int v = absl::GetFlag(FLAGS_x);",
        "void f() { absl::SetFlag(&FLAGS_x, 1); }"}) {
    for (std::string_view path : {"dcfs/a.cc", "dcfs/a.cpp"}) {
      EXPECT_THAT(
          Mains("cc_library", {{std::string(path), absl::StrCat(kMain, flag)}}),
          ElementsAre(StartsWith(absl::StrCat(
              path,
              ": defines main and names a flag, and is a source of the "
              "cc_library //dcfs:a; fix: "))))
          << flag;
    }
  }
}

TEST(LibraryDefinesMain, ReadsASourceOfTheRootPackage) {
  EXPECT_THAT(
      LibraryDefinesMain(SourceTree({{"r.cc", absl::StrCat(kMain, kFlag)}}),
                         {{"//:r", RuleOf("cc_library", {"//:r.cc"})}}),
      ElementsAre(Property(&Refusal::text, StartsWith("r.cc: "))));
}

TEST(LibraryDefinesMain, TakesTheOtherFilesAndRules) {
  std::string both = absl::StrCat(kMain, kFlag);
  EXPECT_THAT(Mains("cc_library", {{"dcfs/a.h", both}}), IsEmpty());
  EXPECT_THAT(Mains("cc_library", {{"dcfs/a.cc", std::string(kMain)}}),
              IsEmpty());
  EXPECT_THAT(Mains("cc_library", {{"dcfs/a.cc", std::string(kMain)},
                                   {"dcfs/b.cc", std::string(kFlag)}}),
              IsEmpty());
  EXPECT_THAT(
      Mains("cc_library",
            {{"dcfs/a.cc", absl::StrCat("int main(int argc);\n", kFlag)}}),
      IsEmpty());
  for (std::string_view kind : {"cc_binary", "cc_test"}) {
    EXPECT_THAT(Mains(kind, {{"dcfs/a.cc", both}}), IsEmpty()) << kind;
  }
  // A generated source, and one of another repository.
  EXPECT_THAT(LibraryDefinesMain(
                  SourceTree({}),
                  {{"//a:a", RuleOf("cc_library", {"//a:g.cc", "@x//:y.cc"})}}),
              IsEmpty());
}

std::vector<std::string> KernelUsers(const TestGraph &graph) {
  return TextsOfRealRules(HostTestsKernelLayer(graph));
}

// `graph` with a library that compiles the mount's source, and with what
// reaches that library in another way than by `deps`.
std::vector<std::string> KernelUsersWithMount(TestGraph graph) {
  graph["//t:mount"] = RuleOf("cc_library", {"//dcfs:main.cc"});
  graph["//t:alias"] = RuleOf("alias");
  graph["//t:alias"].actual = "//t:mount";
  graph["//t:hides"] = RuleOf("cc_library");
  graph["//t:hides"].implementation_deps = {"//t:mount", "//t:hides"};
  return KernelUsers(graph);
}

TEST(HostTestsKernelLayer, RefusesATestThatLinksTheMount) {
  // Only the runner of the guests makes a shell test a guest's.
  for (const GuestRule &rule :
       {RuleOf("cc_test", {"//dcfs:main.cc"}),
        RuleOf("cc_test", {}, {"//dcfs:main.cc"}),
        RuleOf("cc_test", {}, {"//bedrock:syscalls", "//t:mount"}),
        RuleOf("cc_test", {}, {"//t:alias"}),
        RuleOf("cc_test", {}, {"//t:hides"}),
        RuleOf("sh_test", {"//t:run.sh"}, {"//t:mount"})}) {
    EXPECT_THAT(KernelUsersWithMount({{"//t:a", rule}}),
                ElementsAre(StartsWith(
                    "//t:a: is a host test and links //dcfs:main.cc, which")));
  }
}

TEST(HostTestsKernelLayer, TakesWhatDoesNotLinkIt) {
  GuestRule runs = RuleOf("sh_test");
  runs.data = {"//t:bin"};
  EXPECT_THAT(
      KernelUsersWithMount(
          {{"//t:guest",
            RuleOf("sh_test", {"@bedrock//test/qemu:run_qemu_of_a_test"},
                   {"//t:mount"})},
           {"//t:runs", runs},
           {"//t:bin", RuleOf("cc_binary", {}, {"//t:mount"})},
           {"//t:calls", RuleOf("cc_test", {}, {"//bedrock:syscalls"})}}),
      IsEmpty());
}

// What the check says of a rule file with the value `mechanized`.
std::vector<std::string> Labels(std::string_view mechanized,
                                std::string_view path = "docs/rules/style/a.md",
                                std::string_view indent = "") {
  return TextsOfRealRules(MechanizedLabels(
      SourceTree({{std::string(path), absl::StrCat("---\nid: rule-x\n", indent,
                                                   "mechanized: ", mechanized,
                                                   "\n---\n\nText.\n")},
                  {"tools/style_matchers/real.query", "m\n"}}),
      {{"//t:cc", RuleOf("cc_test")},
       {"//t:sh", RuleOf("sh_test")},
       {"//t:lib", RuleOf("cc_library")},
       {"//tools:banned_symbols_test", RuleOf("cc_test")}},
      {"real"}));
}

TEST(MechanizedLabels, TakesTheChecksThatAreThere) {
  for (std::string_view value : {"none", "//t:cc", "repo_shape:real",
                                 "[//t:sh, repo_shape:real, "
                                 "style_matcher:real, "
                                 "groundrules:ascii_only]"}) {
    EXPECT_THAT(Labels(value), IsEmpty()) << value;
  }
}

TEST(MechanizedLabels, TakesABuildCheckOfBedrock) {
  EXPECT_THAT(Labels("//checks:a.bzl"), IsEmpty());
  EXPECT_THAT(Labels("//tools:style_matchers_test"), IsEmpty());
}

// No proof, and none tried: the check reads the text of a rule file, and
// crux-llvm has no body for RE2 or a long std::string (bedrock's README).
TEST(MechanizedLabels, TakesACheckOfBedrockForDcfssOwn) {
  EXPECT_THAT(Labels("//tools/banned_symbols:banned_symbols_test.bzl"),
              IsEmpty());
  // The graph has no //tools/diff_coverage:diff_coverage_test.
  EXPECT_THAT(Labels("//tools/coverage:diff_coverage_test"),
              ElementsAre(HasSubstr(", which is no test of ")));
}

TEST(MechanizedLabels, RefusesACheckThatIsNot) {
  constexpr std::string_view kNames = "docs/rules/style/a.md: names the check ";
  for (std::string_view label :
       {"//t:gone", "//t:lib", "//t:a.bzl", "//checks:a"}) {
    EXPECT_THAT(Labels(label), ElementsAre(StartsWith(absl::StrCat(
                                   kNames, label, ", which is no test of "))));
  }
  EXPECT_THAT(Labels("repo_shape:gone"),
              ElementsAre(StartsWith(absl::StrCat(
                  kNames, "repo_shape:gone, which is no check of "))));
  EXPECT_THAT(Labels("style_matcher:gone"),
              ElementsAre(StartsWith(
                  absl::StrCat(kNames,
                               "style_matcher:gone, which has no "
                               "tools/style_matchers/gone.query in bedrock; "
                               "fix: "))));
  EXPECT_THAT(Labels("groundrules:gone"),
              ElementsAre(StartsWith(
                  absl::StrCat(kNames,
                               "groundrules:gone, which is no check of "
                               "@bedrock//checks; fix: "))));
  EXPECT_THAT(Labels("tools/a.cc"),
              ElementsAre(StartsWith(absl::StrCat(
                  kNames, "tools/a.cc, which is neither //pkg:target, "))));
  EXPECT_THAT(Labels("[//t:cc, //t:gone, repo_shape:real, repo_shape:gone]"),
              ElementsAre(HasSubstr("//t:gone"), HasSubstr("repo_shape:gone")));
}

TEST(MechanizedLabels, RefusesAnEmptyList) {
  for (std::string_view value : {"[]", "[ ]", "[,]"}) {
    for (std::string_view indent : {"", " "}) {
      EXPECT_THAT(
          Labels(value, "docs/rules/style/a.md", indent),
          ElementsAre(StartsWith(
              "docs/rules/style/a.md: has an empty list of checks; fix: ")))
          << value;
    }
  }
}

TEST(MechanizedLabels, RefusesARuleFileThatItCannotRead) {
  EXPECT_THAT(TextsOfRealRules(MechanizedLabels(
                  SourceTree({{"docs/rules/style/a.md", "Text.\n"}}), {}, {})),
              ElementsAre(HasSubstr("cannot be read as a rule file: INVALID")));
}

TEST(MechanizedLabels, ReadsNoTemplateAndNoPage) {
  for (std::string_view path :
       {"docs/rules/style/_sections.md", "docs/rules/mechanized.md"}) {
    EXPECT_THAT(Labels("//t:gone", path), IsEmpty()) << path;
  }
}

}  // namespace
}  // namespace dcfs
