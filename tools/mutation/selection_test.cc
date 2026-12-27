// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/selection.h"

#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/equivalent.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/test_mutants.h"

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): the lines, seeds
// and counts of the mutants that a test makes.
namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Ge;
using ::testing::IsEmpty;
using ::testing::Le;
using ::testing::Ne;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAreArray;

absl::btree_set<std::string> OperatorsOf(
    const std::vector<PlannedMutant> &mutants) {
  absl::btree_set<std::string> operators;
  for (const PlannedMutant &planned : mutants) {
    operators.insert(planned.mutant.operator_name);
  }
  return operators;
}

TEST(ParsePartTest, WantsKOfN) {
  for (std::string_view bad : {"0/7", "8/7", "x", "1/", "1/2/3", "x/3", ""}) {
    EXPECT_THAT(ParsePart(bad), StatusIs(absl::StatusCode::kInvalidArgument))
        << bad;
  }
  ASSERT_OK_AND_ASSIGN(PartOf part, ParsePart("3/7"));
  EXPECT_EQ(part.part, 3);
  EXPECT_EQ(part.count, 7);
}

TEST(SampleMutantsTest, TakesOneMutantOfALine) {
  std::vector<PlannedMutant> sample =
      SampleMutants(TestMutantsOfTwoFunctions(), 1, std::nullopt);
  absl::btree_set<std::pair<std::string, int>> lines;
  for (const PlannedMutant &planned : sample) {
    lines.emplace(planned.mutant.file, planned.mutant.line);
  }
  EXPECT_THAT(sample, SizeIs(16));
  EXPECT_THAT(lines, SizeIs(16));
}

TEST(SampleMutantsTest, BoundsAFunctionAndTakesSeveralOperators) {
  std::vector<PlannedMutant> sample =
      SampleMutants(TestMutantsOfTwoFunctions(), 1, 3);
  absl::btree_map<std::string, std::vector<PlannedMutant>> by_function;
  for (const PlannedMutant &planned : sample) {
    by_function[planned.mutant.function].push_back(planned);
  }
  ASSERT_THAT(by_function, SizeIs(2));
  EXPECT_THAT(by_function["a"], SizeIs(3));
  EXPECT_THAT(by_function["b"], SizeIs(3));
  EXPECT_THAT(OperatorsOf(by_function["a"]), SizeIs(Ge(2)));
}

// A bound of one must not always take the first operator of the alphabet.
TEST(SampleMutantsTest, TakesAnotherOperatorForAnotherSeed) {
  std::vector<PlannedMutant> mutants;
  for (std::string_view name : {"constant", "enum-swap", "logical", "negate",
                                "relational", "status-return", "swap-args"}) {
    int line = static_cast<int>(mutants.size()) + 1;
    mutants.push_back(TestMutant({.line = line,
                                  .operator_name = std::string(name),
                                  .before = absl::StrCat("b", line),
                                  .after = std::string(name)}));
  }
  constexpr int kSeeds = 30;
  absl::btree_set<std::string> taken;
  for (int seed = 1; seed < kSeeds; ++seed) {
    std::vector<PlannedMutant> sample = SampleMutants(mutants, seed, 1);
    ASSERT_THAT(sample, SizeIs(1));
    taken.insert(sample[0].mutant.operator_name);
  }
  EXPECT_THAT(taken, SizeIs(Ge(4)));
  EXPECT_THAT(taken, Contains("status-return"));
}

TEST(SampleMutantsTest, DependsOnTheSeedAndNotOnTheLines) {
  std::vector<PlannedMutant> mutants = TestMutantsOfTwoFunctions();
  std::vector<std::string> sample = KeysOf(SampleMutants(mutants, 1, 3));
  EXPECT_EQ(sample, KeysOf(SampleMutants(mutants, 1, 3)));
  EXPECT_THAT(KeysOf(SampleMutants(mutants, 2, 3)), Ne(sample));
  // Code above them that grows moves them all.
  constexpr int kMoved = 90;
  for (PlannedMutant &planned : mutants) {
    planned.mutant.line += kMoved;
    planned.mutant.start += kMoved;
    planned.mutant.end += kMoved;
  }
  EXPECT_EQ(sample, KeysOf(SampleMutants(mutants, 1, 3)));
}

TEST(TakeInTurnsTest, TakesSeveralOperatorsAndAlwaysTheSame) {
  std::vector<PlannedMutant> sample =
      SampleMutants(TestMutantsOfTwoFunctions(), 1, std::nullopt);
  std::vector<PlannedMutant> taken = TakeInTurns(sample, 5, 1);
  EXPECT_THAT(taken, SizeIs(5));
  EXPECT_THAT(OperatorsOf(taken), SizeIs(Ge(3)));
  EXPECT_EQ(KeysOf(taken), KeysOf(TakeInTurns(sample, 5, 1)));
}

TEST(TakeInTurnsTest, TakesAllOfFewer) {
  std::vector<PlannedMutant> mutants = TestMutantsOfTwoFunctions();
  EXPECT_THAT(TakeInTurns(mutants, 1000, 1), SizeIs(mutants.size()));
}

constexpr int kGroups = 7;

// Of each function named by a letter, 39 lines with three mutants.
std::vector<PlannedMutant> ManyMutants(std::string_view functions) {
  constexpr int kLines = 39;
  std::vector<PlannedMutant> mutants;
  for (char function : functions) {
    for (int line = 1; line <= kLines; ++line) {
      for (int each = 0; each < 3; ++each) {
        mutants.push_back(
            TestMutant({.file = absl::StrCat(
                            "dcfs/", std::string_view(&function, 1), ".cc"),
                        .function = std::string(1, function),
                        .line = line,
                        .before = absl::StrCat("x", line),
                        .after = absl::StrCat("y", each)}));
      }
    }
  }
  return mutants;
}

TEST(GroupOfTest, DependsOnTheKeyAlone) {
  PlannedMutant mutant = TestMutant({});
  int group = GroupOf(mutant, kGroups);
  mutant.mutant.line = 500;
  mutant.mutant.start = 5000;
  mutant.mutant.nth = 2;
  mutant.id = 9;
  EXPECT_EQ(GroupOf(mutant, kGroups), group);
}

// Shared with the runs before the C++ tester: a mutant that changed its group
// would read as a survivor that is gone, and one that is new.
TEST(GroupOfTest, IsTheGroupOfEarlierRuns) {
  std::vector<int> groups;
  for (int line = 1; line <= 6; ++line) {
    groups.push_back(
        GroupOf(TestMutant({.line = line, .before = absl::StrCat("x", line)}),
                kGroups));
  }
  EXPECT_THAT(groups, ElementsAre(2, 3, 6, 1, 1, 2));
}

TEST(MutantsOfGroupTest, TheGroupsTileTheMutantsEvenly) {
  std::vector<PlannedMutant> mutants = ManyMutants("abcdefgh");
  std::vector<std::string> found;
  std::vector<size_t> sizes;
  for (int group = 1; group <= kGroups; ++group) {
    ASSERT_OK_AND_ASSIGN(
        std::vector<PlannedMutant> mine,
        MutantsOfGroup(mutants, {}, {.part = group, .count = kGroups}));
    sizes.push_back(mine.size());
    absl::c_copy(KeysOf(mine), std::back_inserter(found));
  }
  EXPECT_THAT(found, UnorderedElementsAreArray(KeysOf(mutants)));
  double mean = static_cast<double>(mutants.size()) / kGroups;
  EXPECT_THAT(sizes, Each(AllOf(Ge(0.7 * mean), Le(1.3 * mean))));
}

TEST(MutantsOfGroupTest, AnAddedFunctionMovesNoOtherMutant) {
  std::vector<PlannedMutant> before = ManyMutants("abcd");
  std::vector<PlannedMutant> after = ManyMutants("abcde");
  for (int group = 1; group <= kGroups; ++group) {
    PartOf part = {.part = group, .count = kGroups};
    ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> old,
                         MutantsOfGroup(before, {}, part));
    ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> now,
                         MutantsOfGroup(after, {}, part));
    std::erase_if(now, [](const PlannedMutant &planned) {
      return planned.mutant.function == "e";
    });
    EXPECT_EQ(KeysOf(now), KeysOf(old));
  }
}

TEST(MutantsOfGroupTest, RefusesTwoMutantsOfOneIdentity) {
  std::vector<PlannedMutant> mutants = ManyMutants("a");
  PartOf group = {.part = GroupOf(mutants[0], kGroups), .count = kGroups};
  EXPECT_THAT(MutantsOfGroup(mutants, {}, group), IsOk());
  PlannedMutant again = mutants[0];
  again.mutant.start = 99;
  mutants.push_back(again);
  EXPECT_THAT(MutantsOfGroup(mutants, {}, group),
              StatusIs(::testing::_, ::testing::HasSubstr(again.mutant.key)));
}

TEST(MutantsOfGroupTest, KeepsTheEquivalentOnes) {
  std::vector<PlannedMutant> mutants = ManyMutants("ab");
  std::vector<EquivalentMutant> entries = {{.file = "dcfs/a.cc",
                                            .function = "a",
                                            .op = "relational",
                                            .before = "x1",
                                            .after = "y0",
                                            .reason = "r"}};
  size_t count = 0;
  for (int group = 1; group <= kGroups; ++group) {
    ASSERT_OK_AND_ASSIGN(
        std::vector<PlannedMutant> mine,
        MutantsOfGroup(mutants, entries, {.part = group, .count = kGroups}));
    count += mine.size();
  }
  EXPECT_EQ(count, mutants.size());
}

TEST(SelectChangedTest, LeavesNothingOutWithoutABudget) {
  std::vector<PlannedMutant> mutants = ManyMutants("a");
  ChangedSelection one = SelectChanged(mutants, {}, 1, std::nullopt);
  EXPECT_THAT(one.chosen, SizeIs(mutants.size()));
  EXPECT_THAT(one.suppressed, IsEmpty());
  EXPECT_EQ(one.not_run, size_t{0});
  EXPECT_EQ(KeysOf(one.chosen),
            KeysOf(SelectChanged(mutants, {}, 2, std::nullopt).chosen));
}

TEST(SelectChangedTest, SaysWhatIsOverTheBudget) {
  // A sample has one mutant of each of the 39 lines.
  ChangedSelection selection = SelectChanged(ManyMutants("a"), {}, 1, 30);
  EXPECT_THAT(selection.chosen, SizeIs(30));
  EXPECT_EQ(selection.not_run, size_t{9});
}

// An equivalent mutant that took the place of a live one on its line would hide
// it.
TEST(SelectChangedTest, AnEquivalentMutantTakesNoPlace) {
  std::vector<PlannedMutant> mutants = {
      TestMutant({}), TestMutant({.before = ">", .after = ">="})};
  std::vector<EquivalentMutant> entries = {{.file = "dcfs/a.cc",
                                            .function = "f",
                                            .op = "relational",
                                            .before = "<",
                                            .after = "<=",
                                            .reason = "r"}};
  constexpr int kSeeds = 40;
  for (int seed = 1; seed < kSeeds; ++seed) {
    ChangedSelection selection = SelectChanged(mutants, entries, seed, 30);
    EXPECT_THAT(KeysOf(selection.chosen), ElementsAre(mutants[1].mutant.key));
    EXPECT_THAT(selection.suppressed, SizeIs(1));
  }
}

TEST(ShardOfTest, OfCppHasARunOfIds) {
  std::vector<PlannedMutant> mutants(277);
  NumberMutants(mutants);
  std::vector<int> ids;
  for (int part = 1; part <= 6; ++part) {
    std::vector<int> mine = IdsOf(ShardOf(mutants, {.part = part, .count = 6}));
    EXPECT_THAT(mine, SizeIs(AllOf(Ge(46), Le(47))));
    absl::c_copy(mine, std::back_inserter(ids));
  }
  // In order, so each shard is a run.
  EXPECT_EQ(ids, IdsOf(mutants));
}

TEST(ShardOfTest, OfTlaSharesOutEachModule) {
  std::vector<PlannedMutant> mutants;
  for (std::string_view file : {"formal/a.tla", "formal/b.tla"}) {
    for (int line = 1; line <= 7; ++line) {
      mutants.push_back(TestMutant({.file = std::string(file), .line = line}));
      mutants.back().language = MutantLanguage::kTla;
    }
  }
  NumberMutants(mutants);
  std::vector<int> ids;
  for (int part = 1; part <= 3; ++part) {
    std::vector<PlannedMutant> mine =
        ShardOf(mutants, {.part = part, .count = 3});
    absl::c_copy(IdsOf(mine), std::back_inserter(ids));
    auto of_a = absl::c_count_if(mine, [](const PlannedMutant &planned) {
      return planned.mutant.file == "formal/a.tla";
    });
    EXPECT_THAT(of_a, AllOf(Ge(2), Le(3)));
    EXPECT_THAT(mine, SizeIs(AllOf(Ge(4), Le(5))));
  }
  EXPECT_THAT(ids, UnorderedElementsAreArray(IdsOf(mutants)));
}

}  // namespace
}  // namespace dcfs
// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)
