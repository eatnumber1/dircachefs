// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYSCALLS_TIMERFD_H_
#define DCFS_SYSCALLS_TIMERFD_H_

// timerfd_create(2) and timerfd_settime(2), apart from the other wrappers
// (syscalls.h) because dcfs has no timers but one, the sync timer (russ,
// 2026-12-23: "Yes, I approve that one timer."; docs/rules/style/no-timers.md):
// tools/banned_symbols.txt lets this object alone make one.

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"

namespace dcfs::syscalls {

// A timer of CLOCK_MONOTONIC, which stands still in suspend, not set.
// Non-blocking and O_CLOEXEC.
absl::StatusOr<FileDescriptor> timerfd_create();

// Sets it to become readable once, `after` from now (at least a nanosecond: 0
// would unset it), whatever it was set to before.
absl::Status timerfd_settime(const FileDescriptor &timer, absl::Duration after);

// Takes the expiry it is readable for; EAGAIN if it has none.
absl::Status timerfd_read(const FileDescriptor &timer);

}  // namespace dcfs::syscalls

#endif  // DCFS_SYSCALLS_TIMERFD_H_
