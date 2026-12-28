// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The text of three times, for a line (dcfs/metadata_cache.h): of no matter to
// harness_log_limits.cc, and crux does not get through absl's formatting.
#include <string>

#include "dcfs/metadata_cache.h"

namespace dcfs {

// NOLINTNEXTLINE(modernize-use-string-view): dcfs declares it so.
std::string FormatRawTimes(const RawTimes &) { return {}; }

}  // namespace dcfs
