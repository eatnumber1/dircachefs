// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the text of a BUILD or .bzl file into a tree, for the checks that ask
// what the text says rather than what Bazel makes of it.
#ifndef DCFS_TOOLS_REPO_SHAPE_STARLARK_H_
#define DCFS_TOOLS_REPO_SHAPE_STARLARK_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"

namespace dcfs {

enum class StarlarkKind {
  kBlock,      // the statements of a file or of an indented suite
  kDef,        // `text` is its name; its kParameters, then a kBlock
  kLambda,     // its kParameters, then its result
  kParameter,  // `text` is its name, with its stars; its default, if any
  kIf,         // a condition and a kBlock for each branch, and that of `else`
  kFor,        // a target and what it goes over, then a kBlock in a statement
  kReturn,     // what it returns, if anything
  kFlow,       // `text` is pass, break or continue
  kAssign,     // `text` is `=`, `+=` and so on; the target, then the value
  kCall,       // the function, then the arguments
  kKeyword,    // `text` is the argument's name, `*` or `**`; its value
  kAttribute,  // `text` is the name after the dot; what is before it
  kIndex,      // what is indexed, then the parts of the index or slice
  kOperator,   // the operands of a chain of operators, or of `x if c else y`
  kList,       // the items; in a comprehension kFors and conditions follow
  kDict,       // the same, a key and a value at a time
  kTuple,      // the items
  kName,       // `text`
  kString,     // `text` is its value, with \x, \u and \0 as they are written
  kConstant,   // `text` is None, True, False or a number
};

struct StarlarkNode {
  StarlarkKind kind = StarlarkKind::kBlock;
  int line = 1;  // where it starts
  std::string text;
  // In the order that they are written in. A chain of operators does not say
  // how they bind.
  std::vector<StarlarkNode> children;
};

// The file `text`, a kBlock. An error is InvalidArgument and says what is wrong
// with the text: "line 3: a string has no end".
absl::StatusOr<StarlarkNode> ParseStarlark(std::string_view text);

// The nodes of `kind` among `root` and the nodes below it, in the order that
// they start in.
std::vector<const StarlarkNode *absl_nonnull> NodesOfKind(
    const StarlarkNode &root, StarlarkKind kind);

// The calls of the plain name `function` in `root`, in the same order.
std::vector<const StarlarkNode *absl_nonnull> CallsOf(
    const StarlarkNode &root, std::string_view function);

// The name of what the kCall `call` calls: `f` for `f()` and for `x.f()`, or
// empty.
std::string_view CalledName(const StarlarkNode &call);

// The value of the keyword argument `name` of the kCall `call`, or null.
const StarlarkNode *absl_nullable KeywordArgument(const StarlarkNode &call,
                                                  std::string_view name);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_STARLARK_H_
