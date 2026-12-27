// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FORMAL_SPEC_CHECK_TLC_RUNS_H_
#define DCFS_FORMAL_SPEC_CHECK_TLC_RUNS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// A TLC run, whose files are paths.
struct TlcRun {
  std::string spec;
  std::string config;
  // The modules that the root module needs, but TLC's own.
  std::vector<std::string> sources;
  // What the target says of the run besides its files.
  struct Target {
    std::string name;
    // What TLC has to print, and the arguments it gets.
    std::string outcome;
    // Whether TLC has to find an error.
    bool fails = false;
    // How many workers TLC has, or the resource class that says it.
    std::string workers;
  };
  Target target = {};
};

// The runs of the tlc_test targets in `query`, the XML that Bazel's query
// //formal:tlc_runs_query prints. The files are paths in runfiles; the target
// of one that is generated is the genrule, whose output is the file.
absl::StatusOr<std::vector<TlcRun>> ParseTlcRuns(std::string_view query);

}  // namespace dcfs

#endif  // DCFS_FORMAL_SPEC_CHECK_TLC_RUNS_H_
