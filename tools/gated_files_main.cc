// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Checks the coverage baseline over a range of commits (tools/gated_files.h;
// the gated-file list is gone, russ 2026-12-13):
//
//   bazel run //tools:gated_files_tool -- --first=REV --last=REV
//       [--workspace=DIR]
//
// Run it from the lane that holds the branch. It prints the report the merge
// record quotes; the exit code is 0 for an accepted range and 3 for a refused
// one. 2 (usage, or the check could not be made) and 1 (a flag Abseil does
// not know) mean there is no verdict.
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/strings/str_format.h"
#include "tools/base/environment.h"
#include "tools/gated_files_cli.h"
#include "tools/process_runner.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units
// (absl::FindCommandLineFlag).
ABSL_FLAG(std::string, first, "", "The range's first commit (included).");
ABSL_FLAG(std::string, last, "", "The range's last commit.");
ABSL_FLAG(std::string, workspace, "",
          "The checkout to work in (default: $BUILD_WORKSPACE_DIRECTORY, "
          "which `bazel run` sets, else the current directory).");
// NOLINTEND(misc-use-internal-linkage)

namespace {

// The value of `name` in `environment`, or "".
std::string Env(
    const absl::flat_hash_map<std::string, std::string> &environment,
    const std::string &name) {
  auto found = environment.find(name);
  return found == environment.end() ? "" : found->second;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(dcfs::kGatedFilesUsage);
  const std::vector<char *> rest = absl::ParseCommandLine(argc, argv);
  if (rest.size() > 1) {
    absl::FPrintF(stderr, "%s", dcfs::kGatedFilesUsage);
    return 2;
  }
  dcfs::GatedFilesToolArgs args = {.first = absl::GetFlag(FLAGS_first),
                                   .last = absl::GetFlag(FLAGS_last),
                                   .workspace = absl::GetFlag(FLAGS_workspace)};
  // This process's environment; empty when it cannot be read.
  absl::flat_hash_map<std::string, std::string> environment;
  if (auto read = dcfs::ReadEnvironment(); read.ok()) {
    environment = *std::move(read);
  }
  if (args.workspace.empty()) {
    args.workspace = Env(environment, "BUILD_WORKSPACE_DIRECTORY");
  }
  dcfs::ProcessRunner runner(Env(environment, "PATH"));
  const dcfs::GatedFilesToolResult result =
      dcfs::RunGatedFilesTool(args, runner);
  absl::PrintF("%s", result.out);
  absl::FPrintF(stderr, "%s", result.err);
  return result.exit_code;
}
