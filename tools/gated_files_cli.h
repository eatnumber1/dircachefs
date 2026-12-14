// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The coverage-baseline command (tools/gated_files_main.cc) without its flags
// and its process: what it does with the values the flags gave.
#ifndef DCFS_TOOLS_GATED_FILES_CLI_H_
#define DCFS_TOOLS_GATED_FILES_CLI_H_

#include <string>

#include "tools/command_runner.h"

namespace dcfs::gated_files {

struct ToolArgs {
  std::string first;
  std::string last;
  std::string workspace;  // the directory to work in; empty: the current one
};

// What the command writes and returns.
struct ToolResult {
  int exit_code = 0;  // 0 accepted, 3 refused; 2: no verdict
  std::string out;    // the report, for standard output
  std::string err;    // the reason it could not be made, for standard error
};

inline constexpr char kUsage[] =
    "usage: gated_files_tool --first=REV --last=REV [--workspace=DIR]\n";

ToolResult RunTool(const ToolArgs &args, command::CommandRunner &runner);

}  // namespace dcfs::gated_files

#endif  // DCFS_TOOLS_GATED_FILES_CLI_H_
