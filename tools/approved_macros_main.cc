// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// `bazel run //tools:approved_macros -- --write` writes the options of
// .clang-tidy that tools/approved_macros.txt determines.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/approved_macros.h"

namespace {

absl::Status Run(const std::vector<std::string_view> &args) {
  absl::flat_hash_map<std::string, std::string> environment;
  ASSIGN_OR_RETURN(environment, dcfs::ReadEnvironment());
  const std::string &root = environment["BUILD_WORKSPACE_DIRECTORY"];
  if (root.empty() || args.size() != 1 || args.front() != "--write") {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: tools/bazel run //tools:approved_macros -- --write";
  }
  ASSIGN_OR_RETURN(std::string list, dcfs::ReadFileToString(absl::StrCat(
                                         root, "/tools/approved_macros.txt")));
  ASSIGN_OR_RETURN(std::vector<dcfs::ApprovedMacro> macros,
                   dcfs::ParseApprovedMacros(list));
  std::string path = absl::StrCat(root, "/.clang-tidy");
  ASSIGN_OR_RETURN(std::string config, dcfs::ReadFileToString(path));
  return dcfs::WriteStringToFile(path, dcfs::WithMacroOptions(macros, config));
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  absl::Status status = Run({argv_span.begin() + 1, argv_span.end()});
  if (!status.ok()) {
    absl::FPrintF(stderr, "approved_macros: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
