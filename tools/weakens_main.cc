// SPDX-License-Identifier: MIT
// The test-weakening check of a slice (followup F282), from a lane:
//
//   bazel run //tools:weakens_tool -- --first=REV --last=REV
//       [--workspace=DIR]
//
// Run it from the lane that holds the branch. It prints the report the merge
// record quotes; the exit code is 0 for an accepted slice and 3 for a refused
// one. 2 (usage, or the check could not be made) and 1 (a flag Abseil does
// not know) mean there is no verdict.
#include <string>
#include <string_view>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "dcfs/syscalls.h"
#include "tools/process_runner.h"
#include "tools/weakens.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units
// (absl::FindCommandLineFlag).
ABSL_FLAG(std::string, first, "", "The slice's first commit (included).");
ABSL_FLAG(std::string, last, "", "The slice's last commit.");
ABSL_FLAG(std::string, workspace, "",
          "The checkout to work in (default: $BUILD_WORKSPACE_DIRECTORY, "
          "which `bazel run` sets, else the current directory).");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr char kUsage[] =
    "usage: weakens_tool --first=REV --last=REV [--workspace=DIR]\n";

// The value of `name` in the environment `envp` (main's third argument), or "".
std::string Env(char **envp, std::string_view name) {
  for (; *envp != nullptr; ++envp) {
    std::string_view entry = *envp;
    if (absl::ConsumePrefix(&entry, name) && absl::ConsumePrefix(&entry, "=")) {
      return std::string(entry);
    }
  }
  return "";
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv, char **envp) {
  absl::SetProgramUsageMessage(kUsage);
  const std::vector<char *> rest = absl::ParseCommandLine(argc, argv);
  if (rest.size() > 1) {
    absl::FPrintF(stderr, "%s", kUsage);
    return 2;
  }
  std::string workspace = absl::GetFlag(FLAGS_workspace);
  if (workspace.empty()) {
    workspace = Env(envp, "BUILD_WORKSPACE_DIRECTORY");
  }
  if (!workspace.empty()) {
    if (absl::Status moved = dcfs::syscalls::chdir(workspace); !moved.ok()) {
      absl::FPrintF(stderr, "weakens_tool: %s\n",
                    absl::StrCat(workspace, ": ", moved.ToString()).c_str());
      return 2;
    }
  }
  dcfs::test_first::ProcessRunner runner(Env(envp, "PATH"));
  const dcfs::weakens::Options options = {
      .first = absl::GetFlag(FLAGS_first),
      .last = absl::GetFlag(FLAGS_last)};
  const absl::StatusOr<dcfs::weakens::Report> report =
      dcfs::weakens::Check(runner, options);
  if (!report.ok()) {
    absl::FPrintF(stderr, "weakens_tool: %s\n",
                  report.status().ToString().c_str());
    return 2;
  }
  absl::PrintF("%s", dcfs::weakens::FormatReport(*report));
  return report->Accepted() ? 0 : dcfs::weakens::kRejected;
}
