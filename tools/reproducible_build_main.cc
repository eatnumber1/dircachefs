// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The reproducible-build check (the library, tools/reproducible_build.h, says
// what it does). CI runs it; it cannot be a test, since it starts Bazel:
//
//   tools/bazel run //tools:reproducible_build
//       [-- FLAG...]
//
// FLAG is of `bazel build`. REPRO_TMP=DIRECTORY keeps the copies and the
// outputs there, and uses again the outputs that an earlier run left.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"
#include "tools/ci_program.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"
#include "tools/reproducible_build.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> flags(argv_span.begin() + 1, argv_span.end());
  return dcfs::RunCiProgram(
      [&flags](const dcfs::CiVariables &variables, dcfs::CiHost &host) {
        auto value = [&variables](std::string_view name) -> std::string {
          auto found = variables.find(name);
          return found == variables.end() ? "" : found->second;
        };
        dcfs::ReproducibleBuild build = {
            .workspace = value("BUILD_WORKSPACE_DIRECTORY"),
            .kept = value("REPRO_TMP"),
            .profile = value("DCFS_CI_PROFILE"),
            .flags = flags};
        if (std::string temporary = value("TMPDIR"); !temporary.empty()) {
          build.temporary = temporary;
        }
        if (build.workspace.empty()) {
          host.Err(
              "reproducible_build: run with: bazel run "
              "//tools:reproducible_build\n");
          return 2;
        }
        return dcfs::BuildReproducibly(build, host);
      });
}
