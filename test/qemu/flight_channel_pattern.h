// SPDX-License-Identifier: MIT
// The bytes the flight recorder's channel tests send from the guest and check
// on the host (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.1): every byte
// value, 0x00, 0x0a and 0x0d included (a tty in cooked mode would change
// them), in a stream larger than one write of the virtio console driver
// (32 KiB, drivers/char/virtio_console.c:817).
#ifndef TEST_QEMU_FLIGHT_CHANNEL_PATTERN_H_
#define TEST_QEMU_FLIGHT_CHANNEL_PATTERN_H_

#include <cstddef>
#include <string>

namespace dcfs::testonly {

// chosen: 300000 bytes, about nine times the driver's 32 KiB cap on one write,
// so the sender must handle short writes, and small enough to cross the
// channel in a fraction of a second at the speeds the note expects.
inline constexpr size_t kFlightPatternBytes = 300000;

// Byte i is a mix of i that visits all 256 values (the multiplier is odd, so
// i * 167 mod 256 is a bijection on each run of 256) and shifts by the block
// number, so two blocks differ and a block moved or lost shows.
inline std::string FlightPattern(size_t bytes) {
  std::string pattern(bytes, '\0');
  for (size_t i = 0; i < bytes; ++i) {
    pattern[i] = static_cast<char>((i * 167 + (i >> 8)) & 0xff);
  }
  return pattern;
}

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_CHANNEL_PATTERN_H_
