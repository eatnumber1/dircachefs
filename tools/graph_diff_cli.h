// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The build-graph weakening command (tools/graph_diff_main.cc) without its
// flags and its process: what it does with the values the flags gave.
#ifndef DCFS_TOOLS_GRAPH_DIFF_CLI_H_
#define DCFS_TOOLS_GRAPH_DIFF_CLI_H_

#include <string>

namespace dcfs {

struct GraphDiffToolArgs {
  std::string base = {};  // the graph at the range's base
  std::string tip = {};   // and at its tip: files of `bazel query` output
};

// What the command writes and returns.
struct GraphDiffToolResult {
  int exit_code = 0;     // 0 accepted, 3 refused; 2: no verdict
  std::string out = {};  // the report, for standard output
  std::string err = {};  // the reason it could not be made, for standard error
};

inline constexpr char kGraphDiffUsage[] =
    "usage: graph_diff_tool --base=FILE --tip=FILE\n"
    "each file is `bazel query --noimplicit_deps "
    "--output=streamed_jsonproto \"filter('^//', deps(set(ROOTS)))\"`, run at "
    "the range's base and at its tip\n";

// The exit code of a run that gave no verdict.
inline constexpr int kGraphDiffNoVerdictExit = 2;

GraphDiffToolResult RunGraphDiffTool(const GraphDiffToolArgs &args);

}  // namespace dcfs

#endif  // DCFS_TOOLS_GRAPH_DIFF_CLI_H_
