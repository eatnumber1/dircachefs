// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/bazel run //tools/agents:install
// Installs the guard in the main checkout of the checkout it is run in. Its
// arguments are the guard and the list of the guard's sources, as labels.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/agents/agent_checkout.h"
#include "tools/agents/installed_guard.h"

namespace dcfs {
namespace {

absl::StatusOr<std::string> Install(std::string_view program,
                                    std::string_view labels) {
  ASSIGN_OR_RETURN(auto environment, ReadEnvironment());
  const std::string &workspace = environment["BUILD_WORKSPACE_DIRECTORY"];
  if (workspace.empty()) {
    return FailedPreconditionErrorBuilder()
           << "run this with `tools/bazel run`";
  }
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(program));
  ASSIGN_OR_RETURN(std::string sources, ReadFileToString(labels));
  std::vector<std::string> paths;
  for (std::string_view label :
       absl::StrSplit(sources, '\n', absl::SkipEmpty())) {
    // The label `//PACKAGE:NAME` is the file PACKAGE/NAME.
    label.remove_prefix(2);
    paths.push_back(absl::StrReplaceAll(label, {{":", "/"}}));
  }
  ASSIGN_OR_RETURN(std::string manifest, ManifestOf(workspace, paths));
  std::string main = CheckoutOf(workspace).main;
  RETURN_IF_ERROR(InstallGuard(main, text, manifest));
  return main;
}

}  // namespace
}  // namespace dcfs

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  constexpr size_t kArguments = 3;  // its name is the first
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() != kArguments) {
    absl::FPrintF(stderr, "usage: install GUARD SOURCES\n");
    return 1;
  }
  absl::StatusOr<std::string> main = dcfs::Install(args[1], args[2]);
  if (!main.ok()) {
    absl::FPrintF(stderr, "install: %s\n", main.status().ToString());
    return 1;
  }
  absl::PrintF("installed %s/%s/%s\n", *main, dcfs::kGuardDirectory,
               dcfs::kGuardName);
  return 0;
}
