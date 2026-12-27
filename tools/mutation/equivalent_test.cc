// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// $EQUIVALENT is the repository's own list.
#include "tools/mutation/equivalent.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/test_mutants.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

// The deletion of m.End() in f, and its entry with `more` members.
PlannedMutant Deletion(int nth = 1) {
  return TestMutant({.operator_name = "delete-statement",
                     .op = "delete-call End",
                     .before = "m.End()",
                     .after = "(void)0",
                     .nth = nth});
}
std::string Entry(std::string_view more = "") {
  return absl::StrCat(
      R"js({"file": "dcfs/a.cc", "function": "f", "op": "delete-call End",)js",
      R"js("before": "m.End()", "after": "(void)0", "reason": "why")js", more,
      "}\n");
}

TEST(ParseEquivalentsTest, RefusesAnEntryWithoutAReason) {
  constexpr std::string_view kStart =
      R"js({"file": "a", "function": "f", "op": "o", "before": "b",)js";
  for (std::string_view end :
       {R"js("after": "c"})js", R"js("after": "c", "reason": ""})js",
        R"js("after": "c", "reason": "  "})js"}) {
    EXPECT_THAT(ParseEquivalents(absl::StrCat(kStart, end)),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << end;
  }
}

TEST(ParseEquivalentsTest, RefusesAnEntryWithoutItsTexts) {
  for (std::string_view entry :
       {R"js({"file": "a", "function": "f", "op": "o", "before": "b",
              "reason": "r"})js",
        R"js({"file": "a", "function": "f", "op": "o", "before": "b",
              "after": null, "reason": "r"})js",
        R"js({"file": "a", "function": "f", "op": "o", "before": "",
              "after": "c", "reason": "r"})js",
        R"js({"function": "f", "op": "o", "before": "b", "after": "c",
              "reason": "r"})js",
        R"js({"file": "a", "op": "o", "before": "b", "after": "c",
              "reason": "r"})js",
        R"js({"file": "a", "function": "f", "before": "b", "after": "c",
              "reason": "r"})js",
        "not json"}) {
    // An entry is one line.
    EXPECT_THAT(ParseEquivalents(OneSpaced(entry)),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << entry;
  }
}

TEST(ParseEquivalentsTest, SkipsCommentsAndEmptyLines) {
  ASSERT_OK_AND_ASSIGN(std::vector<EquivalentMutant> entries,
                       ParseEquivalents(absl::StrCat("# c\n\n", Entry())));
  EXPECT_THAT(entries, SizeIs(1));
}

TEST(ParseEquivalentsTest, ReadsTheRepositorysList) {
  ASSERT_OK_AND_ASSIGN(std::string text,
                       ScriptReadFile(ScriptPathFromEnv("EQUIVALENT")));
  ASSERT_OK_AND_ASSIGN(std::vector<EquivalentMutant> entries,
                       ParseEquivalents(text));
  EXPECT_THAT(entries, Not(IsEmpty()));
}

TEST(MatchesTest, GoesByTheTextsAndNotByTheLine) {
  ASSERT_OK_AND_ASSIGN(std::vector<EquivalentMutant> entries,
                       ParseEquivalents(Entry()));
  Mutant mutant = Deletion().mutant;
  EXPECT_TRUE(Matches(entries[0], mutant));
  ++mutant.line;
  EXPECT_TRUE(Matches(entries[0], mutant));
  mutant.function = "g";
  EXPECT_FALSE(Matches(entries[0], mutant));
  mutant = Deletion().mutant;
  mutant.op = "negate-if";
  EXPECT_FALSE(Matches(entries[0], mutant));
  mutant = Deletion().mutant;
  mutant.replacement = "x";
  EXPECT_FALSE(Matches(entries[0], mutant));
}

// drop-step of TLA+ deletes its text.
TEST(MatchesTest, NamesADeletionByItsEmptyAfter) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<EquivalentMutant> entries,
      ParseEquivalents(OneSpaced(
          R"js({"file": "dcfs/a.cc", "function": "f", "op": "drop-step",
                "before": ", b.fn", "after": "", "reason": "why"})js")));
  Mutant mutant =
      TestMutant(
          {.operator_name = "drop-step", .before = ", b.fn", .after = ""})
          .mutant;
  EXPECT_TRUE(Matches(entries[0], mutant));
  mutant.replacement = "x";
  EXPECT_FALSE(Matches(entries[0], mutant));
}

TEST(MatchesTest, TellsAlikeMutantsApartByNth) {
  ASSERT_OK_AND_ASSIGN(std::vector<EquivalentMutant> entries,
                       ParseEquivalents(Entry(R"js(, "nth": 2)js")));
  EXPECT_FALSE(Matches(entries[0], Deletion(1).mutant));
  EXPECT_TRUE(Matches(entries[0], Deletion(2).mutant));
}

TEST(SplitEquivalentsTest, GivesTheSuppressedTheirReason) {
  ASSERT_OK_AND_ASSIGN(std::vector<EquivalentMutant> entries,
                       ParseEquivalents(Entry()));
  std::vector<PlannedMutant> mutants = {Deletion(), TestMutant({})};
  SplitMutants split = SplitEquivalents(mutants, entries);
  EXPECT_THAT(KeysOf(split.live), ElementsAre(mutants[1].mutant.key));
  ASSERT_THAT(split.suppressed, SizeIs(1));
  EXPECT_EQ(split.suppressed[0].reason, "why");
}

TEST(EquivalentWarningsTest, NamesWhatMatchesNothingOrSeveral) {
  std::string gone = R"js({"file": "dcfs/a.cc", "function": "gone",
      "op": "delete-call End", "before": "m.End()", "after": "(void)0",
      "reason": "why"})js";
  std::string one_line =
      absl::StrCat(Entry(), OneSpaced(gone), "\n", Entry(R"js(, "nth": 2)js"));
  ASSERT_OK_AND_ASSIGN(std::vector<EquivalentMutant> entries,
                       ParseEquivalents(one_line));
  std::vector<PlannedMutant> found = {Deletion(1), Deletion(2)};
  EXPECT_THAT(EquivalentWarnings(entries, found),
              ElementsAre(HasSubstr("matches 2 mutants"),
                          HasSubstr("matches no mutant")));
}

}  // namespace
}  // namespace dcfs
