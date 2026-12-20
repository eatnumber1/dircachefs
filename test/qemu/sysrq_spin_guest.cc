// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test that hangs on purpose by spinning: it never sleeps or makes a
// system call, so that a dump of its tasks (sysrq_hang_guest.cc waits instead)
// comes from the kernel's interrupt handler over a task that is running, as a
// guest stuck in a loop of its own would be. Its limit kills it.
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(SysrqSpinGuest, SpinsUntilTheLimitKillsIt) {
  volatile bool never = false;
  while (!never) {
  }
  FAIL() << "the spin ended";
}

}  // namespace
}  // namespace dcfs
