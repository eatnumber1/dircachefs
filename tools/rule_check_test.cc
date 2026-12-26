// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rule_check.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/refusal_testonly.h"
#include "tools/rule_language.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kWords =
    "term code\nterm timer\nterm timeout : timer\nterm test\n"
    "verb contain contains\nverb use uses\n";

RuleSource File(std::string_view name, std::string_view text,
                std::string_view keys = "") {
  return {.path = absl::StrCat(name, ".md"),
          .contents = absl::StrCat("---\nid: rule-", name, "\n", keys,
                                   "---\n\n", text)};
}

absl::StatusOr<std::vector<std::string>> Refusals(
    const std::vector<RuleSource> &files,
    const absl::btree_set<std::string> &unconverted = {}) {
  ASSIGN_OR_RETURN(WordList words, WordList::Parse(kWords));
  return TextsOfRealRules(CheckRules(files, words, unconverted));
}

TEST(SplitSentencesTest, SplitsAtAFullStopOutsideCode) {
  EXPECT_THAT(SplitSentences("Code must use `a. b`\n  or v1.2.\n\nNo end "),
              ElementsAre("Code must use `a. b` or v1.2.", "No end"));
  EXPECT_THAT(SplitSentences(" \n"), IsEmpty());
}

TEST(SplitSentencesTest, AListItemIsASentenceWithoutItsMark) {
  EXPECT_THAT(SplitSentences("- Code must use\n  a.\n- Code - b.\n"),
              ElementsAre("Code must use a.", "Code - b."));
}

TEST(PathListTest, HoldsThePathsAndNotTheComments) {
  EXPECT_THAT(PathList("# Not yet.\n\na.md\n b.md \n"),
              ElementsAre("a.md", "b.md"));
}

TEST(CheckRulesTest, AcceptsRulesThatAgree) {
  EXPECT_THAT(Refusals({File("a", "Code must not contain a timer.\n"),
                        File("b",
                             "Code must contain a test. A test may use "
                             "code.\n\n<!-- background -->\nAnything.")}),
              IsOkAndHolds(IsEmpty()));
}

TEST(CheckRulesTest, RefusesEachSentenceItCannotRead) {
  EXPECT_THAT(
      Refusals({File("a", "Timers are bad. Code must sleep.")}),
      IsOkAndHolds(ElementsAre(
          HasSubstr(
              "a.md says 'Timers are bad.': INVALID_ARGUMENT: has 'timers'"),
          HasSubstr(
              "a.md says 'Code must sleep.': INVALID_ARGUMENT: has 'sleep'"))));
  EXPECT_THAT(Refusals({File("a", "<!-- background -->\nWhy.")}),
              IsOkAndHolds(ElementsAre(HasSubstr("a.md has no text"))));
  EXPECT_THAT(Refusals({{.path = "a.md", .contents = "Text."}}),
              IsOkAndHolds(ElementsAre(
                  HasSubstr("INVALID_ARGUMENT: has no front matter"))));
}

TEST(CheckRulesTest, RefusesAContradictionBetweenTwoFiles) {
  EXPECT_THAT(Refusals({File("a", "Code must not contain a timer."),
                        File("b", "Code may contain a timeout.")}),
              IsOkAndHolds(ElementsAre(
                  AllOf(HasSubstr("a.md says 'Code must not contain a timer.'"),
                        HasSubstr("b.md says 'Code may contain a timeout.'"),
                        HasSubstr("a contradiction")))));
}

TEST(CheckRulesTest, AcceptsADeclaredException) {
  RuleSource ban = File("a", "Code must not contain a timer.");
  RuleSource exception =
      File("b", "Code may contain a timeout.", "exception_to: [rule-a]\n");
  EXPECT_THAT(Refusals({ban, exception}), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Refusals({exception, ban}), IsOkAndHolds(IsEmpty()));
}

TEST(CheckRulesTest, AcceptsAnExceptionBesideItsRule) {
  EXPECT_THAT(Refusals({File("a",
                             "Code must not contain a timer. Code may "
                             "contain a timeout.")}),
              IsOkAndHolds(IsEmpty()));
}

TEST(CheckRulesTest, RefusesARuleThatFollowsFromAnotherFilesInEitherOrder) {
  RuleSource broad = File("a", "Code must not contain a timer.");
  RuleSource narrow = File("b", "Code must not contain a timeout.");
  EXPECT_THAT(
      Refusals({broad, narrow}),
      IsOkAndHolds(ElementsAre(HasSubstr("one follows from the other"))));
  EXPECT_THAT(
      Refusals({narrow, broad}),
      IsOkAndHolds(ElementsAre(HasSubstr("one follows from the other"))));
}

TEST(CheckRulesTest, SkipsAnUnconvertedFileAndAPointerToAnotherGuide) {
  EXPECT_THAT(Refusals({File("a", "Timers are bad."),
                        File("b", "A link.", "source: cpp#Naming\n")},
                       {"a.md"}),
              IsOkAndHolds(IsEmpty()));
}

TEST(CheckRulesTest, RefusesAListEntryThatIsNotAnUnconvertedFile) {
  EXPECT_THAT(
      Refusals({File("a", "Code must contain a test."),
                File("b", "A link.", "source: cpp#Naming\n")},
               {"a.md", "b.md", "c.md"}),
      IsOkAndHolds(ElementsAre(HasSubstr("a.md is converted"),
                               HasSubstr("b.md only points at another guide"),
                               HasSubstr("c.md does not exist"))));
}

}  // namespace
}  // namespace dcfs
