// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The README's CI badges: each is read off the lines one CI job prints. A line
// that is not there is an error: a changed line must not turn into a stale or
// an empty badge.
#ifndef DCFS_TOOLS_BADGES_BADGE_JSON_H_
#define DCFS_TOOLS_BADGES_BADGE_JSON_H_

#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

struct Badge {
  std::string message;
  std::string_view color;
};

// From the verdict of tools/coverage_gate.sh in `output`; green if no value is
// below its one in `baseline`, the text of dcfs/coverage_baseline.txt.
absl::StatusOr<Badge> CoverageBadge(std::string_view output,
                                    std::string_view baseline);

// From the verdict of //tools:reproducible_build.
absl::StatusOr<Badge> ReproducibleBadge(std::string_view output);

// From the table of a mutation report.
absl::StatusOr<Badge> MutationBadge(std::string_view report);

// From the log of a TLC run.
absl::StatusOr<Badge> TlcBadge(std::string_view log);

// From the JSON of each run of osv-scanner in `scans`: the findings that
// `config`, the text of osv-scanner.toml, does not ignore.
absl::StatusOr<Badge> OsvBadge(std::span<const std::string> scans,
                               std::string_view config);

// `badge` labelled `label` in the JSON shields.io reads
// (https://shields.io/badges/endpoint-badge), a newline at its end.
std::string EndpointJson(std::string_view label, const Badge &badge);

}  // namespace dcfs

#endif  // DCFS_TOOLS_BADGES_BADGE_JSON_H_
