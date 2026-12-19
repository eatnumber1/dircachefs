// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Known-bad input of the approved_settings self-check
// (//tools:repo_shape_self_check_test): an Abseil flag and an environment
// variable that tools/approved_settings.txt does not list. Never shipped.
#include <cstdlib>

#include "absl/flags/flag.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units
// (absl::FindCommandLineFlag).
ABSL_FLAG(int, unapproved_fixture_flag, 0, "Not approved: the check fails.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

[[maybe_unused]] bool UnapprovedFixtureEnv() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): never called; only scanned.
  return std::getenv("DCFS_UNAPPROVED_FIXTURE_ENV") != nullptr;
}

}  // namespace

// The fixture stands for the file of a shipped binary's main, the one file
// that may define a flag (docs/rules/style/flags-in-main-only.md).
int main() { return UnapprovedFixtureEnv() ? 1 : 0; }
