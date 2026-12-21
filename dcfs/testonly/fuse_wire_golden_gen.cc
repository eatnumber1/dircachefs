// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints dcfs/fuse_wire_golden.txt: libfuse's encoding of every case of
// fuse_wire_cases.h; with the argument `requests`,
// dcfs/fuse_wire_request_golden.txt: libfuse's decoding of every request of
// fuse_wire_libfuse.cc. Run them with
//   bazel run //dcfs/testonly:fuse_wire_golden_gen > dcfs/fuse_wire_golden.txt
//   bazel run //dcfs/testonly:fuse_wire_golden_gen -- requests \
//     > dcfs/fuse_wire_request_golden.txt
// after a change of the cases; //dcfs/testonly:fuse_wire_differential_test
// fails until the files are libfuse's.

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/fuse_wire_libfuse.h"

namespace {

// The text of the file `requests` names (true: the request goldens).
absl::StatusOr<std::string> GoldenText(bool requests) {
  if (requests) {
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
  bool requests = argc == 2 && std::string_view(argv[1]) == "requests";
  if (argc > 2 || (argc == 2 && !requests)) {
    absl::FPrintF(stderr, "usage: fuse_wire_golden_gen [requests]\n");
    return 1;
  }
  absl::StatusOr<std::string> text = GoldenText(requests);
  if (!text.ok()) {
    absl::FPrintF(stderr, "fuse_wire_golden_gen: %s\n",
                  text.status().ToString());
    return 1;
  }
  absl::PrintF("%s", *text);
  return 0;
}
