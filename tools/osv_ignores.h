// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The findings osv-scanner.toml tells the vulnerability scanner to ignore.
#ifndef DCFS_TOOLS_OSV_IGNORES_H_
#define DCFS_TOOLS_OSV_IGNORES_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/time/civil_time.h"

namespace dcfs {

// One [[IgnoredVulns]] entry.
struct OsvIgnore {
  std::string id;
  std::optional<absl::CivilDay> until;
  std::string reason;
};

// The entries of `config`, in the file's order. This reads the part of TOML
// that the file uses: comments, [[IgnoredVulns]] headers, and under one `id`
// and `reason` with a plain "string" and `ignoreUntil` with a date. Any other
// line is an error that names it, so that no entry is ever missed.
absl::StatusOr<std::vector<OsvIgnore>> ParseOsvIgnores(std::string_view config);

}  // namespace dcfs

#endif  // DCFS_TOOLS_OSV_IGNORES_H_
