// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/time_convert.h"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

constexpr int64_t kMinSec = std::numeric_limits<int64_t>::min();
constexpr int64_t kMaxSec = std::numeric_limits<int64_t>::max();
using Nsec = decltype(timespec::tv_nsec);
constexpr Nsec kMaxNsec = 999999999;
constexpr Nsec kBillion = 1000000000;
constexpr int64_t kSomeSec = 1700000000;
constexpr Nsec kSomeNsec = 123456789;
constexpr Nsec kOtherNsec = 987654321;

struct timespec Ts(int64_t sec, Nsec nsec) {
  return timespec{.tv_sec = static_cast<time_t>(sec), .tv_nsec = nsec};
}

// Every valid timespec the cache or the kernel can hold: nanosecond
// resolution, negative times (before the epoch, tv_nsec stays positive),
// and tv_sec at both ends of the int64 range.
std::vector<struct timespec> ValidTimespecs() {
  return {Ts(0, 0),
          Ts(0, 1),
          Ts(1, 0),
          Ts(1, kMaxNsec),
          Ts(kSomeSec, kSomeNsec),
          Ts(-1, 0),
          Ts(-1, kMaxNsec),
          Ts(-1, 1),
          Ts(-kSomeSec, kOtherNsec),
          Ts(kMinSec, 0),
          Ts(kMinSec, 1),
          Ts(kMinSec, kMaxNsec),
          Ts(kMaxSec, 0),
          Ts(kMaxSec, 1),
          Ts(kMaxSec, kMaxNsec)};
}

TEST(TimeConvertTest, EveryValidTimespecRoundTripsExactly) {
  for (const struct timespec &in : ValidTimespecs()) {
    SCOPED_TRACE(testing::Message() << in.tv_sec << "s " << in.tv_nsec << "ns");
    absl::StatusOr<absl::Time> time = FromTimespec(in);
    ASSERT_THAT(time, IsOk());
    EXPECT_NE(*time, absl::InfiniteFuture());
    EXPECT_NE(*time, absl::InfinitePast());
    absl::StatusOr<struct timespec> out = TimespecFromTime(*time);
    ASSERT_THAT(out, IsOk());
    EXPECT_EQ(out->tv_sec, in.tv_sec);
    EXPECT_EQ(out->tv_nsec, in.tv_nsec);
  }
}

TEST(TimeConvertTest, DistinctTimespecsGiveDistinctTimesInOrder) {
  std::vector<struct timespec> all = ValidTimespecs();
  for (size_t i = 0; i < all.size(); ++i) {
    for (size_t j = 0; j < all.size(); ++j) {
      absl::StatusOr<absl::Time> a = FromTimespec(all[i]);
      absl::StatusOr<absl::Time> b = FromTimespec(all[j]);
      ASSERT_THAT(a, IsOk());
      ASSERT_THAT(b, IsOk());
      bool same =
          all[i].tv_sec == all[j].tv_sec && all[i].tv_nsec == all[j].tv_nsec;
      bool less =
          all[i].tv_sec < all[j].tv_sec ||
          (all[i].tv_sec == all[j].tv_sec && all[i].tv_nsec < all[j].tv_nsec);
      EXPECT_EQ(*a == *b, same) << i << " " << j;
      EXPECT_EQ(*a < *b, less) << i << " " << j;
    }
  }
}

TEST(TimeConvertTest, ANanosecondOutsideZeroToABillionIsRefused) {
  for (Nsec bad : {Nsec{-1}, kBillion, std::numeric_limits<Nsec>::max()}) {
    SCOPED_TRACE(bad);
    EXPECT_THAT(FromTimespec(Ts(kSomeSec, bad)),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

TEST(TimeConvertTest, TheInfiniteTimesHaveNoTimespec) {
  EXPECT_THAT(TimespecFromTime(absl::InfinitePast()),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(TimespecFromTime(absl::InfiniteFuture()),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(TimeConvertTest, ATimeFinerThanANanosecondIsFlooredToTheNanosecond) {
  // absl::Time counts quarter-nanosecond ticks.
  constexpr Nsec kWholeNs = 3;
  constexpr int64_t kTicksPerNs = 4;
  absl::Duration quarter = absl::Nanoseconds(1) / kTicksPerNs;
  absl::Time epoch = absl::UnixEpoch();
  absl::StatusOr<struct timespec> up = TimespecFromTime(
      epoch + absl::Nanoseconds(kWholeNs) + quarter * kWholeNs);
  ASSERT_THAT(up, IsOk());
  EXPECT_EQ(up->tv_sec, 0);
  EXPECT_EQ(up->tv_nsec, kWholeNs);
  absl::StatusOr<struct timespec> before = TimespecFromTime(epoch - quarter);
  ASSERT_THAT(before, IsOk());
  EXPECT_EQ(before->tv_sec, -1);
  EXPECT_EQ(before->tv_nsec, kMaxNsec);
}

}  // namespace
}  // namespace dcfs
