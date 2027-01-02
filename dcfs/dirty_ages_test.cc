// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dirty_ages.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/base/nullability.h"
#include "absl/time/time.h"
#include "bedrock/proof/proved_test.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Le;

constexpr absl::Duration kWait = absl::Seconds(40);
constexpr absl::Duration kEighth = absl::Seconds(5);
constexpr absl::Time kStart = absl::FromUnixSeconds(1'800'000'000);

// What DirtyAges is told at one time.
struct Told {
  absl::Time at;
  uint64_t seq = 0;
};

// Any second of the four minutes from kStart.
absl::Time AnyTime(const void *absl_nonnull name) {
  constexpr uint32_t kMost = 255;
  return kStart + absl::Seconds(Any32UpTo(name, kMost));
}

// chosen: of four crux makes no proof (it stops at an assertion of its own).
constexpr size_t kTimes = 3;
using ThreeTold = std::array<Told, kTimes>;

// Three times and the clock then, which never goes back; the times may, as
// somebody may set them.
ThreeTold AnyTold() {
  constexpr uint32_t kMost = 255;
  uint64_t first = uint64_t{1} + Any32UpTo("the first seq", kMost);
  uint64_t second = first + Any32UpTo("rows until the second", kMost);
  uint64_t third = second + Any32UpTo("rows until the third", kMost);
  return {Told{.at = AnyTime("first"), .seq = first},
          Told{.at = AnyTime("second"), .seq = second},
          Told{.at = AnyTime("third"), .seq = third}};
}

DirtyAges AgesOf(const ThreeTold &all) {
  DirtyAges ages;
  for (const Told &told : all) ages.Note(told.at, told.seq, kWait);
  return ages;
}

// No row is taken for older than it is; since the time was last set back, for
// at most an eighth of the wait younger; and those told of last for none. Here
// and below for one wait and three times.
PROVED_TEST(DirtyAgesTest, ARowIsOldEnoughOnceItsPairIs) {
  ThreeTold all = AnyTold();
  absl::Time now = AnyTime("now");
  uint64_t found = AgesOf(all).OldEnough(now, kWait);
  bool told_so = false;
  bool forward = true;
  absl::Time after = now;
  for (size_t i = all.size(); i-- > 0;) {
    const Told &told = all[i];
    absl::Duration age = now - told.at;
    if (told.seq == found && age >= kWait) told_so = true;
    forward &= told.at <= after;
    after = told.at;
    if (forward && age >= kWait + kEighth) EXPECT_TRUE(found >= told.seq);
  }
  EXPECT_TRUE(told_so || found == 0);
  if (now - all.back().at >= kWait) EXPECT_EQ(found, all.back().seq);
  SOMETIMES(found == all[1].seq);
  SOMETIMES(found == 0);
}

// When a row was first told of, for the timer that is to come for it: a later
// time puts that off. While the time goes forward it is at most an eighth of
// the wait after the row was first told of, or already a wait ago.
PROVED_TEST(DirtyAgesTest, ARowIsAsOldAsTheFirstPairThatHasIt) {
  ThreeTold all = AnyTold();
  uint64_t seq = Any64("seq");
  DirtyAges ages = AgesOf(all);
  std::optional<absl::Time> seen = ages.FirstSeen(seq);
  EXPECT_EQ(seen.has_value(), seq <= all.back().seq);
  if (!seen.has_value()) return;
  bool told_so = false;
  bool forward = true;
  std::optional<absl::Time> first;
  absl::Time before = kStart;
  for (const Told &told : all) {
    if (told.seq >= seq && told.at == *seen) told_so = true;
    if (told.seq >= seq && !first.has_value()) first = told.at;
    forward &= told.at >= before;
    before = told.at;
  }
  EXPECT_TRUE(told_so);
  if (forward && first.has_value()) {
    EXPECT_TRUE(*seen < *first + kEighth || all.back().at - *seen >= kWait);
  }
  EXPECT_TRUE(ages.OldEnough(*seen + kWait, kWait) >= seq);
  // And not before: PeriodicSync::MayHaveOldRow goes by that. (No row has 0.)
  absl::Time now = AnyTime("now");
  EXPECT_TRUE(seq == 0 || now - *seen >= kWait ||
              ages.OldEnough(now, kWait) < seq);
  SOMETIMES(seq > all[0].seq);
}

// With a wait of zero every row is old enough at once (the kernel's expiry
// and period at zero).
PROVED_TEST(DirtyAgesTest, WithNoWaitEveryRowIsOldEnough) {
  DirtyAges ages;
  for (const Told &told : AnyTold()) {
    ages.Note(told.at, told.seq, absl::ZeroDuration());
    EXPECT_EQ(ages.OldEnough(told.at, absl::ZeroDuration()), told.seq);
    SOMETIMES(ages.size() == 1);
  }
}

// However often it is told, and for however long, it holds a few pairs, and a
// row is taken for at most an eighth of the wait younger than it is. Not
// proved: that takes one time more than the 17 pairs it may hold, and crux
// makes no proof of four (kTimes).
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

}  // namespace
}  // namespace dcfs
