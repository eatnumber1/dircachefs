// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints dcfs/fuse_wire_golden.txt: libfuse's encoding of every case of
// fuse_wire_cases.h; with the argument `requests`,
// dcfs/fuse_wire_request_golden.txt: libfuse's decoding of every request of
// fuse_wire_libfuse.cc. Run them with
//   bazel run //dcfs/testonly:fuse_wire_golden_gen > dcfs/fuse_wire_golden.txt
//   bazel run //dcfs/testonly:fuse_wire_golden_gen -- requests \
//     > dcfs/fuse_wire_request_golden.txt
//   bazel run //dcfs/testonly:fuse_wire_golden_gen -- lifecycle \
//     > dcfs/fuse_lifecycle_golden.txt
// after a change of the cases; //dcfs/testonly:fuse_wire_differential_test
// fails until the files are libfuse's.

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/testonly/fuse_lifecycle.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/fuse_wire_libfuse.h"

namespace {

// libfuse's lifecycle outcomes, destroys at most once (fuse_lifecycle.h).
absl::StatusOr<std::string> LifecycleText() {
  std::vector<dcfs::LifecycleOutcome> outcomes;
  for (const std::vector<dcfs::LifecycleMessage> &sequence :
       dcfs::EverySequence(dcfs::kLifecycleLongest)) {
    absl::StatusOr<dcfs::LifecycleOutcome> outcome =
        dcfs::LibfuseLifecycle(sequence);
    if (!outcome.ok()) return outcome.status();
    outcome->destroys = std::min(outcome->destroys, 1);
    outcomes.push_back(*std::move(outcome));
  }
  return dcfs::LifecycleGoldenText(outcomes);
}

// The text of the file `mode` names: "" the encoding goldens, "requests"
// the request goldens, "lifecycle" the lifecycle goldens.
absl::StatusOr<std::string> GoldenText(std::string_view mode) {
  if (mode == "lifecycle") return LifecycleText();
  if (mode == "requests") {
    absl::StatusOr<std::vector<dcfs::DecodeCase>> cases =
        dcfs::LibfuseDecodings();
    if (!cases.ok()) return cases.status();
    return dcfs::FormatRequestGoldens(*cases);
  }
  absl::StatusOr<dcfs::GoldenSet> goldens = dcfs::LibfuseEncodings();
  if (!goldens.ok()) return goldens.status();
  return dcfs::FormatGoldens(*goldens);
}

}  // namespace

int main(int argc, char **argv) {
  std::string_view mode = argc == 2 ? argv[1] : "";
  if (argc > 2 || (argc == 2 && mode != "requests" && mode != "lifecycle")) {
    absl::FPrintF(stderr, "usage: fuse_wire_golden_gen [requests|lifecycle]\n");
    return 1;
  }
  absl::StatusOr<std::string> text = GoldenText(mode);
  if (!text.ok()) {
    absl::FPrintF(stderr, "fuse_wire_golden_gen: %s\n",
                  text.status().ToString());
    return 1;
  }
  absl::PrintF("%s", *text);
  return 0;
}
