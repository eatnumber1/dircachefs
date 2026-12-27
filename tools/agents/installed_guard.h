// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guard as the hook runs it: a copy of the program in a directory of the
// main checkout that git ignores, beside a manifest of the sources it was
// built from. Bazel cannot build it for each command. A copy whose sources have
// changed since goes on judging by the rules it has, and says so.
#ifndef DCFS_TOOLS_AGENTS_INSTALLED_GUARD_H_
#define DCFS_TOOLS_AGENTS_INSTALLED_GUARD_H_

#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The directory in the main checkout.
inline constexpr std::string_view kGuardDirectory = ".guard";
inline constexpr std::string_view kGuardName = "bash_guard";
inline constexpr std::string_view kManifestName = "sources.sha256";

// The manifest of the files `paths` of the checkout `root`, as sha256sum(1)
// prints it.
absl::StatusOr<std::string> ManifestOf(std::string_view root,
                                       std::span<const std::string> paths);

// OK if the files that `manifest` lists are in `root` as it lists them.
absl::Status CheckManifest(std::string_view root, std::string_view manifest);

// Installs `program`, the text of the guard, in the checkout `main`. An error
// if `main` has other sources than `manifest`; what was installed then stays.
absl::Status InstallGuard(std::string_view main, std::string_view program,
                          std::string_view manifest);

// OK if `program`, the path of an installed guard, was built from the sources
// that its checkout has now.
absl::Status CheckIsCurrent(std::string_view program);

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_INSTALLED_GUARD_H_
