// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of the russ-gated files (plan step 25.62): a range of commits may
// change a file that only russ may change (tools/gated_files.txt) only if a
// commit message of the range carries his approval for that file. The coverage
// baseline is not gated: a range may change it only by a measured raise
// (docs/rules/process/coverage-baseline.md). The logic only; git is run by a
// CommandRunner, so the unit tests script it.
#ifndef DCFS_TOOLS_GATED_FILES_H_
#define DCFS_TOOLS_GATED_FILES_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/test_first.h"

namespace dcfs::gated_files {

// The list of gated files, read at the range's last commit. The list is gated
// whatever it says, so a branch cannot widen its own exemption.
inline constexpr char kGatedList[] = "tools/gated_files.txt";

// A line of the list: `path | the rule that says only russ may change it`.
struct GatedFile {
  std::string path;
  std::string rule;
};

// The list's lines; `#` starts a comment line. An error Status names the line
// with no path or no rule, and a path listed twice.
absl::StatusOr<std::vector<GatedFile>> ParseGatedList(std::string_view text);

// russ's approval of a change to one file, as a commit message carries it:
//
//   Russ-approved: PATH (russ, YYYY-MM-DD: "HIS WORDS")
//
// at the start of a line. The tool cannot tell his words from invented ones:
// the orchestrator asks him and copies them in.
struct Approval {
  std::string path;
  std::string date;
  std::string quote;
};

struct Approvals {
  std::vector<Approval> found;
  // Lines that start with the keyword and are not of that form, whole: such a
  // line approves nothing and refuses the range, so a typo is not skipped.
  std::vector<std::string> malformed;
};

Approvals ReadApprovals(std::string_view message);

// The coverage baseline (docs/rules/process/coverage-baseline.md): not on the
// gated list, since a raise that equals a cited coverage run needs no ruling.
inline constexpr char kCoverageBaseline[] = "dcfs/coverage_baseline.txt";

// The two values of the baseline, or of a coverage run, in hundredths of a
// percent: 97.27 is 9727.
struct Coverage {
  int lines = 0;
  int branches = 0;
};

// The text of dcfs/coverage_baseline.txt: `lines 97.27` and `branches 83.97`,
// each once, in either order, each value with two decimals. An error Status
// says what is wrong.
absl::StatusOr<Coverage> ParseBaseline(std::string_view text);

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
  Coverage values;
  std::string source;  // between the parentheses
};

struct CoverageRuns {
  std::vector<CoverageRun> found;
  // Lines that start with the keyword and are not of that form, whole: such a
  // line cites nothing and refuses the range, so a typo is not skipped.
  std::vector<std::string> malformed;
};

CoverageRuns ReadCoverageRuns(std::string_view message);

struct Options {
  std::string first;  // the range's first commit (any revision git resolves)
  std::string last;   // the range's last commit
};

// A gated file the range changes and the approval that covers it.
struct Touch {
  std::string path;
  std::string commit;       // the first commit of the range that changes it
  std::string approved_in;  // the commit with the approval; empty: none
  Approval approval;
};

// A change of the coverage baseline that the range may make: no value lower,
// and one cited run's values equal to every value that changed.
struct BaselineChange {
  Coverage before;
  Coverage after;
  CoverageRun run;
  std::string run_in;  // the commit that cites the run
};

struct Report {
  std::string first;  // full commit ids
  std::string last;
  std::vector<Touch> touched;
  std::optional<BaselineChange> baseline;  // set when the values changed
  std::vector<std::string> reasons;        // why the range is refused

  bool Accepted() const { return reasons.empty(); }
};

// Checks the commits from `first` to `last`, both included. An error Status
// means the check could not be made; a range that fails it is a Report that
// is refused.
absl::StatusOr<Report> CheckRange(test_first::CommandRunner &runner,
                                  const Options &options);

// The report as the text a merge record quotes.
std::string FormatReport(const Report &report);

}  // namespace dcfs::gated_files

#endif  // DCFS_TOOLS_GATED_FILES_H_
