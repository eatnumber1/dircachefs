// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Removes the LLVM release archive from the Bazel repository cache of a CI job
// (~/.cache/bazel-repo-cache) before the job saves it:
//
//   drop_llvm_archive WORKSPACE
//
// WORKSPACE is the checkout. The action .github/actions/llvm-archive-drop
// builds the program before the job's tests: after them the runner is too full
// for bazel_gate to start Bazel.
#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "tools/ci_program.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"
#include "tools/drop_llvm_archive.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> arguments(argv_span.begin() + 1, argv_span.end());
  return dcfs::RunCiProgram(
      [&arguments](const dcfs::CiVariables &variables, dcfs::CiHost &host) {
        // [] gives "" for a variable that is not set.
        dcfs::CiVariables values = variables;
        std::string home = values["HOME"];
        if (arguments.size() != 1 || home.empty()) {
          host.Err("usage: HOME=DIRECTORY drop_llvm_archive WORKSPACE\n");
          return 2;
        }
        absl::StatusOr<std::string> module =
            host.ReadFile(absl::StrCat(arguments.front(), "/MODULE.bazel"));
        absl::Status dropped =
            module.ok()
                ? dcfs::DropLlvmArchive(
                      *module, absl::StrCat(home, "/.cache/bazel-repo-cache"))
                : module.status();
        if (dropped.ok()) return 0;
        host.Err(absl::StrCat("drop_llvm_archive: ", dropped, "\n"));
        return 1;
      });
}
