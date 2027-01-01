// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the programs of the git hooks (tools/githooks) and their installer ask
// git: git is found on `path` (a PATH) and runs in the working directory, with
// its standard error the caller's own.
#ifndef DCFS_TOOLS_GIT_HOOK_H_
#define DCFS_TOOLS_GIT_HOOK_H_

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "weakens/command_runner.h"

namespace dcfs {

// A program install_hooks puts in GIT_COMMON_DIR/dcfs-hooks, and the git
// pathspecs (gitglossary(7)) whose file contents determine whether an
// installed copy is still up to date.
struct HookProgram {
  std::string_view name;
  std::span<const std::string_view> sources;
};

inline constexpr std::array<std::string_view, 4> kCommitMsgHookSources = {
    "tools/commit_msg_hook*",
    "tools/commit_subjects*",
    "tools/git_hook.*",
    "tools/text_files.*",
};

// MODULE.bazel pins bedrock, which grows_tool and most of weakens_tool are made
// from.
inline constexpr std::array<std::string_view, 2> kWeakensToolSources = {
    "tools/weakens_*",
    "MODULE.bazel",
};

inline constexpr std::array<std::string_view, 1> kGrowsToolSources = {
    "MODULE.bazel",
};

inline constexpr std::array<HookProgram, 3> kInstalledHookPrograms = {{
    {.name = "commit_msg_hook", .sources = kCommitMsgHookSources},
    {.name = "weakens_tool", .sources = kWeakensToolSources},
    {.name = "grows_tool", .sources = kGrowsToolSources},
}};

// The path of the recorded source manifest beside `installed_program`.
std::string HookManifestPath(std::string_view installed_program);

// The git blob id and path (`<blob> <path>\n`, sorted by path) of every
// existing file matching `sources` in `workspace`, tracked or untracked
// (excluding gitignored files). Uncommitted edits are hashed from the work
// tree.
absl::StatusOr<std::string> HookSourceManifest(
    CommandRunner &runner, std::string_view workspace,
    std::span<const std::string_view> sources);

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
