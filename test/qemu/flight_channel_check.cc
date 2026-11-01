// SPDX-License-Identifier: MIT
// The host side of the flight recorder's channel test, all of it, so that
// run-qemu.sh (--flight-check) holds only two calls: `--qemu-args DIR` prints
// the QEMU arguments of the channel (a virtio-serial device whose virtconsole
// port writes the file DIR/flight.raw as bytes arrive; QEMU's file chardev
// truncates an existing file on open, chardev/char-file.c), and `--check DIR`,
// run after QEMU exits, succeeds when that file holds exactly the pattern the
// guest sent (test/qemu/flight_channel_pattern.h), byte for byte, and says
// where it first differs otherwise.

#include <cstddef>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "test/qemu/flight_channel_pattern.h"

int main(int argc, char **argv) {
  if (argc != 3 || (std::string_view(argv[1]) != "--qemu-args" &&
                    std::string_view(argv[1]) != "--check")) {
    std::fprintf(stderr,
                 "usage: flight_channel_check --qemu-args DIR | --check DIR\n");
    return 2;
  }
  const std::string file = std::string(argv[2]) + "/flight.raw";
  if (std::string_view(argv[1]) == "--qemu-args") {
    std::printf(
        "-device virtio-serial-device -chardev file,id=flight,path=%s "
        "-device virtconsole,chardev=flight\n",
        file.c_str());
    return 0;
  }
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "flight_channel_check: cannot open %s\n",
                 file.c_str());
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
