// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test that hangs on purpose, with a timer: it waits an hour for a
// descriptor nobody writes, so that it outlives the guest's time limit (a run
// of it with a short limit reads what the host asks the guest kernel for
// before the kill: the task's name and its kernel stack, in the serial log).
// The wait has a timeout, so the guest's deadlock detector
// (guest/deadlock.h) does not call it a deadlock: time will wake it, and only
// the limit ends it. The deadlock with no timer is deadlock_hang_test's.
#include <poll.h>
#include <sys/poll.h>
#include <sys/socket.h>

#include <array>
#include <utility>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(SysrqHangGuest, WaitsAnHourForAByteNobodySends) {
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> sockets =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_TRUE(sockets.ok()) << sockets.status();
  std::array<syscalls::PollEntry, 1> entries = {
      syscalls::PollEntry{.fd = sockets->first, .events = POLLIN}};
  syscalls::poll(entries, absl::Hours(1)).status().IgnoreError();
  FAIL() << "the hour passed";
}

}  // namespace
}  // namespace dcfs
