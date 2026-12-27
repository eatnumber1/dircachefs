// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rule_language.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kWords = R"(
# Whom a rule binds.
term agent
term author : agent
term Integration : agent
term cloud thread : agent
term reader

term baseline
term branch
term main : branch
term checkout
term class
term code
term credential
term crash
term commit
term debug string : string
term failure
term gate
term string
term test
term large test
term timer
term timeout : timer
term time bound
term tool

verb contain contains
verb create creates
verb depend depends
verb fail fails
verb fix fixes
verb submit submits
verb log logs
verb lower lowers
verb print prints
verb push pushes
verb run runs
verb send sends
verb test tests
verb use uses
verb write writes

state durable
state first

say checkout : clone
say checkout : worktree
)";

absl::StatusOr<WordList> Words() { return WordList::Parse(kWords); }

absl::StatusOr<RuleSentence> Read(std::string_view text) {
  ASSIGN_OR_RETURN(WordList words, Words());
  return ParseRuleSentence(text, words);
}

auto Refused(std::string_view message) {
  return StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(message));
}

auto Term(std::string_view term) { return Field(&RuleNoun::term, term); }

auto Noun(std::string_view term, std::string_view qualifier) {
  return AllOf(Term(term), Field(&RuleNoun::qualifier, qualifier),
               Field(&RuleNoun::every, false));
}

absl::StatusOr<RuleRelation> Relation(std::string_view first,
                                      std::string_view second) {
  ASSIGN_OR_RETURN(WordList words, Words());
  ASSIGN_OR_RETURN(RuleSentence one, ParseRuleSentence(first, words));
  ASSIGN_OR_RETURN(RuleSentence other, ParseRuleSentence(second, words));
  return CompareRules(one, other, words);
}

TEST(WordListTest, AcceptsAnEmptyList) {
  EXPECT_THAT(WordList::Parse(""), IsOk());
}

TEST(WordListTest, ATermIsAKindOfItsBroaderTermsAndOfTheTermItEndsWith) {
  ASSERT_OK_AND_ASSIGN(WordList words, Words());
  EXPECT_TRUE(words.IsKindOf("timeout", "timer"));
  EXPECT_TRUE(words.IsKindOf("large test", "test"));
  EXPECT_TRUE(words.IsKindOf("`Backing` class", "class"));
  EXPECT_TRUE(words.IsKindOf("test", "test"));
  EXPECT_FALSE(words.IsKindOf("timer", "timeout"));
  EXPECT_FALSE(words.IsKindOf("test", "large test"));
}

TEST(WordListTest, KindsThatNameEachOtherEnd) {
  ASSERT_OK_AND_ASSIGN(WordList words,
                       WordList::Parse("term a1 : b1\nterm b1 : a1\nterm c1"));
  EXPECT_TRUE(words.IsKindOf("a1", "b1"));
  EXPECT_FALSE(words.IsKindOf("a1", "c1"));
}

TEST(WordListTest, RefusesALineItCannotRead) {
  EXPECT_THAT(WordList::Parse("\nnoun agent"), Refused("line 2: is none of"));
  EXPECT_THAT(WordList::Parse("term"), Refused("line 1: names no word"));
  EXPECT_THAT(WordList::Parse("verb run"), Refused("line 1: is none of"));
  EXPECT_THAT(WordList::Parse("state very durable"),
              Refused("line 1: is none of"));
  EXPECT_THAT(WordList::Parse("say checkout"), Refused("line 1: is none of"));
}

TEST(WordListTest, RefusesAWordWithTwoMeanings) {
  EXPECT_THAT(WordList::Parse("term agent\nterm agent"),
              Refused("line 2: 'agent' is listed twice"));
  EXPECT_THAT(WordList::Parse("term agent that runs"),
              Refused("line 1: 'that' belongs to the grammar"));
  EXPECT_THAT(WordList::Parse("term clone\nsay checkout : clone"),
              Refused("'clone' is both a word to use and one to replace"));
  EXPECT_THAT(WordList::Parse("verb clone clones\nsay create : clone"),
              Refused("'clone' is both a word to use and one to replace"));
  EXPECT_THAT(WordList::Parse("state stable\nsay durable : stable"),
              Refused("'stable' is both a word to use and one to replace"));
  EXPECT_THAT(WordList::Parse("say checkout : clone\nsay copy : clone"),
              Refused("line 2: 'say copy : clone' says again"));
}

TEST(WordListTest, RefusesAVerbOrAStateListedTwice) {
  EXPECT_THAT(WordList::Parse("verb run runs\nverb run ran"),
              Refused("line 2: 'verb run ran' says again"));
  EXPECT_THAT(WordList::Parse("state durable\nstate durable"),
              Refused("line 2: 'state durable' says again"));
}

TEST(WordListTest, RefusesABroaderTermThatIsNotListed) {
  EXPECT_THAT(WordList::Parse("term timeout : timer"),
              Refused("'timer', a kind of which is 'timeout', is no "
                      "term of the list"));
}

TEST(ParseRuleSentenceTest, ReadsWhoMustNotDoWhatToWhat) {
  ASSERT_OK_AND_ASSIGN(
      RuleSentence rule,
      Read("An agent must not print, log or send a credential."));
  EXPECT_EQ(rule.modal, RuleModal::kMustNot);
  EXPECT_THAT(rule.subjects, ElementsAre(Term("agent")));
  EXPECT_THAT(rule.verbs, ElementsAre("print", "log", "send"));
  EXPECT_THAT(rule.objects, ElementsAre(Term("credential")));
  EXPECT_THAT(rule.phrases, IsEmpty());
  EXPECT_THAT(rule.condition, IsEmpty());
}

TEST(ParseRuleSentenceTest, ReadsAConditionUpToItsComma) {
  ASSERT_OK_AND_ASSIGN(RuleSentence rule,
                       Read("When a test fails in a gate, the author must "
                            "first fix the test."));
  EXPECT_EQ(rule.condition, "when a test fails in a gate");
  EXPECT_THAT(rule.subjects, ElementsAre(Term("author")));
  EXPECT_THAT(rule.states, ElementsAre("first"));
  EXPECT_THAT(rule.verbs, ElementsAre("fix"));
}

TEST(ParseRuleSentenceTest, GivesAPhraseToTheVerbAndOfAndThatToTheNoun) {
  ASSERT_OK_AND_ASSIGN(RuleSentence rule,
                       Read("Code must not use the string of a test instead "
                            "of a `Status`."));
  EXPECT_THAT(rule.objects, ElementsAre(Noun("string", "of a test")));
  EXPECT_THAT(rule.phrases,
              ElementsAre(Field(&RulePhrase::text, "instead of a `Status`")));
}

TEST(ParseRuleSentenceTest, GivesAPhraseAfterAThatClauseToTheVerbOfTheClause) {
  ASSERT_OK_AND_ASSIGN(RuleSentence rule,
                       Read("An author must fix a test that fails in a gate."));
  EXPECT_THAT(rule.objects, ElementsAre(Noun("test", "that fails in a gate")));
  EXPECT_THAT(rule.phrases, IsEmpty());
}

TEST(ParseRuleSentenceTest, GivesAPhraseBeforeTheVerbToTheSubject) {
  ASSERT_OK_AND_ASSIGN(RuleSentence rule,
                       Read("Code in a test may use a timer."));
  EXPECT_THAT(rule.subjects, ElementsAre(Noun("code", "in a test")));
}

TEST(ParseRuleSentenceTest, ReadsAChoiceOfStates) {
  ASSERT_OK_AND_ASSIGN(
      RuleSentence rule,
      Read("A string must be durable, first or durable in a test."));
  EXPECT_THAT(rule.states, ElementsAre("durable", "first", "durable"));
  EXPECT_THAT(Read("A string must be durable or a test."),
              Refused("has 'or' where"));
}

TEST(ParseRuleSentenceTest, RefusesAListWithTwoReadings) {
  EXPECT_THAT(Read("Code must use a test, a tool and a timer or a string."),
              Refused("has 'or' where"));
  EXPECT_THAT(Read("Code must use a test or a tool and a timer."),
              Refused("has 'and' where"));
  EXPECT_THAT(Read("Code must use a test, a tool."),
              Refused("ends where 'and' or 'or'"));
}

TEST(ParseRuleSentenceTest, ReadsEachShape) {
  for (std::string_view text :
       {"Only Integration may push main.", "Code should not use a timer.",
        "An author should fix a failure.", "A timeout is not a time bound.",
        "After a failure, the gate must not push main.",
        "Before an agent pushes a branch, the agent must run each test.",
        "A test must print whether the tool runs.",
        "The author must run the test after the author fixes the failure.",
        "A test that only a gate runs must print the failure.",
        "A tool must use a timer only in a test.", "Code must be a test.",
        "Code must not use a tool that no test runs.",
        "When no gate runs, an author must run each test.",
        "When a test does not fail, a gate must run the tool to test code.",
        "A test that never fails must lower the baseline.",
        "When a gate never fails, an author must write a large test."}) {
    EXPECT_THAT(Read(text), IsOk()) << text;
  }
}

TEST(ParseRuleSentenceTest, RefusesAWordThatIsNotListed) {
  EXPECT_THAT(Read("An agent must not nuke a branch."),
              Refused("has 'nuke' where a verb of the word list"));
  EXPECT_THAT(Read("An agent must not create a gizmo."),
              Refused("has 'gizmo' where a term of the word list"));
}

TEST(ParseRuleSentenceTest, RefusesAWordThatIsNotListedInAPhrase) {
  EXPECT_THAT(Read("Code must use a timer in a gizmo."),
              Refused("has 'gizmo' where a term of the word list"));
}

TEST(ParseRuleSentenceTest, RefusesAConditionWithNoVerb) {
  EXPECT_THAT(Read("When a test, an author must fix the test."),
              Refused("has ',' where a verb of the word list"));
  EXPECT_THAT(Read("When a test does fail, an author must fix the test."),
              Refused("has 'fail' where 'not'"));
  EXPECT_THAT(Read("When a test does not nuke, an author must fix the test."),
              Refused("has 'nuke' where a verb of the word list"));
}

TEST(ParseRuleSentenceTest, RefusesAGrammarWordInTheWrongPlace) {
  EXPECT_THAT(Read("of a test."), Refused("has 'of' where a term"));
  EXPECT_THAT(Read("An agent must push only main."),
              Refused("has 'only' where a term"));
  EXPECT_THAT(Read("An agent must print, a test."),
              Refused("has ',' where a term"));
}

TEST(ParseRuleSentenceTest, NamesTheWordToUse) {
  EXPECT_THAT(Read("An agent must not create a worktree."),
              Refused("has 'worktree' where a term of the word list should "
                      "stand; say 'checkout'"));
}

TEST(ParseRuleSentenceTest, RefusesASentenceThatIsNoRule) {
  EXPECT_THAT(Read("An agent must run a test"), Refused("full stop"));
  EXPECT_THAT(Read("Code must contain no timer."),
              Refused("has 'no' where a noun that is not denied"));
  EXPECT_THAT(Read("An agent runs a test."), Refused("has 'runs' where"));
  EXPECT_THAT(Read("Only an agent must run a test."), Refused("'may'"));
  EXPECT_THAT(Read("An agent must"), Refused("full stop"));
  EXPECT_THAT(Read("An agent must."), Refused("ends where a verb"));
  EXPECT_THAT(Read("An agent must run a test the tool."),
              Refused("has 'the' where a preposition"));
  EXPECT_THAT(Read("When a test fails the author must fix the test."),
              Refused("a comma"));
  EXPECT_THAT(Read("Code must use `Status."), Refused("backtick"));
  EXPECT_THAT(Read("."), Refused("ends where a term"));
}

TEST(CompareRulesTest, APermissionConflictsWithABroaderBan) {
  constexpr std::string_view kBan = "Code must not contain a timer.";
  EXPECT_THAT(Relation("Code may contain a timer.", kBan),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation(kBan, "Code must contain a timeout."),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("Code may contain a string.", kBan),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, ADutyTowardsEachThingConflictsWithABanOnSome) {
  constexpr std::string_view kBan = "The gate must not run a large test.";
  EXPECT_THAT(Relation("The gate must run each test.", kBan),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("The gate must run any test.", kBan),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("The gate must run a test.", kBan),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, WhatOnlyOneMayDoConflictsWithAnothersPermission) {
  constexpr std::string_view kOnly = "Only Integration may push a branch.";
  EXPECT_THAT(Relation("A cloud thread may push a branch.", kOnly),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("Only an author may push main.", kOnly),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("Integration must push main.", kOnly),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, WhatOnlyTwoMayDoIsLeftToEachOfThem) {
  constexpr std::string_view kTwo =
      "Only Integration or a cloud thread may push a branch.";
  EXPECT_THAT(Relation("A cloud thread may push main.", kTwo),
              IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(Relation("Integration must push main.", kTwo),
              IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(Relation("An author may push main.", kTwo),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("Only Integration may push main.", kTwo),
              IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(Relation(kTwo, "Only Integration may push a branch."),
              IsOkAndHolds(RuleRelation::kRepeats));
}

TEST(CompareRulesTest, ANarrowerBanRepeatsABroaderOneAndNotTheReverse) {
  constexpr std::string_view kBroad = "An agent must not push a branch.";
  constexpr std::string_view kNarrow = "An author must not push main.";
  EXPECT_THAT(Relation(kNarrow, kBroad), IsOkAndHolds(RuleRelation::kRepeats));
  EXPECT_THAT(Relation(kBroad, kNarrow), IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(Relation(kBroad, kBroad), IsOkAndHolds(RuleRelation::kRepeats));
}

TEST(CompareRulesTest, ABroaderDutyRepeatsANarrowerOneAndNotTheReverse) {
  constexpr std::string_view kBroad = "An author must write a test.";
  constexpr std::string_view kNarrow = "An author must write a large test.";
  EXPECT_THAT(Relation(kBroad, kNarrow), IsOkAndHolds(RuleRelation::kRepeats));
  EXPECT_THAT(Relation(kNarrow, kBroad), IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(Relation("The gate must run each large test.",
                       "The gate must run each test."),
              IsOkAndHolds(RuleRelation::kRepeats));
}

TEST(CompareRulesTest, WhatNarrowsANounNarrowsARule) {
  constexpr std::string_view kBan =
      "An agent must not push the branch of an author.";
  EXPECT_THAT(Relation("An agent may push the main of an author.", kBan),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("An agent may push the main of a reader.", kBan),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, AStateNarrowsARule) {
  constexpr std::string_view kFirst = "An agent must first run a test.";
  EXPECT_THAT(Relation("An author must first run a test.", kFirst),
              IsOkAndHolds(RuleRelation::kRepeats));
  EXPECT_THAT(Relation(kFirst, "An agent must run a test."),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, RulesUnderOneConditionAreCompared) {
  constexpr std::string_view kBan =
      "When a test fails, an agent must not push a branch.";
  EXPECT_THAT(
      Relation("When a test fails, an author must not push a branch.", kBan),
      IsOkAndHolds(RuleRelation::kRepeats));
  EXPECT_THAT(Relation("When a test fails, an author may push a branch.", kBan),
              IsOkAndHolds(RuleRelation::kConflict));
}

TEST(CompareRulesTest, AConditionNarrowsARule) {
  constexpr std::string_view kAlways = "An agent must not push main.";
  constexpr std::string_view kSometimes =
      "When a test fails, an agent must not push main.";
  EXPECT_THAT(Relation(kSometimes, kAlways),
              IsOkAndHolds(RuleRelation::kRepeats));
  EXPECT_THAT(Relation(kAlways, kSometimes), IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(Relation("An agent may push main.", kSometimes),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, APhraseNarrowsARule) {
  constexpr std::string_view kBan = "Code must not use a timer in a test.";
  EXPECT_THAT(Relation("Code may use a timer in a large test.", kBan),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("Code may use a timer in a tool.", kBan),
              IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(Relation("Code may use a timer.", kBan),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, APhraseThatExcludesIsNotNarrowedByANarrowerNoun) {
  for (std::string_view phrase : {"without", "outside", "before", "until"}) {
    std::string broad =
        absl::StrCat("An agent must not push main ", phrase, " a test.");
    std::string narrow =
        absl::StrCat("An agent must not push main ", phrase, " a large test.");
    EXPECT_THAT(Relation(narrow, broad), IsOkAndHolds(RuleRelation::kNone))
        << phrase;
    EXPECT_THAT(Relation(broad, narrow), IsOkAndHolds(RuleRelation::kNone))
        << phrase;
  }
}

TEST(CompareRulesTest, APermissionOnlySomewhereRepeatsNoBroaderOne) {
  constexpr std::string_view kNarrow =
      "Code may use a timer only in a large test.";
  EXPECT_THAT(Relation(kNarrow, "Code may use a timer only in a test."),
              IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(Relation(kNarrow, "Code may use a timer."),
              IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(
      Relation(kNarrow, "Code may use a tool or a timer only in a large test."),
      IsOkAndHolds(RuleRelation::kRepeats));
}

TEST(CompareRulesTest, ADutyWithAChoiceIsNotADutyToTakeOneOfThem) {
  for (std::string_view choice : {"An author must write a test or a tool.",
                                  "An author should write a test or a tool.",
                                  "An author must write, run or fix a test.",
                                  "An author or a tool must write a test."}) {
    std::string duty = absl::StrContains(choice, "should")
                           ? "An author should write a test."
                           : "An author must write a test.";
    EXPECT_THAT(Relation(duty, choice), IsOkAndHolds(RuleRelation::kNone))
        << choice;
    EXPECT_THAT(Relation(choice, duty), IsOkAndHolds(RuleRelation::kRepeats))
        << choice;
    EXPECT_THAT(Relation(choice, "An author must not write a test."),
                IsOkAndHolds(RuleRelation::kNone))
        << choice;
  }
}

TEST(CompareRulesTest, ADutyWithAChoiceConflictsWithABanOnEachPartOfIt) {
  EXPECT_THAT(Relation("An author must write a test or a tool.",
                       "An author must not write a tool or a test."),
              IsOkAndHolds(RuleRelation::kConflict));
}

TEST(CompareRulesTest, ADutyTowardsTwoThingsHoldsForEach) {
  constexpr std::string_view kBoth = "An author must write a test and a tool.";
  EXPECT_THAT(Relation("An author must write a tool.", kBoth),
              IsOkAndHolds(RuleRelation::kRepeats));
  EXPECT_THAT(Relation(kBoth, "An author must not write a tool."),
              IsOkAndHolds(RuleRelation::kConflict));
}

TEST(CompareRulesTest, ADutyInTwoPlacesDoesNotFollowFromADutyInOne) {
  EXPECT_THAT(Relation("An author must run the tool in a test and a gate.",
                       "An author must run the tool in a test."),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, ABanOnTwoPlacesAtOnceDoesNotFollowFromABanOnAThird) {
  EXPECT_THAT(Relation("Code must not use a tool in a string and a gate.",
                       "Code must not use a tool in a test."),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, ADutyInOnePlaceOnlyDoesNotFollowFromOneInABroader) {
  EXPECT_THAT(Relation("Code must use a timer only in a large test.",
                       "Code must use a timer only in a test."),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, ADutyOfAGroupConflictsWithABanOnAMember) {
  EXPECT_THAT(
      Relation("An agent must push main.", "An author must not push main."),
      IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("An agent should push main.",
                       "An author must not push a branch."),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(
      Relation("An agent may push main.", "An author must not push main."),
      IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(
      Relation("An agent must push a branch.", "An author must not push main."),
      IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, ADutyConflictsWithABanUnderACondition) {
  constexpr std::string_view kDuty = "An agent must run the test.";
  EXPECT_THAT(
      Relation(kDuty, "When a test fails, an agent must not run the test."),
      IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("When a test fails, an agent must run the test.",
                       "When a gate fails, an agent must not run the test."),
              IsOkAndHolds(RuleRelation::kNone));
  EXPECT_THAT(
      Relation(kDuty, "When a test fails, only Integration may run the test."),
      IsOkAndHolds(RuleRelation::kConflict));
}

TEST(CompareRulesTest, ADutyTowardsEachThingIsOneWithShouldToo) {
  EXPECT_THAT(Relation("The gate should run each test.",
                       "The gate must not run a large test."),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("An agent must run each test.",
                       "Only Integration may run a large test."),
              IsOkAndHolds(RuleRelation::kConflict));
  EXPECT_THAT(Relation("The gate must run each test.",
                       "The gate must not run a large test in a tool."),
              IsOkAndHolds(RuleRelation::kNone));
}

TEST(CompareRulesTest, ADefinitionIsComparedWithNothing) {
  EXPECT_THAT(Relation("A timeout is not a time bound.",
                       "Code must not depend on a timeout."),
              IsOkAndHolds(RuleRelation::kNone));
}

}  // namespace
}  // namespace dcfs
