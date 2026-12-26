// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a tlc_test (third_party/tlaplus/tlc.bzl) judges a run of TLC: the options
// the rule writes, what the rule's action recorded of the run, and the verdict
// on what TLC printed and exited with.
#ifndef DCFS_TOOLS_TLC_TEST_RUNNER_H_
#define DCFS_TOOLS_TLC_TEST_RUNNER_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The attributes of a tlc_test. A path is relative to the runfiles, which are
// the working directory when the test starts.
struct TlcTestOptions {
  // The file third_party/tlaplus/run/TlcRun.java wrote.
  std::string tlc_output = {};
  // The outcome: a violation with this text, a deadlock, or, with neither, no
  // error.
  std::string expect_violation = {};
  bool expect_deadlock = false;
  // Lines TLC must print, whatever the outcome.
  std::vector<std::string> expect_output = {};
  std::optional<int64_t> expect_distinct_states = std::nullopt;
  // The committed coverage report, or empty.
  std::string coverage = {};
};

// Reads the options file the rule writes: a `key=value` line for each
// attribute, a list's key once for each element. An unknown key, a repeated
// one that is no list, a value that cannot be one and a missing key that every
// test has are errors.
absl::StatusOr<TlcTestOptions> ParseTlcTestOptions(std::string_view text);

// A run of TLC that came to its end.
struct TlcRun {
  int status = 0;
  // What TLC printed, on either stream.
  std::string_view output = {};
};

// Reads the text of a `tlc_output` file, which the result points into. A text
// without the line of the exit status at its end is one that was cut short: an
// error.
absl::StatusOr<TlcRun> ParseTlcRun(std::string_view text);

struct TlcVerdict {
  bool passed = false;
  // What the test says after TLC's own output, whole lines. A failure's reason
  // is the last of them. tools/mutation/mutate.py reads these texts.
  std::string report = {};
};

// Judges `run`. `coverage` is the text of the committed coverage report, if
// there is one. An error is a report that cannot be read.
absl::StatusOr<TlcVerdict> JudgeTlc(const TlcTestOptions &options,
                                    const TlcRun &run,
                                    std::string_view coverage);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TLC_TEST_RUNNER_H_
