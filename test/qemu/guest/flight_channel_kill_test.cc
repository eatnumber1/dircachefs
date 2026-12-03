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
#include <string_view>

#include "absl/status/status_matchers.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/flight_channel_sender.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// The line run-qemu.sh waits for (--kill-on in this test's BUILD rule).
constexpr std::string_view kMarker = "DCFS-FLIGHT-CUT-NOW";

TEST(FlightChannelKillTest, TheFileSurvivesAKillAfterTheDrain) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor port, testonly::OpenFlightPort());
  ASSERT_THAT(testonly::SendPatternAndDrain(port), IsOk());
  ASSERT_GT(
      std::printf("%.*s\n", static_cast<int>(kMarker.size()), kMarker.data()),
      0);
  ASSERT_EQ(std::fflush(stdout), 0);
  // The host kills QEMU now; a pause that returns would end the test as a
  // pass, which this test must not be without the kill.
  while (true) {
    syscalls::pause().IgnoreError();
  }
}

}  // namespace
}  // namespace dcfs
