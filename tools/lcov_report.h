// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_LCOV_REPORT_H_
#define DCFS_TOOLS_LCOV_REPORT_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The records of the lcov report `lcov` that are of our code (bedrock/, dcfs/,
// fusewire/, bench/, examples/, tools/) and measured a line: Bazel lists test
// files and scripts with LF:0. What is already cut comes back as it is.
std::string CutToOurCode(std::string_view lcov);

// How many lines of the file `source` ran, by its record in `lcov`. An error
// if none did, or if there is no such record.
absl::StatusOr<uint64_t> LinesRun(std::string_view lcov,
                                  std::string_view source);

}  // namespace dcfs

#endif  // DCFS_TOOLS_LCOV_REPORT_H_
