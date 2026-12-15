// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The determinism check of the noisy job (ci.yml, job `noisy`;
// test/qemu/README.md, "A noisy run"). russ, 2026-12-14: the tests should be
// deterministic, so the cache key is always accurate. The job runs each small
// and medium test three times with the same inputs; this reads the log of
// each run (Bazel's `PACKAGE/TARGET/run_N_of_M/test.log`; for a sharded test
// `shard_K_of_S_run_N_of_M/`, compared run against run within each shard)
// and names every target whose runs' verdict lines differ, a flaky one too.
// Runs are compared only with each other, never with the normal gate's.
#ifndef DCFS_TOOLS_NOISY_VERDICTS_H_
#define DCFS_TOOLS_NOISY_VERDICTS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs::noisy_verdicts {

// The verdict lines of `log`, sorted (so the order the tests of one target
// finished in does not matter, and a line that repeats counts as often as it
// repeats). A verdict line is a TEST/xfstests/gtest/TAP line, the summary of
// trace_validate.sh, run-qemu.sh's `== RESULT:` and kill lines,
// ALL-TESTS-PASSED and the expected-oops line. What differs between runs of
// a correct test is removed: colour, durations, I/O counts, `(see ...)`,
// pressure figures and ` [load-starved]`.
std::vector<std::string> VerdictLines(std::string_view log);

// One problem per target (per shard of a sharded one) under `testlogs`,
// with two runs or more, whose runs' verdict lines differ: its label, and
// for each run the lines the other runs did not all have. Empty if every
// target agrees with itself. An error if a log cannot be read.
absl::StatusOr<std::vector<std::string>> Compare(std::string_view testlogs);

}  // namespace dcfs::noisy_verdicts

#endif  // DCFS_TOOLS_NOISY_VERDICTS_H_
