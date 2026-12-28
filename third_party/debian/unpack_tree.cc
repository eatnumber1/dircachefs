// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/unpack_tree.h"

#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

// Runs argv[0] of the system's directories, with this process's output.
absl::Status RunTool(const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(std::string program,
                   ResolveProgram(argv.front(), "/usr/bin:/bin"));
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(program, argv, Capture::kNothing));
  if (run.wait_status == 0) return absl::OkStatus();
  return InternalErrorBuilder() << absl::StrJoin(argv, " ") << " failed";
}

}  // namespace

absl::Status UnpackTree(const std::string &root,
                        std::span<const std::string> tars,
                        std::span<const std::string> excludes) {
  RETURN_IF_ERROR(RunTool({"mkdir", "-p", root}));
  std::vector<std::string> command = {
      "tar",        "-C", root, "--no-same-owner", "--no-same-permissions",
      "--anchored",
  };
  for (const std::string &exclude : excludes) {
    // The names in a data tar begin with "./".
    command.push_back(absl::StrCat("--exclude=./", exclude));
  }
  command.emplace_back("-xf");
  for (const std::string &tar : tars) {
    command.push_back(tar);
    RETURN_IF_ERROR(RunTool(command));
    command.pop_back();
  }
  return RunTool({"chmod", "-R", "u+rwX", root});
}

}  // namespace dcfs
