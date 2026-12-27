// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which tests saw which side of each condition, from the lcov files of one run
// of `bazel coverage`.
//
// A mutant that makes a condition always false can fail only a test in which
// the condition was true, so `run --reach` begins with those. The table only
// orders the tests: a mistake in it costs time, never a verdict.
#ifndef DCFS_TOOLS_MUTATION_REACH_H_
#define DCFS_TOOLS_MUTATION_REACH_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Of one line, the tests by their index in ReachTable::tests. A line of several
// conditions has the union of their sides.
struct ReachedLine {
  // None for a line without branch records.
  std::optional<std::vector<size_t>> true_side = std::nullopt;
  std::optional<std::vector<size_t>> false_side = std::nullopt;
  std::vector<size_t> ran = {};

  bool operator==(const ReachedLine &) const = default;
};

struct ReachTable {
  std::vector<std::string> tests;
  // The tests of the run that have no usable coverage file.
  std::vector<std::string> unknown;
  // By "file:line".
  absl::btree_map<std::string, ReachedLine> lines;
};

std::string ReachJson(const ReachTable &table);
absl::StatusOr<ReachTable> ParseReach(std::string_view json);

// The status of each test that a build event file has a summary of. Nothing
// else of the file is read or shown: it holds the command line, and so the key.
absl::btree_map<std::string, std::string> TestsOfRun(
    std::string_view build_events);

struct CoverageFiles {
  // What a test's coverage.dat holds, or none.
  absl::FunctionRef<std::optional<std::string>(std::string_view label)> lcov;
  // How many lines a file of the tree has, or none if it is not there.
  absl::FunctionRef<std::optional<int>(std::string_view file)> line_count;
};
// The table of `tests`, with their status, and of no other: the output
// directory keeps the files of tests that an earlier run ran, with the lines of
// another tree.
//
// `notes` is told of each file that is not of this tree. A UML twin
// (`NAME_uml`) without a file has the lines of its target `NAME`.
ReachTable MakeReachTable(
    const absl::btree_map<std::string, std::string> &tests,
    const CoverageFiles &files, std::vector<std::string> &notes);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_REACH_H_
