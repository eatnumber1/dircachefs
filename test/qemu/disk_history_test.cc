// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DiskHistory over synthetic traces and logs: which states of two disks a cut
// may leave, and that a write and its log entry are tied or refused.
#include "test/qemu/disk_history.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

constexpr uint32_t kMajor = 253;
constexpr std::array<DiskNumber, kPairDisks> kDisks = {
    {{.major = kMajor, .minor = 0}, {.major = kMajor, .minor = 1}}};
constexpr size_t kAllOfThem = 8;
constexpr size_t kBlockSectors = 8;

std::string Issued(std::string_view request) {
  return absl::StrCat("run-1 [000] ..... 1: block_bio_queue: ", request,
                      " [kworker/0:1 a]\n");
}
std::string Completed(std::string_view request) {
  return absl::StrCat("run-1 [000] ..... 1: block_bio_complete: ", request,
                      " [0]\n");
}
std::string Whole(std::string_view request) {
  return Issued(request) + Completed(request);
}
std::string Marked(std::string_view mark) {
  return absl::StrCat("run-1 [000] ..... 1: tracing_mark_write: ", mark, "\n");
}

absl::StatusOr<DiskHistory> Make(std::string_view trace, std::string first_log,
                                 std::string second_log = "") {
  ASSIGN_OR_RETURN(DiskTrace parsed, ParseDiskTrace(trace, kDisks));
  return DiskHistory::Make(std::move(parsed),
                           {std::move(first_log), std::move(second_log)});
}

// Each state as "<writes of the first disk>|<writes of the second>".
absl::StatusOr<std::vector<std::string>> Shown(
    const absl::StatusOr<DiskHistory> &history, size_t choices = kAllOfThem) {
  RETURN_IF_ERROR(history.status());
  ASSIGN_OR_RETURN(std::vector<PairState> states,
                   history->States("from", "to", choices));
  std::vector<std::string> shown;
  shown.reserve(states.size());
  for (const PairState &state : states) {
    shown.push_back(
        absl::StrCat(absl::StrJoin(Difference({}, state.disks[0]), " "), "|",
                     absl::StrJoin(Difference({}, state.disks[1]), " ")));
  }
  return shown;
}

TEST(DiskHistoryTest, WritesNotFlushedAreThereOrNotInEachCombination) {
  EXPECT_THAT(Shown(Make(absl::StrCat(Marked("from"), Whole("253,0 W 8 + 8"),
                                      Whole("253,0 WM 16 + 8"), Marked("to")),
                         "0 8 8 NONE\n1 16 8 METADATA\n")),
              IsOkAndHolds(UnorderedElementsAre("|", "0:0-8|", "1:0-8|",
                                                "0:0-8 1:0-8|")));
}

TEST(DiskHistoryTest, AFlushMakesDurableWhatHadCompletedWhenItWasIssued) {
  // The second write completes while the FLUSH is under way.
  EXPECT_THAT(
      Shown(Make(absl::StrCat(
                     Whole("253,0 W 8 + 8"), Issued("253,0 W 16 + 8"),
                     Issued("253,0 FWS 0 + 0"), Completed("253,0 W 16 + 8"),
                     Completed("253,0 WS 0 + 0"), Marked("from"), Marked("to")),
                 "0 8 8 NONE\n1 0 0 FLUSH\n2 16 8 NONE\n")),
      IsOkAndHolds(UnorderedElementsAre("0:0-8|", "0:0-8 2:0-8|")));
}

TEST(DiskHistoryTest, AFlushThatHasNotCompletedMakesNothingDurable) {
  EXPECT_THAT(
      Shown(Make(absl::StrCat(Whole("253,0 W 8 + 8"), Issued("253,0 FWS 0 + 0"),
                              Marked("from"), Marked("to"),
                              Completed("253,0 WS 0 + 0")),
                 "0 8 8 NONE\n1 0 0 FLUSH\n")),
      IsOkAndHolds(UnorderedElementsAre("|", "0:0-8|")));
}

TEST(DiskHistoryTest, AFuaWriteIsDurableOnceCompletedAndMakesNoOtherSo) {
  EXPECT_THAT(
      Shown(Make(absl::StrCat(Whole("253,0 W 8 + 8"), Whole("253,0 WFS 16 + 8"),
                              Marked("from"), Marked("to")),
                 "0 16 8 FUA\n1 8 8 NONE\n")),
      IsOkAndHolds(UnorderedElementsAre("0:0-8|", "1:0-8 0:0-8|")));
}

TEST(DiskHistoryTest, AWriteWithAPreflushIsThereOnlyAfterWhatItsFlushCovers) {
  // The kernel splits it, so that it completes without the PREFLUSH.
  EXPECT_THAT(
      Shown(Make(absl::StrCat(Whole("253,0 W 8 + 8"), Marked("from"),
                              Issued("253,0 FWFS 16 + 8"), Marked("to"),
                              Completed("253,0 WFS 16 + 8")),
                 "0 8 8 NONE\n1 0 0 FLUSH\n2 16 8 FUA\n")),
      IsOkAndHolds(UnorderedElementsAre("|", "0:0-8|", "0:0-8 2:0-8|")));
}

// The two disks' states are of one instant: once the second has the write
// that followed the first's FLUSH, the first has what it flushed.
TEST(DiskHistoryTest, NoStateHasADiskAheadOfTheOthersFlush) {
  EXPECT_THAT(Shown(Make(absl::StrCat(Marked("from"), Whole("253,0 W 8 + 8"),
                                      Whole("253,0 FWS 0 + 0"),
                                      Whole("253,1 W 32 + 8"), Marked("to")),
                         "0 8 8 NONE\n1 0 0 FLUSH\n", "0 32 8 NONE\n")),
              IsOkAndHolds(UnorderedElementsAre("|", "0:0-8|", "0:0-8|0:0-8")));
}

TEST(DiskHistoryTest, AWriteOfSeveralBlocksIsTornBetweenTwo) {
  EXPECT_THAT(Shown(Make(absl::StrCat(Marked("from"), Whole("253,0 W 0 + 24"),
                                      Marked("to")),
                         "0 0 24 NONE\n")),
              IsOkAndHolds(UnorderedElementsAre("|", "0:0-8|", "0:8-24|",
                                                "0:0-8 0:8-24|")));
}

TEST(DiskHistoryTest, ALaterWriteCoversPartOfAnEarlierOne) {
  EXPECT_THAT(
      Shown(Make(
          absl::StrCat(Whole("253,0 W 0 + 8"), Whole("253,0 W 2 + 2"),
                       Whole("253,0 FWS 0 + 0"), Marked("from"), Marked("to")),
          "0 0 8 NONE\n1 2 2 NONE\n2 0 0 FLUSH\n")),
      IsOkAndHolds(ElementsAre("0:0-2 1:0-2 0:4-8|")));
}

// dm-log-writes logs a FUA write before the ordinary ones that completed
// first, so the log's order is not what the disk has.
TEST(DiskHistoryTest, TheLastToCompleteIsThereWhateverTheLogsOrder) {
  EXPECT_THAT(
      Shown(Make(absl::StrCat(Whole("253,0 W 0 + 8"), Whole("253,0 WFS 0 + 8"),
                              Marked("from"), Marked("to")),
                 "0 0 8 FUA\n1 0 8 NONE\n")),
      IsOkAndHolds(ElementsAre("0:0-8|")));
}

TEST(DiskHistoryTest, MoreWritesThanChoicesAreTakenInGroups) {
  std::string writes;
  std::string log;
  constexpr size_t kWrites = 6;
  for (size_t i = 0; i < kWrites; ++i) {
    absl::StrAppend(&writes,
                    Whole(absl::StrCat("253,0 W ", kBlockSectors * i, " + 8")));
    absl::StrAppend(&log, i, " ", kBlockSectors * i, " 8 NONE\n");
  }
  EXPECT_THAT(
      Shown(Make(absl::StrCat(writes, Marked("from"), Marked("to")), log), 2),
      IsOkAndHolds(
          UnorderedElementsAre("|", "0:0-8 1:0-8 2:0-8|", "3:0-8 4:0-8 5:0-8|",
                               "0:0-8 1:0-8 2:0-8 3:0-8 4:0-8 5:0-8|")));
  // At the next cut, every second one.
  absl::StrAppend(&log, kWrites, " 800 8 FUA\n");
  EXPECT_THAT(Shown(Make(absl::StrCat(writes, Marked("from"),
                                      Whole("253,0 WFS 800 + 8"), Marked("to")),
                         log),
                    2),
              IsOkAndHolds(::testing::IsSupersetOf(
                  {"0:0-8 2:0-8 4:0-8 6:0-8|", "1:0-8 3:0-8 5:0-8 6:0-8|"})));
}

TEST(DiskHistoryTest, ADiskAtAMarkWithAndWithoutWhatIsNotDurable) {
  ASSERT_OK_AND_ASSIGN(
      DiskHistory history,
      Make(absl::StrCat(Whole("253,0 WFS 0 + 8"), Whole("253,0 W 8 + 8"),
                        Marked("here")),
           "0 0 8 FUA\n1 8 8 NONE\n"));
  ASSERT_OK_AND_ASSIGN(DiskImage lost,
                       history.At(0, "here", DiskHistory::Volatile::kLost));
  ASSERT_OK_AND_ASSIGN(DiskImage kept,
                       history.At(0, "here", DiskHistory::Volatile::kKept));
  EXPECT_THAT(Difference({}, lost), ElementsAre("0:0-8"));
  EXPECT_THAT(Difference(lost, kept), ElementsAre("1:0-8"));
  EXPECT_THAT(history.At(0, "there", DiskHistory::Volatile::kKept),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("there")));
}

// "<first>-<end>=<entry>:<offset>" for each extent.
DiskImage Image(std::string_view text) {
  DiskImage image;
  for (std::string_view word : absl::StrSplit(text, ' ')) {
    constexpr size_t kNumbers = 4;
    std::array<std::string_view, kNumbers> words =
        absl::StrSplit(word, absl::ByAnyChar("-=:"));
    auto [first, end, entry, offset] = words;
    uint64_t at = 0;
    Extent extent;
    EXPECT_TRUE(absl::SimpleAtoi(first, &at));
    EXPECT_TRUE(absl::SimpleAtoi(end, &extent.end));
    EXPECT_TRUE(absl::SimpleAtoi(entry, &extent.entry));
    EXPECT_TRUE(absl::SimpleAtoi(offset, &extent.offset));
    image[at] = extent;
  }
  return image;
}

TEST(DifferenceTest, WritesOnlyWhatTheDiskLacks) {
  DiskImage from = Image("0-8=1:0 16-24=2:0");
  EXPECT_THAT(Difference(from, from), IsEmpty());
  // Entry 1 is there whole, and in `to` cut in two by entry 3.
  EXPECT_THAT(Difference(from, Image("0-2=1:0 2-4=3:5 4-8=1:4 16-32=4:0")),
              ElementsAre("3:5-7", "4:0-16"));
  // The middle of an entry is there.
  EXPECT_THAT(Difference(Image("4-6=1:4"), Image("0-8=1:0")),
              ElementsAre("1:0-4", "1:6-8"));
}

TEST(DiskHistoryTest, AWriteWithoutItsEntryIsRefused) {
  std::string trace = Whole("253,0 W 8 + 8");
  EXPECT_THAT(Make(trace, "").status(),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("lacks a write of sector 8")));
  // Of another length, and FUA.
  EXPECT_THAT(Make(trace, "0 8 16 NONE\n").status(),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("lacks")));
  EXPECT_THAT(Make(trace, "0 8 8 FUA\n").status(),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("lacks")));
  // The other disk's.
  EXPECT_THAT(Make(trace, "", "0 8 8 NONE\n").status(),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("lacks")));
}

TEST(DiskHistoryTest, AnEntryWithoutItsWriteIsRefused) {
  EXPECT_THAT(Make(Whole("253,0 W 8 + 8"), "0 8 8 NONE\n1 8 8 NONE\n").status(),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("entry 1 of the log of disk 0")));
}

// The first FLUSH took the first write with it and completes last, so the log
// has the second write before the first.
TEST(DiskHistoryTest, WritesWhoseOrderInTheLogIsOpenAreRefused) {
  EXPECT_THAT(
      Make(absl::StrCat(Whole("253,0 W 8 + 8"), Issued("253,0 FW 0 + 0"),
                        Whole("253,0 W 8 + 8"), Issued("253,0 FWFS 16 + 8"),
                        Completed("253,0 WFS 16 + 8"),
                        Completed("253,0 W 0 + 0")),
           "0 8 8 NONE\n1 0 0 FLUSH\n2 16 8 FUA\n3 8 8 NONE\n4 0 0 FLUSH\n")
          .status(),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("whose order in the log is not known")));
}

TEST(DiskHistoryTest, RequestsThatCannotBePairedAreRefused) {
  EXPECT_THAT(Make(Issued("253,0 W 8 + 8"), "0 8 8 NONE\n").status(),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("has not completed")));
  EXPECT_THAT(Make(Completed("253,0 W 8 + 8"), "0 8 8 NONE\n").status(),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("was not issued")));
  EXPECT_THAT(
      Make(Issued("253,0 W 8 + 8") + Issued("253,0 W 8 + 8"), "").status(),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("at once")));
  // The disk may take two that overlap in either order.
  for (std::string_view other : {"253,0 W 12 + 8", "253,0 W 0 + 9",
                                 "253,0 W 10 + 2", "253,0 WFS 0 + 24"}) {
    EXPECT_THAT(
        Make(Issued("253,0 W 8 + 8") + Issued(other), "").status(),
        StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("at once")))
        << other;
  }
}

TEST(DiskHistoryTest, WritesSideBySideOrOnTwoDisksMayBeUnderWayAtOnce) {
  std::string issued;
  std::string completed;
  for (std::string_view request :
       {"253,0 W 8 + 8", "253,0 W 0 + 8", "253,0 W 16 + 8", "253,1 W 8 + 8"}) {
    absl::StrAppend(&issued, Issued(request));
    absl::StrAppend(&completed, Completed(request));
  }
  EXPECT_THAT(Make(issued + completed, "0 8 8 NONE\n1 0 8 NONE\n2 16 8 NONE\n",
                   "0 8 8 NONE\n")
                  .status(),
              IsOk());
}

TEST(DiskHistoryTest, ALogThatIsNoneAndADiscardInItAreRefused) {
  EXPECT_THAT(Make("", "zero 8 8 NONE\n").status(),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not an entry of a log")));
  EXPECT_THAT(Make("", "0 8 8 DISCARD\n").status(),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("a discard in a log")));
}

TEST(ParseDiskTraceTest, ReadsAndCommentsAreLeftOutAndMarksCountTheRest) {
  ASSERT_OK_AND_ASSIGN(
      DiskTrace trace,
      ParseDiskTrace(absl::StrCat("# tracer: nop\n", Whole("253,1 RM 0 + 8"),
                                  Issued("253,1 W 8 + 8"), Marked("a mark")),
                     kDisks));
  EXPECT_EQ(trace.events.size(), 1U);
  EXPECT_THAT(trace.marks,
              ElementsAre(::testing::Pair("a mark", trace.events.size())));
}

TEST(ParseDiskTraceTest, WhatItCannotJudgeIsRefused) {
  struct Case {
    std::string line;
    std::string_view why;
  };
  for (const Case &c : std::vector<Case>{
           {.line = "run-1 [000] ..... 1: sched_switch: x\n",
            .why = "not an event"},
           {.line = Issued("253,0 W 8 8"), .why = "not a block event"},
           {.line = Issued("253 W 8 + 8"), .why = "not a block event"},
           {.line = Issued("253,7 W 8 + 8"), .why = "an event of another disk"},
           {.line = Issued("253,0 F 8 + 8"), .why = "no operation"},
           {.line = Issued("253,0 DS 8 + 8"),
            .why = "neither a read, a write nor a FLUSH"},
           {.line =
                "run-1 [000] ..... 1: block_bio_complete: 253,0 W 8 + 8 [-5]\n",
            .why = "a request failed"},
           {.line = Marked("twice") + Marked("twice"),
            .why = "a mark given twice"}}) {
    EXPECT_THAT(ParseDiskTrace(c.line, kDisks).status(),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(c.why)))
        << c.line;
  }
}

}  // namespace
}  // namespace dcfs
