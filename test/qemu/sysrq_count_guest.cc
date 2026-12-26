// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test that hangs on purpose in time-travel=ext mode after a burst of
// system calls that fail with a definitive errno (kill(2) of a process that is
// not there, ESRCH), then blocks for a signal nobody sends. The dump of its
// tasks (the guest kernel's sysrq-t, asked for through the management console
// at the limit) must say how many calls the task made since virtual time last
// moved, whether that count is current or time has moved since (it has: the
// task blocks, the guest idles and the clock steps), the last of them kill,
// returning -ESRCH
// (third_party/linux/0007-um-ext-syscall-counts-in-the-dump.patch). The burst
// is far below the kernel's bound (0008): that is tt_bound_guest.cc.
#include <sys/types.h>

#include "absl/status/status.h"
#include "bedrock/syscalls_process.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

constexpr int kCalls = 5000;
// More than the guest's pid_max: no such process.
constexpr pid_t kNoSuchPid = 2000000;

TEST(SysrqCountGuest, BlocksAfterAFewThousandFailingCalls) {
  for (int i = 0; i < kCalls; ++i) {
    ASSERT_FALSE(syscalls::kill(kNoSuchPid, 0).ok());
  }
  absl::Status paused = syscalls::pause();
  FAIL() << "pause returned: " << paused;
}

}  // namespace
}  // namespace dcfs
