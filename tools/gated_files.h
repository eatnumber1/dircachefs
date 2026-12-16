// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Checks the coverage baseline over a range of commits (plan step 25.62, F242):
// a range may change dcfs/coverage_baseline.txt only by a measured raise
// (docs/rules/process/coverage-baseline.md). The list of russ-gated files and
// his `Russ-approved:` trailers are gone (russ, 2026-12-13: "get rid of it");
// the names gated_files and gated_files_tool stay until a follow-up renames
// them. The logic only; git is run by a CommandRunner, so the unit tests
// script it.
#ifndef DCFS_TOOLS_GATED_FILES_H_
#define DCFS_TOOLS_GATED_FILES_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/command_runner.h"

namespace dcfs {

// The coverage baseline (docs/rules/process/coverage-baseline.md): a raise that
// equals a cited coverage run needs no ruling.
inline constexpr char kCoverageBaseline[] = "dcfs/coverage_baseline.txt";

// The two values of the baseline, or of a coverage run, in hundredths of a
// percent: 97.27 is 9727.
struct BaselineCoverage {
  int lines = 0;
  int branches = 0;
};

// The text of dcfs/coverage_baseline.txt: `lines 97.27` and `branches 83.97`,
// each once, in either order, each value with two decimals. An error Status
// says what is wrong.
absl::StatusOr<BaselineCoverage> ParseCoverageBaseline(std::string_view text);

// A coverage run cited in a commit message, at the start of a line:
//
//   Coverage-run: lines 97.31 branches 84.05 (CI run 18342)
//
// the values the coverage gate printed for that run (rounded to two decimals,
// the values its note names) and where the run is. The
// tool cannot tell a real run from an invented one: the baseline above what a
// run measures fails the coverage gate of CI, so a false citation is found
// there.
struct CoverageRun {
  BaselineCoverage values;
  std::string source;  // between the parentheses
};

struct CoverageRuns {
  std::vector<CoverageRun> found;
  // Lines that start with the keyword and are not of that form, whole: such a
  // line cites nothing and refuses the range, so a typo is not skipped.
  std::vector<std::string> malformed;
};

CoverageRuns ReadCoverageRuns(std::string_view message);

struct GatedFilesOptions {
  std::string first;  // the range's first commit (any revision git resolves)
  std::string last;   // the range's last commit
};

// A change of the coverage baseline that the range may make: no value lower,
// and one cited run's values equal to every value that changed.
struct BaselineChange {
  BaselineCoverage before;
  BaselineCoverage after;
  CoverageRun run;
  std::string run_in;  // the commit that cites the run
};

struct GatedFilesReport {
  std::string first;  // full commit ids
  std::string last;
  std::optional<BaselineChange> baseline;  // set when the values changed
  std::vector<std::string> reasons;        // why the range is refused

  bool Accepted() const { return reasons.empty(); }
};

// Checks the commits from `first` to `last`, both included. An error Status
// means the check could not be made; a range that fails it is a
// GatedFilesReport that is refused.
absl::StatusOr<GatedFilesReport> CheckGatedFilesRange(
    command::CommandRunner &runner, const GatedFilesOptions &options);

// The report as the text a merge record quotes.
std::string FormatGatedFilesReport(const GatedFilesReport &report);

}  // namespace dcfs

#endif  // DCFS_TOOLS_GATED_FILES_H_
