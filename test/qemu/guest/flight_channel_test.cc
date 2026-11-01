// SPDX-License-Identifier: MIT
// The flight recorder's channel, the first of S1.1's red tests
// (docs/plan/notes/kernel-tracing-2026-10-31.md): the guest sends a pattern of
// every byte value, in a stream far larger than the hvc driver's output
// buffer, through the virtio console's hvc port in raw mode, waits for the
// output to drain, and ends normally. tcdrain waits until hvc's output buffer
// is empty (hvc_console.c:599-606), and the write itself spins for the host's
// acknowledgement on a console port (virtio_console.c:636-638). The host side
// (test/qemu/flight_channel_check.cc, run by run-qemu.sh after QEMU exits)
// compares the file the chardev wrote with the pattern. The test prints the
// channel's throughput. It does not by itself show that tcdrain waited, nor
// that the file is written as bytes arrive: S1.1's second test, a --kill-on at
// a marker printed after tcdrain, does.

#include <asm-generic/ioctls.h>
#include <bits/time.h>
#include <fcntl.h>
#include <termios.h>

#include <cstddef>
#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_channel_pattern.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// The first virtconsole port is hvc0 (the kernel console is ttyS0).
constexpr std::string_view kPort = "/dev/hvc0";
constexpr double kBytesPerKib = 1024.0;
constexpr double kNanosPerSecond = 1e9;

TEST(FlightChannelTest, ThePatternReachesTheHostByteForByte) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor port,
      backing::Openat(DirFd::Cwd(), kPort, O_WRONLY | O_NOCTTY, 0));
  struct termios tio = {};
  ASSERT_THAT(backing::Ioctl(port, TCGETS, &tio), IsOk());
  cfmakeraw(&tio);
  ASSERT_THAT(backing::Ioctl(port, TCSETS, &tio), IsOk());

  std::string pattern = testonly::FlightPattern(testonly::kFlightPatternBytes);
  ASSERT_OK_AND_ASSIGN(struct timespec start,
                       syscalls::clock_gettime(CLOCK_MONOTONIC));
  size_t done = 0;
  while (done < pattern.size()) {
    ASSERT_OK_AND_ASSIGN(
        size_t written,
        backing::Write(port, pattern.data() + done, pattern.size() - done));
    done += written;
  }
  // tcdrain(3) is this ioctl: it returns once hvc's output buffer is empty
  // (hvc_console.c:599-606). TCGETS and TCSETS take libc's struct termios
  // because the kernel's struct is a prefix of it on x86_64.
  ASSERT_THAT(backing::Ioctl(port, TCSBRK, 1), IsOk());
  ASSERT_OK_AND_ASSIGN(struct timespec end,
                       syscalls::clock_gettime(CLOCK_MONOTONIC));
  double seconds =
      static_cast<double>(end.tv_sec - start.tv_sec) +
      (static_cast<double>(end.tv_nsec - start.tv_nsec) / kNanosPerSecond);
  std::printf("FLIGHT-CHANNEL bytes=%zu seconds=%.3f kib_per_second=%.0f\n",
              done, seconds,
              static_cast<double>(done) / kBytesPerKib / seconds);
}

}  // namespace
}  // namespace dcfs
