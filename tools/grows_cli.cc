// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/grows_cli.h"

#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/syscalls.h"
#include "tools/grows.h"
#include "weakens/command_runner.h"

namespace dcfs {

int GrowsNoVerdict(const absl::Status &status) {
  absl::FPrintF(stderr, "grows_tool: %s\n", status.ToString().c_str());
  return kNoVerdictExit;
}

GrowsToolResult RunGrowsTool(const GrowsToolArgs &args, CommandRunner &runner) {
  if (args.first.empty() || args.last.empty()) {
    return {.exit_code = kNoVerdictExit, .err = kGrowsUsage};
  }
  if (!args.workspace.empty()) {
    if (absl::Status moved = syscalls::chdir(args.workspace); !moved.ok()) {
      return {.exit_code = kNoVerdictExit,
              .err = absl::StrCat("grows_tool: ", args.workspace, ": ",
                                  moved.ToString(), "\n")};
    }
  }
  absl::StatusOr<GrowsReport> report =
      CheckGrows(runner, {.first = args.first, .last = args.last});
  if (!report.ok()) {
    return {
        .exit_code = kNoVerdictExit,
        .err = absl::StrCat("grows_tool: ", report.status().ToString(), "\n")};
  }
  return {.exit_code = report->Accepted() ? 0 : kGrowsRefused,
          .out = FormatGrowsReport(*report)};
}

}  // namespace dcfs
