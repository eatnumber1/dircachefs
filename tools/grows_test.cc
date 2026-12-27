// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit tests of the check of the lists that only shrink (tools/grows.h): the
// logic over strings, and the range over a scripted runner (no git is run).
#include "tools/grows.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/command_runner.h"
#include "tools/grows_cli.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr char kList[] = "tools/list.txt";
// The exit code of a tool that gives no verdict.
constexpr int kNoVerdict = 2;
// The N of the `bars:2` the marker test writes.
constexpr int kTwoKeyFields = 2;
constexpr std::size_t kTwoFindings = 2;
// The Grows: lines the trailer test writes.
constexpr std::size_t kThreeTrailers = 3;

std::string Marked(std::string_view marker, std::string_view rows) {
  return absl::StrCat("# header\n# shrink-only: ", marker, "\n", rows);
}

// The names of the entries a verdict's growth has.
std::vector<std::string> Grew(const ListVerdict &verdict) {
  std::vector<std::string> names;
  names.reserve(verdict.growth.size());
  for (const GrowsFinding &finding : verdict.growth) {
    names.push_back(finding.entry);
  }
  return names;
}

ListVerdict Judge(std::string_view before, std::string_view after,
                  const Renames &renames = {}) {
  return JudgeList(kList, before, after, renames);
}

// The marker of `text`, which has one.
ShrinkMarker MarkerOf(std::string_view text) {
  absl::StatusOr<std::optional<ShrinkMarker>> read = ParseShrinkMarker(text);
  EXPECT_THAT(read, IsOkAndHolds(testing::Ne(std::nullopt)));
  return read.ok() && read->has_value() ? **read : ShrinkMarker{};
}

TEST(ShrinkMarker, ReadsEachFormatAndOption) {
  ShrinkMarker lines = MarkerOf("# shrink-only: lines\n");
  EXPECT_EQ(lines.format, ListFormat::kLines);
  EXPECT_FALSE(lines.needs_russ);
  ShrinkMarker bars =
      MarkerOf("x\n# shrink-only: bars:2 prefix=allow approval=russ\n");
  EXPECT_EQ(bars.format, ListFormat::kBars);
  EXPECT_EQ(bars.key_fields, kTwoKeyFields);
  EXPECT_EQ(bars.prefix, "allow");
  EXPECT_TRUE(bars.needs_russ);
  EXPECT_EQ(MarkerOf("# shrink-only: word").format, ListFormat::kWord);
  EXPECT_EQ(MarkerOf("# shrink-only: count").format, ListFormat::kCount);
  EXPECT_EQ(MarkerOf("# shrink-only: bar-count").format, ListFormat::kBarCount);
  EXPECT_EQ(MarkerOf("# shrink-only: no").format, ListFormat::kNotRatchet);
}

TEST(ShrinkMarker, AFileWithNoMarkerHasNone) {
  ASSERT_OK_AND_ASSIGN(auto marker,
                       ParseShrinkMarker("# only comments\nrow\n"));
  EXPECT_FALSE(marker.has_value());
}

TEST(ShrinkMarker, AnUnreadableMarkerIsAnError) {
  for (std::string_view text :
       {"# shrink-only:\n", "# shrink-only: sorted\n",
        "# shrink-only: bars:0\n", "# shrink-only: bars:10\n",
        "# shrink-only: bars:x\n", "# shrink-only: lines kind=x\n",
        "# shrink-only: lines prefix=\n",
        "# shrink-only: lines\n# shrink-only: lines\n"}) {
    EXPECT_THAT(ParseShrinkMarker(text),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << text;
  }
}

TEST(HeaderSaysShrinkOnly, ReadsTheLeadingCommentsWhateverTheirBreaks) {
  EXPECT_TRUE(HeaderSaysShrinkOnly("# The list only\n# shrinks.\nrow\n"));
  EXPECT_TRUE(HeaderSaysShrinkOnly("# It Does Not Grow\nrow\n"));
  EXPECT_FALSE(HeaderSaysShrinkOnly("# a list\nrow\n# only shrinks\n"));
  EXPECT_FALSE(HeaderSaysShrinkOnly("row\n"));
  EXPECT_TRUE(HeaderSaysShrinkOnly("# only shrinks"));
  EXPECT_TRUE(HeaderSaysShrinkOnly("# the list will only shrink\nrow\n"));
  EXPECT_TRUE(HeaderSaysShrinkOnly("# a list that never grows\nrow\n"));
  EXPECT_TRUE(HeaderSaysShrinkOnly("# this list shrinks\nrow\n"));
  EXPECT_FALSE(HeaderSaysShrinkOnly(""));
}

TEST(JudgeList, ALineAddedToAPlainListGrowsIt) {
  ListVerdict verdict =
      Judge(Marked("lines", "a\nb\n"), Marked("lines", "a\nb\nc\n"));
  EXPECT_TRUE(verdict.ratchet);
  EXPECT_THAT(Grew(verdict), ElementsAre("c"));
  EXPECT_EQ(verdict.growth[0].before, 0);
  EXPECT_EQ(verdict.growth[0].after, 1);
  EXPECT_EQ(verdict.growth[0].new_text, "c");
  EXPECT_THAT(verdict.refused, IsEmpty());
}

TEST(JudgeList, ARemovedLineACommentAndAReorderingAreClean) {
  std::string before = Marked("lines", "a\nb\nc\n");
  EXPECT_THAT(Judge(before, Marked("lines", "a\nc\n")).growth, IsEmpty());
  EXPECT_THAT(Judge(before, Marked("lines", "c\nb\na\n")).growth, IsEmpty());
  EXPECT_THAT(
      Judge(before, absl::StrCat("# a new header\n", before, "# more\n\n"))
          .growth,
      IsEmpty());
}

TEST(JudgeList, AWordListIgnoresTheReasonButNotANewWord) {
  std::string before = Marked("word", "a.cc because\nb.cc why\n");
  EXPECT_THAT(
      Judge(before, Marked("word", "a.cc another reason\nb.cc why\n")).growth,
      IsEmpty());
  EXPECT_THAT(Grew(Judge(before, Marked("word", "a.cc x\nb.cc y\nc.cc z\n"))),
              ElementsAre("c.cc"));
}

TEST(JudgeList, ACountListGrowsByANewPathOrAHigherCount) {
  std::string before = Marked("count", "a.md 3\nb.md 2 | reason\n");
  EXPECT_THAT(Grew(Judge(before, Marked("count", "a.md 4\nb.md 2 | reason\n"))),
              ElementsAre("a.md"));
  EXPECT_THAT(Grew(Judge(before, Marked("count", "a.md 3\nb.md 2\nc.md 1\n"))),
              ElementsAre("c.md"));
  // Lower, removed, or a reason changed: clean.
  EXPECT_THAT(
      Judge(before, Marked("count", "a.md 1\nb.md 2 | other reason\n")).growth,
      IsEmpty());
  EXPECT_THAT(Judge(before, Marked("count", "a.md 3\n")).growth, IsEmpty());
}

TEST(JudgeList, ACountRaisedFromNothingToZeroIsNotGrowth) {
  EXPECT_THAT(Judge(Marked("count", ""), Marked("count", "a.md 0\n")).growth,
              IsEmpty());
}

TEST(JudgeList, ABarCountSumsTheFunctionsOfAFileAndCheck) {
  std::string before =
      Marked("bar-count", "a.cc|Old|check_one|2\na.cc|Other|check_two|1\n");
  // A function renamed, with the same count: not growth.
  EXPECT_THAT(
      Judge(before, Marked("bar-count",
                           "a.cc|New|check_one|2\na.cc|Other|check_two|1\n"))
          .growth,
      IsEmpty());
  // One of the sites fixed while another is added in the same file and check:
  // the sum stays, so it is let through.
  EXPECT_THAT(Judge(before, Marked("bar-count",
                                   "a.cc|Old|check_one|1\n"
                                   "a.cc|Added|check_one|1\n"
                                   "a.cc|Other|check_two|1\n"))
                  .growth,
              IsEmpty());
  // A rename that also raises the count: growth.
  EXPECT_THAT(Grew(Judge(before, Marked("bar-count",
                                        "a.cc|New|check_one|3\n"
                                        "a.cc|Other|check_two|1\n"))),
              ElementsAre("a.cc check_one"));
  // A new site for another check of the file, or in another file: growth.
  EXPECT_THAT(Grew(Judge(before, Marked("bar-count",
                                        "a.cc|Old|check_one|2\n"
                                        "a.cc|Other|check_two|1\n"
                                        "a.cc|F|check_three|1\n"
                                        "b.cc|F|check_one|1\n"))),
              ElementsAre("a.cc check_three", "b.cc check_one"));
}

// The rows of a function's complexity hold its value (style_checks_allow.txt):
// a raised value is growth, a lowered one is not.
TEST(JudgeList, ARaisedComplexityValueIsGrowth) {
  std::string check = "readability-function-cognitive-complexity";
  std::string before = Marked("bar-count", "a.cc|Old|" + check + "|40\n");
  EXPECT_THAT(
      Grew(Judge(before, Marked("bar-count", "a.cc|Old|" + check + "|41\n"))),
      ElementsAre("a.cc " + check));
  EXPECT_THAT(
      Judge(before, Marked("bar-count", "a.cc|Old|" + check + "|39\n")).growth,
      IsEmpty());
}

TEST(JudgeList, AFileRenamedByTheCommitKeepsItsRows) {
  std::string before = Marked("bar-count", "old.cc|F|check|2\n");
  std::string after = Marked("bar-count", "new.cc|F|check|2\n");
  EXPECT_THAT(Grew(Judge(before, after)), ElementsAre("new.cc check"));
  EXPECT_THAT(Judge(before, after, {{"old.cc", "new.cc"}}).growth, IsEmpty());
  // Renamed, and one more site: growth, in the new name.
  EXPECT_THAT(Grew(Judge(before, Marked("bar-count", "new.cc|F|check|3\n"),
                         {{"old.cc", "new.cc"}})),
              ElementsAre("new.cc check"));
  // A count list's path is renamed alike.
  EXPECT_THAT(Judge(Marked("count", "old.md 4\n"),
                    Marked("count", "new.md 4\n"), {{"old.md", "new.md"}})
                  .growth,
              IsEmpty());
}

TEST(JudgeList, BarsCountTheRowsOfTheLeadingFields) {
  std::string before = Marked("bars:1", "a.cc | F | reason\n");
  // The function renamed and the reason reworded: the same file, one row.
  EXPECT_THAT(
      Judge(before, Marked("bars:1", "a.cc | G | another reason\n")).growth,
      IsEmpty());
  EXPECT_THAT(
      Grew(Judge(before, Marked("bars:1", "a.cc | F | r\na.cc | G | r\n"))),
      ElementsAre("a.cc"));
  EXPECT_THAT(
      Grew(Judge(before, Marked("bars:1", "a.cc | F | r\nb.cc | F | r\n"))),
      ElementsAre("b.cc"));
  // Two key fields: the tag and the label make the entry.
  std::string tagged = Marked("bars:2", "external | //a:t | why | F1\n");
  EXPECT_THAT(
      Judge(tagged, Marked("bars:2", "external | //a:t | reworded | F2\n"))
          .growth,
      IsEmpty());
  EXPECT_THAT(Grew(Judge(tagged, Marked("bars:2",
                                        "external | //a:t | why | F1\n"
                                        "local | //a:t | why | F1\n"))),
              ElementsAre("local //a:t"));
}

// dcfs/testonly/cache_facts.txt: `bars:4 approval=russ`, a row for each fact,
// kind, column and condition of its mark. Whatever makes a fact or what it
// covers wider is a new row, and asks for russ's words; a row that goes does
// not.
TEST(JudgeList, FactListRowsAreGrowthWhenTheyAreNewOrChange) {
  std::string before =
      Marked("bars:4 approval=russ",
             "H1 | defect | inodes.id |\n"
             "H2 | allowed | inodes.atime_s | of directories\n");
  auto judge = [&](std::string_view rows) {
    return Judge(before, Marked("bars:4 approval=russ", rows));
  };
  // A new fact.
  ListVerdict fact = judge(
      "H1 | defect | inodes.id |\n"
      "H2 | allowed | inodes.atime_s | of directories\n"
      "H9 | defect | dirty.untold |\n");
  EXPECT_THAT(Grew(fact), ElementsAre("H9 defect|dirty.untold|"));
  EXPECT_TRUE(fact.needs_russ);
  // A fact that takes a column.
  EXPECT_THAT(Grew(judge("H1 | defect | inodes.id |\n"
                         "H1 | defect | inodes.fuse_gen |\n"
                         "H2 | allowed | inodes.atime_s | of directories\n")),
              ElementsAre("H1 defect|inodes.fuse_gen|"));
  // A condition made wider.
  EXPECT_THAT(Grew(judge("H1 | defect | inodes.id |\n"
                         "H2 | allowed | inodes.atime_s | of every kind\n")),
              ElementsAre("H2 allowed|inodes.atime_s|of every kind"));
  // A defect turned allowed.
  EXPECT_THAT(Grew(judge("H1 | allowed | inodes.id |\n"
                         "H2 | allowed | inodes.atime_s | of directories\n")),
              ElementsAre("H1 allowed|inodes.id|"));
  // A row that goes, a comment and a reordering are clean.
  EXPECT_THAT(judge("H2 | allowed | inodes.atime_s | of directories\n").growth,
              IsEmpty());
  EXPECT_THAT(judge("H2 | allowed | inodes.atime_s | of directories\n"
                    "H1 | defect | inodes.id |\n")
                  .growth,
              IsEmpty());
}

TEST(JudgeList, ASwapOfARowIsGrowthWhenTheEntryIsFinerThanTheFirstField) {
  // dcfs/backing.cc loses the exemption of OldFn and gains one for NewFn: a
  // new exemption. With one key field the group is the file, whose weight is
  // the same; the list names the function too, so it has two.
  std::string before = "a.cc | OldFn | reason\n";
  std::string after = "a.cc | NewFn | reason\n";
  EXPECT_THAT(Grew(Judge(Marked("bars:2", before), Marked("bars:2", after))),
              ElementsAre("a.cc NewFn"));
  EXPECT_THAT(Judge(Marked("bars:1", before), Marked("bars:1", after)).growth,
              IsEmpty());
}

TEST(JudgeList, APrefixLimitsTheRatchetToTheRowsThatStartWithIt) {
  std::string before = Marked("bars:1 prefix=gap:", "ban x | y\ngap: a | r\n");
  EXPECT_THAT(Judge(before, Marked("bars:1 prefix=gap:",
                                   "ban x | y\nban z | y\n"
                                   "gap: a | r\n"))
                  .growth,
              IsEmpty());
  EXPECT_THAT(
      Grew(Judge(before, Marked("bars:1 prefix=gap:",
                                "ban x | y\ngap: a | r\ngap: b | r\n"))),
      ElementsAre("gap: b"));
}

TEST(JudgeList, ANewRatchetFileIsGrowthByItsInitialRows) {
  ListVerdict verdict = Judge("", Marked("lines", "a\nb\n"));
  EXPECT_THAT(Grew(verdict), ElementsAre("a", "b"));
  EXPECT_THAT(Judge("", Marked("lines", "")).growth, IsEmpty());
}

TEST(JudgeList, AddingTheMarkerToAnExistingListChangesNothingByItself) {
  ListVerdict verdict = Judge("# The list only shrinks.\na\nb\n",
                              "# The list only shrinks.\n# shrink-only: lines\n"
                              "a\nb\n");
  EXPECT_TRUE(verdict.ratchet);
  EXPECT_THAT(verdict.growth, IsEmpty());
  EXPECT_THAT(verdict.refused, IsEmpty());
}

TEST(JudgeList, TakingTheMarkerAwayIsGrowth) {
  ListVerdict verdict = Judge(Marked("lines", "a\n"), "# header\na\nb\n");
  ASSERT_THAT(verdict.growth, SizeIs(1));
  EXPECT_EQ(verdict.growth[0].kind, GrowsFindingKind::kMarkerRemoved);
  // So is changing it to `no`.
  verdict = Judge(Marked("lines", "a\n"), Marked("no", "a\nb\n"));
  ASSERT_THAT(verdict.growth, SizeIs(1));
  EXPECT_EQ(verdict.growth[0].kind, GrowsFindingKind::kMarkerRemoved);
}

// The kinds of the findings a verdict's growth has.
std::vector<GrowsFindingKind> Kinds(const ListVerdict &verdict) {
  std::vector<GrowsFindingKind> kinds;
  kinds.reserve(verdict.growth.size());
  for (const GrowsFinding &finding : verdict.growth) {
    kinds.push_back(finding.kind);
  }
  return kinds;
}

TEST(JudgeList, ChangingTheFormatIsGrowthEvenWhenTheRowsDoNotRise) {
  // count -> word: every row weighs 1 after, 3 before: no row rises, but the
  // list now measures something else.
  ListVerdict verdict =
      Judge(Marked("count", "a.md 3\n"), Marked("word", "a.md 3\n"));
  EXPECT_THAT(Kinds(verdict), ElementsAre(GrowsFindingKind::kMarkerChanged));
  verdict = Judge(Marked("bar-count", "a.cc|F|c|1\n"),
                  Marked("bars:1", "a.cc|F|c|1\n"));
  EXPECT_THAT(Kinds(verdict), ElementsAre(GrowsFindingKind::kMarkerChanged));
  // A row added with the change is waived with it: one finding per list.
  verdict =
      Judge(Marked("count", "a.md 3\n"), Marked("word", "a.md 3\nb.md 1\n"));
  EXPECT_THAT(Kinds(verdict), ElementsAre(GrowsFindingKind::kMarkerChanged));
}

TEST(JudgeList, ChangingThePrefixOrTheKeyFieldsIsGrowth) {
  ListVerdict verdict =
      Judge(Marked("lines", "a\nb\n"), Marked("lines prefix=ZZZ", "a\nb\nc\n"));
  EXPECT_THAT(Kinds(verdict), Contains(GrowsFindingKind::kMarkerChanged));
  verdict =
      Judge(Marked("bars:2", "a | b | r\n"), Marked("bars:1", "a | b | r\n"));
  EXPECT_THAT(Kinds(verdict), ElementsAre(GrowsFindingKind::kMarkerChanged));
  // A prefix taken away widens the ratchet: rows that were outside it.
  verdict =
      Judge(Marked("lines prefix=a", "a1\nb1\n"), Marked("lines", "a1\nb1\n"));
  EXPECT_THAT(Kinds(verdict), ElementsAre(GrowsFindingKind::kMarkerChanged));
}

TEST(JudgeList, DroppingTheApprovalIsGrowthThatNeedsHisWord) {
  ListVerdict verdict =
      Judge(Marked("lines approval=russ", "a\n"), Marked("lines", "a\n"));
  EXPECT_THAT(Kinds(verdict), ElementsAre(GrowsFindingKind::kMarkerChanged));
  EXPECT_TRUE(verdict.needs_russ);
  // And adding one is not growth.
  verdict = Judge(Marked("lines", "a\n"), Marked("lines approval=russ", "a\n"));
  EXPECT_THAT(verdict.growth, IsEmpty());
  // An unchanged marker with a different order of options is no change.
  verdict = Judge(Marked("bars:1 prefix=a approval=russ", "a | r\n"),
                  Marked("bars:1 approval=russ prefix=a", "a | r\n"));
  EXPECT_THAT(verdict.growth, IsEmpty());
}

TEST(JudgeRemovedList, TheLossOfAMarkerIsGrowthUnderTheOldMarkersRules) {
  ListVerdict verdict = JudgeRemovedList(kList, Marked("lines", "a\n"));
  EXPECT_THAT(Kinds(verdict), ElementsAre(GrowsFindingKind::kMarkerRemoved));
  EXPECT_FALSE(verdict.needs_russ);
  verdict = JudgeRemovedList(kList, Marked("lines approval=russ", "a\n"));
  EXPECT_THAT(Kinds(verdict), ElementsAre(GrowsFindingKind::kMarkerRemoved));
  EXPECT_TRUE(verdict.needs_russ);
  EXPECT_THAT(JudgeRemovedList(kList, Marked("no", "a\n")).growth, IsEmpty());
  EXPECT_THAT(JudgeRemovedList(kList, "# no marker\na\n").growth, IsEmpty());
  EXPECT_THAT(JudgeRemovedList(kList, "# shrink-only: nonsense\n").growth,
              IsEmpty());
}

TEST(JudgeList, AHeaderThatSaysItOnlyShrinksNeedsTheMarker) {
  ListVerdict verdict = Judge("", "# This list only shrinks.\na\n");
  EXPECT_FALSE(verdict.ratchet);
  ASSERT_THAT(verdict.refused, SizeIs(1));
  EXPECT_EQ(verdict.refused[0].kind, GrowsFindingKind::kUnmarked);
  // `no` is a declaration that the words are about something else.
  EXPECT_THAT(
      Judge("", "# This list only shrinks.\n# shrink-only: no\na\n").refused,
      IsEmpty());
  // A list that says nothing of the kind is no ratchet.
  EXPECT_THAT(Judge("", "# A list.\na\n").refused, IsEmpty());
}

TEST(JudgeList, AnUnreadableMarkerOrRowIsRefused) {
  ListVerdict verdict = Judge("", "# shrink-only: nonsense\na\n");
  ASSERT_THAT(verdict.refused, SizeIs(1));
  EXPECT_EQ(verdict.refused[0].kind, GrowsFindingKind::kBadMarker);
  EXPECT_THAT(verdict.refused[0].entry, HasSubstr("nonsense"));
  verdict = Judge("", Marked("count", "a.md three\nb.md 1\nc.md\n"));
  ASSERT_THAT(verdict.refused, SizeIs(kTwoFindings));
  EXPECT_EQ(verdict.refused[0].kind, GrowsFindingKind::kBadRow);
  EXPECT_THAT(verdict.refused[0].entry, HasSubstr("line 3: a.md three"));
  verdict = Judge("", Marked("bar-count", "a.cc|F|check\n"));
  EXPECT_THAT(verdict.refused, SizeIs(1));
  verdict = Judge("", Marked("bar-count", "a.cc|F|check|x\nb.cc|F|check|-1\n"));
  EXPECT_THAT(verdict.refused, SizeIs(kTwoFindings));
  verdict = Judge("", Marked("count", "a.md -1\n"));
  EXPECT_THAT(verdict.refused, SizeIs(1));
  // A marker the file had before and cannot be read is no ratchet before.
  verdict = Judge("# shrink-only: nonsense\n", Marked("lines", "a\n"));
  EXPECT_THAT(Grew(verdict), ElementsAre("a"));
  verdict = Judge("", Marked("bars:3", "a | b\n"));
  EXPECT_THAT(verdict.refused, SizeIs(1));
}

TEST(JudgeList, AListThatWasMarkedNoIsNoRatchetBefore) {
  ListVerdict verdict = Judge(Marked("no", "a\n"), Marked("lines", "a\nb\n"));
  EXPECT_THAT(Grew(verdict), ElementsAre("b"));
  EXPECT_THAT(Judge(Marked("no", "a\n"), Marked("no", "a\nb\n")).growth,
              IsEmpty());
}

TEST(JudgeList, ADeclaredApprovalIsKeptWhenTheCommitDropsIt) {
  ListVerdict verdict =
      Judge(Marked("lines approval=russ", "a\n"), Marked("lines", "a\nb\n"));
  EXPECT_TRUE(verdict.needs_russ);
  EXPECT_THAT(Kinds(verdict), ElementsAre(GrowsFindingKind::kMarkerChanged));
}

TEST(ParseRussCitation, WantsTheDateAndAFollowupsRow) {
  std::optional<RussCitation> cited =
      ParseRussCitation("russ 2026-10-17 F1234");
  if (!cited.has_value()) FAIL() << "no citation";
  EXPECT_EQ(cited->date, "2026-10-17");
  EXPECT_EQ(cited->row, "F1234");
  for (std::string_view reason :
       {"", "russ", "russ 2026-10-17", "russ 2026-10-17 1234",
        "russ 2026-10-17 F", "russ 2026-10-17 F12x", "russ 2026-1-17 F1",
        "russ 20261017xx F1", "Russ 2026-10-17 F1", "russ asked 2026-10-17 F1",
        "russ 2026-10-17: \"no new shell\"", "russ 2026-10-17 F1 and more",
        "russ 2026-10-17  F1"}) {
    EXPECT_FALSE(ParseRussCitation(reason).has_value()) << reason;
  }
}

TEST(RowQuotesRuss, WantsTheDateAndAQuotedSentenceAfterIt) {
  EXPECT_TRUE(RowQuotesRuss("F9\tnote russ, 2026-10-17 \"no new shell\"\topen",
                            "2026-10-17"));
  EXPECT_TRUE(RowQuotesRuss(
      "F9\t2026-12-17\tM\tany time\tnote russ, 2026-10-17: \"no new shell\" "
      "(source)\topen",
      "2026-10-17"));
  for (std::string_view row :
       {"", "russ, 2026-10-17: no new shell", "russ, 2026-10-18: \"x\"",
        "russ 2026-10-17 \"x\"", "russ, 2026-10-17: \"\"",
        "russ, 2026-10-17: \" \"", "russ, 2026-10-17: \"unclosed",
        "\"quoted\" before russ, 2026-10-17",
        "per russ, 2026-10-17 ruling\t\"someone else's words\"",
        "per russ, 2026-10-17 ruling: \"someone else's words\"",
        "russ, 2026-10-17: unquoted\nother line \"x\"",
        "russ, 2026-10-17: \"unclosed\tsecond field \"x\""}) {
    EXPECT_FALSE(RowQuotesRuss(row, "2026-10-17")) << row;
  }
}

TEST(GrowsWaivers, ReadsTheLastParagraphOnly) {
  std::vector<GrowsWaiver> waivers = GrowsWaivers(
      "subject\n\nGrows: tools/not_a_trailer.txt in the body\n\n"
      "Grows: tools/a.txt  a reason with words \nGrows: tools/b.txt\n"
      "Grows:\nCo-Authored-By: N/A\n");
  ASSERT_THAT(waivers, SizeIs(kThreeTrailers));
  EXPECT_EQ(waivers[0].path, "tools/a.txt");
  EXPECT_EQ(waivers[0].reason, "a reason with words");
  EXPECT_FALSE(waivers[0].too_long);
  EXPECT_EQ(waivers[1].path, "tools/b.txt");
  EXPECT_EQ(waivers[1].reason, "");
  EXPECT_EQ(waivers[2].path, "");
  EXPECT_THAT(GrowsWaivers(""), IsEmpty());
  EXPECT_THAT(GrowsWaivers("subject only"), IsEmpty());
}

TEST(GrowsWaivers, ALineOverTheWidthIsMarked) {
  std::string line =
      absl::StrCat("Grows: tools/a.txt ", std::string(kGrowsLineColumns, 'x'));
  ASSERT_GT(line.size(), kGrowsLineColumns);
  EXPECT_TRUE(GrowsWaivers(line)[0].too_long);
  line.resize(kGrowsLineColumns);
  EXPECT_FALSE(GrowsWaivers(line)[0].too_long);
}

ListVerdict Grown(std::string_view entry, bool needs_russ = false) {
  ListVerdict verdict = {.ratchet = true, .needs_russ = needs_russ};
  verdict.growth.push_back({.kind = GrowsFindingKind::kGrew,
                            .list = "",
                            .entry = std::string(entry)});
  return verdict;
}

TEST(JudgeCommit, AGrowthWithATrailerIsWaivedAndWithoutOneIsAFinding) {
  absl::btree_map<std::string, ListVerdict> lists = {{"a.txt", Grown("x")}};
  GrowsCommit refused =
      JudgeCommit("c1", lists, "subject\n\nCo-Authored-By: N/A");
  ASSERT_THAT(refused.findings, SizeIs(1));
  EXPECT_EQ(refused.findings[0].kind, GrowsFindingKind::kGrew);
  GrowsCommit waived = JudgeCommit(
      "c1", lists, "subject\n\nGrows: a.txt a new site\nCo-Authored-By: N/A");
  EXPECT_THAT(waived.findings, IsEmpty());
  EXPECT_THAT(waived.waived, ElementsAre("a.txt: a new site"));
  EXPECT_FALSE(waived.misplaced_waiver);
}

// A `Grows:` line above the last paragraph is not a trailer: the growth is
// refused, and the report says the line was seen and why it was not read.
TEST(JudgeCommit, AGrowsLineOutsideTheLastParagraphIsNamedAsNotRead) {
  absl::btree_map<std::string, ListVerdict> lists = {{"a.txt", Grown("x")}};
  GrowsCommit refused = JudgeCommit(
      "c1", lists, "subject\n\nGrows: a.txt a new site\n\nCo-Authored-By: N/A");
  ASSERT_THAT(refused.findings, SizeIs(1));
  EXPECT_TRUE(refused.misplaced_waiver);
  GrowsReport report;
  report.first = "c0";
  report.last = "c1";
  report.commits.push_back(refused);
  std::string text = FormatGrowsReport(report);
  EXPECT_THAT(text, HasSubstr("has a `Grows:` line that is not read"));
  EXPECT_THAT(text, HasSubstr("send it to the reviewer to judge"));
  // Also beside a trailer that is read: the other list's line is above it.
  lists.emplace("b.txt", Grown("y"));
  GrowsCommit mixed = JudgeCommit(
      "c1", lists, "subject\n\nGrows: b.txt why\n\nGrows: a.txt a new site");
  EXPECT_THAT(mixed.waived, ElementsAre("a.txt: a new site"));
  ASSERT_THAT(mixed.findings, SizeIs(1));
  EXPECT_TRUE(mixed.misplaced_waiver);
  // A commit with nothing refused gets no note: its growth is waived and the
  // stray line above cost it nothing.
  lists.erase("b.txt");
  GrowsCommit clean = JudgeCommit(
      "c1", lists, "subject\n\nGrows: a.txt early\n\nGrows: a.txt a new site");
  EXPECT_THAT(clean.findings, IsEmpty());
  EXPECT_TRUE(clean.misplaced_waiver);
  GrowsReport accepted;
  accepted.first = "c0";
  accepted.last = "c1";
  accepted.commits.push_back(clean);
  EXPECT_THAT(FormatGrowsReport(accepted), Not(HasSubstr("not read")));
}

TEST(JudgeCommit, ATrailerNamesEachGrownList) {
  absl::btree_map<std::string, ListVerdict> lists = {{"a.txt", Grown("x")},
                                                     {"b.txt", Grown("y")}};
  GrowsCommit commit =
      JudgeCommit("c1", lists, "s\n\nGrows: a.txt reason\nCo-Authored-By: N/A");
  ASSERT_THAT(commit.findings, SizeIs(1));
  EXPECT_EQ(commit.findings[0].entry, "y");
  EXPECT_THAT(commit.waived, SizeIs(1));
}

TEST(JudgeCommit, TheFirstProblemOfSeveralTrailersForAListIsTheOneReported) {
  absl::btree_map<std::string, ListVerdict> lists = {{"a.txt", Grown("x")}};
  GrowsCommit commit = JudgeCommit(
      "c1", lists, "s\n\nGrows: a.txt\nGrows: a.txt\nGrows: a.txt reason\n");
  EXPECT_THAT(commit.findings, IsEmpty());
  EXPECT_THAT(commit.waived, ElementsAre("a.txt: reason"));
  commit = JudgeCommit("c1", lists, "s\n\nGrows: a.txt\nGrows: a.txt\n");
  EXPECT_EQ(commit.findings[0].entry, "gives no reason");
}

TEST(JudgeCommit, ATrailerForAListThatDidNotGrowIsStale) {
  absl::btree_map<std::string, ListVerdict> lists = {
      {"a.txt", ListVerdict{.ratchet = true}}};
  for (std::string_view path : {"a.txt", "other.txt"}) {
    GrowsCommit commit = JudgeCommit(
        "c1", lists, absl::StrCat("s\n\nGrows: ", path, " reason\n"));
    ASSERT_THAT(commit.findings, SizeIs(1)) << path;
    EXPECT_EQ(commit.findings[0].kind, GrowsFindingKind::kStaleWaiver);
    EXPECT_EQ(commit.findings[0].list, path);
  }
}

TEST(JudgeCommit, ATrailerThatCannotWaiveLeavesTheGrowthRefused) {
  absl::btree_map<std::string, ListVerdict> lists = {{"a.txt", Grown("x")}};
  std::string too_long =
      absl::StrCat("Grows: a.txt ", std::string(kGrowsLineColumns, 'r'));
  for (const auto &[message, problem] :
       {std::pair<std::string, std::string_view>{"s\n\nGrows: a.txt\n",
                                                 "gives no reason"},
        {"s\n\nGrows:\n", "names no list"},
        {too_long, "columns"}}) {
    GrowsCommit commit = JudgeCommit("c1", lists, message);
    std::vector<std::string> entries;
    entries.reserve(commit.findings.size());
    for (const GrowsFinding &finding : commit.findings) {
      entries.push_back(finding.entry);
    }
    // The growth stays a finding, with the trailer's problem beside it.
    EXPECT_THAT(entries, Contains(HasSubstr(problem))) << message;
    EXPECT_THAT(entries, Contains("x")) << message;
    EXPECT_TRUE(commit.waived.empty()) << message;
  }
}

// The path of the longest list, with the longest `Grows:` line it can have.
constexpr char kLongList[] = "tools/repo_shape_guest_shell_lines.txt";
constexpr char kRussRow[] =
    "F1234\t2026-12-17\tMechanization\tany time\tnew shell: russ, 2026-10-17: "
    "\"one more\"\topen";

TEST(JudgeCommit, AListThatAsksForRussIsWaivedByACitedRowWithHisQuote) {
  absl::btree_map<std::string, ListVerdict> lists = {
      {kLongList, Grown("x.sh", true)}};
  std::string plain = absl::StrCat("s\n\nGrows: ", kLongList, " needed\n");
  GrowsCommit refused = JudgeCommit("c1", lists, plain);
  ASSERT_THAT(refused.findings, SizeIs(kTwoFindings));
  EXPECT_EQ(refused.findings[0].kind, GrowsFindingKind::kBadWaiver);
  EXPECT_THAT(refused.findings[0].entry, HasSubstr("russ YYYY-MM-DD Fnnnn"));
  GrowsReport report;
  report.commits.push_back(refused);
  EXPECT_THAT(
      FormatGrowsReport(report),
      HasSubstr("; fix: name the list's PATH and a reason, `Grows: PATH "
                "REASON`, on one line the presubmit reads whole (`is over N "
                "columns` gives its limit); a russ list cites `russ "
                "YYYY-MM-DD Fnnnn`"));
  EXPECT_EQ(refused.findings[1].kind, GrowsFindingKind::kGrew);
  // The real long path, with the citation, fits in a trailer line.
  std::string cited =
      absl::StrCat("s\n\nGrows: ", kLongList, " russ 2026-10-17 F1234\n");
  ASSERT_LE(cited.size(), kGrowsLineColumns + 4);
  GrowsCommit waived =
      JudgeCommit("c1", lists, cited, {{"F1234", std::string(kRussRow)}});
  EXPECT_THAT(waived.findings, IsEmpty());
  EXPECT_THAT(waived.waived, SizeIs(1));
}

TEST(JudgeCommit, ACitedRowThatIsMissingOrDoesNotQuoteHimDoesNotWaive) {
  absl::btree_map<std::string, ListVerdict> lists = {
      {kLongList, Grown("x.sh", true)}};
  std::string cited =
      absl::StrCat("s\n\nGrows: ", kLongList, " russ 2026-10-17 F1234\n");
  struct Case {
    CitedRows rows;
    std::string_view problem;
  };
  std::vector<Case> cases = {
      {.rows = {}, .problem = "does not exist"},
      {.rows = {{"F1234", "F1234\tnote russ, 2026-10-18: \"x\""}},
       .problem = "russ, 2026-10-17"},
      {.rows = {{"F1234", "F1234\tnote russ, 2026-10-17: no quote"}},
       .problem = "quoted"}};
  for (const Case &test : cases) {
    GrowsCommit commit = JudgeCommit("c1", lists, cited, test.rows);
    ASSERT_THAT(commit.findings, SizeIs(kTwoFindings)) << test.problem;
    EXPECT_EQ(commit.findings[0].kind, GrowsFindingKind::kBadWaiver);
    EXPECT_THAT(commit.findings[0].entry, HasSubstr(test.problem));
    EXPECT_THAT(commit.waived, IsEmpty());
  }
}

TEST(JudgeCommit, ARefusalNoTrailerWaivesIsReportedWhateverTheTrailers) {
  ListVerdict verdict = {.ratchet = true};
  verdict.refused.push_back(
      {.kind = GrowsFindingKind::kUnmarked, .list = "u.txt"});
  GrowsCommit commit =
      JudgeCommit("c1", {{"u.txt", verdict}}, "s\n\nGrows: u.txt reason\n");
  ASSERT_GE(commit.findings.size(), 1u);
  EXPECT_EQ(commit.findings[0].kind, GrowsFindingKind::kUnmarked);
}

// A runner that answers the scripted command lines and makes every other one
// an internal error.
class ScriptedRunner : public CommandRunner {
 public:
  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    std::string line = absl::StrJoin(argv, " ");
    asked.insert(line);
    if (auto at = answers.find(line); at != answers.end()) return at->second;
    return absl::InternalError("unscripted command: " + line);
  }

  void Say(const std::string &line, std::string output, int exit_code = 0) {
    answers[line] = {.exit_code = exit_code, .output = std::move(output)};
  }

  absl::flat_hash_map<std::string, CommandResult> answers;
  // The command lines the check ran.
  absl::btree_set<std::string> asked;
};

constexpr char kFirst[] = "1111111111111111111111111111111111111111";
constexpr char kSecond[] = "2222222222222222222222222222222222222222";
// The parent of kFirst: the range's BASE, where a cited row must already be.
constexpr char kBase[] = "0000000000000000000000000000000000000000";

// The command that lists the files of commit `id`.
std::string DiffTree(std::string_view id) {
  return absl::StrCat(
      "git diff-tree -r -M --no-commit-id --name-status -z "
      "--root ",
      id);
}

// The words joined by NUL, as `git diff-tree -z` prints them.
std::string Nul(const std::vector<std::string_view> &words) {
  return absl::StrJoin(words, std::string_view("\0", 1));
}

// A range of two commits: kFirst changes nothing of the lists, kSecond adds a
// row to tools/list.txt (and renames old.cc, which its rows mention).
ScriptedRunner TwoCommits(std::string_view message_of_second) {
  ScriptedRunner runner;
  runner.Say(absl::StrCat("git rev-parse --verify ", kFirst, "^{commit}"),
             absl::StrCat(kFirst, "\n"));
  runner.Say("git rev-parse --verify HEAD^{commit}",
             absl::StrCat(kSecond, "\n"));
  runner.Say(absl::StrCat("git rev-list --reverse ", kFirst, "..", kSecond),
             absl::StrCat(kSecond, "\n"));
  for (std::string_view id : {kFirst, kSecond}) {
    runner.Say(absl::StrCat("git log -1 --format=%B ", id),
               id == kFirst ? "first\n\nCo-Authored-By: N/A\n"
                            : std::string(message_of_second));
  }
  runner.Say(DiffTree(kFirst), Nul({"M", "README.md", ""}));
  runner.Say(DiffTree(kSecond),
             Nul({"M", "tools/list.txt", "R090", "old.cc", "new.cc", "D",
                  "gone.txt", "A", "tools/new_list.txt", ""}));
  runner.Say(absl::StrCat("git show ", kSecond, ":tools/list.txt"),
             Marked("bar-count", "new.cc|F|check|1\nb.cc|G|check|1\n"));
  runner.Say(absl::StrCat("git show ", kSecond, "^:tools/list.txt"),
             Marked("bar-count", "old.cc|F|check|1\n"));
  runner.Say(absl::StrCat("git show ", kSecond, ":tools/new_list.txt"),
             "# a list\nanything\n");
  runner.Say(absl::StrCat("git show ", kSecond, "^:gone.txt"),
             "# a list\nanything\n");
  return runner;
}

TEST(CheckGrows, JudgesEachCommitOfTheRangeWithItsOwnTrailers) {
  ScriptedRunner runner = TwoCommits("add a site\n\nCo-Authored-By: N/A\n");
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_FALSE(report.Accepted());
  ASSERT_THAT(report.commits, SizeIs(1));
  EXPECT_EQ(report.commits[0].id, kSecond);
  // old.cc was renamed to new.cc, so only b.cc's site is new.
  ASSERT_THAT(report.commits[0].findings, SizeIs(1));
  EXPECT_EQ(report.commits[0].findings[0].entry, "b.cc check");
  std::string text = FormatGrowsReport(report);
  EXPECT_THAT(text, HasSubstr("grows: REJECTED"));
  // A refusal says the way out.
  EXPECT_THAT(text, HasSubstr("fix: "));
  EXPECT_THAT(text, HasSubstr("`Grows: PATH REASON`"));
  EXPECT_THAT(text, HasSubstr("`Grows: PATH russ YYYY-MM-DD Fnnnn`"));
  EXPECT_THAT(text, HasSubstr("docs/rules/process/test-weakening.md"));
  EXPECT_THAT(text, HasSubstr("list grew: tools/list.txt: b.cc check"));
  EXPECT_THAT(text, HasSubstr("+ b.cc|G|check|1"));
}

TEST(CheckGrows, ATrailerOfTheCommitWaivesAndTheReportSaysSo) {
  ScriptedRunner runner = TwoCommits(
      "add a site\n\nGrows: tools/list.txt a site the check now sees\n");
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(FormatGrowsReport(report),
              HasSubstr("waived by Grows: tools/list.txt: a site the check"));
  EXPECT_THAT(FormatGrowsReport(report), testing::Not(HasSubstr("fix: ")));
}

TEST(CheckGrows, AnAcceptedRangeWithNothingToSayReportsNoFindings) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(absl::StrCat("git show ", kSecond, ":tools/list.txt"),
             Marked("bar-count", "new.cc|F|check|1\n"));
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(FormatGrowsReport(report), HasSubstr("no findings"));
}

TEST(CheckGrows, AnAddedListIsReadWithNothingBefore) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(absl::StrCat("git show ", kSecond, ":tools/list.txt"),
             Marked("bar-count", "new.cc|F|check|1\n"));
  runner.Say(absl::StrCat("git show ", kSecond, ":tools/new_list.txt"),
             Marked("lines", "first\n"));
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  ASSERT_THAT(report.commits, SizeIs(1));
  EXPECT_EQ(report.commits[0].findings[0].list, "tools/new_list.txt");
  EXPECT_EQ(report.commits[0].findings[0].entry, "first");
}

TEST(CheckGrows, AGitFailureIsNoVerdict) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(absl::StrCat("git show ", kSecond, "^:tools/list.txt"),
             "fatal: bad object", kGitFatal);
  EXPECT_THAT(CheckGrows(runner, {.first = kFirst, .last = "HEAD"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
  EXPECT_THAT(CheckGrows(runner, {.first = "", .last = "HEAD"}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(CheckGrows(runner, {.first = kFirst, .last = ""}),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(CheckGrows, ADeletedRatchetNeedsATrailerAndAnUnmarkedFileDoesNot) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(absl::StrCat("git show ", kSecond, ":tools/list.txt"),
             Marked("bar-count", "new.cc|F|check|1\n"));
  runner.Say(absl::StrCat("git show ", kSecond, "^:gone.txt"),
             Marked("lines", "a\n"));
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  ASSERT_THAT(report.commits, SizeIs(1));
  ASSERT_THAT(report.commits[0].findings, SizeIs(1));
  EXPECT_EQ(report.commits[0].findings[0].kind,
            GrowsFindingKind::kMarkerRemoved);
  EXPECT_EQ(report.commits[0].findings[0].list, "gone.txt");
  ScriptedRunner waived =
      TwoCommits("s\n\nGrows: gone.txt the list is retired\n");
  waived.Say(absl::StrCat("git show ", kSecond, ":tools/list.txt"),
             Marked("bar-count", "new.cc|F|check|1\n"));
  waived.Say(absl::StrCat("git show ", kSecond, "^:gone.txt"),
             Marked("lines", "a\n"));
  ASSERT_OK_AND_ASSIGN(report,
                       CheckGrows(waived, {.first = kFirst, .last = "HEAD"}));
  EXPECT_TRUE(report.Accepted());
}

TEST(CheckGrows, ARatchetRenamedOutOfDotTxtIsNeverReadAfterwardsSoItIsGrowth) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(DiffTree(kSecond), Nul({"R100", "tools/x.txt", "tools/x.list"}));
  runner.Say(absl::StrCat("git show ", kSecond, "^:tools/x.txt"),
             Marked("count", "a.md 1\n"));
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  ASSERT_THAT(report.commits, SizeIs(1));
  ASSERT_THAT(report.commits[0].findings, SizeIs(1));
  EXPECT_EQ(report.commits[0].findings[0].kind,
            GrowsFindingKind::kMarkerRemoved);
  EXPECT_EQ(report.commits[0].findings[0].list, "tools/x.txt");
}

// The command that asks which of `paths` of commit `id` have a marker line.
std::string MarkerGrep(std::string_view id, std::string_view paths) {
  return absl::StrCat("git grep -l -z -e ^# shrink-only: ", id, " -- ", paths);
}

// A range whose second commit changes `changes` (and no list).
ScriptedRunner CommitChanging(const std::vector<std::string_view> &changes) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(DiffTree(kSecond), Nul(changes));
  return runner;
}

TEST(CheckGrows, AMarkerInAFileThatIsNotDotTxtIsRefused) {
  // grows.cc reads only .txt files, so a marker anywhere else is no ratchet:
  // a raised count there would pass.
  ScriptedRunner runner =
      CommitChanging({"A", "tools/x.list", "M", "tools/y.tsv", ""});
  runner.Say(MarkerGrep(kSecond, "tools/x.list tools/y.tsv"),
             absl::StrCat(kSecond, ":tools/x.list", std::string(1, '\0')));
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_FALSE(report.Accepted());
  ASSERT_THAT(report.commits, SizeIs(1));
  ASSERT_THAT(report.commits[0].findings, SizeIs(1));
  EXPECT_EQ(report.commits[0].findings[0].kind,
            GrowsFindingKind::kMarkerNotInTxt);
  EXPECT_EQ(report.commits[0].findings[0].list, "tools/x.list");
  EXPECT_THAT(FormatGrowsReport(report), HasSubstr("fix: name the file .txt"));
}

TEST(CheckGrows, AMarkerInASourceOrDocFileIsNotLookedFor) {
  // The sources, tests and docs of the check quote the marker.
  ScriptedRunner runner = CommitChanging(
      {"M", "tools/grows.h",     "A", "docs/a.md",       "M", "tools/b.py",
       "M", "tools/BUILD.bazel", "M", "tools/c.bzl",     "M", "tools/d.sh",
       "M", "tools/e.c",         "M", "tools/f.cpp",     "M", "tools/g.hpp",
       "M", "tools/h.cc",        "D", "tools/gone.list", ""});
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_TRUE(report.Accepted());
  for (const std::string &line : runner.asked) {
    EXPECT_THAT(line, testing::Not(HasSubstr("git grep")));
  }
}

TEST(CheckGrows, AFileWithNoMarkerLineIsAccepted) {
  ScriptedRunner runner = CommitChanging({"M", "tools/y.tsv", ""});
  runner.Say(MarkerGrep(kSecond, "tools/y.tsv"), "", 1);
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_TRUE(report.Accepted());
}

TEST(CheckGrows, AGrepThatCannotRunIsNoVerdict) {
  // Nothing is scripted for the grep: the runner cannot run it.
  ScriptedRunner runner = CommitChanging({"M", "tools/y.tsv", ""});
  EXPECT_THAT(CheckGrows(runner, {.first = kFirst, .last = "HEAD"}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("unscripted command: git grep")));
}

TEST(CheckGrows, AGrepThatFailsIsNoVerdict) {
  ScriptedRunner runner = CommitChanging({"M", "tools/y.tsv", ""});
  runner.Say(MarkerGrep(kSecond, "tools/y.tsv"), "fatal: bad", 2);
  EXPECT_THAT(CheckGrows(runner, {.first = kFirst, .last = "HEAD"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
}

// A range whose second commit grows a russ list (the real long path) and
// cites F1234 twice, a row that is there with his quote.
ScriptedRunner RussRunner() {
  std::string cite =
      absl::StrCat("Grows: ", kLongList, " russ 2026-10-17 F1234");
  ScriptedRunner runner =
      TwoCommits(absl::StrCat("add\n\n", cite, "\n", cite, "\n"));
  runner.Say(DiffTree(kSecond), Nul({"M", kLongList, ""}));
  runner.Say(absl::StrCat("git show ", kSecond, ":", kLongList),
             Marked("count approval=russ", "a.sh 1\nb.sh 1\n"));
  runner.Say(absl::StrCat("git show ", kSecond, "^:", kLongList),
             Marked("count approval=russ", "a.sh 1\n"));
  runner.Say(absl::StrCat("git rev-parse --verify --quiet ", kFirst, "^"),
             absl::StrCat(kBase, "\n"));
  runner.Say(absl::StrCat("git ls-tree --name-only ", kBase,
                          " -- docs/plan/followups/F1234.tsv"),
             "docs/plan/followups/F1234.tsv\n");
  runner.Say(absl::StrCat("git show ", kBase, ":docs/plan/followups/F1234.tsv"),
             kRussRow);
  return runner;
}

TEST(CheckGrows, ARussListIsWaivedByARowThatIsAtTheRangesBase) {
  ScriptedRunner runner = RussRunner();
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_TRUE(report.Accepted()) << FormatGrowsReport(report);
}

TEST(CheckGrows, ARowThatIsNotAtTheBaseDoesNotWaiveHoweverItGotThere) {
  // The row is in the judged commit (or an earlier one of the range) and not
  // at BASE: the approval would arrive in the change it waives.
  ScriptedRunner runner = RussRunner();
  runner.Say(absl::StrCat("git ls-tree --name-only ", kBase,
                          " -- docs/plan/followups/F1234.tsv"),
             "");
  runner.Say(absl::StrCat("git ls-tree --name-only ", kSecond,
                          " -- docs/plan/followups/F1234.tsv"),
             "docs/plan/followups/F1234.tsv\n");
  runner.Say(
      absl::StrCat("git show ", kSecond, ":docs/plan/followups/F1234.tsv"),
      kRussRow);
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(FormatGrowsReport(report), HasSubstr("does not exist"));
}

TEST(CheckGrows, AGitThatCannotBeRunForTheBaseIsNoVerdict) {
  ScriptedRunner runner = RussRunner();
  runner.answers.erase(
      absl::StrCat("git rev-parse --verify --quiet ", kFirst, "^"));
  EXPECT_THAT(CheckGrows(runner, {.first = kFirst, .last = "HEAD"}),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(CheckGrows, ARangeThatStartsAtARootCommitHasNoRowsToCite) {
  ScriptedRunner runner = RussRunner();
  runner.Say(absl::StrCat("git rev-parse --verify --quiet ", kFirst, "^"), "",
             1);
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(FormatGrowsReport(report), HasSubstr("does not exist"));
}

TEST(CheckGrows, AListRenamedWithinDotTxtKeepsItsRows) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(DiffTree(kSecond), Nul({"R095", "tools/a.txt", "tools/b.txt"}));
  runner.Say(absl::StrCat("git show ", kSecond, ":tools/b.txt"),
             Marked("lines", "a\nb\n"));
  runner.Say(absl::StrCat("git show ", kSecond, "^:tools/a.txt"),
             Marked("lines", "a\nb\n"));
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_TRUE(report.Accepted()) << FormatGrowsReport(report);
}

TEST(CheckGrows, ARenameIntoDotTxtReadsTheOldPathBefore) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(DiffTree(kSecond), Nul({"R100", "tools/x.list", "tools/x.txt"}));
  runner.Say(absl::StrCat("git show ", kSecond, ":tools/x.txt"),
             Marked("lines", "a\nb\n"));
  runner.Say(absl::StrCat("git show ", kSecond, "^:tools/x.list"), "a\n");
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  ASSERT_THAT(report.commits, SizeIs(1));
  EXPECT_EQ(report.commits[0].findings[0].entry, "b");
}

TEST(FormatGrowsReport, SaysWhatEachKindOfFindingIs) {
  GrowsReport report = {.first = kFirst, .last = kSecond};
  GrowsCommit commit = {.id = kSecond};
  for (GrowsFindingKind kind :
       {GrowsFindingKind::kMarkerRemoved, GrowsFindingKind::kMarkerChanged,
        GrowsFindingKind::kBadMarker, GrowsFindingKind::kBadRow,
        GrowsFindingKind::kBadWaiver, GrowsFindingKind::kStaleWaiver}) {
    commit.findings.push_back({.kind = kind, .list = "l.txt", .entry = "why"});
  }
  commit.findings.push_back(
      {.kind = GrowsFindingKind::kUnmarked, .list = "u.txt"});
  commit.findings.push_back({.kind = GrowsFindingKind::kGrew,
                             .list = "g.txt",
                             .entry = "a.md",
                             .before = 1,
                             .after = 2,
                             .old_text = "a.md 1",
                             .new_text = "a.md 2"});
  report.commits.push_back(commit);
  std::string text = FormatGrowsReport(report);
  for (
      std::string_view want :
      {"list no longer shrink-only: l.txt: why; fix: put the list back with "
       "its `# shrink-only:` line, or add a `Grows:` line for it as for "
       "growth; see docs/rules/process/test-weakening.md",
       "unreadable marker: l.txt: why; fix: write the marker as one line, "
       "`# shrink-only: FORMAT [approval=russ] [prefix=P]`, FORMAT one of "
       "lines, word, count, bar-count or bars:N",
       "row not of the list's format: l.txt: why; fix: make the row of the "
       "list's FORMAT, the word on its marker line, or take the row out",
       "Grows: trailer cannot waive: l.txt: why; fix: name the list's PATH and "
       "a reason, `Grows: PATH REASON`, on one line the presubmit reads whole "
       "(`is over N columns` gives its limit); a russ list cites `russ "
       "YYYY-MM-DD Fnnnn`",
       "Grows: trailer for a list that did not grow: l.txt: why; fix: take the "
       "`Grows:` line out of the message: the list did not grow",
       "list's marker changed: l.txt: why; fix: write the marker back as it "
       "was, or waive the change with a `Grows:` line as for growth",
       "no # shrink-only: line: u.txt; fix: add the marker line for the list's "
       "FORMAT, or take out of its header the words that say it only shrinks",
       "list grew: g.txt: a.md (before 1, after 2)\n", "    - a.md 1\n",
       "    + a.md 2\n"}) {
    EXPECT_THAT(text, HasSubstr(want));
  }
}

TEST(CheckGrows, AnyFailingGitCommandIsNoVerdict) {
  for (ScriptedRunner runner : {TwoCommits("s\n"), RussRunner()}) {
    ASSERT_THAT(CheckGrows(runner, {.first = kFirst, .last = "HEAD"}), IsOk());
    for (const std::string &command : runner.asked) {
      ScriptedRunner failing = runner;
      failing.Say(command, "fatal", kGitFatal);
      EXPECT_THAT(CheckGrows(failing, {.first = kFirst, .last = "HEAD"}),
                  StatusIs(absl::StatusCode::kInternal))
          << command;
    }
  }
}

TEST(CheckGrows, AListWhoseHeaderSaysItOnlyShrinksNeedsItsMarker) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(absl::StrCat("git show ", kSecond, ":tools/new_list.txt"),
             "# This list only shrinks.\nrow\n");
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  ASSERT_THAT(report.commits, SizeIs(1));
  EXPECT_EQ(report.commits[0].findings.back().kind,
            GrowsFindingKind::kUnmarked);
  EXPECT_THAT(
      FormatGrowsReport(report),
      HasSubstr(
          "no # shrink-only: line: tools/new_list.txt; fix: add the marker "
          "line for the list's FORMAT, or take out of its header the words "
          "that say it only shrinks"));
}

TEST(CheckGrows, ARenameWithoutItsNewPathIsIgnored) {
  ScriptedRunner runner = TwoCommits("s\n");
  runner.Say(DiffTree(kSecond), Nul({"R090", "old.cc"}));
  ASSERT_OK_AND_ASSIGN(GrowsReport report,
                       CheckGrows(runner, {.first = kFirst, .last = "HEAD"}));
  EXPECT_TRUE(report.Accepted());
}

TEST(RunGrowsTool, NoVerdictForAnEnvironmentItCannotRead) {
  EXPECT_EQ(GrowsNoVerdict(absl::InternalError("no procfs")), kNoVerdict);
}

TEST(RunGrowsTool, ExitsAsTheToolStatesIt) {
  ScriptedRunner runner = TwoCommits("add a site\n\nCo-Authored-By: N/A\n");
  GrowsToolResult refused =
      RunGrowsTool({.first = kFirst, .last = "HEAD"}, runner);
  EXPECT_EQ(refused.exit_code, kGrowsRefused);
  EXPECT_THAT(refused.out, HasSubstr("grows: REJECTED"));
  ScriptedRunner waived =
      TwoCommits("add\n\nGrows: tools/list.txt it is a new site\n");
  EXPECT_EQ(RunGrowsTool({.first = kFirst, .last = "HEAD"}, waived).exit_code,
            0);
  EXPECT_EQ(RunGrowsTool({.first = kFirst, .last = ""}, runner).exit_code,
            kNoVerdict);
  EXPECT_EQ(RunGrowsTool({.first = "", .last = kFirst}, runner).exit_code,
            kNoVerdict);
  GrowsToolResult broken = RunGrowsTool({.first = "x", .last = "y"}, runner);
  EXPECT_EQ(broken.exit_code, kNoVerdict);
  EXPECT_THAT(broken.err, HasSubstr("grows_tool:"));
  GrowsToolResult lost = RunGrowsTool(
      {.first = kFirst, .last = "HEAD", .workspace = "/no/such/directory"},
      runner);
  EXPECT_EQ(lost.exit_code, kNoVerdict);
  EXPECT_THAT(lost.err, HasSubstr("/no/such/directory"));
}

}  // namespace
}  // namespace dcfs
