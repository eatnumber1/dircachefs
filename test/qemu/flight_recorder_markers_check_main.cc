// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host side of the flight recorder's guest test
// (test/qemu/guest/flight_recorder_test.cc), run by run-qemu.sh
// (--flight-check): flight_recorder_check's `--qemu-args LOG` and `--check
// LOG`, and `--check` also wants every marker the guest test wrote on each CPU,
// in order (test/qemu/flight_recorder_check.h, CheckMarkers).
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "test/qemu/flight_check_main.h"
#include "test/qemu/flight_recorder_check.h"
#include "test/qemu/guest/flight_recorder.h"

namespace {

absl::StatusOr<std::string> CheckStreamAndMarkers(std::string_view bytes) {
  absl::Status status = dcfs::testonly::CheckRecorderStream(bytes);
  if (!status.ok()) return status;
  status =
      dcfs::testonly::CheckMarkers(bytes, dcfs::testonly::kFlightMarkerCpus,
                                   dcfs::testonly::kFlightMarkersPerCpu);
  if (!status.ok()) return status;
  return absl::StrCat(
      "the stream (", bytes.size(), " bytes) is an answer and has all ",
      dcfs::testonly::kFlightMarkersPerCpu, " markers of each CPU, in order");
}

}  // namespace

int main(int argc, char **argv) {
  std::vector<std::string_view> args(argv, argv + argc);
  return dcfs::testonly::RunFlightCheck("flight_recorder_markers_check", args,
                                        CheckStreamAndMarkers);
}
