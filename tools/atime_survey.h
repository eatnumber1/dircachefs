// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_ATIME_SURVEY_H_
#define DCFS_TOOLS_ATIME_SURVEY_H_

// Reads what TLC printed in a survey of the access-time matrix
// (formal/atime_matrix.bzl: atime_matrix's survey = True, run with
// --test_output=all) and writes formal/atime_results.bzl from it.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs::atime_survey {

// atime_matrix.bzl's PROPERTIES and COUNTERS, in their order: a result
// lists its violated properties and its maxima in it.
inline constexpr std::array kProperties = {
    std::string_view("CleanNotBehind"),
    std::string_view("CrashSafe"),
    std::string_view("NoAtimeOnlySpinup"),
    std::string_view("NoAtimeSpinupBeforeExpiry"),
    std::string_view("AtimeEventuallyKnown"),
    std::string_view("BackingAgrees"),
    std::string_view("KernelFlagsKept"),
    std::string_view("NoBackwardAtime"),
};
inline constexpr std::array kCounters = {
    std::string_view("fsyncs"), std::string_view("spins"),
    std::string_view("waits"), std::string_view("held")};
// The lengths of atime_matrix.bzl's PROPERTIES and COUNTERS.
inline constexpr size_t kPropertyCount = 8;
inline constexpr size_t kCounterCount = 4;
static_assert(kProperties.size() == kPropertyCount);
static_assert(kCounters.size() == kCounterCount);

// What TLC printed for one run.
struct RunResult {
  std::vector<std::string> violated;  // in kProperties' order
  // The largest each counter reached, in kCounters' order; 0 when TLC
  // printed none.
  std::array<int64_t, kCounters.size()> maxima{};
  int64_t generated = 0;  // states generated
  int64_t distinct = 0;   // distinct states found
  // The reach lines, as printed, each once, in the order they first came.
  std::vector<std::string> reached;

  friend bool operator==(const RunResult &, const RunResult &) = default;
};

// Each run's result, by its test's name without "_test".
using Results = absl::btree_map<std::string, RunResult>;

// The runs in `logs`, Bazel's output with --test_output=all: each test's
// output starts with a line "==== ... Test output for //pkg:NAME_test:".
// An error for a run TLC did not finish ("Model checking completed. No
// error has been found." and the final states line), a property or
// counter not in the lists above, a run found twice, and logs with no run.
absl::StatusOr<Results> ParseRuns(std::span<const std::string> logs);

// formal/atime_results.bzl's text for `results`: its docstring, then one
// entry per run, on one line when that fits in 80 columns. An error for a
// reach line that a Starlark '...' string cannot hold as it is (one with a
// quote or a backslash).
absl::StatusOr<std::string> FormatResults(const Results &results);

}  // namespace dcfs::atime_survey

#endif  // DCFS_TOOLS_ATIME_SURVEY_H_
