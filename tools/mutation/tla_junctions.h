// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The conjunctions and disjunctions of a TLA+ definition whose operands the
// tokens alone tell. Those are the bulleted lists, and the chains `a /\ b /\ c`
// with no list in them and nothing at their depth that binds looser.
#ifndef DCFS_TOOLS_MUTATION_TLA_JUNCTIONS_H_
#define DCFS_TOOLS_MUTATION_TLA_JUNCTIONS_H_

#include <cstddef>
#include <string_view>
#include <vector>

#include "tools/mutation/tla_module.h"

namespace dcfs {

inline constexpr std::string_view kTlaAnd = "/\\";
inline constexpr std::string_view kTlaOr = "\\/";

// The bytes [start, end) of a source.
struct TlaSpan {
  size_t start = 0;
  size_t end = 0;
};

struct TlaJunction {
  std::string_view op;  // kTlaAnd or kTlaOr
  std::vector<TlaSpan> operands = {};
  std::vector<size_t> operators;  // tokens: each bullet, or each infix operator
  bool bulleted = false;
};

// Those with two or more operands.
std::vector<TlaJunction> TlaJunctions(const TlaModule &module,
                                      const TlaDefinition &definition);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_TLA_JUNCTIONS_H_
