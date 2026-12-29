// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// bazel run //tools/repo_shape
// Runs every check of the repository's shape over the checkout, those of
// bedrock that our projects share too, prints what is wrong and exits 1 if
// anything is, or 2 if it could not read the files. source_checks.txt says what
// the shared checks let pass.
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "checks/check_names.h"
#include "checks/exceptions.h"
#include "checks/git_files.h"
#include "checks/source_tree.h"
#include "checks/tree_checks.h"
#include "groundrules/refusal.h"
#include "tools/repo_shape/checks.h"
#include "tools/rule_tree.h"
#include "weakens/process_runner.h"

namespace {

constexpr int kRefused = 1;
constexpr int kNoVerdict = 2;

constexpr char kExceptions[] = "source_checks.txt";

// The shared rules that the file at `listing` names, which are in the runfiles.
absl::StatusOr<dcfs::SourceTree> SharedRules(const std::string &listing) {
  ASSIGN_OR_RETURN(std::string text, dcfs::ReadTextFile(listing));
  std::vector<std::string> paths =
      absl::StrSplit(text, '\n', absl::SkipEmpty());
  return dcfs::ReadSourceTree(".", paths);
}

// `tree` with the files of `shared`. A file of the checkout goes before a
// shared one of its path.
dcfs::SourceTree With(const dcfs::SourceTree &tree,
                      const dcfs::SourceTree &shared) {
  dcfs::SourceTree::Files files = tree.files();
  files.insert(shared.files().begin(), shared.files().end());
  return dcfs::SourceTree(std::move(files), tree.binaries());
}

absl::StatusOr<std::string> Problems() {
  ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());
  std::string root = environment["BUILD_WORKSPACE_DIRECTORY"];
  std::string shared_rules = environment["SHARED_RULES"];
  if (root.empty() || shared_rules.empty()) {
    return absl::StatusBuilder(absl::StatusCode::kInvalidArgument)
           << "run this with `bazel run`";
  }
  dcfs::ProcessRunner git(environment["PATH"]);
  ASSIGN_OR_RETURN(dcfs::SourceTree tree, dcfs::ReadCheckout(root, git));
  ASSIGN_OR_RETURN(dcfs::SourceTree shared, SharedRules(shared_rules));
  ASSIGN_OR_RETURN(
      std::vector<groundrules::Exception> exceptions,
      groundrules::ParseExceptions(tree.Text(kExceptions).value_or(""),
                                   groundrules::CheckNames()),
      _.SetPrepend() << kExceptions << ": ");
  dcfs::SourceTree declared = With(dcfs::WithoutNestedModules(tree), shared);
  std::string problems;
  for (const auto &results :
       {dcfs::DeclaredFileChecks(declared), dcfs::EveryFileChecks(tree)}) {
    for (const dcfs::CheckResult &check : results) {
      problems += dcfs::Report(check.refusals);
    }
  }
  problems += dcfs::Report(
      groundrules::TreeChecks(tree, shared, exceptions, /*programs=*/{}));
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
