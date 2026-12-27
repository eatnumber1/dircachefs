// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The C++ in which a mutant says nothing (arid.txt): a log statement, the text
// of a diagnostic, a hook for a test.
#ifndef DCFS_TOOLS_MUTATION_CPP_ARID_H_
#define DCFS_TOOLS_MUTATION_CPP_ARID_H_

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "re2/re2.h"
#include "tools/mutation/cpp_ast.h"

namespace dcfs {

// The bytes [start, end) of a source, and why they are arid.
struct AridSpan {
  size_t start = 0;
  size_t end = 0;
  std::string_view reason;  // the rules' own
};

// `source` with its comments, strings and character literals blank. Each
// offset and each line stays.
std::string MaskCpp(std::string_view source);

class CppAridRules {
 public:
  // Reads `KIND ARGUMENT... | reason` from each line. The macros have no nodes
  // of their own, so those rules read the text, the others the AST:
  //   macro NAME...          the whole statement `NAME(...) << ...;`
  //   macro-stream NAME...   what follows `NAME(...)` in its statement
  //   function NAME...       a function
  //   function-regex REGEX   a function
  //   stream-head REGEX      what is streamed into the result of a call
  static absl::StatusOr<CppAridRules> Parse(std::string_view text);

  // Why the function is arid, or nothing.
  std::string_view FunctionReason(std::string_view name) const;

  // The arid parts of a function. `masked` is its source, masked.
  std::vector<AridSpan> SpansIn(AstRef function, std::string_view masked) const;

 private:
  struct Pattern {
    absl_nonnull std::unique_ptr<RE2> regex;
    std::string reason;
  };
  using Names = absl::btree_map<std::string, std::string>;  // with the reasons

  absl::Status Add(std::string_view kind, std::string argument,
                   std::string reason);
  std::string_view BuilderReason(AstRef call) const;
  void AddStreamed(AstRef function, std::string_view masked,
                   std::vector<AridSpan> &spans) const;

  Names macros_;
  Names macro_streams_;
  Names functions_;
  std::vector<Pattern> function_patterns_;
  std::vector<Pattern> stream_heads_;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_CPP_ARID_H_
