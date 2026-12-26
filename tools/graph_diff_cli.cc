// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/graph_diff_cli.h"

#include <fcntl.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/graph_diff.h"

namespace dcfs {
namespace {

absl::StatusOr<TestGraph> ReadGraph(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(std::string text, ReadAll(fd));
  return ParseTestGraph(text);
}

GraphDiffToolResult NoVerdict(std::string_view why) {
  return {.exit_code = kGraphDiffNoVerdictExit,
          .err = absl::StrCat("graph_diff_tool: ", why, "\n")};
}

}  // namespace

GraphDiffToolResult RunGraphDiffTool(const GraphDiffToolArgs &args) {
  if (args.base.empty() || args.tip.empty()) {
    return {.exit_code = kGraphDiffNoVerdictExit, .err = kGraphDiffUsage};
  }
  absl::StatusOr<TestGraph> base = ReadGraph(args.base);
  if (!base.ok()) {
    return NoVerdict(absl::StrCat(args.base, ": ", base.status()));
  }
  absl::StatusOr<TestGraph> tip = ReadGraph(args.tip);
  if (!tip.ok()) {
    return NoVerdict(absl::StrCat(args.tip, ": ", tip.status()));
  }
  GraphDiffReport report = CompareTestGraphs(*base, *tip);
  return {.exit_code = report.Accepted() ? 0 : kGraphDiffRejected,
          .out = FormatGraphDiffReport(report)};
}

}  // namespace dcfs
