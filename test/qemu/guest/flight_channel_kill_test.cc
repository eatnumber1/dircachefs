// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The second of S1.1's red tests
// (docs/plan/notes/kernel-tracing-2026-10-31.md): the channel's file survives
// the end of QEMU. The guest sends the pattern, waits for the output to drain,
// prints a marker on the console and blocks; run-qemu.sh (--kill-on) kills QEMU
// with SIGKILL when it reads the marker, and the host check then requires the
// whole pattern in the file. That shows that the bytes were in QEMU's file when
// the guest's write and drain returned (a byte still in the guest at the kill
// would be missing) and that the file is written as the bytes arrive (QEMU is
// gone, so nothing was flushed at its exit). It does not show that tcdrain
// itself waited: the write is already synchronous on a console port
// (virtio_console.c:636-638), and tcdrain covers only hvc's retry path
// (hvc_console.c:481-484).

#include <cstdio>
#include <ctime>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/flight_channel_sender.h"

namespace dcfs {
namespace {

// How long the test waits for the host's kill (a bound on nothing: it ends
// the wait that would otherwise be an untimed one).
constexpr time_t kWaitForTheKillSeconds = 600;

using ::absl_testing::IsOk;

// The line run-qemu.sh waits for (--kill-on in this test's BUILD rule).
constexpr std::string_view kMarker = "DCFS-FLIGHT-CUT-NOW";

TEST(FlightChannelKillTest, TheFileSurvivesAKillAfterTheDrain) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor port, OpenFlightPort());
  ASSERT_THAT(SendPatternAndDrain(port), IsOk());
  ASSERT_GT(
      std::printf("%.*s\n", static_cast<int>(kMarker.size()), kMarker.data()),
      0);
  ASSERT_EQ(std::fflush(stdout), 0);
  // The host kills QEMU now. The wait has a timeout: the host is a waker the
  // guest's deadlock detector (guest/deadlock.h) cannot see, so a wait with
  // none would be called a deadlock two looks later, before a slow host's
  // kill. A sleep that ends is no pass: the test fails then.
  syscalls::nanosleep({.tv_sec = kWaitForTheKillSeconds, .tv_nsec = 0})
      .IgnoreError();
  FAIL() << "QEMU was not killed";
}

}  // namespace
}  // namespace dcfs
