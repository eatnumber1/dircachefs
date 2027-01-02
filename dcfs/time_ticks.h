// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A time as one number, for an atomic: an absl::Time is too long for one.
#ifndef DCFS_TIME_TICKS_H_
#define DCFS_TIME_TICKS_H_

#include <cstdint>

#include "absl/time/time.h"

namespace dcfs {

// chosen: a power of two that is more than the microseconds of a second.
inline constexpr int64_t kTicksPerSecond = 1 << 20;

// `time` as a number that is greater for a later time: its whole seconds since
// 1970, and below them its microseconds. Not the microseconds alone: crux does
// not get through a comparison of two products by a million.
//
// Takes for given that the second of `time` is from -2^43 to less than 2^43,
// some 278,000 years from 1970 either way: the product by kTicksPerSecond has
// room for no other, so absl::InfinitePast() must not come here.
inline int64_t TimeTicks(absl::Time time) {
  int64_t seconds = absl::ToUnixSeconds(time);
  return (seconds * kTicksPerSecond) +
         absl::ToInt64Microseconds(time - absl::FromUnixSeconds(seconds));
}

// The whole seconds since 1970 of a time's TimeTicks.
inline int64_t SecondOfTicks(int64_t ticks) {
  // (Of one before 1970 too the microseconds count up from its second.)
  return (ticks - (ticks & (kTicksPerSecond - 1))) / kTicksPerSecond;
}

// The time of TimeTicks, to the microsecond.
inline absl::Time TimeOfTicks(int64_t ticks) {
  return absl::FromUnixSeconds(SecondOfTicks(ticks)) +
         absl::Microseconds(ticks & (kTicksPerSecond - 1));
}

}  // namespace dcfs

#endif  // DCFS_TIME_TICKS_H_
