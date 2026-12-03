// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes the flight recorder's channel tests send from the guest and check
// on the host (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.1): every byte
// value, 0x00, 0x0a and 0x0d included (a tty in cooked mode would change them),
// in a stream larger than the 4 KiB output buffer of the hvc driver
// (drivers/char/virtio_console.c:1283 and hvc_console.c:518-531), so the
// driver moves it in many pieces while the guest's write(2) takes it in one
// call: a tty write loops until the whole count is written (n_tty_write).
#ifndef TEST_QEMU_FLIGHT_CHANNEL_PATTERN_H_
#define TEST_QEMU_FLIGHT_CHANNEL_PATTERN_H_

#include <cstddef>
#include <string>

namespace dcfs::testonly {

// chosen: 300000 bytes, about seventy times the hvc output buffer and more
// than four periods of the pattern's 64 KiB, and small enough to cross the
// channel in a fraction of a second at the speeds the note expects.
inline constexpr size_t kFlightPatternBytes = 300000;

// Byte i is a mix of i that visits all 256 values (the multiplier is odd, so
// i * 167 mod 256 is a bijection on each run of 256) and shifts by the block
// number and by the 64 KiB block number, so two blocks of 256 bytes differ and
// the pattern repeats only every 16 MiB: a block moved or lost shows.
inline std::string FlightPattern(size_t bytes) {
  std::string pattern(bytes, '\0');
  for (size_t i = 0; i < bytes; ++i) {
    pattern[i] = static_cast<char>((i * 167 + (i >> 8) + (i >> 16)) & 0xff);
  }
  return pattern;
}

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_CHANNEL_PATTERN_H_
