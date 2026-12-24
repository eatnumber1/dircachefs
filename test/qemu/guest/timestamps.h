// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_TIMESTAMPS_H_
#define TEST_QEMU_GUEST_TIMESTAMPS_H_

// What a kernel fact needs to compare times on a kernel that has coarse ones.
// Linux 6.12 has no multigrain timestamps (6.13 has), so a change is stamped
// with the time of the last clock tick: two changes within a tick leave equal
// times, and on a fast runner a MakeFiles, a look and a change can be one
// tick. A comparison of the times before and after a change then says nothing,
// that they differ or that they are equal.

#include <ctime>
#include <string_view>

#include "absl/status/status.h"

namespace dcfs {

// Sets the times of the directory `path` back to a fixed old time. A directory
// aged first differs from itself after any change of its entries, without a
// wait, and a comparison that finds it equal then means that nothing changed
// it. (Not its ctime, which no call sets: compare the mtime, or both.)
absl::Status AgeTheDirectory(std::string_view path);

// Returns once the clock that stamps changes on the file system of the
// directory `dir` is past `time`: a file made in `dir` and removed again has a
// ctime later than it. For a change that must be stamped differently from one
// made before it, where the time of that one is not the object's to set (a
// new object's ctime): the clock is read until it has ticked; nothing is
// slept.
absl::Status WaitForTheClockPast(std::string_view dir,
                                 const struct timespec &time);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_TIMESTAMPS_H_
