// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dirty_ages.h"

#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/time/time.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Le;

constexpr absl::Duration kWait = absl::Seconds(40);
constexpr absl::Duration kLater = absl::Seconds(10);
constexpr absl::Time kStart = absl::FromUnixSeconds(1'800'000'000);

TEST(DirtyAgesTest, ARowIsOldEnoughOnceItsPairIs) {
  DirtyAges ages;
  EXPECT_EQ(ages.OldEnough(kStart, kWait), 0);
  constexpr uint64_t kFirst = 7;
  constexpr uint64_t kSecond = 9;
  ages.Note(kStart, kFirst, kWait);
  ages.Note(kStart + kLater, kSecond, kWait);
  EXPECT_EQ(ages.OldEnough(kStart + kWait - absl::Seconds(1), kWait), 0);
  EXPECT_EQ(ages.OldEnough(kStart + kWait, kWait), kFirst);
  EXPECT_EQ(ages.OldEnough(kStart + kWait + kLater, kWait), kSecond);
}

// With a wait of zero every row is old enough at once (the kernel's expiry
// and period at zero).
TEST(DirtyAgesTest, WithNoWaitEveryRowIsOldEnough) {
  DirtyAges ages;
  for (uint64_t seq : {uint64_t{1}, uint64_t{2}}) {
    ages.Note(kStart, seq, absl::ZeroDuration());
    EXPECT_EQ(ages.OldEnough(kStart, absl::ZeroDuration()), seq);
  }
}

// However often it is told, and for however long, it holds a few pairs, and a
// row is taken for at most an eighth of the wait younger than it is.
TEST(DirtyAgesTest, HoldsFewPairsWhateverTheWait) {
  DirtyAges ages;
  constexpr absl::Duration kDay = absl::Hours(24);
  constexpr int kMinutes = 3 * 24 * 60;
  constexpr size_t kMost = 11;
  for (int minute = 0; minute < kMinutes; ++minute) {
    absl::Time now = kStart + absl::Minutes(minute);
    // The clock ticks once a minute: a row's seq is its minute.
    ages.Note(now, static_cast<uint64_t>(minute), kDay);
    ASSERT_THAT(ages.size(), Le(kMost));
    int64_t old = minute - absl::ToInt64Minutes(kDay);
    constexpr int64_t kParts = 8;
    int64_t slack = absl::ToInt64Minutes(kDay) / kParts;
    int64_t found = static_cast<int64_t>(ages.OldEnough(now, kDay));
    ASSERT_LE(found, old < 0 ? 0 : old) << "a row too young";
    ASSERT_GE(found, old - slack) << "a row kept too long";
  }
}

// A clock set back makes the rows wait again; one set forward makes them old.
TEST(DirtyAgesTest, AClockThatIsSetOnlyMovesTheAges) {
  DirtyAges ages;
  constexpr uint64_t kSeq = 7;
  ages.Note(kStart, kSeq, kWait);
  absl::Time back = kStart - absl::Hours(1);
  ages.Note(back, kSeq + 1, kWait);
  EXPECT_EQ(ages.OldEnough(back + kWait - absl::Seconds(1), kWait), 0);
  EXPECT_EQ(ages.OldEnough(back + kWait, kWait), kSeq + 1);
  EXPECT_EQ(ages.OldEnough(back + absl::Hours(1), kWait), kSeq + 1);
}

// When a row was first told of, for the timer that is to come for it.
TEST(DirtyAgesTest, ARowIsAsOldAsTheFirstPairThatHasIt) {
  DirtyAges ages;
  EXPECT_EQ(ages.FirstSeen(1), std::nullopt);
  constexpr uint64_t kSeq = 7;
  ages.Note(kStart, kSeq, kWait);
  absl::Time later = kStart + kWait / 2;
  ages.Note(later, kSeq + 2, kWait);
  EXPECT_EQ(ages.FirstSeen(kSeq), kStart);
  EXPECT_EQ(ages.FirstSeen(kSeq + 1), later);
  EXPECT_EQ(ages.FirstSeen(kSeq + 3), std::nullopt);
}

}  // namespace
}  // namespace dcfs
