// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host side of the flight recorder's stream test, run by run-qemu.sh
// (--flight-check): `--qemu-args LOG` and `--check LOG` as in
// test/qemu/flight_check_main.h; `--check` succeeds only when the file the
// recorder streamed is an answer (test/qemu/flight_recorder_check.h) and says
// which of the conditions failed otherwise.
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

namespace {

absl::StatusOr<std::string> CheckStream(std::string_view bytes) {
  absl::Status status = dcfs::CheckRecorderStream(bytes);
  if (!status.ok()) return status;
  return absl::StrCat("the stream (", bytes.size(),
                      " bytes) has a setup, a stats record, no loss and the "
                      "events the counters say");
}

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  return dcfs::RunFlightCheck("flight_recorder_check", args, CheckStream);
}
