// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The report of a run of mutants, in Markdown.
#ifndef DCFS_TOOLS_MUTATION_REPORT_H_
#define DCFS_TOOLS_MUTATION_REPORT_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "tools/mutation/mutant_record.h"

namespace dcfs {

// The mutants that a run left out.
struct NotRun {
  size_t budget = 0;
  size_t time = 0;
  size_t disk = 0;  // the disk was nearly full
};

// A table with a row for each operator, then how fast the mutants ran.
// `seconds` is how long the run took, or the sum of the mutants' times.
std::string SummaryTable(std::span<const MutantResult> results,
                         std::optional<double> seconds = std::nullopt,
                         const NotRun &not_run = {});

// `SURVIVOR file:line in function: op: old -> new`.
std::string SurvivorLine(const MutantResult &result);

// The survivors by function, then what is invalid, flaky or an error.
std::vector<std::string> SurvivorLines(std::span<const MutantResult> results);

// The mutants of drop-branch in three lists: those that nobody notices, whose
// branch can go, those that only tests linking the library notice, and those
// that a test of the finished daemon notices. Nothing if there are none.
std::vector<std::string> WhoNoticesLines(std::span<const MutantResult> results);

struct ReportInput {
  std::span<const MutantResult> results;
  // What makes the run incomplete.
  std::span<const std::string> problems = {};
  // Files that have no mutants, with why.
  std::span<const std::string> files_left_out = {};
  // The branches that have no mutant, by the reason.
  absl::btree_map<std::string, int> skipped = {};
};
std::string MutationReport(const ReportInput &input);

// Each line, and a line feed after it.
std::string LinesText(std::span<const std::string> lines);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_REPORT_H_
