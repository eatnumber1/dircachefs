// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/time_convert.h"

#include <cstdint>
#include <ctime>
#include <limits>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/parser_proof/proved_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

using Nsec = decltype(timespec::tv_nsec);
constexpr Nsec kMaxNsec = 999999999;

struct timespec Ts(int64_t sec, Nsec nsec) {
  return timespec{.tv_sec = static_cast<time_t>(sec), .tv_nsec = nsec};
}

// Any timespec whatever, valid or not.
struct timespec AnyTimespec(const void *absl_nonnull sec,
                            const void *absl_nonnull nsec) {
  return Ts(static_cast<int64_t>(Any64(sec)), static_cast<Nsec>(Any64(nsec)));
}

bool IsValid(const struct timespec &ts) {
  return ts.tv_nsec >= 0 && ts.tv_nsec <= kMaxNsec;
}

PROOF(TimeConvertProof, ATimespecRoundTripsExactlyOrIsRefused) {
  struct timespec in = AnyTimespec("sec", "nsec");
  absl::StatusOr<absl::Time> time = FromTimespec(in);
  EXPECT_EQ(time.ok(), IsValid(in));
  SOMETIMES(time.ok());
  SOMETIMES(!time.ok());
  if (time.ok() && IsValid(in)) {
    absl::StatusOr<struct timespec> out = TimespecFromTime(*time);
    EXPECT_TRUE(out.ok());
    if (out.ok()) {
      EXPECT_EQ(out->tv_sec, in.tv_sec);
      EXPECT_EQ(out->tv_nsec, in.tv_nsec);
    }
  }
}

PROOF(TimeConvertProof, TimesAreInTheOrderOfTheirTimespecs) {
  struct timespec a = AnyTimespec("a's sec", "a's nsec");
  struct timespec b = AnyTimespec("b's sec", "b's nsec");
  absl::StatusOr<absl::Time> time_a = FromTimespec(a);
  absl::StatusOr<absl::Time> time_b = FromTimespec(b);
  if (time_a.ok() && time_b.ok()) {
    bool same = a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
    bool less =
        a.tv_sec < b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec < b.tv_nsec);
    EXPECT_EQ(*time_a == *time_b, same);
    EXPECT_EQ(*time_a < *time_b, less);
    SOMETIMES(same);
    SOMETIMES(less);
  }
}

TEST(TimeConvertTest, ANanosecondOutsideZeroToABillionIsRefused) {
  for (Nsec bad : {Nsec{-1}, kMaxNsec + 1, std::numeric_limits<Nsec>::max()}) {
    SCOPED_TRACE(bad);
    EXPECT_THAT(FromTimespec(Ts(1, bad)),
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
