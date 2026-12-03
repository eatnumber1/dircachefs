// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/lane_sandbox_pinned.h"

#include <memory>
#include <string>

#include "rules_cc/cc/runfiles/runfiles.h"

namespace dcfs::lane_sandbox {

std::string PinnedBwrapRlocation() { return LANE_SANDBOX_BWRAP_RLOCATION; }

// The runfiles library's own recipe (rules_cc cc/runfiles/runfiles.h, "Create a
// Runfiles object and use rlocation to look up runfile paths"): `Create` for a
// binary, with `BAZEL_CURRENT_REPOSITORY`, which every target that depends on
// the library has; it returns nullptr on error; `Rlocation` returns "" for a
// runfile it does not know. The path it looks up is the rlocationpath of the
// pinned package, which the BUILD file defines (tools/agents/BUILD.bazel,
// `$(rlocationpath ...)`, as merge_lane does for its data).
std::string PinnedBwrap(const std::string &argv0) {
  std::string error;
  std::unique_ptr<rules_cc::cc::runfiles::Runfiles> runfiles(
      rules_cc::cc::runfiles::Runfiles::Create(argv0, BAZEL_CURRENT_REPOSITORY,
                                               &error));
  if (runfiles == nullptr) return "";
  return runfiles->Rlocation(PinnedBwrapRlocation());
}

}  // namespace dcfs::lane_sandbox
