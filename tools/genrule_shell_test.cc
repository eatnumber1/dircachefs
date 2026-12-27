// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/genrule_shell.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAreArray;

std::string Rule(std::string_view kind, std::string_view attributes) {
  return absl::StrCat("    <rule class=\"", kind,
                      "\" location=\"BUILD.bazel:1:8\" name=\"//a/b:c\">\n",
                      attributes, "    </rule>\n");
}

constexpr std::string_view kTwo =
    "        <string name=\"cmd\" value=\"cp $&lt; $@ &amp;&amp; echo\"/>\n";

TEST(GenrulesOfSeveralStatementsTest, NamesTheRuleOrItsMacro) {
  constexpr std::string_view kLines =
      "        <string name=\"cmd\" value=\"set -e&#10;cp $&lt; $@\"/>\n";
  constexpr std::string_view kMacro =
      "        <string name=\"generator_function\" value=\"m\"/>\n";
  EXPECT_THAT(GenrulesOfSeveralStatements(Rule("genrule", kTwo)),
              ElementsAre("//a/b:c"));
  EXPECT_THAT(GenrulesOfSeveralStatements(Rule("genrule", kLines)),
              ElementsAre("//a/b:c"));
  EXPECT_THAT(
      GenrulesOfSeveralStatements(Rule("genrule", absl::StrCat(kTwo, kMacro))),
      ElementsAre("//a/b|m"));
}

// Bazel runs cmd_bash, not cmd, where a rule has both.
TEST(GenrulesOfSeveralStatementsTest, JudgesTheCommandForBashToo) {
  constexpr std::string_view kOne =
      "        <string name=\"cmd\" value=\"cp $&lt; $@\"/>\n";
  constexpr std::string_view kBashOfTwo =
      "        <string name=\"cmd_bash\" value=\"cp $&lt; $@; echo\"/>\n";
  EXPECT_THAT(GenrulesOfSeveralStatements(
                  Rule("genrule", absl::StrCat(kOne, kBashOfTwo))),
              ElementsAre("//a/b:c"));
  EXPECT_THAT(GenrulesOfSeveralStatements(
                  Rule("genrule", absl::StrCat(kBashOfTwo, kOne))),
              ElementsAre("//a/b:c"));
}

TEST(GenrulesOfSeveralStatementsTest, PassesOneStatementAndOtherRules) {
  constexpr std::string_view kOne =
      "        <string name=\"cmd\" value=\"$(location :t) &quot;$$(a)&quot; "
      "'|' &gt; $@\"/>\n";
  EXPECT_THAT(GenrulesOfSeveralStatements(Rule("genrule", kOne)), IsEmpty());
  EXPECT_THAT(GenrulesOfSeveralStatements(Rule("genrule", "")), IsEmpty());
  EXPECT_THAT(GenrulesOfSeveralStatements(Rule("other", kTwo)), IsEmpty());
}

TEST(RunShellCallsTest, CountsTheCalls) {
  EXPECT_EQ(RunShellCalls("ctx.actions.run_shell(\nx.run_shell(a)"), 2);
  EXPECT_EQ(RunShellCalls("ctx.actions.run(\n# run_shell is not used"), 0);
}

std::string Text(std::string_view path) {
  absl::StatusOr<std::string> text = ReadFileToString(path);
  if (!text.ok()) {
    ADD_FAILURE() << path << ": " << text.status();
    return "";
  }
  return *std::move(text);
}

// Those that are still more are in genrule_shell.txt, which only shrinks.
TEST(GenruleShellTest, TheTreesAreTheKnownOnes) {
  std::vector<std::string> found;
  for (const std::string &rule :
       GenrulesOfSeveralStatements(Text(RequiredVariable("TEST_GRAPH")))) {
    found.push_back(rule);
  }
  std::string files = Text(RequiredVariable("ALL_FILES"));
  for (std::string_view file : absl::StrSplit(files, '\n')) {
    if (!file.ends_with(".bzl")) continue;
    int calls = RunShellCalls(Text(file));
    for (int call = 0; call < calls; ++call) {
      found.push_back(absl::StrCat("run_shell in ", file));
    }
  }
  std::vector<std::string> known;
  std::string list = Text(RequiredVariable("GENRULE_SHELL"));
  for (std::string_view line : absl::StrSplit(list, '\n', absl::SkipEmpty())) {
    if (!line.starts_with('#')) known.emplace_back(line);
  }
  EXPECT_THAT(found, UnorderedElementsAreArray(known))
      << "fix: make the command one statement, or a program in C++ that the "
         "rule runs; a rule that is one now leaves tools/genrule_shell.txt";
}

}  // namespace
}  // namespace dcfs
