// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test that hangs on purpose: it waits for a signal nobody sends, so
// that it outlives the guest's time limit (a run of it with a short limit
// reads what the host asks the guest kernel for before the kill: the task's
// name and its kernel stack, in the serial log).
#include "absl/status/status.h"
#include "dcfs/syscalls_process.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(SysrqHangGuest, WaitsForASignalNobodySends) {
  absl::Status paused = syscalls::pause();
  FAIL() << "pause returned: " << paused;
}

}  // namespace
}  // namespace dcfs
