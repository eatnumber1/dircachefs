// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_REPRODUCIBLE_BUILD_H_
#define DCFS_TOOLS_REPRODUCIBLE_BUILD_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/ci_test_driver.h"

namespace dcfs {

// The last line of a run that found no difference.
inline constexpr std::string_view kReproducible =
    "reproducible: the release bundle is byte-identical across two builds\n";

struct ReproducibleBuild {
  // The absolute path of the checkout.
  std::string workspace;
  // An existing directory for the copies, the output bases and the outputs,
  // which stays and whose outputs are used again: for debugging a difference
  // without rebuilding. Empty: a new one below `temporary`, removed at the end.
  std::string kept = {};
  std::string temporary = "/tmp";
  // Where Bazel writes its profile, if anywhere: `-a` and `-b` go into the
  // names of the two builds'.
  std::string profile = {};
  // More flags of `bazel build`.
  std::vector<std::string> flags = {};
};

// Builds what a release publishes (//tools/release:bundle) twice, from two
// copies of the checkout at different paths, in two output bases with no disk
// cache, and compares the files byte for byte. The exit status is 0 if they
// are the same; a difference is shown (tools/repro_compare.h) and 1, as is a
// step that failed.
int BuildReproducibly(const ReproducibleBuild &build, CiHost &host);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPRODUCIBLE_BUILD_H_
