// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Sums a Bazel JSON trace profile (`--profile`) into a table of where the time
// of a CI job went. The test driver has Bazel put the target label and the
// primary output into the profile, which tell whose action it was.
#ifndef DCFS_TOOLS_CI_PROFILE_H_
#define DCFS_TOOLS_CI_PROFILE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The rows of the table, in its order.
enum class ProfilePart {
  // "Fetching repository" events, but for the next row's.
  kFetch,
  // The same of the pinned LLVM toolchain: its download and extraction.
  kLlvm,
  // Actions of a target in another repository or below //third_party (the
  // kernel, QEMU, the Debian image and so on). An action without a target is
  // one if its primary output is below external/.
  kThirdParty,
  // Actions of a target below //dcfs, //tools, //bench or //test: compiles,
  // links, genrules, runfiles.
  kOurs,
  // The remaining actions that are no test.
  kOther,
  // Test runs. One served from the cache runs no action and is not counted.
  kTest,
  // The components of the critical path as Bazel reports it.
  kCriticalPath,
};
inline constexpr size_t kProfileParts = 7;

// Times are in microseconds, as in the profile.
struct ProfileRow {
  // How long at least one event of the row was running. The rows overlap, so
  // these do not add up to the total.
  int64_t wall = 0;
  // The sum of the events' durations.
  int64_t busy = 0;
  size_t events = 0;
};

struct ProfileComponent {
  int64_t duration = 0;
  std::string name;
};

struct ProfileSummary {
  // From the start of the Bazel client to "Complete build"; without those
  // markers, from the first event to the end of the last.
  int64_t total = 0;
  // Indexed by ProfilePart.
  std::array<ProfileRow, kProfileParts> rows = {};
  // The longest of the critical path, the longest first.
  std::vector<ProfileComponent> longest;

  const ProfileRow &Row(ProfilePart part) const {
    return rows.at(static_cast<size_t>(part));
  }
};

// Sums `profile`, the JSON that Bazel wrote.
absl::StatusOr<ProfileSummary> SummarizeProfile(std::string_view profile);

// The markdown table of the profile called `name`.
std::string ProfileTable(std::string_view name, const ProfileSummary &summary);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_PROFILE_H_
