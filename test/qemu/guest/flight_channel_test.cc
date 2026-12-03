// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The flight recorder's channel, the first of S1.1's red tests
// (docs/plan/notes/kernel-tracing-2026-10-31.md): the guest sends a pattern of
// every byte value, in a stream far larger than the hvc driver's output
// buffer, through the virtio console's hvc port in raw mode (the sender is
// test/qemu/guest/flight_channel_sender.h), waits for the output to drain, and
// ends normally. The host side (test/qemu/flight_channel_check.cc, run by
// run-qemu.sh after QEMU exits) compares the file the chardev wrote with the
// pattern. The test prints the channel's throughput. It does not by itself
// show that the file is written as bytes arrive: S1.1's second test, a
// --kill-on at a marker printed after the drain, does.

#include <bits/time.h>

#include <cstdio>
#include <ctime>

#include "absl/status/status_matchers.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_channel_pattern.h"
#include "test/qemu/guest/flight_channel_sender.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr double kBytesPerKib = 1024.0;
constexpr double kNanosPerSecond = 1e9;

TEST(FlightChannelTest, ThePatternReachesTheHostByteForByte) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor port, testonly::OpenFlightPort());
  ASSERT_OK_AND_ASSIGN(struct timespec start,
                       syscalls::clock_gettime(CLOCK_MONOTONIC));
  ASSERT_THAT(testonly::SendPatternAndDrain(port), IsOk());
  ASSERT_OK_AND_ASSIGN(struct timespec end,
                       syscalls::clock_gettime(CLOCK_MONOTONIC));
  double seconds =
      static_cast<double>(end.tv_sec - start.tv_sec) +
      (static_cast<double>(end.tv_nsec - start.tv_nsec) / kNanosPerSecond);
  std::printf("FLIGHT-CHANNEL bytes=%zu seconds=%.3f kib_per_second=%.0f\n",
              testonly::kFlightPatternBytes, seconds,
              static_cast<double>(testonly::kFlightPatternBytes) /
                  kBytesPerKib / seconds);
}

}  // namespace
}  // namespace dcfs
