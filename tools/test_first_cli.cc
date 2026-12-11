// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_first_cli.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "tools/test_first.h"

namespace dcfs::test_first {
namespace {

// The exit code of a rejected change: the contract `ToolResult::exit_code` in
// tools/test_first_cli.h states (0 accepted, 3 rejected, 2 no verdict).
constexpr int kExitRejected = 3;

// The gate is run as tools/agents/README.md, "bazel_gate", gives it:
// `python3 -I tools/agents/bazel_gate.py bazel ARGS`; the gate's own file says
// why `-I` (https://docs.python.org/3/using/cmdline.html#cmdoption-I: isolated
// mode puts neither the script's directory nor the user site on sys.path).
constexpr std::string_view kPython = "python3";
constexpr std::string_view kIsolated = "-I";
constexpr std::string_view kBazel = "bazel";

ToolResult NoVerdict(std::string_view why) {
  return {.exit_code = 2, .err = absl::StrCat("test_first_tool: ", why, "\n")};
}

// The absolute paths of `paths`, made before the change of directory (see
// `RunTool`), or the reason one has none.
absl::StatusOr<std::vector<std::string>> Resolved(
    const std::vector<std::string> &paths) {
  std::vector<std::string> resolved;
  for (const std::string &path : paths) {
    absl::StatusOr<std::string> real = syscalls::realpath(path);
    if (!real.ok()) {
      return InternalErrorBuilder() << path << ": " << real.status();
    }
    resolved.push_back(*std::move(real));
  }
  return resolved;
}

// The contents of each of `paths`, read with `cat` in the directory the
// runner works in.
absl::StatusOr<std::vector<std::string>> ReadAll(
    CommandRunner &runner, const std::vector<std::string> &paths) {
  std::vector<std::string> texts;
  for (const std::string &path : paths) {
    std::vector<std::string> cat = {"cat", path};
    ASSIGN_OR_RETURN(CommandResult read, runner.Run(cat));
    if (read.exit_code != 0) {
      return InternalErrorBuilder()
             << "cannot read " << path << ": " << read.output;
    }
    texts.push_back(std::move(read.output));
  }
  return texts;
}

// The files of `--non_test_files` (ToolArgs::non_test_files).
ToolResult ListNonTestFiles(const ToolArgs &args, CommandRunner &runner) {
  if (args.first.empty()) return {.exit_code = 2, .err = kUsage};
  if (!args.workspace.empty()) {
    if (absl::Status moved = syscalls::chdir(args.workspace); !moved.ok()) {
      return NoVerdict(absl::StrCat(args.workspace, ": ", moved.ToString()));
    }
  }
  absl::StatusOr<std::vector<std::string>> files =
      NonTestFiles(runner, args.first);
  if (!files.ok()) return NoVerdict(files.status().ToString());
  std::string out;
  for (const std::string &file : *files) absl::StrAppend(&out, file, "\n");
  return {.out = std::move(out)};
}

// `--fixes_test` names the red stage of a commit judged alone.
bool FixesWithoutGreen(const ToolArgs &args) {
  return !args.fixes_test.empty() && !args.green_only;
}

}  // namespace

ToolResult RunTool(const ToolArgs &args, CommandRunner &runner) {
  if (args.non_test_files) return ListNonTestFiles(args, runner);
  if (args.first.empty() || args.last.empty() || args.test_graph.empty() ||
      args.test_list.empty() || args.bazel_gate.empty() ||
      args.last_test_graph.empty() != args.last_test_list.empty() ||
      FixesWithoutGreen(args)) {
    return {.exit_code = 2, .err = kUsage};
  }
  // Made absolute before the change of directory below, which would leave a
  // relative path (`bazel run` gives the runfiles one) pointing elsewhere.
  std::string buildozer = args.buildozer;
  if (absl::StrContains(buildozer, '/')) {
    absl::StatusOr<std::string> resolved = syscalls::realpath(buildozer);
    if (!resolved.ok()) {
      return NoVerdict(
          absl::StrCat(buildozer, ": ", resolved.status().ToString()));
    }
    buildozer = *std::move(resolved);
  }
  std::vector<std::string> files = {args.test_graph, args.test_list,
                                    args.bazel_gate};
  if (!args.last_test_graph.empty()) {
    files.insert(files.end(), {args.last_test_graph, args.last_test_list});
  }
  absl::StatusOr<std::vector<std::string>> paths = Resolved(files);
  if (!paths.ok()) return NoVerdict(paths.status().ToString());
  if (!args.workspace.empty()) {
    if (absl::Status moved = syscalls::chdir(args.workspace); !moved.ok()) {
      return NoVerdict(absl::StrCat(args.workspace, ": ", moved.ToString()));
    }
  }
  absl::StatusOr<std::vector<std::string>> texts = ReadAll(runner, *paths);
  if (!texts.ok()) return NoVerdict(texts.status().ToString());
  Options options = {.first = args.first,
                     .last = args.last,
                     .bazel_flags = args.bazel_flags,
                     .bazel = {std::string(kPython), std::string(kIsolated),
                               (*paths)[2], std::string(kBazel)},
                     .buildozer = std::move(buildozer),
                     .test_graph = std::move((*texts)[0]),
                     .test_list = std::move((*texts)[1]),
                     .green_only = args.green_only,
                     .fixes_test = args.fixes_test};
  constexpr size_t kLastGraph = 3;
  if (texts->size() > kLastGraph) {
    options.last_test_graph = std::move((*texts)[kLastGraph]);
    options.last_test_list = std::move((*texts)[kLastGraph + 1]);
  }
  absl::StatusOr<Report> report = Check(runner, options);
  if (!report.ok()) return NoVerdict(report.status().ToString());
  return {.exit_code = report->Accepted() ? 0 : kExitRejected,
          .out = FormatReport(*report)};
}

}  // namespace dcfs::test_first
