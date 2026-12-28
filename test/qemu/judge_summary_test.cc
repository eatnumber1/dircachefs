// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/judge_summary.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::Optional;
using ::testing::Pair;
using ::testing::StartsWith;

// What the crash point allows of a state.
struct Allowed {
  int64_t bound = 0;
  int64_t acked = 0;
  int64_t upper = 0;
  bool in_script = false;
};

StateResult Result(std::string_view name, Outcome outcome,
                   std::optional<int64_t> last, std::optional<int64_t> first,
                   Allowed allowed, std::string_view counts = "") {
  return {
      .name = std::string(name),
      .outcome = outcome,
      .first = first,
      .last = last,
      .bound = allowed.bound,
      .acked = allowed.acked,
      .upper = allowed.upper,
      .in_script = allowed.in_script,
      .info = counts.empty() ? "" : absl::StrCat("frames=9 commits=2 ", counts),
      .entries = "94 97:0-8",
      .detail = "why it failed"};
}

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): the commits of made
// verdicts, which the tests repeat.
std::vector<StateResult> Canned() {
  using enum Outcome;
  constexpr Allowed kFirst = {.upper = 32, .in_script = true};
  constexpr Allowed kFirstAcked = {.acked = 17, .upper = 32, .in_script = true};
  constexpr Allowed kSecond = {
      .bound = 17, .acked = 31, .upper = 40, .in_script = true};
  constexpr Allowed kLast = {.bound = 31, .acked = 33, .upper = 60};
  constexpr Allowed kEarly = {.bound = 31, .acked = 33, .upper = 45};
  Allowed last_in_script = kLast;
  last_in_script.in_script = true;
  return {
      Result("prefix-93", kAllowed, 0, 0, kFirst),
      Result("state-93-fua-1", kAllowed, 17, 17, kFirstAcked,
             "beyond=3 aftergap=0"),
      Result("state-93-tear-2", kAllowed, 7, 5, kFirstAcked,
             "beyond=2 aftergap=2"),
      Result("state-102-subset-1", kAllowed, 31, 31, kSecond,
             "beyond=1 aftergap=1"),
      Result("state-102-subset-2", kAllowed, 20, 20, kSecond),
      Result("state-110-lose1-1", kAllowed, 40, 40, kLast,
             "beyond=4 aftergap=1"),
      Result("state-110-lose1-2", kNoState, std::nullopt, std::nullopt, kLast),
      Result("state-110-lose1-3", kLost, 20, 20, kLast),
      Result("state-110-lose1-4", kNoMount, std::nullopt, std::nullopt, kLast),
      // The database does not open, so the reach counts leave its WAL out.
      Result("state-110-lose1-5", kNoDatabase, std::nullopt, std::nullopt,
             last_in_script, "beyond=1 aftergap=1"),
      // Past the crash point: its first commit, 50, is above the upper, 45.
      Result("state-110-lose1-6", kAllowed, 50, 50, kEarly),
      Result("state-110-lose1-7", kError, std::nullopt, std::nullopt, kLast),
      // Not past the crash point: its first commit, 40, is below the upper,
      // 45, though its last, 50, is above it.
      Result("state-110-lose1-8", kAllowed, 50, 40, kEarly),
      Result("full-log", kAllowed, 150, 150,
             {.bound = 107, .acked = 107, .upper = 150}),
  };
}
// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)

TEST(JudgeSummaryTest, CountsWhatWasCountedByHand) {
  JudgeSummary summary = Summarize(Canned());
  EXPECT_EQ(summary.states, 14);
  // No state, lost, not mounted, not opened, not made, and one past the crash
  // point.
  EXPECT_EQ(summary.violations, 6);
  // Recovered below the last commit of a completed operation: state-93-tear-2
  // (7 < 17) and state-102-subset-2 (20 < 31).
  EXPECT_EQ(summary.lost_acked, 2);
  EXPECT_THAT(summary.min_margin, Optional(0));
  EXPECT_EQ(summary.reach_beyond, 4);
  EXPECT_EQ(summary.reach_gap, 3);
  EXPECT_EQ(summary.reach_gap_script, 2);
}

TEST(JudgeSummaryTest, TheExampleIsTheFirstInScriptStateWithAGap) {
  EXPECT_EQ(Summarize(Canned()).reach_example,
            "state-93-tear-2: recovered commit 7 (frames=9 commits=2 beyond=2 "
            "aftergap=2); entries: 94 97:0-8");
}

TEST(JudgeSummaryTest, EachViolationSaysWhy) {
  std::vector<std::string> violations;
  for (const StateResult &result : Canned()) {
    std::string why = Violation(result);
    if (!why.empty()) {
      violations.push_back(absl::StrCat(result.name, ": ", why));
    }
  }
  EXPECT_THAT(
      violations,
      ElementsAre(
          "state-110-lose1-2: the recovered database () is the state after no "
          "commit: a commit survived an earlier lost one; entries: 94 97:0-8",
          "state-110-lose1-3: an acknowledged synced commit was lost: "
          "recovered the state after commit 20, the bound is 31; entries: 94 "
          "97:0-8",
          "state-110-lose1-4: the crash state does not mount: why it failed; "
          "entries: 94 97:0-8",
          "state-110-lose1-5: the database does not open as a database: why "
          "it failed; entries: 94 97:0-8",
          "state-110-lose1-6: recovered the state after commit 50 (or a later "
          "one alike), past the last the crash point allows (45): a replay "
          "bug; entries: 94 97:0-8",
          "state-110-lose1-7: the crash state was not made: why it failed; "
          "entries: 94 97:0-8"));
}

TEST(JudgeSummaryTest, TheHistogramCountsStatesPerRecoveredCommit) {
  EXPECT_THAT(
      SummaryLines(Summarize(Canned())),
      ElementsAre(
          "recovered (commit: states): none:1 0:1 7:1 17:1 20:2 31:1 40:1 "
          "50:2 150:1",
          HasSubstr("reach: 4 states with this generation's frames past the "
                    "recovered ones, 3 with one after a frame that did not "
                    "land, 2 of them in the script's epochs"),
          HasSubstr("reach example: state-93-tear-2: recovered commit 7")));
}

TEST(JudgeSummaryTest, NoStateAndCommitZeroAreTwoRecoveredStates) {
  EXPECT_THAT(Summarize(Canned()).recovered,
              AllOf(Contains(Pair(Eq(std::nullopt), 1)),
                    Contains(Pair(Optional(0), 1))));
}

TEST(JudgeSummaryTest, NoStatesHaveNoMarginAndNoExample) {
  JudgeSummary summary = Summarize({});
  EXPECT_EQ(summary.states, 0);
  EXPECT_EQ(summary.min_margin, std::nullopt);
  EXPECT_THAT(SummaryLines(summary), testing::SizeIs(2));
}

// The entries of a log of `lines`, joined for a search of what they say.
std::string Entries(const std::vector<std::string> &lines, int64_t from,
                    int64_t to) {
  return absl::StrCat(
      absl::StrJoin(EntryLines(absl::StrJoin(lines, "\n"), from, to), "\n"),
      "\n");
}

TEST(EntryLinesTest, OnlyTheEntriesAskedForAreListed) {
  EXPECT_THAT(
      EntryLines("0 100 8 FLUSH|FUA\n1 200 8 NONE\n2 300 8 NONE\n", 0, 2),
      ElementsAre(StartsWith("entries [0, 2) of the log"),
                  "  0 100 8 FLUSH|FUA", "  1 200 8 NONE"));
}

// The pairs of entries that write a common sector are listed after the
// entries, a FUA write with an ordinary one marked: their log order is not
// their completion order. A MARK and a DISCARD write nothing.
TEST(EntryLinesTest, TheOverlappingPairsAreListed) {
  EXPECT_THAT(
      Entries(
          {"0 100 8 FLUSH|FUA", "1 104 8 NONE", "2 0 0 MARK op3", "3 108 8 FUA",
           "4 112 4 NONE", "5 112 4 NONE", "6 120 4 DISCARD", "7 120 4 NONE"},
          0, 8),
      AllOf(HasSubstr("overlap: entry 0 (FLUSH|FUA) and entry 1 (NONE) both "
                      "write sectors [104, 108): a FUA write and an ordinary "
                      "one, whose log order is not their completion order\n"),
            HasSubstr("overlap: entry 1 (NONE) and entry 3 (FUA) both write "
                      "sectors [108, 112)"),
            HasSubstr("overlap: entry 4 (NONE) and entry 5 (NONE) both write "
                      "sectors [112, 116)\n"),
            Not(HasSubstr("entry 6 (")), Not(HasSubstr("entry 2 ("))));
}

// An ordinary write, a FLUSH, then a FUA write to the same sector: the
// ordinary one was logged before the FLUSH, so it completed before the FUA
// write that was logged after it. That pair is listed but not marked; the
// FUA write first and the ordinary one after is marked, and so is an ordinary
// write and a FUA write with no FLUSH between them.
TEST(EntryLinesTest, AFlushBetweenAnOrdinaryWriteAndAFuaWriteOrdersThem) {
  EXPECT_THAT(
      Entries({"0 100 8 NONE", "1 0 0 FLUSH", "2 104 8 FUA", "3 200 8 FUA",
               "4 204 8 NONE", "5 300 8 NONE", "6 304 8 FUA"},
              0, 7),
      AllOf(HasSubstr("overlap: entry 0 (NONE) and entry 2 (FUA) both write "
                      "sectors [104, 108)\n"),
            HasSubstr("overlap: entry 3 (FUA) and entry 4 (NONE) both write "
                      "sectors [204, 208): a FUA write and an ordinary one"),
            HasSubstr("overlap: entry 5 (NONE) and entry 6 (FUA) both write "
                      "sectors [304, 308): a FUA write and an ordinary one")));
}

// Pairs that are not marked are listed up to 64, then counted; the marked
// ones are always listed, however many unmarked pairs come first.
TEST(EntryLinesTest, MarkedPairsAreListedWhateverTheUnmarkedOnesCome) {
  // More ordinary writes of one sector than the 64 unmarked pairs shown.
  constexpr int kOrdinaryWrites = 20;
  std::vector<std::string> list;
  list.reserve(kOrdinaryWrites + 1);
  for (int i = 0; i < kOrdinaryWrites; ++i) {
    list.emplace_back(absl::StrCat(i, " 100 8 NONE"));
  }
  list.emplace_back("20 100 8 FUA");
  // 190 pairs of ordinary writes: 64 shown, 126 counted; 20 marked pairs.
  EXPECT_THAT(
      Entries(list, 0, kOrdinaryWrites + 1),
      AllOf(HasSubstr("126 more overlapping pairs, none of them a FUA write "
                      "and an ordinary one, not shown\n"),
            HasSubstr("overlap: entry 0 (NONE) and entry 20 (FUA) both write "
                      "sectors [100, 108): a FUA write"),
            HasSubstr("overlap: entry 19 (NONE) and entry 20 (FUA) both write "
                      "sectors [100, 108): a FUA write")));
}

}  // namespace
}  // namespace dcfs
