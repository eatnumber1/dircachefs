// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The findings of one `bazel test` of the noisy CI job (.github/ci/noisy.sh;
// test/qemu/README.md, "A noisy run"). That job runs the suite with the quiet
// kernel's sysctls left at the kernel's defaults and each small and medium test
// three times, so a failure there is a finding, not a red push.
#ifndef DCFS_TOOLS_NOISY_REPORT_H_
#define DCFS_TOOLS_NOISY_REPORT_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// What Bazel says of all the runs of one test.
struct NoisyTestSummary {
  std::string status;  // Bazel's name: PASSED, FLAKY, TIMEOUT and so on
  uint64_t runs = 0;
  uint64_t failed_runs = 0;
};

// By label.
using NoisyTestSummaries = absl::btree_map<std::string, NoisyTestSummary>;

// The test summaries in `events`, the text of the file that Bazel writes for
// --build_event_json_file: one JSON object to a line. A line that is not one,
// or a summary with no label, is an error that names the line.
absl::StatusOr<NoisyTestSummaries> ParseNoisyTestSummaries(
    std::string_view events);

// The markdown for the job summary of the invocation `name`: how many tests
// ended how, and a table of those that did not simply pass.
std::string NoisyReport(std::string_view name, const NoisyTestSummaries &tests);

// Copies the log directory of every test that did not simply pass from
// `testlogs`, Bazel's testlogs directory, to the same place below `out`, which
// is made if it is missing. Symlinks are followed; one that leads nowhere, and
// what is neither a file nor a directory, is left out. A test with no log
// directory is skipped.
absl::Status CopyNoisyLogs(const NoisyTestSummaries &tests,
                           std::string_view testlogs, std::string_view out);

}  // namespace dcfs

#endif  // DCFS_TOOLS_NOISY_REPORT_H_
