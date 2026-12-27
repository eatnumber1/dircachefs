// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the programs of the git hooks (tools/githooks) and their installer ask
// git: git is found on `path` (a PATH) and runs in the working directory, with
// its standard error the caller's own.
#ifndef DCFS_TOOLS_GIT_HOOK_H_
#define DCFS_TOOLS_GIT_HOOK_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// What `git ARGS` prints when it reads `input` (absent: the caller's own
// standard input). An exit status other than 0 is an error.
absl::StatusOr<std::string> GitOutput(
    std::string_view path, const std::vector<std::string> &args,
    std::optional<std::string_view> input = std::nullopt);

// Whether `git ARGS` exits 0; 1 is no, and any other status an error.
absl::StatusOr<bool> GitSays(std::string_view path,
                             const std::vector<std::string> &args);

// GIT_COMMON_DIR, which the worktrees of a repository share.
absl::StatusOr<std::string> GitCommonDirectory(std::string_view path);

// Whether this checkout asked for the guard of main, by `install_hooks
// --guard-main`.
absl::StatusOr<bool> GuardsMain(std::string_view path);

}  // namespace dcfs

#endif  // DCFS_TOOLS_GIT_HOOK_H_
