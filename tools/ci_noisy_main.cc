// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One `bazel test` of CI's noisy job (the library, tools/ci_noisy.h, says what
// it does):
//
//   tools/bazel run //tools:ci_noisy
//       -- NAME [--targets=LABEL,LABEL...] [driver or Bazel arguments...]
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "tools/ci_noisy.h"
#include "tools/ci_program.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  if (args.empty() || absl::StartsWith(args.front(), "-")) {
    absl::FPrintF(stderr, "usage: ci_noisy NAME [ARGUMENT...]\n");
    return 2;
  }
  return dcfs::RunCiProgram(
      [&args](const dcfs::CiVariables &variables, dcfs::CiHost &host) {
        auto workspace = variables.find("BUILD_WORKSPACE_DIRECTORY");
        if (workspace == variables.end()) {
          host.Err("noisy: run with: bazel run //tools:ci_noisy\n");
          return 2;
        }
        return dcfs::DriveCiNoisy(args.front(), std::span(args).subspan(1),
                                  workspace->second,
                                  dcfs::CiEnvironmentFor(variables), host);
      });
}
