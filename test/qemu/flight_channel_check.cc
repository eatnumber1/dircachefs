// SPDX-License-Identifier: MIT
// The host side of the flight recorder's channel test, all of it, so that
// run-qemu.sh (--flight-check) holds only two calls: `--qemu-args LOG` prints
// the QEMU arguments of the channel (a virtio-serial device whose virtconsole
// port writes the boot's file as bytes arrive; QEMU's file chardev truncates
// an existing file on open, chardev/char-file.c, so a multi-boot test needs a
// file per boot), and `--check LOG`, run after QEMU exits, succeeds when that
// file holds exactly the pattern the guest sent
// (test/qemu/flight_channel_pattern.h), byte for byte, and says where it first
// differs otherwise.
//
// LOG is the path of the boot's serial log (run-qemu.sh's $LOG). The boot's
// file is in LOG's directory: flight.raw for the default boot (serial.log),
// flight-STEM.raw otherwise, STEM being LOG's name without a trailing ".log"
// and with every character outside A-Za-z0-9_.- turned into "_", as the
// coverage file names of run-qemu.sh are. It lives here, not in run-qemu.sh,
// because the shell is capped (tools/repo_shape_guest_shell_lines.txt) and the
// logic is C++ (docs/rules/style/cpp-over-shell.md). A LOG without a name, or
// whose STEM is empty, "." or "..", is a usage error (exit 2).

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "test/qemu/flight_channel_pattern.h"

namespace {

constexpr int kUsageError = 2;

// The file name of the boot named `log_name`, or an empty string for a name
// that cannot be one.
std::string BootFileName(std::string_view log_name) {
  if (log_name == "serial.log") {
    return "flight.raw";
  }
  absl::ConsumeSuffix(&log_name, ".log");
  std::string stem(log_name);
  for (char &c : stem) {
    const bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '.' ||
                      c == '-';
    if (!safe) {
      c = '_';
    }
  }
  if (stem.empty() || stem == "." || stem == "..") {
    return "";
  }
  return absl::StrCat("flight-", stem, ".raw");
}

}  // namespace

int main(int argc, char **argv) {
  const bool qemu_args =
      argc == 3 && std::string_view(argv[1]) == "--qemu-args";
  const bool check = argc == 3 && std::string_view(argv[1]) == "--check";
  const std::filesystem::path log = argc == 3 ? argv[2] : "";
  const std::string name = BootFileName(log.filename().string());
  if ((!qemu_args && !check) || name.empty()) {
    std::fprintf(stderr,
                 "usage: flight_channel_check --qemu-args LOG | --check LOG\n");
    return kUsageError;
  }
  const std::string file = (log.parent_path() / name).string();
  if (qemu_args) {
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
