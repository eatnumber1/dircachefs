// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host side of the flight recorder's kill test
// (test/qemu/guest/flight_recorder_kill_test.cc), run by run-qemu.sh
// (--flight-check): the file of a killed run holds the hung task's event
// (test/qemu/flight_recorder_check.h, CheckKilledStream).
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "test/qemu/flight_check_main.h"
#include "test/qemu/flight_recorder_check.h"
#include "test/qemu/guest/flight_recorder.h"

namespace {

absl::StatusOr<std::string> CheckKilled(std::string_view bytes) {
  absl::Status status = dcfs::CheckKilledStream(bytes, dcfs::kFlightHungComm);
  if (!status.ok()) return status;
  return absl::StrCat("the killed run's stream (", bytes.size(),
                      " bytes) holds an event of ", dcfs::kFlightHungComm);
}

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  return dcfs::RunFlightCheck("flight_recorder_killed_check", args,
                              CheckKilled);
}
