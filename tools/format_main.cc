// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Formats the C and C++ files of the checkout with the pinned clang-format, and
// its Bazel files with the pinned buildifier:
//
//   bazel run //tools:format [-- --all | --check] [-- --root=DIR]
//
// It rewrites the files that differ from main (ChangedFilesToFormat in
// tools/format.h), or every one with --all: 1,155 files took over two minutes
// on a machine with a load of 45, where four lanes did so at once (2026-12-24).
// --check looks at every file and changes nothing. The exit code is 1 when
// --check finds a file that would change, and 2 on an error.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "tools/format.h"
#include "weakens/process_runner.h"

namespace {

constexpr int kUnformatted = 1;
constexpr int kError = 2;

struct Arguments {
  bool check = false;
  bool all = false;
  std::string root;
  dcfs::Formatters formatters;
};

absl::StatusOr<Arguments> Parse(const std::vector<std::string_view> &args,
                                std::string_view workspace) {
  Arguments parsed = {.check = false,
                      .all = false,
                      .root = std::string(workspace),
                      .formatters = {}};
  for (std::string_view arg : args) {
    if (arg == "--check") {
      parsed.check = true;
    } else if (arg == "--all") {
      parsed.all = true;
    } else if (absl::ConsumePrefix(&arg, "--root=")) {
      parsed.root = arg;
    } else if (absl::ConsumePrefix(&arg, "--clang-format=")) {
      parsed.formatters.clang_format = arg;
    } else if (absl::ConsumePrefix(&arg, "--style=")) {
      parsed.formatters.style = arg;
    } else if (absl::ConsumePrefix(&arg, "--buildifier=")) {
      parsed.formatters.buildifier = arg;
    } else {
      return dcfs::InvalidArgumentErrorBuilder() << "no such option: " << arg;
    }
  }
  if (parsed.root.empty() || parsed.formatters.clang_format.empty() ||
      parsed.formatters.style.empty() || parsed.formatters.buildifier.empty()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: tools/bazel run //tools:format [-- --all | --check]";
  }
  return parsed;
}

absl::StatusOr<int> Run(const std::vector<std::string_view> &args) {
  ASSIGN_OR_RETURN((absl::flat_hash_map<std::string, std::string> environment),
                   dcfs::ReadEnvironment());
  ASSIGN_OR_RETURN(Arguments arguments,
                   Parse(args, environment["BUILD_WORKSPACE_DIRECTORY"]));
  dcfs::ProcessRunner runner(environment["PATH"]);
  if (arguments.check) {
    ASSIGN_OR_RETURN(std::vector<std::string> files,
                     dcfs::TrackedFilesToFormat(runner, arguments.root));
    ASSIGN_OR_RETURN(
        dcfs::FormatVerdict verdict,
        dcfs::CheckFormat(runner, arguments.formatters, arguments.root, files));
    absl::FPrintF(stderr, "%s", verdict.output);
    absl::PrintF("%d of %d files need formatting\n", verdict.unformatted.size(),
                 files.size());
    return verdict.unformatted.empty() ? 0 : kUnformatted;
  }
  ASSIGN_OR_RETURN(std::vector<std::string> files,
                   arguments.all
                       ? dcfs::TrackedFilesToFormat(runner, arguments.root)
                       : dcfs::ChangedFilesToFormat(runner, arguments.root));
  absl::PrintF("format: %d files\n", files.size());
  RETURN_IF_ERROR(
      dcfs::Format(runner, arguments.formatters, arguments.root, files));
  return 0;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  absl::StatusOr<int> exit_code = Run({argv_span.begin() + 1, argv_span.end()});
  if (!exit_code.ok()) {
    absl::FPrintF(stderr, "format: %s\n", exit_code.status().ToString());
    return kError;
  }
  return *exit_code;
}
