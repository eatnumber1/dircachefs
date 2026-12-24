// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/syscalls_timerfd.h"

// include-cleaner attributes CLOCK_MONOTONIC and struct itimerspec to these
// headers, not <ctime>.
#include <bits/time.h>
#include <bits/types/struct_itimerspec.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "dcfs/fd_raw.h"
#include "dcfs/status.h"

namespace dcfs::syscalls {

absl::StatusOr<FileDescriptor> timerfd_create() {
  int fd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
  if (fd == -1) return ErrnoToStatus(errno, "timerfd_create");
  return FdAccess::Wrap(fd);
}

absl::Status timerfd_settime(const FileDescriptor &timer,
                             absl::Duration after) {
  struct itimerspec once = {
      .it_interval = {},
      .it_value = absl::ToTimespec(std::max(after, absl::Nanoseconds(1)))};
  if (::timerfd_settime(FdAccess::Get(timer), /*flags=*/0, &once, nullptr) ==
      -1) {
    return ErrnoToStatus(errno, "timerfd_settime");
  }
  return absl::OkStatus();
}

absl::Status timerfd_read(const FileDescriptor &timer) {
  uint64_t expirations = 0;
  if (::read(FdAccess::Get(timer), &expirations, sizeof(expirations)) == -1) {
    return ErrnoToStatus(errno, "timerfd read");
  }
  return absl::OkStatus();
}

}  // namespace dcfs::syscalls
