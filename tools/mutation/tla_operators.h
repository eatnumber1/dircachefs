// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The mutants of a TLA+ module (README.md, "TLA+ mode").
#ifndef DCFS_TOOLS_MUTATION_TLA_OPERATORS_H_
#define DCFS_TOOLS_MUTATION_TLA_OPERATORS_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/tla_rules.h"

namespace dcfs {

struct TlaMutationInput {
  std::string_view file;  // the path a mutant names
  std::string_view source;
  // The sources of the modules that it extends: what their definitions do to
  // the state tells a guard from an effect.
  std::span<const std::string> extended = {};
  const TlaAridRules *absl_nullable arid = nullptr;
  std::span<const std::string> views = {};  // definitions, all arid
  std::span<const std::vector<std::string>> sets = {};
  // If given, only the definitions that these lines touch have mutants.
  std::optional<std::span<const LineRange>> changed = std::nullopt;
};

// Every mutant, in the order of the source, of which some places have none (the
// README, "What it cannot reach").
//
// An effect, which is a prime, UNCHANGED or a definition that has one, is never
// dropped, negated or swapped: TLC cannot evaluate the result, and that tells
// nothing of the model.
//
// A mark of the source that cannot
// be read is the error.
absl::StatusOr<std::vector<Mutant>> TlaMutants(const TlaMutationInput &input);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_TLA_OPERATORS_H_
