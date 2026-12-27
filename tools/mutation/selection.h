// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which of the mutants of the code a run judges.
//
// A choice is a hash of the seed and of a mutant's key, never of its place, so
// an edit elsewhere in the code does not change it.
#ifndef DCFS_TOOLS_MUTATION_SELECTION_H_
#define DCFS_TOOLS_MUTATION_SELECTION_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/mutation/equivalent.h"
#include "tools/mutation/mutant_record.h"

namespace dcfs {

// The K-th of N parts, from 1: "K/N".
struct PartOf {
  int part = 1;
  int count = 1;
};
absl::StatusOr<PartOf> ParsePart(std::string_view text);

// At most one mutant of each source line and, if given, at most
// `per_function` of each function, in the order of the source.
std::vector<PlannedMutant> SampleMutants(std::span<const PlannedMutant> mutants,
                                         int seed,
                                         std::optional<size_t> per_function);

// The first `count` mutants when the operators take turns, so that a cut has
// several operators. In the order of the source.
std::vector<PlannedMutant> TakeInTurns(std::span<const PlannedMutant> mutants,
                                       size_t count, int seed);

// The group, from 1, of the mutant when there are `groups`: a hash of its key
// alone. Two mutants with one key have one group.
int GroupOf(const PlannedMutant &planned, int groups);

// Every mutant of the group, in the order of the source, those of
// equivalent.txt too. An error if two of `found` have one identity: the report
// of the rotation tells mutants apart by it.
absl::StatusOr<std::vector<PlannedMutant>> MutantsOfGroup(
    std::span<const PlannedMutant> found,
    std::span<const EquivalentMutant> entries, PartOf group);

struct ChangedSelection {
  std::vector<PlannedMutant> chosen;
  std::vector<PlannedMutant> suppressed;
  size_t not_run = 0;  // over the budget
};
// With a budget, that many of a sample; without, every mutant, so what runs
// depends on the code alone.
ChangedSelection SelectChanged(std::span<const PlannedMutant> found,
                               std::span<const EquivalentMutant> entries,
                               int seed, std::optional<size_t> budget);

// The mutants that one of several jobs runs. Those of C++ are a run of ids, so
// that a job's baseline has the killers of its own files alone. Those of TLA+,
// which all have the same killers, are dealt out in turn: a survivor costs a
// run of every killer, and a job with one bad module took 5.2 hours where
// another took 1.1 (2026-12-26).
std::vector<PlannedMutant> ShardOf(std::span<const PlannedMutant> mutants,
                                   PartOf shard);

// Gives each its id, from 1.
void NumberMutants(std::span<PlannedMutant> mutants);

void SortBySource(std::vector<PlannedMutant> &mutants);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_SELECTION_H_
