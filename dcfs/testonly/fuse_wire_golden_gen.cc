// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints dcfs/fuse_wire_golden.txt: libfuse's encoding of every case of
// fuse_wire_cases.h. Run it with
//   bazel run //dcfs/testonly:fuse_wire_golden_gen > dcfs/fuse_wire_golden.txt
// after a change of the cases; //dcfs/testonly:fuse_wire_differential_test
// fails until fuse_wire's encoding equals libfuse's.
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/fuse_wire_libfuse.h"

int main() {
  absl::StatusOr<dcfs::GoldenSet> goldens = dcfs::LibfuseEncodings();
  if (!goldens.ok()) {
    absl::FPrintF(stderr, "fuse_wire_golden_gen: %s\n",
                  goldens.status().ToString());
    return 1;
  }
  absl::PrintF("%s", dcfs::FormatGoldens(*goldens));
  return 0;
}
