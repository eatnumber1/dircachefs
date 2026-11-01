// SPDX-License-Identifier: MIT
// The flight recorder's channel, the first of S1.1's red tests
// (docs/plan/notes/kernel-tracing-2026-10-31.md): the guest sends a pattern of
// every byte value, in more than one 32 KiB write, through the virtio
// console's hvc port in raw mode, waits for the host to take it (tcdrain
// spins for the host's acknowledgement on a console port,
// drivers/char/virtio_console.c:636-638), and ends normally. The host side
// (test/qemu/flight_channel_check.cc, run by run-qemu.sh after QEMU exits)
// compares the file the chardev wrote with the pattern. The test also prints
// the channel's throughput.

#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <string>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_channel_pattern.h"

namespace dcfs {
namespace {

// The first virtconsole port is hvc0 (the kernel console is ttyS0).
constexpr const char *kPort = "/dev/hvc0";

TEST(FlightChannelTest, ThePatternReachesTheHostByteForByte) {
  int fd = open(kPort, O_WRONLY | O_NOCTTY);
  ASSERT_GE(fd, 0) << kPort << ": errno " << errno;
  struct termios tio;
  ASSERT_EQ(tcgetattr(fd, &tio), 0) << "errno " << errno;
  cfmakeraw(&tio);
  ASSERT_EQ(tcsetattr(fd, TCSANOW, &tio), 0) << "errno " << errno;

  const std::string pattern =
      testonly::FlightPattern(testonly::kFlightPatternBytes);
  auto start = std::chrono::steady_clock::now();
  size_t done = 0;
  while (done < pattern.size()) {
    ssize_t n = write(fd, pattern.data() + done, pattern.size() - done);
    if (n < 0 && errno == EINTR) continue;
    ASSERT_GT(n, 0) << "write: errno " << errno << " after " << done;
    done += static_cast<size_t>(n);
  }
  ASSERT_EQ(tcdrain(fd), 0) << "tcdrain: errno " << errno;
  auto elapsed = std::chrono::steady_clock::now() - start;
  double seconds = std::chrono::duration<double>(elapsed).count();
  ASSERT_EQ(close(fd), 0);
  std::printf("FLIGHT-CHANNEL bytes=%zu seconds=%.3f kib_per_second=%.0f\n",
              done, seconds, static_cast<double>(done) / 1024.0 / seconds);
}

}  // namespace
}  // namespace dcfs
