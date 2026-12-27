// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// equivalent.txt: the mutants that a person found to be equivalent to the
// source.
#ifndef DCFS_TOOLS_MUTATION_EQUIVALENT_H_
#define DCFS_TOOLS_MUTATION_EQUIVALENT_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"

namespace dcfs {

// It names a mutant by its texts, never by its line.
struct EquivalentMutant {
  std::string file;
  std::string function;
  std::string op;
  std::string before;
  std::string after;  // empty for a deletion
  std::string reason;
  // Which of the mutants with these texts, or each of them.
  std::optional<int> nth = std::nullopt;
};

// One JSON object on each line that is not empty and does not begin with `#`.
absl::StatusOr<std::vector<EquivalentMutant>> ParseEquivalents(
    std::string_view text);

bool Matches(const EquivalentMutant &entry, const Mutant &mutant);

// What the maintainer must know of the entries that do not name one mutant of
// `found`: the code of one that matches none is gone, and one that matches
// several also hides a mutant that is added later.
std::vector<std::string> EquivalentWarnings(
    std::span<const EquivalentMutant> entries,
    std::span<const PlannedMutant> found);

struct SplitMutants {
  std::vector<PlannedMutant> live;
  std::vector<PlannedMutant> suppressed;  // each with its reason
};
SplitMutants SplitEquivalents(std::span<const PlannedMutant> mutants,
                              std::span<const EquivalentMutant> entries);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_EQUIVALENT_H_
