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
  dcfs::ci::Variables variables;
  for (size_t i = 0; envp[i] != nullptr; ++i) {
    std::pair<std::string_view, std::string_view> entry =
        absl::StrSplit(envp[i], absl::MaxSplits('=', 1));
    variables[std::string(entry.first)] = std::string(entry.second);
  }
  if (absl::Status moved = dcfs::ci::EnterWorkspace(variables); !moved.ok()) {
    absl::FPrintF(stderr, "test.sh: %s\n", moved.ToString());
    return 1;
  }
  dcfs::ci::SystemHost host = dcfs::ci::HostFor(variables);
  std::vector<std::string> args(argv + 1, argv + argc);
  return dcfs::ci::Drive(args, dcfs::ci::EnvironmentFor(variables), host);
}
