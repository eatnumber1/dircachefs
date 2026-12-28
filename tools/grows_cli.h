// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The shrink-only-lists command (tools/grows_main.cc) without its flags and
// its process: what it does with the values the flags gave.
#ifndef DCFS_TOOLS_GROWS_CLI_H_
#define DCFS_TOOLS_GROWS_CLI_H_

#include <string>

#include "absl/status/status.h"
#include "weakens/command_runner.h"

namespace dcfs {

struct GrowsToolArgs {
  std::string first;
  std::string last;
  // The directory to work in; empty: the current one.
  std::string workspace = {};
};

// What the command writes and returns.
struct GrowsToolResult {
  int exit_code = 0;     // 0 accepted, 3 refused; 2: no verdict
  std::string out = {};  // the report, for standard output
  std::string err = {};  // the reason it could not be made, for standard error
};

inline constexpr char kGrowsUsage[] =
    "usage: grows_tool --first=REV --last=REV [--workspace=DIR]\n";

// The exit code of a run that gave no verdict.
inline constexpr int kNoVerdictExit = 2;

// What the command does when it cannot even read its environment: the status
// on standard error, and the exit code of no verdict (2).
int GrowsNoVerdict(const absl::Status &status);

GrowsToolResult RunGrowsTool(const GrowsToolArgs &args, CommandRunner &runner);

}  // namespace dcfs

#endif  // DCFS_TOOLS_GROWS_CLI_H_
