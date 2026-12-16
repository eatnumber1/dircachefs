// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/gated_files_cli.h"

#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/syscalls.h"
#include "tools/command_runner.h"
#include "tools/gated_files.h"

namespace dcfs {

namespace {

// The exit code of a refused range: the contract tools/gated_files_main.cc
// states (0 accepted, 3 refused, 2 no verdict), and
// `GatedFilesToolResult::exit_code` repeats it.
constexpr int kExitRefused = 3;

}  // namespace

GatedFilesToolResult RunGatedFilesTool(const GatedFilesToolArgs &args,
                                       command::CommandRunner &runner) {
  if (args.first.empty() || args.last.empty()) {
    return {.exit_code = 2, .err = kGatedFilesUsage};
  }
  if (!args.workspace.empty()) {
    if (absl::Status moved = syscalls::chdir(args.workspace); !moved.ok()) {
      return {.exit_code = 2,
              .err = absl::StrCat("gated_files_tool: ", args.workspace, ": ",
                                  moved.ToString(), "\n")};
    }
  }
  absl::StatusOr<GatedFilesReport> report =
      CheckGatedFilesRange(runner, {.first = args.first, .last = args.last});
  if (!report.ok()) {
    return {.exit_code = 2,
            .err = absl::StrCat(
                "gated_files_tool: ", report.status().ToString(), "\n")};
  }
  return {.exit_code = report->Accepted() ? 0 : kExitRefused,
          .out = FormatGatedFilesReport(*report)};
}

}  // namespace dcfs
