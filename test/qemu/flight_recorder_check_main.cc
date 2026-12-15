// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host side of the flight recorder's stream test, run by run-qemu.sh
// (--flight-check): `--qemu-args LOG` and `--check LOG` as in
// test/qemu/flight_check_main.h; `--check` succeeds only when the file the
// recorder streamed is an answer (test/qemu/flight_recorder_check.h) and says
// which of the conditions failed otherwise.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "test/qemu/flight_check_main.h"
#include "test/qemu/flight_recorder_check.h"

namespace {

absl::StatusOr<std::string> CheckStream(std::string_view bytes) {
  absl::Status status = dcfs::testonly::CheckRecorderStream(bytes);
  if (!status.ok()) return status;
  return absl::StrCat("the stream (", bytes.size(),
                      " bytes) has a setup, a stats record, no loss and the "
                      "events the counters say");
}

}  // namespace

int main(int argc, char **argv) {
  std::vector<std::string_view> args(argv, argv + argc);
  return dcfs::testonly::RunFlightCheck("flight_recorder_check", args,
                                        CheckStream);
}
