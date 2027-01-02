// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The two histories as dcfs/spinup_estimate.h tells them, each kept here for
// one spin-down time in whole seconds: at the start, and after one event more,
// from whatever the events before it left. So after any number of them, as long
// as their times and the sleep stay in the ranges of AnySecond and kMostAsleep.
// And that of several answers of the cache in a short time the first and the
// last say all, as dcfs/shared_estimate.h takes it.
#include "dcfs/spinup_estimate.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/time/time.h"
#include "bedrock/proof/proved_test.h"
#include "gtest/gtest.h"  // NOLINT(misc-include-cleaner): not in the proof

namespace dcfs {
namespace {

constexpr int64_t kStart = 1'800'000'000;

// Disks that spin down after `spindown` seconds.
struct Told {
  int64_t spindown = 0;
  int64_t awake_until = kStart;
  int64_t spinups = 0;
  int64_t asleep = 0;

  // Asleep until `now`, if they are.
  int64_t Asleep(int64_t now) const {
    int64_t quiet = now - awake_until;
    return quiet > spindown ? quiet - spindown : 0;
  }
  void Use(int64_t at) {
    int64_t slept = Asleep(at);
    if (slept > 0) ++spinups;
    asleep += slept;
    awake_until = at;
  }
};

// Any second of the two hours before the start (a clock that is set back) and
// the two after it: more than twice the longest spin-down time.
int64_t AnySecond(const void *absl_nonnull name) {
  constexpr uint32_t kEachWay = 8192;
  return kStart - kEachWay + Any32UpTo(name, (2 * kEachWay) - 1);
}

struct Event {
  bool cache;
  int64_t quiet_until;
  int64_t at;
};
struct TwoHistories {
  Told without_dcfs;
  Told with_dcfs;
  int64_t left_out = 0;

  void Happens(const Event &event) {
    if (event.cache) {
      without_dcfs.Use(event.at);
      // The clock was set back: no sleep, and the time goes on from there.
      with_dcfs.awake_until = std::min(with_dcfs.awake_until, event.at);
      return;
    }
    // The use came at a time between, which is not known.
    int64_t from = with_dcfs.Asleep(event.quiet_until) > 0
                       ? event.quiet_until
                       : with_dcfs.awake_until;
    if (event.at - from > with_dcfs.spindown) ++left_out;
    without_dcfs.Use(event.quiet_until);
    with_dcfs.Use(event.quiet_until);
    without_dcfs.awake_until = event.at;
    with_dcfs.awake_until = event.at;
  }
};

bool Same(const SpinupEstimate::Disks &disks, const Told &told, int64_t now) {
  return disks.spinups == told.spinups &&
         disks.asleep == absl::Seconds(told.asleep + told.Asleep(now));
}

// What an estimate holds, for one that starts in any state that a sequence of
// events can leave: SpinupEstimate's own members, in their order.
struct HistoryState {
  absl::Time last_use;
  std::array<SpinupEstimate::Disks, kSpindownTimes.size()> disks = {};
};
struct EstimateState {
  HistoryState without_dcfs;
  HistoryState with_dcfs;
  std::array<int64_t, kSpindownTimes.size()> left_out = {};
};

SpinupEstimate::Disks DisksOf(const Told &told) {
  return {.spinups = told.spinups, .asleep = absl::Seconds(told.asleep)};
}

// `told` in the row `which`, and `others` in every other.
HistoryState StateOf(const Told &told, const Told &others, size_t which) {
  HistoryState state = {.last_use = absl::FromUnixSeconds(told.awake_until)};
  state.disks.fill(DisksOf(others));
  state.disks[which] = DisksOf(told);
  return state;
}

SpinupEstimate EstimateOf(const TwoHistories &told, const TwoHistories &others,
                          size_t which) {
  EstimateState state = {
      .without_dcfs = StateOf(told.without_dcfs, others.without_dcfs, which),
      .with_dcfs = StateOf(told.with_dcfs, others.with_dcfs, which)};
  state.left_out.fill(others.left_out);
  state.left_out[which] = told.left_out;
  return std::bit_cast<SpinupEstimate>(state);
}

bool SameHistory(const HistoryState &one, const HistoryState &other) {
  for (size_t which = 0; which < kSpindownTimes.size(); ++which) {
    const SpinupEstimate::Disks &left = one.disks[which];
    const SpinupEstimate::Disks &right = other.disks[which];
    if (left.spinups != right.spinups || left.asleep != right.asleep) {
      return false;
    }
  }
  return one.last_use == other.last_use;
}

// Whether all that the two say from now on is the same.
bool SameState(const SpinupEstimate &one, const SpinupEstimate &other) {
  auto left = std::bit_cast<EstimateState>(one);
  auto right = std::bit_cast<EstimateState>(other);
  // (Not by the arrays' own ==, which is libc's bcmp: crux has none.)
  bool left_out = true;
  for (size_t which = 0; which < kSpindownTimes.size(); ++which) {
    left_out = left_out && left.left_out[which] == right.left_out[which];
  }
  return SameHistory(left.without_dcfs, right.without_dcfs) &&
         SameHistory(left.with_dcfs, right.with_dcfs) && left_out;
}

PROVED_TEST(SpinupEstimateTest, TheDisksAreAwakeAtTheStart) {
  int64_t now = AnySecond("now");
  SpinupEstimate estimate(absl::FromUnixSeconds(kStart));
  SpinupEstimate::Rows rows = estimate.Report(absl::FromUnixSeconds(now));
  for (size_t which = 0; which < kSpindownTimes.size(); ++which) {
    const SpinupEstimate::Row &row = rows[which];
    Told awake = {.spindown = absl::ToInt64Seconds(kSpindownTimes[which])};
    EXPECT_EQ(row.spindown, kSpindownTimes[which]);
    EXPECT_TRUE(Same(row.without_dcfs, awake, now));
    EXPECT_TRUE(Same(row.with_dcfs, awake, now));
    EXPECT_EQ(row.left_out, 0);
    SOMETIMES(row.with_dcfs.asleep > absl::ZeroDuration());
  }
}

// The first answer may come after any quiet time, or before the last use, by a
// clock that was set back.
//
// The others come within the shortest time that the report has a row for
// (kSpindownTimes: five minutes, chosen there). A disk that stops sooner has no
// row: its reader has that of five minutes, which has fewer of its spin-ups.
PROVED_TEST(SpinupEstimateTest, AnswersBetweenTwoOthersChangeNothing) {
  constexpr int64_t kShortest = absl::ToInt64Seconds(kSpindownTimes.front());
  constexpr uint32_t kMostAsleep = 1U << 20;
  TwoHistories before = {
      .without_dcfs = {.awake_until = AnySecond("without"),
                       .spinups = Any32("spin-ups"),
                       .asleep = Any32UpTo("sleep", kMostAsleep)},
      .with_dcfs = {.awake_until = AnySecond("with")}};
  SpinupEstimate each = EstimateOf(before, before, 0);
  int64_t first = AnySecond("first");
  int64_t last = first + Any32UpTo("until the last", kShortest);
  int64_t between =
      std::min(last, first + Any32UpTo("until between", kShortest));
  each.AnsweredFromCache(absl::FromUnixSeconds(first));
  SpinupEstimate ends = each;
  each.AnsweredFromCache(absl::FromUnixSeconds(between));
  each.AnsweredFromCache(absl::FromUnixSeconds(last));
  ends.AnsweredFromCache(absl::FromUnixSeconds(last));
  EXPECT_TRUE(SameState(each, ends));
  SOMETIMES(between > first && last > between);
}

// The rows of the report, as the tests below name them.
enum class Which : uint8_t { kFive, kTen, kTwenty, kThirty, kSixty };
constexpr std::array kNamed = {absl::Minutes(5), absl::Minutes(10),
                               absl::Minutes(20), absl::Minutes(30),
                               absl::Minutes(60)};
static_assert(kNamed == kSpindownTimes);

// The row of one spin-down time: crux ends on no proof of all of them together.
template <Which kWhich>
void AnEventCountsAsTold() {
  constexpr auto kRow = static_cast<size_t>(kWhich);
  constexpr uint32_t kMostAsleep = 1U << 20;
  TwoHistories before = {
      .without_dcfs = {.awake_until = AnySecond("without's last use"),
                       .spinups = Any32("without's spin-ups"),
                       .asleep = Any32UpTo("without's sleep", kMostAsleep)},
      .with_dcfs = {.awake_until = AnySecond("with's last use"),
                    .spinups = Any32("with's spin-ups"),
                    .asleep = Any32UpTo("with's sleep", kMostAsleep)},
      .left_out = Any32("left out")};
  // What the other rows have, which is none of this one's: parts of two words,
  // as a PROVED_TEST may ask for thirteen values.
  uint64_t spinups = Any64("spin-ups elsewhere");
  uint64_t rest = Any64("sleep and left out elsewhere");
  constexpr int kHalf = 32;
  constexpr int kSleepBits = std::bit_width(kMostAsleep - 1);
  TwoHistories others = {
      .without_dcfs = {.spinups = static_cast<uint32_t>(spinups),
                       .asleep = static_cast<int64_t>(rest % kMostAsleep)},
      .with_dcfs = {.spinups = static_cast<int64_t>(spinups >> kHalf),
                    .asleep = static_cast<int64_t>((rest >> kSleepBits) %
                                                   kMostAsleep)},
      .left_out = static_cast<int64_t>(rest >> (2 * kSleepBits))};
  SpinupEstimate estimate = EstimateOf(before, others, kRow);
  Event event = {.cache = Either("cache"),
                 .quiet_until = AnySecond("quiet until"),
                 .at = AnySecond("at")};
  absl::Time at = absl::FromUnixSeconds(event.at);
  if (event.cache) {
    estimate.AnsweredFromCache(at);
  } else {
    estimate.DisksUsed(absl::FromUnixSeconds(event.quiet_until), at);
  }
  int64_t now = AnySecond("now");
  SpinupEstimate::Rows rows = estimate.Report(absl::FromUnixSeconds(now));
  TwoHistories told = before;
  told.without_dcfs.spindown = absl::ToInt64Seconds(kSpindownTimes[kRow]);
  told.with_dcfs.spindown = told.without_dcfs.spindown;
  told.Happens(event);
  const SpinupEstimate::Row &row = rows[kRow];
  EXPECT_TRUE(Same(row.without_dcfs, told.without_dcfs, now));
  EXPECT_TRUE(Same(row.with_dcfs, told.with_dcfs, now));
  EXPECT_EQ(row.left_out, told.left_out);
  SOMETIMES(row.left_out > before.left_out);
}

PROVED_TEST(SpinupEstimateTest, AnEventCountsForDisksThatStopAfterFiveMinutes) {
  AnEventCountsAsTold<Which::kFive>();
}

PROVED_TEST(SpinupEstimateTest, AnEventCountsForDisksThatStopAfterTenMinutes) {
  AnEventCountsAsTold<Which::kTen>();
}

PROVED_TEST(SpinupEstimateTest,
            AnEventCountsForDisksThatStopAfterTwentyMinutes) {
  AnEventCountsAsTold<Which::kTwenty>();
}

PROVED_TEST(SpinupEstimateTest,
            AnEventCountsForDisksThatStopAfterThirtyMinutes) {
  AnEventCountsAsTold<Which::kThirty>();
}

PROVED_TEST(SpinupEstimateTest,
            AnEventCountsForDisksThatStopAfterSixtyMinutes) {
  AnEventCountsAsTold<Which::kSixty>();
}

}  // namespace
}  // namespace dcfs
