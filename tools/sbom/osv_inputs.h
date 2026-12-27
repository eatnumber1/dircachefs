// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the CI job `osv` checks and makes before it scans.
#ifndef DCFS_TOOLS_SBOM_OSV_INPUTS_H_
#define DCFS_TOOLS_SBOM_OSV_INPUTS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/time/civil_time.h"
#include "tools/sbom/pins.h"
#include "tools/sbom/sbom.h"
#include "weakens/command_runner.h"

namespace dcfs {

// What is wrong with the ignores of `config`, osv-scanner.toml: each needs a
// reason and a date, which is not before `today`.
absl::StatusOr<std::vector<std::string>> IgnoreProblems(std::string_view config,
                                                        absl::CivilDay today);

// The pins of `shipped` whose tag is not at their commit upstream, or is not
// there. A pin without a tag has nothing to ask for. `runner` runs git, which
// asks each repository.
absl::StatusOr<std::vector<std::string>> TagProblems(
    CommandRunner &runner,
    const absl::btree_map<std::string, ShippedPin> &shipped);

// Makes, under `directory`, a git root for each component that has a commit,
// which is how osv-scanner takes one: it reads the HEAD of each root and needs
// no objects. A Debian package gets none, the scanner reads it from the SBOM.
// Returns the roots' names.
absl::StatusOr<std::vector<std::string>> WriteGitRoots(
    const Sbom &sbom, std::string_view directory);

// The lines of `texts` in order, each once.
std::string JoinLocks(const std::vector<std::string> &texts);

}  // namespace dcfs

#endif  // DCFS_TOOLS_SBOM_OSV_INPUTS_H_
