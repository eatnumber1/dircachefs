// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/rule_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kRule = "docs/rules/style/a.md";

// A rule file whose front matter has the line `key`, if any.
std::string RuleText(std::string_view key, std::string_view body = "Text.") {
  return absl::StrCat("---\nid: rule-a\n", key, "---\n\n", body, "\n");
}

std::vector<std::string> Links(std::string_view body,
                               std::string_view path = kRule) {
  return TextsOfRealRules(
      RuleLinks(SourceTree({{std::string(path), RuleText("", body)},
                            {"docs/rules/style/b.md", "b\n"}})));
}

TEST(RuleLinks, TakesALinkToWhatIsThere) {
  EXPECT_THAT(
      Links(R"([b](/docs/rules/style/b.md#x), [b](b.md), [dir](../style),
[web](https://example.com/x), [here](#here)

[ref]: /docs/rules/style/b.md

```text
[code](/gone.md)
[code]: /gone.md
```)"),
      IsEmpty());
}

TEST(RuleLinks, RefusesALinkToWhatIsNot) {
  EXPECT_THAT(Links("One.\n\nSee [gone](/docs/rules/process/gone.md)."),
              ElementsAre(StartsWith(
                  "docs/rules/style/a.md:7: links "
                  "docs/rules/process/gone.md, which does not exist")));
  EXPECT_THAT(Links("```text\n\n```\n[gone](gone.md)"),
              ElementsAre(StartsWith(
                  "docs/rules/style/a.md:8: links docs/rules/style/gone.md")));
  EXPECT_THAT(Links("[g][g]\n\n[g]: gone.md"),
              ElementsAre(StartsWith(
                  "docs/rules/style/a.md:7: links docs/rules/style/gone.md")));
}

TEST(RuleLinks, PassesOverWhatIsNoRuleFile) {
  for (std::string_view path :
       {"docs/rules/style/_sections.md", "docs/rules/when.md", "docs/a.md",
        "docs/rules/style/more/a.md", "docs/rules/style/a.txt"}) {
    EXPECT_THAT(Links("[gone](/gone.md)", path), IsEmpty()) << path;
  }
}

// What the check says of a rule with the line `waits_for: VALUE`, where F10 is
// open and F11 is not.
std::vector<std::string> Waits(std::string_view value) {
  constexpr std::string_view kFields = "\t2026-12-22\truss\tnow\ttext\t";
  return TextsOfRealRules(RuleWaits(SourceTree(
      {{std::string(kRule), RuleText(absl::StrCat("waits_for: ", value, "\n"))},
       {"docs/plan/followups/F10.tsv",
        absl::StrCat("F10", kFields, "open (reopened)\n")},
       {"docs/plan/followups/F11.tsv",
        absl::StrCat("F11", kFields, "deleted (stale)\n")}})));
}

TEST(RuleWaits, TakesAnOpenRow) {
  EXPECT_THAT(Waits("F10"), IsEmpty());
  EXPECT_THAT(Waits("[F10]"), IsEmpty());
}

TEST(RuleWaits, RefusesARowThatIsClosedOrGone) {
  EXPECT_THAT(Waits("[F10, F11, F99]"),
              ElementsAre(StartsWith("docs/rules/style/a.md: waits for F11, "
                                     "which is closed"),
                          StartsWith("docs/rules/style/a.md: waits for F99, "
                                     "which is no row")));
}

TEST(RuleWaits, RefusesAnEmptyList) {
  EXPECT_THAT(Waits("[]"), ElementsAre(HasSubstr("has an empty list")));
}

TEST(RuleWaits, LeavesTheOtherRulesAlone) {
  EXPECT_THAT(RuleWaits(SourceTree(
                  {{std::string(kRule), RuleText("")},
                   {"docs/rules/style/b.md", "no front matter\n"},
                   {"docs/rules/style/_c.md", RuleText("waits_for: F11\n")}})),
              IsEmpty());
}

std::vector<std::string> SayWhen(std::string_view agents,
                                 std::string_view rule) {
  return TextsOfRealRules(AgentsMdRulesSayWhen(
      SourceTree({{"AGENTS.md", std::string(agents)},
                  {std::string(kRule), std::string(rule)}})));
}

TEST(AgentsMdRulesSayWhen, WantsTheKeyInARuleThatItLinks) {
  constexpr std::string_view kLink = "1. A ([a](docs/rules/style/a.md#x)).\n";
  for (const std::string &rule : {RuleText(""), std::string("no rule\n")}) {
    EXPECT_THAT(
        SayWhen(kLink, rule),
        ElementsAre(StartsWith("docs/rules/style/a.md: has no applies_when")));
  }
  EXPECT_THAT(SayWhen(kLink, RuleText("applies_when: You write.\n")),
              IsEmpty());
}

TEST(AgentsMdRulesSayWhen, LeavesTheOtherRulesAlone) {
  EXPECT_THAT(SayWhen("[web](https://example.com/x)\n", RuleText("")),
              IsEmpty());
}

TEST(FollowupDefects, RefusesARowWithADefect) {
  EXPECT_THAT(TextsOfRealRules(FollowupDefects(
                  SourceTree({{"docs/plan/followups/F1.tsv", "F1\tx\n"}}))),
              ElementsAre(StartsWith("docs/plan/followups/F1.tsv: is wrong: it "
                                     "has 2 fields, not 6; fix: ")));
}

TEST(FollowupDefects, PassesATreeWithoutRows) {
  EXPECT_THAT(FollowupDefects(SourceTree({{"dcfs/a.cc", ""}})), IsEmpty());
}

}  // namespace
}  // namespace dcfs
