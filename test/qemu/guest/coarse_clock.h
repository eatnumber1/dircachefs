// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Until Linux 6.13 an inode's times are the coarse clock's (fs/inode.c,
// current_time), which moves with the tick, so a native change and one
// through dcfs, slower, fall on either side of a tick unless each waits it
// out. A test that asks whether an operation moved a time waits first. From
// 6.13 a change is stamped later once the time was queried
// (I_CTIME_QUERIED), which those tests check dcfs shows too: no wait there.
// Not for a time-travel guest: its clock moves by events, and the busy loop
// never sees it move (no caller is one).
#ifndef TEST_QEMU_GUEST_COARSE_CLOCK_H_
#define TEST_QEMU_GUEST_COARSE_CLOCK_H_

#include <bits/time.h>

#include <ctime>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace dcfs {

// Whether a kernel of release `release` (uname(2)'s) stamps an inode with the
// coarse clock alone: before Linux 6.13, whose multigrain timestamps
// (I_CTIME_QUERIED, fs/inode.c) stamp a change later than a time that was
// queried. Read from the source of 6.12.122 (current_time and
// inode_set_ctime_current are the coarse clock's) and of 6.18.68 and 7.3.9
// (I_CTIME_QUERIED). What does not start with a major and a minor number is
// not known to have the change.
bool InodeTimesFollowTheTick(std::string_view release);

// Returns when CLOCK_REALTIME_COARSE is later than `time`, so that the next
// change of a file is stamped with a time later than it, on a kernel of
// release `release` whose inode times follow the tick
// (InodeTimesFollowTheTick); at once on any other.
absl::Status WaitOutACoarseStamp(const struct timespec &time,
                                 std::string_view release);

// The same on the running kernel's release.
absl::Status WaitOutACoarseStamp(const struct timespec &time);

// CLOCK_REALTIME_COARSE's time.
absl::StatusOr<absl::Time> CoarseNow();

// Its next time, once that has come, on any kernel.
absl::StatusOr<absl::Time> NextTick();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_COARSE_CLOCK_H_
