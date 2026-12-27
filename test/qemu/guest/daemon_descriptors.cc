// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/daemon_descriptors.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/daemon_costs.h"

namespace dcfs {

absl::StatusOr<std::vector<std::string>> OpenDescriptors(
    const DaemonCounters &daemon) {
  std::string directory = absl::StrCat("/proc/", daemon.pid, "/fd");
  ASSIGN_OR_RETURN(std::vector<std::string> numbers, ListDirectory(directory));
  std::vector<std::string> targets;
  targets.reserve(numbers.size());
  for (std::string_view number : numbers) {
    absl::StatusOr<std::string> target =
        syscalls::readlink(absl::StrCat(directory, "/", number));
    // Closed since the listing, as the daemon's counters file may be.
    if (absl::IsNotFound(target.status())) continue;
    RETURN_IF_ERROR(target.status());
    // Also the file it writes before it renames it to that name.
    if (absl::StartsWith(*target, daemon.counters)) continue;
    targets.push_back(*std::move(target));
  }
  return targets;
}

}  // namespace dcfs
