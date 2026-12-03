// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Where the launcher finds the pinned bubblewrap: the bubblewrap-static of
// @alpine_bubblewrap (third_party/alpine), in the launcher's runfiles.

#ifndef TOOLS_AGENTS_LANE_SANDBOX_PINNED_H_
#define TOOLS_AGENTS_LANE_SANDBOX_PINNED_H_

#include <string>

namespace dcfs::lane_sandbox {

// The runfiles path of the pinned bubblewrap (what `$(rlocationpath ...)`
// expands to for it).
std::string PinnedBwrapRlocation();

// The pinned bubblewrap in the runfiles of the program started as `argv0`, or
// "" when that program has no runfiles.
std::string PinnedBwrap(const std::string &argv0);

}  // namespace dcfs::lane_sandbox

#endif  // TOOLS_AGENTS_LANE_SANDBOX_PINNED_H_
