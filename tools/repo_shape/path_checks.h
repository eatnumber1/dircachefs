// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of the paths that the shipped binaries resolve.
#ifndef DCFS_TOOLS_REPO_SHAPE_PATH_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_PATH_CHECKS_H_

#include <string_view>
#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

inline constexpr std::string_view kPathsList =
    "tools/repo_shape_fds_never_paths.txt";
inline constexpr std::string_view kSyscallsHeader = "bedrock/syscalls.h";
inline constexpr std::string_view kBackingHeader = "bedrock/backing_syscalls.h";

// A function of the product, in a source of `shipped`, calls a wrapper that
// resolves a path from the current directory or from `/` (PathCallsOf) only if
// the list of `tree` names it: `path | function | reason`, or `finding |
// PATH:FUNCTION | owner: Product|Mechanization | ruling` for one to be mended.
// A row whose function calls none is refused, so the list only shrinks.
//
// Not seen: the wrappers of other headers, what a library calls, and whether a
// listed function runs only at the start, as its row says. The guest test
// //test/qemu:fds_never_paths_test sees what the daemon does.
std::vector<Refusal> FdsNeverPaths(const SourceTree &tree,
                                   const SourceTree &shipped);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_PATH_CHECKS_H_
