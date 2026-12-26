// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The calls a MODULE.bazel file makes.
#ifndef DCFS_TOOLS_MODULE_FILE_H_
#define DCFS_TOOLS_MODULE_FILE_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// One call that is a statement of its own, such as `http_file(name = "x")`.
struct ModuleCall {
  std::string function;  // with its dots: `pip.parse`
  // By the name of the argument, the strings its value holds: the value
  // itself, the items of a list or the keys of a dictionary, in the file's
  // order. Empty for a value that is none of those, or is computed.
  absl::flat_hash_map<std::string, std::vector<std::string>> arguments;

  // The value of the argument `name` when it is one string; empty if not.
  std::string Text(std::string_view name) const;
};

// The calls of `text`, in the file's order. The result of a call that is
// assigned to a name (`x = use_extension(...)`) is not a statement and is left
// out. A string of three quotes keeps its backslashes.
absl::StatusOr<std::vector<ModuleCall>> ParseModuleFile(std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MODULE_FILE_H_
