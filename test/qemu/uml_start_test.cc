// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_start.h"

#include <cstdint>
#include <string>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::int64_t kBootNs = 160'000'000;
constexpr std::int64_t kMovedNs = 256'000;
constexpr std::int64_t kSomeClockNs = 1'700'000'012'345'678'901;
constexpr std::uint64_t kSomeHash = 42;

TEST(UmlStartTest, ABootThatEndsBeforeTheStartInstantIsAccepted) {
  EXPECT_THAT(UmlStartRefusal(kBootNs), IsEmpty());
  EXPECT_THAT(UmlStartRefusal(kUmlStartNs), IsEmpty());
}

TEST(UmlStartTest, ABootPastTheStartInstantIsRefusedWithTheWayToFixIt) {
  std::string refusal = UmlStartRefusal(kUmlStartNs + 1);
  EXPECT_THAT(refusal, HasSubstr("took 1000000001 ns"));
  EXPECT_THAT(refusal, HasSubstr("start instant 1000000000 ns"));
  EXPECT_THAT(refusal, HasSubstr("fix: raise kUmlStartNs in "
                                 "test/qemu/uml_start.h"));
}

TEST(UmlStartTest, AClockThatStoodStillIsAccepted) {
  EXPECT_THAT(UmlClockRefusal(kUmlStartNs, kUmlStartNs), IsEmpty());
}

TEST(UmlStartTest, AClockThatMovedBetweenReadsIsRefusedNamingThePatch) {
  std::string refusal = UmlClockRefusal(kUmlStartNs, kUmlStartNs + kMovedNs);
  EXPECT_THAT(refusal, HasSubstr("moved virtual time from 1000000000 to "
                                 "1000256000 ns"));
  EXPECT_THAT(refusal, HasSubstr("0004-um-ext-time-by-events.patch"));
}

TEST(UmlStartTest, TheStartMustLandInTheSlackAfterTheInstant) {
  EXPECT_THAT(UmlStartLandingRefusal(kUmlStartNs), IsEmpty());
  EXPECT_THAT(UmlStartLandingRefusal(kUmlStartNs + kUmlStartSlackNs),
              IsEmpty());
  std::string early = UmlStartLandingRefusal(kUmlStartNs - 1);
  EXPECT_THAT(early, HasSubstr("woke at 999999999 ns"));
  EXPECT_THAT(early, HasSubstr("before the start instant 1000000000 ns"));
  std::string late = UmlStartLandingRefusal(kUmlStartNs + kUmlStartSlackNs + 1);
  EXPECT_THAT(late, HasSubstr("woke at 1000100001 ns"));
  EXPECT_THAT(late, HasSubstr("more than 100000 ns after"));
}

TEST(UmlStartTest, ANeverReadValueIsARefusalNamingWhatAndWhy) {
  std::string refusal =
      UmlUnknownRefusal("the kernel command line", "NOT_FOUND: no such file");
  EXPECT_THAT(refusal, HasSubstr("the kernel command line"));
  EXPECT_THAT(refusal, HasSubstr("NOT_FOUND: no such file"));
  EXPECT_THAT(refusal, HasSubstr("fix:"));
}

TEST(UmlStartTest, TheTimeTravelWordIsTheOneTheRunnerPutsOnTheCommandLine) {
  EXPECT_EQ(kUmlTimeTravelExtWord, "time-travel=ext:");
}

TEST(UmlStartTest, TheEndPinsAreTheTtLogLinesTheRunnerReadsAsRows) {
  EXPECT_EQ(UmlEndPinLines(kSomeClockNs, kSomeHash),
            "TT-LOG guest clock-at-end 1700000012345678901 ns\n"
            "TT-LOG guest rng-at-end 42 hash\n");
}

TEST(UmlStartTest, TheRandomHashIs63BitsAndMovesWithEveryByte) {
  EXPECT_EQ(UmlFnv63(""), kFnvOffset & kLow63Bits);
  EXPECT_NE(UmlFnv63("abcdefgh"), UmlFnv63("abcdefgi"));
  EXPECT_EQ(UmlFnv63("any bytes") >> ((sizeof(std::uint64_t) * 8) - 1), 0);
}

}  // namespace
}  // namespace dcfs
