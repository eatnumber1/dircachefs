// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_COVERAGE_GATE_H_
#define DCFS_TOOLS_COVERAGE_GATE_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// What the coverage gate says of one report.
struct CoverageVerdict {
  bool passed = false;
  // The totals of each scope, then the verdict: lines for standard output.
  // tools/badges reads the line of the scope `dcfs`.
  std::string report = {};
  // Why it failed, or "" if it passed: for standard error.
  std::string failure = {};
  // That coverage rose, and the values to put in the baseline; "" if it did
  // not. It is in `report` too; CI's job summary shows it on its own.
  std::string note = {};
};

// Compares the line and branch coverage of dcfs/*.cc in `lcov`, a combined
// lcov report, with `baseline_text` (dcfs/coverage_baseline.txt). Below it on
// either fails; above it by 0.1, the tolerance for noise, passes with a note,
// for which `branches_left_out`, those of lines that only proofs run, count as
// not taken (docs/coverage.md, "The lines that proofs run"). bench/ and tools/
// are reported, not gated; headers and tests' sources do not count. A branch
// count of 3 * 2^30 or more fails, by name: it is a negative difference ("Known
// coverage artifacts" there), not a count. A missing or bad total is an error.
absl::StatusOr<CoverageVerdict> JudgeCoverage(std::string_view lcov,
                                              std::string_view baseline_text,
                                              uint64_t branches_left_out = 0);

}  // namespace dcfs

#endif  // DCFS_TOOLS_COVERAGE_GATE_H_
