// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test that deadlocks on purpose (qemu_cc_test(expect_deadlock)): the
// shape of the lost wake-up that hung readonly_test_ext4 for an hour. A
// daemon-like process polls with no timeout on a descriptor nobody will write,
// and the test waits for it. The guest's detector (guest/deadlock.h) finds
// that every task waits with no timeout and nothing is in flight, says so on
// the console and ends the guest; the runner passes the test because it meant
// the verdict (DCFS_EXPECT_DEADLOCK), and fails it if the detector does not
// find the deadlock (then the test is left waiting for the limit).
#include <poll.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <array>
#include <utility>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(DeadlockHangGuest, ADaemonPollsForEverAndTheTestWaitsForIt) {
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> sockets =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  ASSERT_TRUE(sockets.ok()) << sockets.status();
  absl::StatusOr<pid_t> daemon = syscalls::fork();
  ASSERT_TRUE(daemon.ok()) << daemon.status();
  if (*daemon == 0) {
    // The daemon: nobody writes to its end, and the test keeps the other open,
    // so that nothing hangs up either.
    std::array<syscalls::PollEntry, 1> entries = {
        syscalls::PollEntry{.fd = sockets->first, .events = POLLIN}};
    absl::StatusOr<int> ready =
        syscalls::poll(entries, absl::InfiniteDuration());
    syscalls::_exit(ready.ok() ? 0 : 1);
  }
  int status = 0;
  absl::StatusOr<pid_t> waited = syscalls::waitpid(*daemon, &status, 0);
  FAIL() << "the daemon ended: " << waited.status() << " status " << status;
}

}  // namespace
}  // namespace dcfs
