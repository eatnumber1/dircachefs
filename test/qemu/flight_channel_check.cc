// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host side of the flight recorder's channel test, all of it, so that
// run-qemu.sh (--flight-check) holds only two calls (the driver is
// test/qemu/flight_check_main.h): `--check LOG`, run after QEMU exits,
// succeeds when the file holds exactly the pattern the guest sent
// (test/qemu/flight_channel_pattern.h), byte for byte, and says where it first
// differs otherwise.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "test/qemu/flight_channel_pattern.h"
#include "test/qemu/flight_check_main.h"

namespace {

// The bytes must be the pattern.
absl::StatusOr<std::string> CheckPattern(std::string_view got) {
  std::string want = dcfs::FlightPattern(dcfs::kFlightPatternBytes);
  size_t common = got.size() < want.size() ? got.size() : want.size();
  for (size_t i = 0; i < common; ++i) {
    if (got[i] != want[i]) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "first difference at byte %zu (got 0x%02x, want 0x%02x)", i,
          static_cast<unsigned char>(got[i]),
          static_cast<unsigned char>(want[i])));
    }
  }
  if (got.size() != want.size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "the file has %zu bytes, the pattern %zu", got.size(), want.size()));
  }
  return absl::StrFormat("%zu bytes, byte for byte", got.size());
}

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  return dcfs::RunFlightCheck("flight_channel_check", args, CheckPattern);
}
