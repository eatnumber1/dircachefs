// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// bazel run //tools/repo_shape
// Runs every check of the repository's shape over the checkout, prints what is
// wrong and exits 1 if anything is, or 2 if it could not read the files.
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "groundrules/refusal.h"
#include "tools/repo_shape/checks.h"
#include "tools/repo_shape/git_files.h"
#include "tools/repo_shape/source_tree.h"

namespace {

constexpr int kRefused = 1;
constexpr int kNoVerdict = 2;

absl::StatusOr<std::string> Problems() {
  ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());
  const std::string &root = environment["BUILD_WORKSPACE_DIRECTORY"];
  if (root.empty()) {
    return absl::StatusBuilder(absl::StatusCode::kInvalidArgument)
           << "run this with `bazel run`";
  }
  ASSIGN_OR_RETURN(dcfs::SourceTree tree, dcfs::ReadCheckout(root));
  std::string problems;
  for (const auto &results :
       {dcfs::DeclaredFileChecks(dcfs::WithoutNestedModules(tree)),
        dcfs::EveryFileChecks(tree)}) {
    for (const dcfs::CheckResult &check : results) {
      problems += dcfs::Report(check.refusals);
    }
  }
  return problems;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  absl::StatusOr<std::string> problems = Problems();
  if (!problems.ok()) {
    absl::FPrintF(stderr, "repo_shape: %s\n", problems.status().ToString());
    return kNoVerdict;
  }
  absl::PrintF("%s", *problems);
  return problems->empty() ? 0 : kRefused;
}
