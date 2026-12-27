// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The mutants of a C++ file.
#ifndef DCFS_TOOLS_MUTATION_CPP_MUTANTS_H_
#define DCFS_TOOLS_MUTATION_CPP_MUTANTS_H_

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "re2/re2.h"
#include "tools/mutation/cpp_arid.h"
#include "tools/mutation/cpp_ast.h"
#include "tools/mutation/cpp_operators.h"
#include "tools/mutation/mutant.h"

namespace dcfs {

// Which functions of a file have mutants.
struct CppFunctionRules {
  bool all = false;
  absl::btree_set<std::string> names = {};
  // Those that call a function whose name one of these matches.
  std::vector<absl_nonnull std::unique_ptr<RE2>> calls = {};
};

// A file of scope.txt, with the target that compiles it.
struct CppScopeFile {
  std::string file;
  std::string target;
  CppFunctionRules rules = {};
};
absl::StatusOr<std::vector<CppScopeFile>> ParseCppScope(std::string_view text);

struct CppMutationInput {
  std::string_view file;  // the path a mutant names
  std::string_view source;
  const CppFunctionRules &rules;
  const CppAridRules &arid;
  std::span<const CppOperator> operators = kDefaultCppOperators;
  // If given, only the functions that these lines touch have mutants.
  std::optional<std::span<const LineRange>> changed = std::nullopt;
};

// Every mutant of the functions, one function after another. What is left out
// is counted in `skipped`.
std::vector<Mutant> CppMutants(const AstDump &dump,
                               const CppMutationInput &input,
                               SkippedCounts &skipped);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_CPP_MUTANTS_H_
