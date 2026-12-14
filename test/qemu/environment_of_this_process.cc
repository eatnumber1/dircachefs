// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/environment_of_this_process.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/environment.h"

namespace dcfs::testonly {

absl::StatusOr<Environment> EnvironmentOfThisProcess() {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString("/proc/self/environ"));
  const std::vector<std::string_view> assignments =
      absl::StrSplit(text, '\0', absl::SkipEmpty());
  return Environment::FromAssignments(assignments);
}

}  // namespace dcfs::testonly
