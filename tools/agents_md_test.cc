// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents_md.h"

#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

std::string RuleText(std::string_view title, std::string_view body) {
  return absl::StrCat("---\ntitle: ", title, "\n---\n\n", body);
}

TEST(AgentsPageTest, PutsARuleWhereTheTemplateNamesIt) {
  absl::btree_map<std::string, std::string> files = {
      {"docs/rules/style/a.md",
       RuleText("No timers",
                "- Code must\n  wait.\n- A timer is bad.\n\n"
                "<!-- background -->\n\nWhy.\n")},
      {"docs/rules/style/b.md", RuleText("Unnamed", "Code must run.\n")}};
  EXPECT_THAT(
      AgentsPage("# Page\n\n<!-- rule: style/a -->\n\nThe end.\n", files),
      IsOkAndHolds("# Page\n\n"
                   "- [No timers](docs/rules/style/a.md): Code must wait. A "
                   "timer is bad.\n\nThe end.\n"));
}

TEST(AgentsPageTest, KeepsALineThatOnlyStartsAsAMark) {
  EXPECT_THAT(AgentsPage("<!-- rule: style/a", {}),
              IsOkAndHolds("<!-- rule: style/a"));
}

TEST(AgentsPageTest, WrapsAnItemButNotInsideCodeOrALink) {
  absl::btree_map<std::string, std::string> files = {
      {"docs/rules/style/a.md",
       RuleText("Two words",
                "A commit must carry a line. Code must use `one long name of "
                "code` in a place.")}};
  EXPECT_THAT(
      AgentsPage("<!-- rule: style/a -->", files),
      IsOkAndHolds(
          "- [Two words](docs/rules/style/a.md): A commit must carry a "
          "line. Code must use\n  `one long name of code` in a place."));
}

TEST(AgentsPageTest, KeepsALongLinkBesideTheMarkOfItsItem) {
  constexpr std::string_view kName =
      "a-name-that-is-so-long-that-its-link-does-not-fit-on-one-line-of-text";
  absl::btree_map<std::string, std::string> files = {
      {absl::StrCat("docs/rules/style/", kName, ".md"),
       RuleText("A title", "Code must run.")}};
  EXPECT_THAT(
      AgentsPage(absl::StrCat("<!-- rule: style/", kName, " -->"), files),
      IsOkAndHolds(absl::StrCat("- [A title](docs/rules/style/", kName,
                                ".md):\n  Code must run.")));
}

TEST(AgentsPageTest, RefusesARuleItCannotPlace) {
  absl::btree_map<std::string, std::string> files = {
      {"docs/rules/style/a.md", RuleText("A", "Code must run.")},
      {"docs/rules/style/b.md", "No front matter."},
      {"docs/rules/style/c.md", "---\nid: rule-c\n---\n\nCode must run."}};
  auto refused = [](std::string_view message) {
    return StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(message));
  };
  EXPECT_THAT(AgentsPage("<!-- rule: style/x -->", files),
              refused("docs/rules/style/x.md is no rule file"));
  EXPECT_THAT(AgentsPage("<!-- rule: style/b -->", files),
              refused("docs/rules/style/b.md: has no front matter"));
  EXPECT_THAT(AgentsPage("<!-- rule: style/c -->", files),
              refused("docs/rules/style/c.md has no title"));
  EXPECT_THAT(
      AgentsPage("<!-- rule: style/a -->\n<!-- rule: style/a -->", files),
      refused("docs/rules/style/a.md stands twice"));
}

}  // namespace
}  // namespace dcfs
