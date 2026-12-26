// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The diff-coverage check: every line and branch that a change adds or touches
// has a hit in the coverage report, or a row in docs/coverage.md. The coverage
// gate compares only the totals, so without it a new uncovered branch passes
// while the total stays above the baseline.
#ifndef DCFS_TOOLS_DIFF_COVERAGE_DIFF_COVERAGE_H_
#define DCFS_TOOLS_DIFF_COVERAGE_DIFF_COVERAGE_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// What a report says of a line.
struct LineCoverage {
  // Nothing if the line is not executable: a comment, a declaration.
  std::optional<uint64_t> hits;
  // How often each branch was taken, by its block and its number there.
  absl::btree_map<std::pair<uint64_t, uint64_t>, uint64_t> branches;
};
// By the file and the number of the line.
using CoverageReport =
    absl::btree_map<std::string, absl::btree_map<int, LineCoverage>>;

// Reads Bazel's combined lcov report. The counts of a file that it has more
// than once are added up; one that it measured no line of is left out.
absl::StatusOr<CoverageReport> ParseCoverageReport(std::string_view lcov);

struct ChangedLine {
  int number = 0;
  std::string text;
};
using ChangedLines = absl::btree_map<std::string, std::vector<ChangedLine>>;

// The lines of the new side that a diff of `git diff -U0` adds or changes. A
// name that git quotes is an error: nothing would match it.
absl::StatusOr<ChangedLines> ParseChangedLines(std::string_view diff);

// A row of the table under "Exempt changed lines" in docs/coverage.md. It
// exempts the lines of the file that have the text in them; the text "(no
// coverage record)" exempts a file that the report does not have.
struct Exemption {
  std::string file;
  std::string text;
  std::string reason;
};
absl::StatusOr<std::vector<Exemption>> ParseExemptions(
    std::string_view document);

struct DiffCoverageVerdict {
  bool passed = false;
  // A line for each changed line that has a row, and for each finding; then
  // the summary.
  std::string report;
};

// Judges the changed .cc, .h and .c files under `prefixes`. Not the tests: what
// coverage measures is the code under test. Not tools/kernel_bugs/ either,
// whose programs are run by hand (docs/coverage.md, "Scope").
//
// A .cc or .c file that the report does not have is a finding: nothing that
// was measured links it. It passes if rows match every one of its changed
// lines, or if it is in the directory of what only proofs run. A header without
// a record is none: its lines are in the records of what includes it.
DiffCoverageVerdict JudgeDiffCoverage(const ChangedLines &changed,
                                      const CoverageReport &report,
                                      std::span<const Exemption> exemptions,
                                      std::span<const std::string> prefixes);

}  // namespace dcfs

#endif  // DCFS_TOOLS_DIFF_COVERAGE_DIFF_COVERAGE_H_
