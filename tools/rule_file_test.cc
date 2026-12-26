// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rule_file.h"

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Pair;

TEST(ParseRuleFileTest, SeparatesTheKeysFromTheText) {
  ASSERT_OK_AND_ASSIGN(RuleFile rule,
                       ParseRuleFile("---\nid: rule-a\ntitle: No: never\n"
                                     "---\n\nThe text.\n\n---\n\nMore.\n"));
  EXPECT_THAT(rule.values,
              ElementsAre(Pair("id", "rule-a"), Pair("title", "No: never")));
  EXPECT_THAT(rule.lists, IsEmpty());
  EXPECT_EQ(rule.body, "The text.\n\n---\n\nMore.\n");
}

TEST(ParseRuleFileTest, ReadsAListInBracketsNoneAndOneItem) {
  ASSERT_OK_AND_ASSIGN(
      RuleFile rule, ParseRuleFile("---\naudience: [author,  style-review, ]\n"
                                   "mechanized: none\nwho: everyone\n---\n"));
  EXPECT_THAT(
      rule.lists,
      ElementsAre(Pair("audience", ElementsAre("author", "style-review")),
                  Pair("mechanized", IsEmpty()),
                  Pair("who", ElementsAre("everyone"))));
}

TEST(ParseRuleFileTest, AListWithNoClosingBracketIsOneItem) {
  ASSERT_OK_AND_ASSIGN(RuleFile rule, ParseRuleFile("---\nwho: [a\n---\n"));
  EXPECT_THAT(rule.lists, ElementsAre(Pair("who", ElementsAre("[a"))));
}

TEST(ParseRuleFileTest, KeepsAValueThatLooksLikeAListUnderAnotherKey) {
  ASSERT_OK_AND_ASSIGN(RuleFile rule,
                       ParseRuleFile("---\ntitle: [a, b]\nempty:\n---\n"));
  EXPECT_THAT(rule.values,
              ElementsAre(Pair("empty", ""), Pair("title", "[a, b]")));
}

TEST(ParseRuleFileTest, AcceptsFrontMatterWithNoKeys) {
  ASSERT_OK_AND_ASSIGN(RuleFile rule, ParseRuleFile("---\n---\nThe text.\n"));
  EXPECT_THAT(rule.values, IsEmpty());
  EXPECT_EQ(rule.body, "The text.\n");
}

TEST(ParseRuleFileTest, RefusesAFileWithNoFrontMatter) {
  EXPECT_THAT(
      ParseRuleFile("The text.\n\n---\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, "has no front matter"));
  EXPECT_THAT(
      ParseRuleFile("---\nid: rule-a\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, "has no front matter"));
}

TEST(ParseRuleFileTest, RefusesALineThatIsNotAKeyAndAValue) {
  EXPECT_THAT(ParseRuleFile("---\nid rule-a\n---\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       "has a front matter line 'id rule-a' that is not "
                       "'key: value'"));
  EXPECT_THAT(ParseRuleFile("---\n: rule-a\n---\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       "has a front matter line ': rule-a' that is not "
                       "'key: value'"));
}

TEST(ParseRuleFileTest, RefusesAKeyGivenTwice) {
  EXPECT_THAT(ParseRuleFile("---\nwho: session\nwho: worker\n---\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       "has the front matter key who twice"));
  EXPECT_THAT(ParseRuleFile("---\nid: rule-a\nid: rule-b\n---\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       "has the front matter key id twice"));
}

}  // namespace
}  // namespace dcfs
