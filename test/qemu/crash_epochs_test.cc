// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/crash_epochs.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Le;
using ::testing::Not;
using ::testing::SizeIs;

// An epoch [10, 16): the FLUSH|FUA journal commit (8 sectors), a mark, a
// 24-sector ordinary write (the WAL writeback: three 4 KiB blocks), an
// 8-sector ordinary write, a FUA write, a 16-sector ordinary write; then the
// next FLUSH at 16 and a write after it.
constexpr std::string_view kLog =
    "9 100 8 NONE\n"
    "10 200 8 FLUSH|FUA\n"
    "11 0 0 MARK op3\n"
    "12 300 24 NONE\n"
    "13 400 8 NONE\n"
    "14 500 8 FUA\n"
    "15 600 16 NONE\n"
    "16 700 8 FLUSH|FUA\n"
    "17 800 8 NONE\n";
constexpr uint64_t kFrom = 10;
constexpr uint64_t kTo = 16;

// More than the epoch has.
constexpr EpochLimits kAll = {
    .share = 100, .exhaustive = 64, .block_sectors = 8, .seed = 1};

// The same log with sectors of 4096 bytes: a 3-sector write is three blocks,
// torn at whole sectors.
constexpr std::string_view kLogOfLargeSectors =
    "9 100 1 NONE\n"
    "10 200 1 FLUSH|FUA\n"
    "11 0 0 MARK op3\n"
    "12 300 3 NONE\n"
    "13 400 1 NONE\n"
    "14 500 1 FUA\n"
    "15 600 2 NONE\n"
    "16 700 1 FLUSH|FUA\n"
    "17 800 1 NONE\n";

CrashEpoch Epoch(std::string_view text, const EpochLimits &limits) {
  absl::StatusOr<std::vector<LogEntry>> log = ParseLogList(text);
  EXPECT_THAT(log, absl_testing::IsOk());
  return log.ok() ? StatesOfEpoch(*log, kFrom, kTo, limits) : CrashEpoch();
}

// Each state as "<kind> <entry>...".
std::vector<std::string> Lines(const CrashEpoch &epoch) {
  std::vector<std::string> lines;
  lines.reserve(epoch.states.size());
  for (const CrashState &state : epoch.states) {
    lines.push_back(
        absl::StrCat(state.kind, " ", absl::StrJoin(state.entries, " ")));
  }
  return lines;
}

TEST(ParseLogListTest, AnEntryHasItsFlagsAndItsMark) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<LogEntry> log,
      ParseLogList("0 8 16 FLUSH|FUA|METADATA\n1 0 0 MARK two words\n"
                   "2 8 8 DISCARD\n"));
  ASSERT_THAT(log, SizeIs(3));
  EXPECT_TRUE(log[0].flush && log[0].fua && !log[0].discard);
  EXPECT_EQ(log[0].sectors, 16);
  EXPECT_EQ(log[1].mark, "two words");
  EXPECT_FALSE(log[1].flush || log[1].fua);
  EXPECT_TRUE(log[2].discard);
}

TEST(ParseLogListTest, ALineThatIsNoEntryIsRefused) {
  for (std::string_view line : {"0 8 16", "x 8 16 NONE", "0 8 y NONE"}) {
    EXPECT_THAT(ParseLogList(line), StatusIs(absl::StatusCode::kInternal,
                                             HasSubstr("no entry of a log")));
  }
}

TEST(CrashEpochsTest, EverySubsetOfAFewWritesIsTaken) {
  CrashEpoch epoch = Epoch(kLog, kAll);
  EXPECT_EQ(epoch.fua_writes, 2);
  EXPECT_EQ(epoch.ordinary_writes, 3);
  EXPECT_TRUE(epoch.exhaustive);
  constexpr int kSubsets = 6;
  EXPECT_EQ(absl::c_count_if(
                epoch.states,
                [](const CrashState &state) { return state.kind == "subset"; }),
            kSubsets);
}

TEST(CrashEpochsTest, EveryStateHoldsOnlyTheEpochsWrites) {
  // A write outside the epoch (9, 16, 17) or the mark (11).
  for (const CrashState &state : Epoch(kLog, kAll).states) {
    EXPECT_THAT(state.entries,
                Each(testing::AnyOf("10", "12", "13", "14", "15",
                                    testing::StartsWith("12:"),
                                    testing::StartsWith("15:"))));
  }
}

TEST(CrashEpochsTest, EveryOrdinaryWriteOfSeveralBlocksIsTorn) {
  CrashEpoch epoch = Epoch(kLog, kAll);
  std::vector<std::string> lines = Lines(epoch);
  for (std::string_view cut :
       {"12:0-8", "12:0-16", "12:16-24", "12:8-24", "15:0-8", "15:8-16"}) {
    EXPECT_THAT(lines, Contains(EndsWith(absl::StrCat(" ", cut))));
  }
  EXPECT_EQ(absl::c_count_if(epoch.states,
                             [](const CrashState &state) {
                               return absl::StartsWith(state.kind, "tear");
                             }),
            epoch.torn);
  // A write of one block is whole or not there.
  EXPECT_THAT(lines, Each(Not(HasSubstr(" 13:"))));
}

TEST(CrashEpochsTest, FuaPrefixesAndSubsetsWithAllFuaWrites) {
  EXPECT_THAT(
      Lines(Epoch(kLog, kAll)),
      AllOf(Contains("fua 10"), Contains("fua 10 14"),
            Contains("subset 10 14 12"), Contains("subset 10 14 13 15")));
}

TEST(CrashEpochsTest, ASampledEpochStaysWithinItsShareAndTearsTheFirst) {
  constexpr EpochLimits kFew = {
      .share = 4, .exhaustive = 2, .block_sectors = 8, .seed = 1};
  CrashEpoch epoch = Epoch(kLog, kFew);
  EXPECT_FALSE(epoch.exhaustive);
  EXPECT_THAT(epoch.states, SizeIs(Le(kFew.share)));
  EXPECT_THAT(Lines(epoch), Contains(HasSubstr(" 12:")));
}

// An epoch of ten ordinary writes of one block, which has 1022 subsets.
std::string ManyWrites() {
  constexpr int kWrites = 10;
  std::string log = "10 0 0 FLUSH\n";
  for (int i = 0; i < kWrites; ++i) {
    absl::StrAppend(&log, i, " 8 8 NONE\n");
  }
  return log;
}

TEST(CrashEpochsTest, ASampleHasEachWriteLostEachKeptAndRandomSubsets) {
  ASSERT_OK_AND_ASSIGN(std::vector<LogEntry> log, ParseLogList(ManyWrites()));
  constexpr EpochLimits kSample = {
      .share = 40, .exhaustive = 16, .block_sectors = 8, .seed = 1};
  CrashEpoch epoch = StatesOfEpoch(log, 0, kFrom, kSample);
  EXPECT_FALSE(epoch.exhaustive);
  EXPECT_THAT(epoch.states, SizeIs(kSample.share));
  std::vector<std::string> lines = Lines(epoch);
  EXPECT_THAT(lines, AllOf(Contains("lose1 1 2 3 4 5 6 7 8 9"),
                           Contains("lose1 0 1 2 3 4 5 6 7 8"),
                           Contains("keep1 0"), Contains("keep1 9"),
                           Contains(testing::StartsWith("random "))));
  // The same states of the same seed, and others of another.
  EXPECT_EQ(Lines(StatesOfEpoch(log, 0, kFrom, kSample)), lines);
  EpochLimits other = kSample;
  other.seed = 2;
  EXPECT_NE(Lines(StatesOfEpoch(log, 0, kFrom, other)), lines);
}

TEST(CrashEpochsTest, TearsFollowTheLogsSectorSize) {
  constexpr EpochLimits kLargeSectors = {
      .share = 100, .exhaustive = 64, .block_sectors = 1, .seed = 1};
  std::vector<std::string> lines =
      Lines(Epoch(kLogOfLargeSectors, kLargeSectors));
  for (std::string_view cut :
       {"12:0-1", "12:2-3", "12:1-3", "15:0-1", "15:1-2"}) {
    EXPECT_THAT(lines, Contains(EndsWith(absl::StrCat(" ", cut))));
  }
}

}  // namespace
}  // namespace dcfs
