// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CI's test driver: `bazel test` of the suite or one shard of it (the library,
// tools/ci_test_driver.h, says what the arguments mean). `bazel run` starts a
// program in its runfiles, and the driver's paths are the checkout's, so it
// goes to the checkout first (BUILD_WORKSPACE_DIRECTORY, which `bazel run`
// sets):
//
//   python3 -I tools/agents/bazel_gate.py bazel run //tools:ci_test_driver
//       -- --config=fast
//
// With --coverage it is the coverage job's instead (tools/ci_coverage.h).
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "tools/ci_coverage.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // This process's environment as it started.
  auto environment = dcfs::ReadEnvironment();
  dcfs::CiVariables variables;
  if (environment.ok()) {
    variables.insert(environment->begin(), environment->end());
  }
  // An environment it cannot read (it says which job to run), a workspace it
  // cannot enter, or signals it cannot pass on to the gate it runs, ends it
  // before the driver runs.
  dcfs::CiSystemHost host = dcfs::CiHostFor(variables);
  absl::Status started = environment.status();
  if (started.ok()) started = dcfs::CiEnterWorkspace(variables);
  if (started.ok()) started = dcfs::CiForwardSignals(host);
  if (!started.ok()) {
    absl::FPrintF(stderr, "test.sh: %s\n", started.ToString());
    return 1;
  }
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  dcfs::CiEnvironment settings = dcfs::CiEnvironmentFor(variables);
  if (std::erase(args, "--coverage") > 0) {
    return dcfs::DriveCiCoverage(args, settings, host);
  }
  return dcfs::DriveCiTest(args, settings, host);
}
