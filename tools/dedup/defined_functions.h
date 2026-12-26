// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions a C++ source defines, as Clang parses it.
#ifndef DCFS_TOOLS_DEDUP_DEFINED_FUNCTIONS_H_
#define DCFS_TOOLS_DEDUP_DEFINED_FUNCTIONS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/dedup/similar_functions.h"

namespace dcfs {

// The functions defined in the source `command` compiles and in the headers of
// this repository it includes, in the order of their definitions; a lambda is
// part of the function it is in. `command` is the compiler and its arguments: a
// driver finds its configuration and its headers beside the compiler's path. A
// source that does not compile is an error.
absl::StatusOr<std::vector<FunctionTokens>> DefinedFunctions(
    const std::vector<std::string> &command);

// Whether the file is of this repository: what is not has a path below
// external/ or an absolute one, and what the build made one below bazel-out/.
bool IsOurs(std::string_view path);

}  // namespace dcfs

#endif  // DCFS_TOOLS_DEDUP_DEFINED_FUNCTIONS_H_
