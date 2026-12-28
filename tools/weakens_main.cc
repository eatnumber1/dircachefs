// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of a slice's tests: that it weakens none (@bedrock//weakens, with
// tools/weakens.conf, weakens_lists.h and weakens_skips.h), and that each new
// one says why it is no proof (@bedrock//weakens:new_tests).
//
//   bazel run //tools:weakens_tool -- --first=REV --last=REV
//       [--workspace=DIR]
//
// It prints the report. The exit code is 0 for an accepted slice and 3 for a
// refused one; 2 and 1 (a flag Abseil does not know) are no verdict.
#include <fcntl.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "groundrules/refusal.h"
#include "tools/weakens_lists.h"
#include "tools/weakens_skips.h"
#include "weakens/new_tests.h"
#include "weakens/process_runner.h"
#include "weakens/weakens.h"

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

// The value of `name` in this process's own environment, read from
// /proc/self/environ rather than getenv, which the style checks refuse
// (char_pointer_string and concurrency-mt-unsafe).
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

// The exit code when the check could not be made: the reason on standard
// error, and no verdict (2).
int NoVerdict(const absl::Status &status) {
  absl::FPrintF(stderr, "weakens_tool: %s\n", status.ToString().c_str());
  return 2;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(kUsage);
  if (absl::ParseCommandLine(argc, argv).size() > 1) {
    absl::FPrintF(stderr, "%s", kUsage);
    return 2;
  }
  std::string workspace = absl::GetFlag(FLAGS_workspace);
  if (workspace.empty()) {
    absl::StatusOr<std::string> env_workspace =
        EnvValue("BUILD_WORKSPACE_DIRECTORY");
    if (!env_workspace.ok()) return NoVerdict(env_workspace.status());
    workspace = std::move(*env_workspace);
  }
  if (!workspace.empty()) {
    if (absl::Status moved = dcfs::syscalls::chdir(workspace); !moved.ok()) {
      absl::FPrintF(stderr, "weakens_tool: %s\n",
                    absl::StrCat(workspace, ": ", moved.ToString()).c_str());
      return 2;
    }
  }
  absl::StatusOr<std::string> path = EnvValue("PATH");
  if (!path.ok()) return NoVerdict(path.status());
  dcfs::ProcessRunner runner(std::move(*path));
  dcfs::ListJudge lists;
  dcfs::SkipJudge skips;
  dcfs::WeakensOptions options = {.first = absl::GetFlag(FLAGS_first),
                                  .last = absl::GetFlag(FLAGS_last),
                                  .config_path = "tools/weakens.conf",
                                  .judges = {&lists, &skips}};
  absl::StatusOr<dcfs::WeakensReport> report =
      dcfs::CheckWeakens(runner, options);
  if (!report.ok()) return NoVerdict(report.status());
  absl::StatusOr<std::vector<groundrules::Refusal>> new_tests =
      groundrules::CheckNewTests(runner, options.first, options.base,
                                 options.last);
  if (!new_tests.ok()) return NoVerdict(new_tests.status());
  absl::PrintF("%s%s", dcfs::FormatWeakensReport(*report),
               groundrules::Report(*new_tests));
  return report->Accepted() && new_tests->empty() ? 0 : dcfs::kWeakensRejected;
}
