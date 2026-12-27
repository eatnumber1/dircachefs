// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the mutation tester is told of a TLA+ module: the arid parts, in which
// a mutant says nothing, and the constants that stand for each other.
#ifndef DCFS_TOOLS_MUTATION_TLA_RULES_H_
#define DCFS_TOOLS_MUTATION_TLA_RULES_H_

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "re2/re2.h"

namespace dcfs {

// The lines, from 1, that the source marks: those from
// `\* mutation: arid begin REASON` to `\* mutation: arid end`, and each that
// ends in `\* mutation: arid REASON`.
absl::StatusOr<absl::btree_set<int>> AridTlaLines(std::string_view source);

// tla_arid.txt.
class TlaAridRules {
 public:
  static absl::StatusOr<TlaAridRules> Parse(std::string_view text);

  bool IsArid(std::string_view definition) const;

 private:
  std::vector<absl_nonnull std::unique_ptr<RE2>> definitions_;
};

// tla_sets.txt: the members of each set, in their order.
absl::StatusOr<std::vector<std::vector<std::string>>> ParseTlaSets(
    std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_TLA_RULES_H_
