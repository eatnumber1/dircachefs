// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The mutants of a C++ function (README.md, "The operators").
#ifndef DCFS_TOOLS_MUTATION_CPP_OPERATORS_H_
#define DCFS_TOOLS_MUTATION_CPP_OPERATORS_H_

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "tools/mutation/cpp_ast.h"
#include "tools/mutation/mutant.h"

namespace dcfs {

enum class CppOperator {
  kRelational,
  kLogical,
  kNegate,
  kEnumSwap,
  kConstant,
  kDeleteStatement,
  kStatusReturn,
  kSwapArguments,
  kDropBranch,
};

// Those of a run that names none. kDropBranch is not one of them: it doubles
// the mutants of every `if`.
inline constexpr std::array kDefaultCppOperators = {
    CppOperator::kRelational,   CppOperator::kLogical,
    CppOperator::kNegate,       CppOperator::kEnumSwap,
    CppOperator::kConstant,     CppOperator::kDeleteStatement,
    CppOperator::kStatusReturn, CppOperator::kSwapArguments,
};

std::string_view CppOperatorName(CppOperator which);
std::optional<CppOperator> CppOperatorNamed(std::string_view name);

// How many places an operator made no mutant of, by the reason.
using SkippedCounts = absl::btree_map<std::string, int>;

// The mutants in the body of `function`. Only their operators, spans and texts
// are set.
std::vector<Mutant> CppMutantsIn(AstRef function, std::string_view source,
                                 std::span<const CppOperator> operators,
                                 SkippedCounts &skipped);

// Whether the span begins with a token of the length that clang says. A node of
// a header can be taken for one of the main file; its span is then of no use.
bool IsSpanOf(const AstSpan &span, std::string_view source);

std::vector<std::string_view> CppTokens(std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_CPP_OPERATORS_H_
