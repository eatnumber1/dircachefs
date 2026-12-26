// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/coarse_clock.h"

#include <bits/time.h>

#include <ctime>
#include <string_view>
#include <utility>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr std::string_view kBeforeMultigrain = "6.12.122";
constexpr std::string_view kMultigrain = "7.3.9";
constexpr time_t kAnHour = 3600;  // seconds

bool Later(const struct timespec &a, const struct timespec &b) {
  return std::pair(a.tv_sec, a.tv_nsec) > std::pair(b.tv_sec, b.tv_nsec);
}

struct timespec CoarseNow() {
  absl::StatusOr<struct timespec> now =
      syscalls::clock_gettime(CLOCK_REALTIME_COARSE);
  EXPECT_THAT(now.status(), IsOk());
  return now.value_or(timespec{});
}

absl::Time FineNow() {
  absl::StatusOr<struct timespec> now = syscalls::clock_gettime(CLOCK_REALTIME);
  EXPECT_THAT(now.status(), IsOk());
  return now.ok() ? absl::TimeFromTimespec(*now) : absl::InfiniteFuture();
}

// Inode times follow the tick before multigrain timestamps (Linux 6.13);
// what is not a release is not known to have them.
TEST(CoarseClockTest, InodeTimesFollowTheTickBeforeLinux6Point13) {
  EXPECT_TRUE(InodeTimesFollowTheTick("6.12.122"));
  EXPECT_TRUE(InodeTimesFollowTheTick("6.12.114-0-virt"));
  EXPECT_TRUE(InodeTimesFollowTheTick("5.15.0-91-generic"));
  EXPECT_FALSE(InodeTimesFollowTheTick("6.13.0-rc1"));
  EXPECT_FALSE(InodeTimesFollowTheTick("6.18.68"));
  EXPECT_FALSE(InodeTimesFollowTheTick("7.3.9"));
  for (std::string_view release :
       {"", "7", "7.", ".13", "x.13", "6.x", "7-rc1", "seven.0", "7-0", "-7.0",
        "+7.0", "not a release"}) {
    EXPECT_TRUE(InodeTimesFollowTheTick(release)) << release;
  }
}

// A time the clock is already past returns at once, on either side.
TEST(CoarseClockTest, ATimeInThePastNeedsNoWait) {
  struct timespec past = {.tv_sec = CoarseNow().tv_sec - 1, .tv_nsec = 0};
  EXPECT_THAT(WaitOutACoarseStamp(past, kBeforeMultigrain), IsOk());
  EXPECT_THAT(WaitOutACoarseStamp(past, kMultigrain), IsOk());
}

// Before multigrain timestamps the present is waited out: afterwards the
// clock is later than it, as the kernel's next stamp will be.
TEST(CoarseClockTest, ThePresentIsWaitedOutBeforeMultigrain) {
  struct timespec now = CoarseNow();
  ASSERT_THAT(WaitOutACoarseStamp(now, kBeforeMultigrain), IsOk());
  EXPECT_TRUE(Later(CoarseNow(), now));
}

// With them nothing is waited for, a time in the future too (a wait for it
// would end by the test's timeout): the stamp is later by itself.
TEST(CoarseClockTest, MultigrainTimestampsNeedNoWait) {
  struct timespec future = {.tv_sec = CoarseNow().tv_sec + kAnHour,
                            .tv_nsec = 0};
  EXPECT_THAT(WaitOutACoarseStamp(future, kMultigrain), IsOk());
}

// A stamp is no later than the fine clock. It is waited out from anywhere in a
// tick: each turn begins an eighth of a millisecond further into one.
TEST(CoarseClockTest, EveryStampIsWaitedOut) {
  constexpr int kTurns = 100;
  constexpr absl::Duration kStep = absl::Microseconds(125);
  for (int turn = 0; turn < kTurns; ++turn) {
    ASSERT_THAT(NextTick(), IsOk());
    absl::Time tick = FineNow();
    absl::Time stamp = tick;
    while (stamp < tick + turn * kStep) stamp = FineNow();
    ASSERT_THAT(WaitOutEveryStamp(), IsOk());
    EXPECT_GT(absl::TimeFromTimespec(CoarseNow()), stamp) << "turn " << turn;
  }
}

}  // namespace
}  // namespace dcfs
