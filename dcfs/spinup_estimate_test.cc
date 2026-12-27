// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/spinup_estimate.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Each;
using ::testing::Field;

constexpr absl::Duration kTwentyMinutes = kSpindownTimes[2];

// "1h30m".
absl::Duration For(std::string_view time) {
  absl::Duration duration;
  EXPECT_TRUE(absl::ParseDuration(time, &duration)) << time;
  return duration;
}

// "10:05", of one day.
absl::Time At(std::string_view time) {
  absl::Time at;
  std::string error;
  EXPECT_TRUE(absl::ParseTime("%Y-%m-%d %H:%M",
                              absl::StrCat("2027-01-15 ", time), &at, &error))
      << error;
  return at;
}

// The disks did I/O at `at` and dcfs saw when.
void Use(SpinupEstimate &estimate, absl::Time at) {
  estimate.DisksUsed(at, at);
}

SpinupEstimate::Row RowOf(const SpinupEstimate &estimate,
                          absl::Duration spindown, absl::Time now) {
  for (const SpinupEstimate::Row &row : estimate.Report(now)) {
    if (row.spindown == spindown) return row;
  }
  ADD_FAILURE() << "no row for " << spindown;
  return {};
}

SpinupEstimate::Disks Disks(int64_t spinups, absl::Duration asleep) {
  return {.spinups = spinups, .asleep = asleep};
}

// Listings from the cache at 10:00, 10:05 and 10:50, and a film at 11:00:
// without dcfs the first and the third listing spin the disks up, with it the
// film alone does.
TEST(SpinupEstimateTest, RequestsCloseTogetherAreOneSpinup) {
  SpinupEstimate estimate(At("08:00"));
  estimate.AnsweredFromCache(At("10:00"));
  estimate.AnsweredFromCache(At("10:05"));
  estimate.AnsweredFromCache(At("10:50"));
  Use(estimate, At("11:00"));
  SpinupEstimate::Row row = RowOf(estimate, kTwentyMinutes, At("11:00"));
  // Asleep from 8:20 to 10:00 and from 10:25 to 10:50; and from 8:20 to 11:00.
  EXPECT_EQ(row.without_dcfs, Disks(2, For("125m")));
  EXPECT_EQ(row.with_dcfs, Disks(1, For("160m")));
  EXPECT_EQ(row.left_out, 0);
}

// Two films with listings between them: without dcfs the disks never sleep,
// with it they do, which costs a spin-up more.
TEST(SpinupEstimateTest, SleepBetweenTwoUsesCostsASpinup) {
  SpinupEstimate estimate(At("09:50"));
  Use(estimate, At("10:00"));
  estimate.AnsweredFromCache(At("10:15"));
  estimate.AnsweredFromCache(At("10:30"));
  Use(estimate, At("10:45"));
  SpinupEstimate::Row row = RowOf(estimate, kTwentyMinutes, At("10:45"));
  EXPECT_EQ(row.without_dcfs, Disks(0, absl::ZeroDuration()));
  EXPECT_EQ(row.with_dcfs, Disks(1, For("25m")));
}

// A quiet time as long as the spin-down time is none longer than it: awake.
TEST(SpinupEstimateTest, TheDisksSleepOnlyAfterTheSpindownTime) {
  SpinupEstimate estimate(At("10:00"));
  Use(estimate, At("10:20"));
  EXPECT_EQ(RowOf(estimate, kTwentyMinutes, At("10:20")).with_dcfs,
            Disks(0, absl::ZeroDuration()));
  Use(estimate, At("10:41"));
  EXPECT_EQ(RowOf(estimate, kTwentyMinutes, At("10:41")).with_dcfs,
            Disks(1, For("1m")));
}

// Every spin-down time has its row, in order, each with its own count.
TEST(SpinupEstimateTest, EachSpindownTimeIsCountedApart) {
  SpinupEstimate estimate(At("10:00"));
  Use(estimate, At("10:25"));
  std::vector<absl::Duration> times;
  std::vector<int64_t> spinups;
  for (const SpinupEstimate::Row &row : estimate.Report(At("10:25"))) {
    times.push_back(row.spindown);
    spinups.push_back(row.with_dcfs.spinups);
  }
  EXPECT_THAT(times, testing::ElementsAreArray(kSpindownTimes));
  EXPECT_THAT(spinups, testing::ElementsAre(1, 1, 1, 0, 0));
}

// I/O at an unknown time of a long quiet time (a film that plays from an open
// file, another program): awake all of it in both histories, and said.
TEST(SpinupEstimateTest, UseAtAnUnknownTimeIsLeftOut) {
  SpinupEstimate estimate(At("10:00"));
  estimate.DisksUsed(At("10:00"), At("13:00"));
  SpinupEstimate::Row row = RowOf(estimate, kTwentyMinutes, At("13:00"));
  EXPECT_EQ(row.without_dcfs, Disks(0, absl::ZeroDuration()));
  EXPECT_EQ(row.with_dcfs, Disks(0, absl::ZeroDuration()));
  EXPECT_EQ(row.left_out, 1);
  // The disks were awake until then.
  Use(estimate, At("13:15"));
  EXPECT_EQ(RowOf(estimate, kTwentyMinutes, At("13:15")).with_dcfs.spinups, 0);
}

// The disks were seen quiet for hours first: the use after that is a spin-up
// whenever it came, and only the time after the last look is left out.
TEST(SpinupEstimateTest, QuietSeenBeforeAnUnknownUseCounts) {
  SpinupEstimate estimate(At("10:00"));
  estimate.DisksUsed(At("14:00"), At("14:10"));
  SpinupEstimate::Row row = RowOf(estimate, kTwentyMinutes, At("14:10"));
  EXPECT_EQ(row.with_dcfs, Disks(1, For("220m")));
  EXPECT_EQ(row.without_dcfs, row.with_dcfs);
  EXPECT_EQ(row.left_out, 0);
}

// A sleep that has not ended counts as sleep and as no spin-up; and asking
// changes nothing.
TEST(SpinupEstimateTest, ASleepThatLastsIsReported) {
  SpinupEstimate estimate(At("10:00"));
  estimate.AnsweredFromCache(At("11:00"));
  for (int asked = 0; asked < 2; ++asked) {
    SpinupEstimate::Row row = RowOf(estimate, kTwentyMinutes, At("12:00"));
    EXPECT_EQ(row.without_dcfs, Disks(1, For("80m")));
    EXPECT_EQ(row.with_dcfs, Disks(0, For("100m")));
  }
}

// A clock set back makes no sleep and no spin-up, and the counts go on from
// the new time.
TEST(SpinupEstimateTest, AClockSetBackCountsNothing) {
  SpinupEstimate estimate(At("10:00"));
  Use(estimate, At("07:00"));
  EXPECT_THAT(estimate.Report(At("06:00")),
              Each(AllOf(Field(&SpinupEstimate::Row::without_dcfs,
                               Disks(0, absl::ZeroDuration())),
                         Field(&SpinupEstimate::Row::with_dcfs,
                               Disks(0, absl::ZeroDuration())),
                         Field(&SpinupEstimate::Row::left_out, 0))));
  Use(estimate, At("07:30"));
  EXPECT_EQ(RowOf(estimate, kTwentyMinutes, At("07:30")).with_dcfs,
            Disks(1, For("10m")));
}

TEST(SpinupEstimateTest, OtherCountsAreNotEqual) {
  EXPECT_NE(Disks(1, For("5m")), Disks(2, For("5m")));
}

// With no use of the disks since: neither history has slept longer.
TEST(SpinupEstimateTest, ACacheAnswerAfterAClockSetBackMovesBoth) {
  SpinupEstimate estimate(At("10:00"));
  estimate.AnsweredFromCache(At("07:00"));
  SpinupEstimate::Row row = RowOf(estimate, kTwentyMinutes, At("08:00"));
  EXPECT_EQ(row.without_dcfs, Disks(0, For("40m")));
  EXPECT_EQ(row.with_dcfs, row.without_dcfs);
}

}  // namespace
}  // namespace dcfs
