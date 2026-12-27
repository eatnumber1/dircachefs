// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Removes the LLVM release archive from the Bazel repository cache of a CI job
// (~/.cache/bazel-repo-cache) before the job saves it:
//
//   tools/bazel run //tools:drop_llvm_archive
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "tools/ci_program.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"
#include "tools/drop_llvm_archive.h"

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  return dcfs::RunCiProgram(
      [](const dcfs::CiVariables &variables, dcfs::CiHost &host) {
        // [] gives "" for a variable that is not set.
        dcfs::CiVariables values = variables;
        std::string workspace = values["BUILD_WORKSPACE_DIRECTORY"];
        std::string home = values["HOME"];
        if (workspace.empty() || home.empty()) {
          host.Err(
              "drop_llvm_archive: run with: bazel run "
              "//tools:drop_llvm_archive\n");
          return 2;
        }
        absl::StatusOr<std::string> module =
            host.ReadFile(absl::StrCat(workspace, "/MODULE.bazel"));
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
