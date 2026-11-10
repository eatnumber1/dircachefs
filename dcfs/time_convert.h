// SPDX-License-Identifier: MIT
#ifndef DCFS_TIME_CONVERT_H_
#define DCFS_TIME_CONVERT_H_

#include <ctime>

#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace dcfs {

// Where a time enters dcfs from a syscall or from the kernel (a statx
// timestamp, a timespec of a FUSE request, a column of the cache), it is
// converted here at once, to an absl::Time, and stays one inside dcfs
// (F800; russ, 2026-11-08). The conversions never alter a time silently:
// each either gives the exact time or refuses with an error.
//
// FromTimespec: the exact time, or INVALID_ARGUMENT when tv_nsec is outside
// [0, 1e9) (a statx and a stored column never hold one; UTIME_NOW and
// UTIME_OMIT are not times and are the caller's own type) or when the time
// is not one absl::Time holds exactly. A timespec is the number of whole
// seconds since the epoch plus a count of nanoseconds, a negative time
// being a negative tv_sec with the positive remainder in tv_nsec.
absl::StatusOr<absl::Time> FromTimespec(const struct timespec &ts);

// TimespecFromTime: the time as a timespec of the same form, or
// INVALID_ARGUMENT for absl::InfinitePast() and absl::InfiniteFuture(),
// which have no timespec (absl::ToTimespec saturates them to the ends of
// the range, which would put a made-up time into the cache; the name is not
// ToTimespec because a call with an absl::Time would find absl's by
// argument-dependent lookup). A time finer than a nanosecond (absl::Time
// counts quarter-nanosecond ticks) is floored to the nanosecond, as
// absl::ToTimespec does; a time that FromTimespec returned comes back
// exactly.
absl::StatusOr<struct timespec> TimespecFromTime(absl::Time time);

}  // namespace dcfs

#endif  // DCFS_TIME_CONVERT_H_
