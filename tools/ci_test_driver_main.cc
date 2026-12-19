// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CI's test driver: `bazel test` of the suite or one shard of it (the library,
// tools/ci_test_driver.h, says what the arguments mean). `bazel run` starts a
// program in its runfiles, and the driver's paths are the checkout's, so it
// goes to the checkout first (BUILD_WORKSPACE_DIRECTORY, which `bazel run`
// sets):
//
//   python3 -I tools/agents/bazel_gate.py bazel run //tools:ci_test_driver
//       -- --config=fast
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv, char **envp) {
  dcfs::CiVariables variables;
  for (size_t i = 0; envp[i] != nullptr; ++i) {
    std::pair<std::string_view, std::string_view> entry =
        absl::StrSplit(envp[i], absl::MaxSplits('=', 1));
    variables[std::string(entry.first)] = std::string(entry.second);
  }
  // A workspace it cannot enter, or signals it cannot pass on to the gate it
  // runs, ends it before the driver runs.
  dcfs::CiSystemHost host = dcfs::CiHostFor(variables);
  absl::Status started = dcfs::CiEnterWorkspace(variables);
  if (started.ok()) started = dcfs::CiForwardSignals(host);
  if (!started.ok()) {
    absl::FPrintF(stderr, "test.sh: %s\n", started.ToString());
    return 1;
  }
  std::vector<std::string> args(argv + 1, argv + argc);
  return dcfs::DriveCiTest(args, dcfs::CiEnvironmentFor(variables), host);
}
