// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions of our sources, by the lines they span: a finding is keyed by
// the function it is in, never by its line, so an edit above it does not
// disturb the allowlists.
#ifndef DCFS_TOOLS_STYLE_FUNCTION_LISTING_H_
#define DCFS_TOOLS_STYLE_FUNCTION_LISTING_H_

#include <compare>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/container/btree_map.h"
#include "tools/style/tidy_output.h"

namespace dcfs {

inline constexpr std::string_view kFileScope = "<file scope>";

struct FunctionExtent {
  int first = 0;
  int last = 0;
  std::string name;

  // Neither is defaulted: docs/coverage.md, "A defaulted operator<=>".
  friend auto operator<=>(const FunctionExtent &a, const FunctionExtent &b) {
    return std::tie(a.first, a.last, a.name) <=>
           std::tie(b.first, b.last, b.name);
  }
  friend bool operator==(const FunctionExtent &a, const FunctionExtent &b) {
    return (a <=> b) == 0;
  }
};

// The functions of each file, in order.
using FunctionListing =
    absl::btree_map<std::string, std::vector<FunctionExtent>>;

// The functions that the findings of kFunctionRule list, read against
// `sources` (text by path). A definition has three diagnostics:
// `function_with_body` where it begins, `function_body` at the `{` of its body
// and `function_bodiless` for `= default` and `= delete`. The name is the
// identifier before the first `(` of the line the definition begins on. It
// ends with the `}` that closes the body, found by counting braces. One whose
// body is not a `{` where the diagnostic points is a macro's (it runs to the
// `)` that closes the invocation) or the compiler's (its line); one whose body
// diagnostic never comes runs to the line before the next function.
FunctionListing ListFunctions(
    std::span<const StyleFinding> findings,
    const absl::btree_map<std::string, std::string> &sources);

// The innermost function of `path` that spans `line`, or kFileScope.
std::string EnclosingFunction(const FunctionListing &functions,
                              std::string_view path, int line);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_FUNCTION_LISTING_H_
