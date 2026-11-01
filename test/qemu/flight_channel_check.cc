// SPDX-License-Identifier: MIT
// The host side of the flight recorder's channel test: run-qemu.sh runs it
// after QEMU exits, with the file the console's chardev wrote
// (--flight-check). It succeeds when the file holds exactly the pattern the
// guest sent (test/qemu/flight_channel_pattern.h), byte for byte, and says
// where it first differs otherwise.

#include <cstddef>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "test/qemu/flight_channel_pattern.h"

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: flight_channel_check FILE\n");
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "flight_channel_check: cannot open %s\n", argv[1]);
    return 1;
  }
  const std::string got((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
  const std::string want =
      dcfs::testonly::FlightPattern(dcfs::testonly::kFlightPatternBytes);
  size_t common = got.size() < want.size() ? got.size() : want.size();
  for (size_t i = 0; i < common; ++i) {
    if (got[i] != want[i]) {
      std::fprintf(stderr,
                   "flight_channel_check: first difference at byte %zu "
                   "(got 0x%02x, want 0x%02x)\n",
                   i, static_cast<unsigned char>(got[i]),
                   static_cast<unsigned char>(want[i]));
      return 1;
    }
  }
  if (got.size() != want.size()) {
    std::fprintf(stderr,
                 "flight_channel_check: the file has %zu bytes, the pattern "
                 "%zu\n",
                 got.size(), want.size());
    return 1;
  }
  std::printf("flight_channel_check: %zu bytes, byte for byte\n", got.size());
  return 0;
}
