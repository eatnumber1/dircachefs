// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The README's coverage badge, read off a line that a CI job prints. A line
// that is not there is an error: a changed line must not turn into a stale or
// an empty badge.
#ifndef DCFS_TOOLS_BADGES_BADGE_JSON_H_
#define DCFS_TOOLS_BADGES_BADGE_JSON_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

struct Badge {
  std::string message;
  std::string_view color;
};

// From the verdict of tools/coverage_gate.cc in `output`; green if no value is
// below its one in `baseline`, the text of dcfs/coverage_baseline.txt.
absl::StatusOr<Badge> CoverageBadge(std::string_view output,
                                    std::string_view baseline);

// `badge` labelled `label` in the JSON shields.io reads
// (https://shields.io/badges/endpoint-badge), a newline at its end.
std::string EndpointJson(std::string_view label, const Badge &badge);

}  // namespace dcfs

#endif  // DCFS_TOOLS_BADGES_BADGE_JSON_H_
