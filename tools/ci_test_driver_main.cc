// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CI's test driver: `bazel test` of the suite or one shard of it (the library,
// tools/ci_test_driver.h, says what the arguments mean). `bazel run` starts a
// program in its runfiles, and the driver's paths are the checkout's, so it
// goes to the checkout first (BUILD_WORKSPACE_DIRECTORY, which `bazel run`
// sets):
//
//   bazel run //tools:ci_test_driver
//       -- --config=fast
//
// With --coverage it is the coverage job's instead (tools/ci_coverage.h).
#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "bedrock/span_of.h"
#include "tools/ci_coverage.h"
#include "tools/ci_program.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  bool coverage = std::erase(args, "--coverage") > 0;
  return dcfs::RunCiProgram(
      [&args, coverage](const dcfs::CiVariables &variables,
                        dcfs::CiHost &host) {
        dcfs::CiEnvironment environment = dcfs::CiEnvironmentFor(variables);
        return coverage ? dcfs::DriveCiCoverage(args, environment, host)
                        : dcfs::DriveCiTest(args, environment, host);
      });
}
