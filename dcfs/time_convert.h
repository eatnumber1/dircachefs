// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TIME_CONVERT_H_
#define DCFS_TIME_CONVERT_H_

#include <ctime>
#include <optional>
#include <string>

#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace dcfs {

// Where a time enters dcfs from the kernel or a syscall (a statx timestamp,
// a FUSE request, a column of the cache) it becomes an absl::Time at once and
// stays one (F800; russ, 2026-11-08). A conversion is exact or refuses, and
// never saturates.

// The exact time, or INVALID_ARGUMENT for a tv_nsec outside [0, 1e9)
// (UTIME_NOW and UTIME_OMIT are not times: the caller's own type). Every
// other timespec is held exactly, tv_sec at either end of the int64 range
// included (time_convert_test pins the ends): absl::Time counts int64
// seconds from the epoch like tv_sec, in quarter-nanosecond ticks
// (absl::time_internal::kTicksPerNanosecond).
absl::StatusOr<absl::Time> FromTimespec(const struct timespec &ts);

// INVALID_ARGUMENT for absl::InfinitePast() and InfiniteFuture(), which
// have no timespec (absl::ToTimespec would saturate them into the cache). A
// time finer than a nanosecond is floored to it, as absl::ToTimespec(Time)
// in absl/time/time.cc does;
// the time FromTimespec returned comes back exactly. Not named ToTimespec:
// a call with an absl::Time would find absl's by argument-dependent lookup.
absl::StatusOr<struct timespec> TimespecFromTime(absl::Time time);

// "<seconds>.<nine digits>" since the epoch, for a log or error message, of a
// time FromTimespec returned: it is finite and at most a nanosecond fine, so
// nothing saturates or is rounded. Not an overload of a FormatTime: a call
// with an absl::Time would find absl::FormatTime by argument-dependent lookup.
std::string FormatTimeOf(absl::Time time);

// Unknown on either side agrees; two known birth times agree only when
// they are the same time, to the nanosecond (formal/ident.tla:BtAgree).
bool BtimesAgree(std::optional<absl::Time> a, std::optional<absl::Time> b);

}  // namespace dcfs

#endif  // DCFS_TIME_CONVERT_H_
