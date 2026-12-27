// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Checks that no list that only shrinks grows without a `Grows:` trailer,
// over a range of commits (tools/grows.h):
//
//   bazel run //tools:grows_tool -- --first=REV --last=REV [--workspace=DIR]
//
// Run it from the lane that holds the branch. It prints the report the merge
// record quotes; the exit code is 0 for an accepted range and 3 for a refused
// one. 2 (usage, or the check could not be made) and 1 (a flag Abseil does
// not know) mean there is no verdict.
#include <fcntl.h>

#include <string>
#include <string_view>
#include <utility>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/grows_cli.h"
#include "weakens/process_runner.h"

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

// The value of `name` in this process's own environment, read from
// /proc/self/environ rather than getenv, which the style checks refuse (as
// tools/weakens_main.cc does).
absl::StatusOr<std::string> EnvValue(std::string_view name) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open("/proc/self/environ", O_RDONLY));
  ASSIGN_OR_RETURN(std::string text, dcfs::ReadAll(fd));
  for (std::string_view entry : absl::StrSplit(text, '\0', absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&entry, name) && absl::ConsumePrefix(&entry, "=")) {
      return std::string(entry);
    }
  }
  return std::string();
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(dcfs::kGrowsUsage);
  if (absl::ParseCommandLine(argc, argv).size() > 1) {
    absl::FPrintF(stderr, "%s", dcfs::kGrowsUsage);
    return 2;
  }
  dcfs::GrowsToolArgs args = {.first = absl::GetFlag(FLAGS_first),
                              .last = absl::GetFlag(FLAGS_last),
                              .workspace = absl::GetFlag(FLAGS_workspace)};
  if (args.workspace.empty()) {
    absl::StatusOr<std::string> workspace =
        EnvValue("BUILD_WORKSPACE_DIRECTORY");
    if (!workspace.ok()) return dcfs::GrowsNoVerdict(workspace.status());
    args.workspace = std::move(*workspace);
  }
  absl::StatusOr<std::string> path = EnvValue("PATH");
  if (!path.ok()) return dcfs::GrowsNoVerdict(path.status());
  dcfs::ProcessRunner runner(std::move(*path));
  dcfs::GrowsToolResult result = dcfs::RunGrowsTool(args, runner);
  absl::PrintF("%s", result.out);
  absl::FPrintF(stderr, "%s", result.err);
  return result.exit_code;
}
