// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/environment_of_this_process.h"

#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "test/qemu/environment.h"

namespace dcfs::testonly {

// Read with std::ifstream, not the dcfs::syscalls wrappers: host tests use
// this, and a host test may not link //dcfs:syscalls (repo_shape_test).
absl::StatusOr<Environment> EnvironmentOfThisProcess() {
  std::ifstream in("/proc/self/environ", std::ios::binary);
  std::string text((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
  // A process started with no environment has an empty file; only a file
  // that cannot be read is an error.
  if (!in.is_open() || in.bad()) {
    return absl::InternalError("cannot read /proc/self/environ");
  }
  std::vector<std::string_view> assignments =
      absl::StrSplit(text, '\0', absl::SkipEmpty());
  return Environment::FromAssignments(assignments);
}

absl::StatusOr<std::string> ValueInEnvironment(
    const absl::StatusOr<Environment> &environment, std::string_view name) {
  if (!environment.ok()) return environment.status();
  return environment->Get(name).value_or("");
}

absl::StatusOr<std::string> EnvironmentValueOfThisProcess(
    std::string_view name) {
  return ValueInEnvironment(EnvironmentOfThisProcess(), name);
}

}  // namespace dcfs::testonly
