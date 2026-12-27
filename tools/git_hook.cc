// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/git_hook.h"

// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

absl::StatusOr<ProgramRun> Git(std::string_view path,
                               const std::vector<std::string> &args,
                               std::optional<std::string_view> input) {
  std::vector<std::string> argv = {"git"};
  argv.insert(argv.end(), args.begin(), args.end());
  ASSIGN_OR_RETURN(std::string git, ResolveProgram("git", path));
  return RunProgram(git, argv, Capture::kStdout, {.input = input});
}

}  // namespace

absl::StatusOr<std::string> GitOutput(std::string_view path,
                                      const std::vector<std::string> &args,
                                      std::optional<std::string_view> input) {
  ASSIGN_OR_RETURN(ProgramRun run, Git(path, args, input));
  if (run.wait_status != 0) {
    return InternalErrorBuilder()
           << "git " << absl::StrJoin(args, " ") << " failed";
  }
  return run.output;
}

absl::StatusOr<bool> GitSays(std::string_view path,
                             const std::vector<std::string> &args) {
  ASSIGN_OR_RETURN(ProgramRun run, Git(path, args, std::nullopt));
  if (run.wait_status == 0) return true;
  if (WIFEXITED(run.wait_status) && WEXITSTATUS(run.wait_status) == 1) {
    return false;
  }
  return InternalErrorBuilder()
         << "git " << absl::StrJoin(args, " ") << " failed";
}

absl::StatusOr<std::string> GitCommonDirectory(std::string_view path) {
  ASSIGN_OR_RETURN(std::string directory,
                   GitOutput(path, {"rev-parse", "--path-format=absolute",
                                    "--git-common-dir"}));
  return std::string(absl::StripTrailingAsciiWhitespace(directory));
}

absl::StatusOr<bool> GuardsMain(std::string_view path) {
  ASSIGN_OR_RETURN(std::string value,
                   GitOutput(path, {"config", "--type=bool", "--default=false",
                                    "dcfs.guardMain"}));
  return value == "true\n";
}

}  // namespace dcfs
