// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The mutants of $SNIPPETS, which has the constructs of the model, and of the
// modules $DCFS_MODULES of the model itself.
#include "tools/mutation/tla_operators.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/tla_module.h"
#include "tools/mutation/tla_rules.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// "BEFORE => AFTER" of each mutant that `operator_name` makes in `function`.
std::vector<std::string> Changes(const std::vector<Mutant> &mutants,
                                 std::string_view function,
                                 std::string_view operator_name) {
  std::vector<std::string> changes;
  for (const Mutant &mutant : mutants) {
    if (mutant.function != function || mutant.operator_name != operator_name) {
      continue;
    }
    changes.push_back(absl::StrCat(OneSpaced(mutant.before), " => ",
                                   OneSpaced(mutant.replacement)));
  }
  return changes;
}

std::vector<Mutant> MutantsOf(std::string_view source) {
  auto mutants = TlaMutants({.file = "m.tla", .source = source});
  if (!mutants.ok()) {
    ADD_FAILURE() << mutants.status();
    return {};
  }
  return *mutants;
}

class SnippetsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(source_,
                         ScriptReadFile(ScriptPathFromEnv("SNIPPETS")));
    ASSERT_OK_AND_ASSIGN(std::string sets_text,
                         ScriptReadFile(ScriptPathFromEnv("TLA_SETS")));
    ASSERT_OK_AND_ASSIGN(sets_, ParseTlaSets(sets_text));
    ASSERT_OK_AND_ASSIGN(mutants_, TlaMutants({.file = "formal/snippets.tla",
                                               .source = source_,
                                               .sets = sets_}));
  }

  std::vector<std::string> ChangesIn(std::string_view function,
                                     std::string_view operator_name) const {
    return Changes(mutants_, function, operator_name);
  }

  std::string source_;
  std::vector<std::vector<std::string>> sets_;
  std::vector<Mutant> mutants_;
};

TEST_F(SnippetsTest, NoMutantIsInACommentOrOutsideADefinition) {
  std::string masked = MaskTla(source_);
  ASSERT_THAT(mutants_, Not(IsEmpty()));
  for (const Mutant &mutant : mutants_) {
    SCOPED_TRACE(mutant.key);
    EXPECT_THAT(mutant.function, Not(IsEmpty()));
    EXPECT_EQ(source_.substr(mutant.start, mutant.end - mutant.start),
              mutant.before);
    EXPECT_NE(mutant.before, mutant.replacement);
    // A masked comment is blank.
    EXPECT_THAT(OneSpaced(std::string_view(masked).substr(
                    mutant.start, mutant.end - mutant.start)),
                Not(IsEmpty()));
  }
}

TEST_F(SnippetsTest, PureOperandsAreNegated) {
  EXPECT_THAT(ChangesIn("RNProbe", "negate"),
              ElementsAre("At(p, \"RN_probe\") => ~(At(p, \"RN_probe\"))"));
  EXPECT_THAT(ChangesIn("Commit", "negate"), ElementsAre("sync => ~(sync)"));
  EXPECT_THAT(
      ChangesIn("CanFill", "negate"),
      UnorderedElementsAre(
          "BugUnguardedFills => ~(BugUnguardedFills)",
          "(inflight = 0 /\\ seq <= s) => ~((inflight = 0 /\\ seq <= s))",
          "inflight = 0 => ~(inflight = 0)", "seq <= s => ~(seq <= s)"));
}

TEST_F(SnippetsTest, GuardsAndConjunctsAreDroppedButNoEffectIs) {
  EXPECT_THAT(ChangesIn("RNProbe", "drop-guard"),
              ElementsAre("At(p, \"RN_probe\") => TRUE"));
  EXPECT_THAT(ChangesIn("Safe", "drop-conjunct"), SizeIs(4));
  EXPECT_THAT(ChangesIn("At", "drop-conjunct"),
              ElementsAre("ps[p].pc = label => TRUE", "Free(p) => TRUE",
                          "mode = \"up\" => TRUE"));
  for (const Mutant &mutant : mutants_) {
    if (mutant.replacement != "TRUE" || mutant.operator_name == "constant" ||
        mutant.operator_name == "durability") {
      continue;
    }
    EXPECT_THAT(mutant.before,
                AllOf(Not(HasSubstr("'")), Not(HasSubstr("Unchanged")),
                      Not(HasSubstr("UNCHANGED")), Not(HasSubstr("Commit"))));
  }
}

TEST_F(SnippetsTest, DisjunctsOfTheNextStateRelationAreDropped) {
  EXPECT_THAT(
      ChangesIn("Next", "drop-disjunct"),
      AllOf(Contains("Arrive(p) => FALSE"),
            Contains("ResolveProbe(p) => FALSE"), Contains("FRead => FALSE"),
            Contains("Recover => FALSE"), Contains("AtimeExpiry => FALSE"),
            // The nested list as a whole.
            Contains(AllOf(HasSubstr("Arrive"), HasSubstr("SyncClearDirty")))));
}

TEST_F(SnippetsTest, AWholeJunctionIsSwappedIfItIsPure) {
  EXPECT_THAT(ChangesIn("Owns", "swap-junction"),
              ElementsAre("inflight = 1 /\\ seq = r.mseq => "
                          "inflight = 1 \\/ seq = r.mseq"));
  EXPECT_THAT(ChangesIn("CanFill", "swap-junction"),
              UnorderedElementsAre(
                  "BugUnguardedFills \\/ (inflight = 0 /\\ seq <= s) => "
                  "BugUnguardedFills /\\ (inflight = 0 /\\ seq <= s)",
                  "inflight = 0 /\\ seq <= s => inflight = 0 \\/ seq <= s"));
  std::vector<std::string> safe = ChangesIn("Safe", "swap-junction");
  ASSERT_THAT(safe, SizeIs(1));
  std::vector<std::string> sides = absl::StrSplit(safe[0], " => ");
  EXPECT_THAT(sides[1], Not(HasSubstr("/\\")));
  EXPECT_EQ(std::vector<std::string>(absl::StrSplit(sides[1], "\\/")).size(),
            5U);
  // The list of each has an effect. In BeginMutation, one operand has a pure
  // chain.
  EXPECT_THAT(ChangesIn("RNProbe", "swap-junction"), IsEmpty());
  EXPECT_THAT(ChangesIn("Bump", "swap-junction"), IsEmpty());
  EXPECT_THAT(ChangesIn("BeginMutation", "swap-junction"),
              ElementsAre("durableD \\/ sync => durableD /\\ sync"));
}

TEST_F(SnippetsTest, ComparisonsButNoAssignmentsAreReplaced) {
  EXPECT_THAT(ChangesIn("CanFill", "relational"),
              ElementsAre("= => #", "<= => <"));
  EXPECT_THAT(ChangesIn("Commit", "relational"), IsEmpty());
  // The `=` of `o = NoObj`, not that of `!.dent[n] =`.
  EXPECT_THAT(ChangesIn("RNCommit", "relational"), ElementsAre("= => #"));
  EXPECT_THAT(ChangesIn("Bump", "relational"), IsEmpty());
}

TEST_F(SnippetsTest, ConstantsBecomeTheirNeighbours) {
  EXPECT_THAT(ChangesIn("Count", "constant"),
              ElementsAre("1 => 0", "1 => 2", "2 => 1", "2 => 3"));
  EXPECT_THAT(ChangesIn("Ranges", "constant"), IsEmpty());
  EXPECT_THAT(ChangesIn("Safe", "constant"),
              AllOf(Contains("FALSE => TRUE"), Contains("\"seq\" => \"ext4\""),
                    Contains("\"seq\" => \"metaprefix\"")));
  EXPECT_THAT(
      ChangesIn("RNCommit", "constant"),
      AllOf(Contains("Absent => NoRow"), Contains("Absent => Unknown")));
}

TEST_F(SnippetsTest, TheDurabilityOfACommitIsReplaced) {
  EXPECT_THAT(ChangesIn("RNCommit", "durability"),
              ElementsAre("FALSE => TRUE"));
  EXPECT_THAT(ChangesIn("BeginMutation", "durability"),
              ElementsAre("sync => FALSE"));
  // Its definition is no call.
  EXPECT_THAT(ChangesIn("Commit", "durability"), IsEmpty());
}

TEST_F(SnippetsTest, ElementsOfATupleAreDroppedAndSwapped) {
  EXPECT_THAT(ChangesIn("Pair", "drop-step"),
              ElementsAre("bCur, => ", ", bSeq => "));
  EXPECT_THAT(ChangesIn("Pair", "swap-step"),
              ElementsAre("bCur, bSeq => bSeq, bCur"));
  for (std::string_view function : {"Frame", "UnchangedBacking"}) {
    EXPECT_THAT(ChangesIn(function, "drop-step"), IsEmpty());
    EXPECT_THAT(ChangesIn(function, "swap-step"), IsEmpty());
  }
  // RNCommit goes on to r.cont, which is no label: there is no step to skip to.
  EXPECT_THAT(ChangesIn("RNProbe", "drop-step"), IsEmpty());
}

TEST_F(SnippetsTest, OnlyChangedDefinitionsHaveMutants) {
  std::vector<std::string> lines = absl::StrSplit(source_, '\n');
  auto owns = absl::c_find_if(
      lines, [](std::string_view line) { return line.starts_with("Owns("); });
  int line = static_cast<int>(owns - lines.begin()) + 1;
  std::vector<LineRange> changed = {{.first = line, .last = line}};
  ASSERT_OK_AND_ASSIGN(
      std::vector<Mutant> mutants,
      TlaMutants({.file = "s.tla", .source = source_, .changed = changed}));
  EXPECT_THAT(mutants,
              AllOf(Not(IsEmpty()), Each(Field(&Mutant::function, "Owns"))));
  changed = {{.first = 1, .last = 1}};
  EXPECT_THAT(
      TlaMutants({.file = "s.tla", .source = source_, .changed = changed}),
      ::absl_testing::IsOkAndHolds(IsEmpty()));
}

TEST(TlaOperatorsTest, AChainSwapsAllItsOperatorsAtOnce) {
  std::vector<Mutant> mutants = MutantsOf("Z == a /\\ b /\\ c\nY == a \\/ b\n");
  EXPECT_THAT(Changes(mutants, "Z", "swap-junction"),
              ElementsAre("a /\\ b /\\ c => a \\/ b \\/ c"));
  EXPECT_THAT(Changes(mutants, "Y", "swap-junction"),
              ElementsAre("a \\/ b => a /\\ b"));
}

TEST(TlaOperatorsTest, OperandsBesideALooserOperatorAreLeftAlone) {
  std::vector<Mutant> mutants =
      MutantsOf("A == a /\\ b \\/ c\nB == \\E x \\in S : a /\\ b\n");
  EXPECT_THAT(mutants, IsEmpty());
}

TEST(TlaOperatorsTest, AListOfOneConjunctHasNothingToDrop) {
  EXPECT_THAT(MutantsOf("Z ==\n    /\\ a < b\n"),
              ElementsAre(Field(&Mutant::op, "relational < -> <=")));
}

TEST(TlaOperatorsTest, TheConditionOfAnOuterIfIsNegatedWhole) {
  EXPECT_THAT(Changes(MutantsOf("A == IF IF a THEN b ELSE c THEN d ELSE e\n"),
                      "A", "negate"),
              UnorderedElementsAre(
                  "IF a THEN b ELSE c => ~(IF a THEN b ELSE c)", "a => ~(a)"));
}

TEST(TlaOperatorsTest, AnEffectOfAnExtendedModuleIsNoGuard) {
  constexpr std::string_view kSource =
      "Act == /\\ Step /\\ y > 0\n       /\\ z = 1\n";
  EXPECT_THAT(Changes(MutantsOf(kSource), "Act", "drop-conjunct"),
              Contains("Step => TRUE"));
  std::vector<std::string> extended = {"Step == x' = 1\n"};
  ASSERT_OK_AND_ASSIGN(
      std::vector<Mutant> mutants,
      TlaMutants({.file = "a.tla", .source = kSource, .extended = extended}));
  EXPECT_THAT(Changes(mutants, "Act", "drop-guard"),
              AllOf(Contains("z = 1 => TRUE"), Not(Contains("Step => TRUE"))));
}

TEST(TlaOperatorsTest, AStepIsSkippedForItsOnlySuccessor) {
  std::vector<Mutant> mutants = MutantsOf(
      "A(p) ==\n    /\\ At(p, \"X\")\n    /\\ ps' = [ps EXCEPT !.pc = \"Y\"]\n"
      "B(p) ==\n    /\\ At(p, \"W\")\n    /\\ ps' = [ps EXCEPT !.pc = "
      "\"X\"]\n");
  EXPECT_THAT(Changes(mutants, "B", "drop-step"),
              ElementsAre("\"X\" => \"Y\""));
  EXPECT_THAT(Changes(mutants, "A", "drop-step"), IsEmpty());
}

class TlaEqualSignTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(TlaEqualSignTest, OnlyTheComparisonsChange) {
  EXPECT_THAT(Changes(MutantsOf(GetParam().input), "A", "relational"),
              ElementsAre("= => #", "= => #"));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, TlaEqualSignTest,
                         testing::Values(
                             bedrock::NamedInput<std::string>{
                                 "AnExceptPathWithAnIndexIsNoComparison",
                                 "A == [f EXCEPT ![a].b[c = d] = e = g]\n"},
                             bedrock::NamedInput<std::string>{
                                 "AnEqualSignAfterAnotherIsAComparison",
                                 "A == = b = c\n"}),
                         bedrock::CaseName());

TEST(TlaOperatorsTest, EqualMutantsOfADefinitionAreCounted) {
  std::vector<Mutant> mutants = MutantsOf("A == f(a < b, c < d)\n");
  ASSERT_THAT(mutants, SizeIs(2));
  EXPECT_EQ(mutants[0].key, "m.tla | A | relational < -> <= | < | <=");
  EXPECT_EQ(mutants[1].key, mutants[0].key);
  EXPECT_EQ(mutants[0].nth, 1);
  EXPECT_EQ(mutants[1].nth, 2);
}

TEST(TlaOperatorsTest, AridPartsHaveNoMutants) {
  std::vector<Mutant> marked = MutantsOf(
      "A ==\n    x < y\n\\* mutation: arid begin the log is not behavior\n"
      "B ==\n    x < y\n\\* mutation: arid end\nC ==\n    x < y\n"
      "D ==\n    /\\ x < y \\* mutation: arid a counter\n    /\\ p = q\n");
  absl::btree_set<std::string> functions;
  for (const Mutant &mutant : marked) functions.insert(mutant.function);
  EXPECT_THAT(functions, UnorderedElementsAre("A", "C", "D"));
  EXPECT_THAT(Changes(marked, "D", "relational"), ElementsAre("= => #"));

  ASSERT_OK_AND_ASSIGN(TlaAridRules arid,
                       TlaAridRules::Parse("def-regex ^Crash | a view\n"));
  std::vector<std::string> views = {"View"};
  ASSERT_OK_AND_ASSIGN(
      std::vector<Mutant> mutants,
      TlaMutants({.file = "a.tla",
                  .source = "View == x < y\nCrashImage == x < y\n"
                            "Other == x < y\n",
                  .arid = &arid,
                  .views = views}));
  EXPECT_THAT(mutants, ElementsAre(Field(&Mutant::function, "Other")));
}

TEST(TlaOperatorsTest, ABadMarkIsAnError) {
  EXPECT_THAT(TlaMutants({.file = "a.tla",
                          .source = "\\* mutation: arid end\nA == x < y\n"}),
              ::absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
}

class ModelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    for (std::string_view path :
         absl::StrSplit(ScriptEnv("DCFS_MODULES"), ' ')) {
      ASSERT_OK_AND_ASSIGN(std::string source, ScriptReadFile(path));
      sources_.push_back(source);
      ASSERT_OK_AND_ASSIGN(std::vector<Mutant> mutants,
                           TlaMutants({.file = path, .source = source}));
      mutants_.push_back(mutants);
    }
  }

  // The mutants of each source, in their order.
  std::vector<std::string> sources_;
  std::vector<std::vector<Mutant>> mutants_;
};

TEST_F(ModelTest, EveryOperatorHasSites) {
  absl::btree_set<std::string> operators;
  size_t count = 0;
  for (const std::vector<Mutant> &mutants : mutants_) {
    count += mutants.size();
    for (const Mutant &mutant : mutants) {
      operators.insert(mutant.operator_name);
    }
  }
  // The model has a tuple only under UNCHANGED, so swap-step has none.
  EXPECT_THAT(operators, ::testing::IsSupersetOf(
                             {"negate", "drop-guard", "drop-conjunct",
                              "drop-disjunct", "swap-junction", "relational",
                              "constant", "durability", "drop-step"}));
  // chosen: far below the number of them, so that a scanner that loses most of
  // the model does not pass.
  constexpr size_t kFewest = 800;
  EXPECT_GT(count, kFewest);
}

TEST_F(ModelTest, BracketsStayBalanced) {
  auto open = [](std::string_view text) {
    std::vector<ptrdiff_t> counts;
    for (std::string_view pair : {"()", "[]", "{}"}) {
      counts.push_back(absl::c_count(text, pair.front()) -
                       absl::c_count(text, pair.back()));
    }
    return counts;
  };
  for (const std::vector<Mutant> &mutants : mutants_) {
    for (const Mutant &mutant : mutants) {
      EXPECT_EQ(open(MaskTla(mutant.before)), open(MaskTla(mutant.replacement)))
          << mutant.key;
    }
  }
}

TEST_F(ModelTest, TheDurablePointOfASyncIsMutated) {
  std::vector<std::string> changes;
  for (const std::vector<Mutant> &mutants : mutants_) {
    for (std::string &change : Changes(mutants, "S2", "durability")) {
      changes.push_back(change);
    }
  }
  EXPECT_THAT(changes, ElementsAre("r.kind \\in ClientSyncKinds => FALSE"));
}

TEST_F(ModelTest, KeysStayWhenTheCodeMoves) {
  for (size_t i = 0; i < sources_.size(); ++i) {
    ASSERT_THAT(mutants_[i], Not(IsEmpty()));
    std::string moved_source = absl::StrCat("\n\n", sources_[i]);
    ASSERT_OK_AND_ASSIGN(
        std::vector<Mutant> moved,
        TlaMutants({.file = mutants_[i][0].file, .source = moved_source}));
    ASSERT_EQ(moved.size(), mutants_[i].size());
    for (size_t j = 0; j < moved.size(); ++j) {
      EXPECT_EQ(moved[j].key, mutants_[i][j].key);
      EXPECT_EQ(moved[j].nth, mutants_[i][j].nth);
      EXPECT_EQ(moved[j].line, mutants_[i][j].line + 2);
    }
  }
}

// A definition that the parser of TLA+ would refuse has no mutant of what is
// missing, and one that is odd has none of what it is not.
TEST(TlaMutantsTest, NoMutantIsMadeOfWhatIsNotThere) {
  struct Case {
    std::string_view body;
    std::string_view operator_name;
  };
  for (const Case &each : std::vector<Case>{
           {.body = "IF x", .operator_name = "negate"},
           {.body = "IF THEN", .operator_name = "negate"},
           {.body = "(x /\\ )", .operator_name = "negate"},
           {.body = "<<a, b", .operator_name = "swap-step"},
           {.body = "<<a, a>>", .operator_name = "swap-step"},
           {.body = "<<a, , b>>", .operator_name = "swap-step"},
           {.body = "Commit", .operator_name = "durability"},
           {.body = "Commit + 1", .operator_name = "durability"},
           {.body = "Commit(a)", .operator_name = "durability"},
           {.body = "0..3", .operator_name = "constant"},
           {.body = "f[1]", .operator_name = "constant"},
           {.body = "99999999999999999999", .operator_name = "constant"},
           {.body = "[r EXCEPT !.pc # \"a\"]", .operator_name = "drop-step"},
           {.body = "At + 1 + 2 + 3", .operator_name = "drop-step"}}) {
    EXPECT_THAT(Changes(MutantsOf(absl::StrCat("A == ", each.body, "\n")), "A",
                        each.operator_name),
                IsEmpty())
        << each.body;
  }
  EXPECT_THAT(MutantsOf("A ==\nCommit(x) == Commit(x, y)\n"), IsEmpty());
}

TEST(TlaMutantsTest, ANumberInASumInAnIndexIsChanged) {
  EXPECT_THAT(Changes(MutantsOf("A == f[1 + x]\n"), "A", "constant"),
              ElementsAre("1 => 0", "1 => 2"));
}

TEST(TlaMutantsTest, AMemberOfASetOfTwoHasOneMutant) {
  std::vector<std::vector<std::string>> sets = {{"None", "Some"}};
  ASSERT_OK_AND_ASSIGN(
      std::vector<Mutant> mutants,
      TlaMutants({.file = "m.tla", .source = "A == None\n", .sets = sets}));
  EXPECT_THAT(Changes(mutants, "A", "constant"), ElementsAre("None => Some"));
}

TEST(TlaMutantsTest, ABulletInABracketIsNotOfTheListAroundIt) {
  EXPECT_THAT(Changes(MutantsOf("A ==\n  /\\ (x\n  /\\ y)\n  /\\ z\n  /\\\n"),
                      "A", "negate"),
              ElementsAre("(x /\\ y) => ~((x /\\ y))", "z => ~(z)"));
}

}  // namespace
}  // namespace dcfs
