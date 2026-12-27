// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// LLVM raw profiles as an lcov report: what cov_collect makes of the profiles
// a guest ships, and //test/qemu:coverage_pipeline_test of a host program's.
#ifndef TEST_QEMU_COV_LCOV_H_
#define TEST_QEMU_COV_LCOV_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

struct LcovExport {
  std::string llvm_profdata;
  std::string llvm_cov;
  // The directory whose *.profraw files are read. The merged profile is
  // written there too.
  std::string profiles;
  // The report's file.
  std::string lcov;
  // The instrumented binaries that wrote the profiles.
  std::vector<std::string> objects;
};

// Writes the report of our code alone: without external/, tests (*_test.cc)
// and testonly/. With no profile the report is empty: no instrumented binary
// exited normally. An error names each profile that cannot be read and each
// count that is no count, since a test must fail rather than report less, or
// other, coverage than it ran.
absl::Status ExportLcov(const LcovExport &wanted);

// A line for each count of `lcov` that is 2^31 or more, with its file and
// line. Such a count is a negative difference of region counters
// (docs/coverage.md, "Known coverage artifacts"): llvm-cov prints a branch's
// as 4294967295 and a line's as 2^64-1. A function that returns in two
// processes, after a fork, does this. It is refused in each test's report,
// because in the combined one 2^32-1 plus a real count looks like a count.
absl::StatusOr<std::string> CountArtifacts(std::string_view lcov);

}  // namespace dcfs

#endif  // TEST_QEMU_COV_LCOV_H_
