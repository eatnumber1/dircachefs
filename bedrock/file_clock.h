// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_FILE_CLOCK_H_
#define BEDROCK_FILE_CLOCK_H_

#include "bedrock/clock_reading.h"

// Two system call wrappers (syscalls.cc), apart from syscalls.h.
namespace bedrock {

// The time by the clock from which the kernel takes the times of files, the
// coarse one, which moves with the tick (fs/inode.c:current_time, Linux v6.12,
// v6.18): what dcfs compares with those, or serves beside them, has to be of
// it.
// Pinned: FileClockFactsTest.AChangeAndAListingHaveTheCoarseTime
ClockReading FileClockNow();

// The time by the fine clock, from which the kernel takes the time of a change
// since 6.13 where the coarse one would not show it: in the tick of another
// change whose time somebody has asked for (fs/inode.c:inode_set_ctime_current,
// Linux v6.18). The kernel's coarse time is not before any such time it gave
// (kernel/time/timekeeping.c:ktime_get_coarse_real_ts64_mg); FileClockNow may
// be, by up to a tick, and then what dcfs dates after the change is of this.
// Pinned: FileClockFactsTest.AChangeAfterAnAskedOneInItsTickHasAFineTime
ClockReading FineClockNow();

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_FILE_CLOCK_H_
