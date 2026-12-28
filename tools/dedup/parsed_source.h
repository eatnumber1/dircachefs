// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A C++ source as Clang parses it.
#ifndef DCFS_TOOLS_DEDUP_PARSED_SOURCE_H_
#define DCFS_TOOLS_DEDUP_PARSED_SOURCE_H_

#include <string>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "clang/Frontend/CompilerInstance.h"

namespace dcfs {

// Parses the source `command` compiles and calls `read` with what Clang then
// knows of it. `command` is the compiler and its arguments: a driver finds its
// configuration and its headers beside the compiler's path. A source that does
// not compile is an error.
absl::Status ReadParsedSource(
    const std::vector<std::string> &command,
    absl::FunctionRef<void(clang::CompilerInstance &)> read);

}  // namespace dcfs

#endif  // DCFS_TOOLS_DEDUP_PARSED_SOURCE_H_
