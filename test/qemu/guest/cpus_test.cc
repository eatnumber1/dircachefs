// SPDX-License-Identifier: MIT
// The guest's vCPU count as the guest sees it (docs/plan/notes/
// kernel-tracing-2026-10-31.md, S1.1 test 3): the flight recorder's per-CPU
// page test needs a guest with at least two vCPUs, and qemu_cc_test's cpus
// attribute is what gives it one. The guest reports its online processors with
// sysconf(_SC_NPROCESSORS_ONLN); with cpus = 2 the kernel brings two online and
// the count is 2, not the one vCPU a unit guest has by default (run-qemu.sh
// --cpus, step 26.14).
#include <unistd.h>

#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(CpusTest, TheGuestSeesTwoOnlineProcessors) {
  EXPECT_EQ(sysconf(_SC_NPROCESSORS_ONLN), 2L);
}

}  // namespace
}  // namespace dcfs
