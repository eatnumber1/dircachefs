// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host side of the test of a guest whose flight recorder fails
// (test/qemu/guest/flight_recorder_failed_test.cc): the same two calls as
// flight_recorder_check, and `--check` wants the file empty, since a recorder
// that fails at once sends nothing.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "test/qemu/flight_check_main.h"
#include "test/qemu/flight_recorder_check.h"

namespace {

absl::StatusOr<std::string> CheckEmpty(std::string_view bytes) {
  absl::Status status = dcfs::CheckNoRecorderStream(bytes);
  if (!status.ok()) return status;
  return "the stream is empty, as a failed recorder leaves it";
}

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  return dcfs::RunFlightCheck("flight_recorder_failed_check", args, CheckEmpty);
}
