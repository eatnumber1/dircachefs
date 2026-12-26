// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test that hangs on purpose: it waits for a signal nobody sends, so
// that it outlives the guest's time limit (a run of it with a short limit
// reads what the host asks the guest kernel for before the kill: the task's
// name and its kernel stack, in the serial log). It waits with no timeout: a
// time-travel guest's virtual clock jumps a timed wait (an hour passes at
// once), and the guest's deadlock detector (guest/deadlock.h) does not look
// at a time-travel guest (README.md, "Deadlock detector").
#include "absl/status/status.h"
#include "bedrock/syscalls_process.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(SysrqHangGuest, WaitsForASignalNobodySends) {
  absl::Status paused = syscalls::pause();
  FAIL() << "pause returned: " << paused;
}

}  // namespace
}  // namespace dcfs
