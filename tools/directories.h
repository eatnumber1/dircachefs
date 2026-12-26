// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_DIRECTORIES_H_
#define DCFS_TOOLS_DIRECTORIES_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The names in the directory `path`, without "." and "..". A directory that
// is not there has none.
absl::StatusOr<std::vector<std::string>> ListNames(const std::string &path);

// As mkdir -p: `path` and what it lacks above it. An error if it ends as
// something that is not a directory.
absl::Status MakeDirectoryPath(std::string_view path);

}  // namespace dcfs

#endif  // DCFS_TOOLS_DIRECTORIES_H_
