// SPDX-License-Identifier: MIT
#include "tools/test_first_cli.h"

#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "dcfs/syscalls.h"
#include "tools/test_first.h"

namespace dcfs::test_first {
namespace {

// The exit code of a rejected change: the contract `ToolResult::exit_code` in
// tools/test_first_cli.h states (0 accepted, 3 rejected, 2 no verdict).
constexpr int kExitRejected = 3;

}  // namespace

ToolResult RunTool(const ToolArgs &args, CommandRunner &runner) {
  if (args.first.empty() || args.last.empty() || args.test_graph.empty() ||
      args.test_list.empty()) {
    return {.exit_code = 2, .err = kUsage};
  }
  // Made absolute before the change of directory below, which would leave a
  // relative path (`bazel run` gives the runfiles one) pointing elsewhere.
  std::string buildozer = args.buildozer;
  if (absl::StrContains(buildozer, '/')) {
    absl::StatusOr<std::string> resolved = syscalls::realpath(buildozer);
    if (!resolved.ok()) {
      return {.exit_code = 2,
              .err = absl::StrCat("test_first_tool: ", buildozer, ": ",
                                  resolved.status().ToString(), "\n")};
    }
    buildozer = *std::move(resolved);
  }
  // Made absolute before the change of directory too.
  std::vector<std::string> paths = {args.test_graph, args.test_list};
  for (std::string &path : paths) {
    absl::StatusOr<std::string> resolved = syscalls::realpath(path);
    if (!resolved.ok()) {
      return {.exit_code = 2,
              .err = absl::StrCat("test_first_tool: ", path, ": ",
                                  resolved.status().ToString(), "\n")};
    }
    path = *std::move(resolved);
  }
  if (!args.workspace.empty()) {
    if (absl::Status moved = syscalls::chdir(args.workspace); !moved.ok()) {
      return {.exit_code = 2,
              .err = absl::StrCat("test_first_tool: ", args.workspace, ": ",
                                  moved.ToString(), "\n")};
    }
  }
  std::vector<std::string> texts;
  for (const std::string &path : paths) {
    const std::vector<std::string> cat = {"cat", path};
    absl::StatusOr<CommandResult> read = runner.Run(cat);
    if (!read.ok() || read->exit_code != 0) {
      return {.exit_code = 2,
              .err = absl::StrCat("test_first_tool: cannot read ", path, ": ",
                                  read.ok() ? read->output
                                            : read.status().ToString(),
                                  "\n")};
    }
    texts.push_back(std::move(read->output));
  }
  const Options options = {.first = args.first,
                           .last = args.last,
                           .bazel_flags = args.bazel_flags,
                           .buildozer = std::move(buildozer),
                           .test_graph = std::move(texts[0]),
                           .test_list = std::move(texts[1])};
  absl::StatusOr<Report> report = Check(runner, options);
  if (!report.ok()) {
    return {.exit_code = 2,
            .err = absl::StrCat("test_first_tool: ", report.status().ToString(),
                                "\n")};
  }
  return {.exit_code = report->Accepted() ? 0 : kExitRejected,
          .out = FormatReport(*report)};
}

}  // namespace dcfs::test_first
