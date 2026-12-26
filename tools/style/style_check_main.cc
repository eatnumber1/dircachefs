// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The style checks over some files or targets:
//
//   bazel run //tools:style_check -- dcfs/backing.cc //bedrock:status
//
// It runs clang-tidy on those translation units alone, with the aspect, the
// allowlists and the .clang-tidy of //tools:style_checks_test, which judges
// every translation unit and takes minutes when none is cached. A file that
// passes here passes there, but for what a part of the outputs cannot answer
// (JudgeFiles, tools/style/verdict.h).
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "tools/process_runner.h"
#include "tools/style/scoped_check.h"
#include "tools/style/verdict.h"

namespace {

using dcfs::CheckPlan;
using dcfs::Sources;
using Environment = absl::flat_hash_map<std::string, std::string>;
using dcfs::StyleLists;

// The absolute `path` without `.`, `..` and repeated slashes. By the text
// alone: a symlink is not followed.
std::string Normalized(std::string_view path) {
  std::vector<std::string_view> parts;
  for (std::string_view part : absl::StrSplit(path, '/', absl::SkipEmpty())) {
    if (part == ".") continue;
    if (part != "..") {
      parts.push_back(part);
    } else if (!parts.empty()) {
      parts.pop_back();
    }
  }
  return absl::StrCat("/", absl::StrJoin(parts, "/"));
}

// `args` as labels and paths below `workspace`; a path is one from
// `directory`, itself below the workspace.
absl::StatusOr<std::vector<std::string>> BelowWorkspace(
    std::span<const std::string> args, std::string_view workspace,
    std::string_view directory) {
  std::string root = absl::StrCat(Normalized(workspace), "/");
  std::vector<std::string> below;
  for (const std::string &arg : args) {
    if (arg.starts_with("//")) {
      below.push_back(arg);
      continue;
    }
    std::string path = Normalized(
        arg.starts_with('/') ? arg : absl::StrCat(directory, "/", arg));
    if (!path.starts_with(root)) {
      return dcfs::InvalidArgumentErrorBuilder()
             << arg << ": not below " << workspace;
    }
    below.push_back(path.substr(root.size()));
  }
  return below;
}

absl::StatusOr<StyleLists> ReadLists(std::string_view workspace) {
  auto read = [workspace](std::string_view name) {
    return dcfs::ReadFileToString(absl::StrCat(workspace, "/", name));
  };
  StyleLists lists;
  ASSIGN_OR_RETURN(lists.allowlist, read("tools/style_checks_allow.txt"));
  ASSIGN_OR_RETURN(lists.thin_allowlist,
                   read("tools/thin_syscall_twin_sites.txt"));
  ASSIGN_OR_RETURN(lists.walk_allowlist,
                   read("tools/unordered_walk_sites.txt"));
  ASSIGN_OR_RETURN(lists.tidy_config, read(".clang-tidy"));
  ASSIGN_OR_RETURN(lists.macros, read("tools/approved_macros.txt"));
  return lists;
}

// How many problems the check of `args` found, each printed.
absl::StatusOr<size_t> Check(std::span<const std::string> args) {
  ASSIGN_OR_RETURN(Environment environment, dcfs::ReadEnvironment());
  std::string workspace = environment["BUILD_WORKSPACE_DIRECTORY"];
  if (workspace.empty()) {
    return dcfs::FailedPreconditionErrorBuilder()
           << "run it with `bazel run //tools:style_check`";
  }
  ASSIGN_OR_RETURN(
      std::vector<std::string> named,
      BelowWorkspace(args, workspace, environment["BUILD_WORKING_DIRECTORY"]));
  ASSIGN_OR_RETURN(std::string python,
                   dcfs::ResolveProgram("python3", environment["PATH"]));
  std::vector<std::string> gate = dcfs::GateCommand(python, workspace);
  auto query = [&](std::string_view expression)
      -> absl::StatusOr<std::vector<std::string>> {
    std::vector<std::string> command = {"query", "--output=label",
                                        std::string(expression)};
    ASSIGN_OR_RETURN(
        std::string labels,
        dcfs::RunBazel(gate, workspace, command, dcfs::Capture::kStdout));
    return absl::StrSplit(labels, '\n', absl::SkipWhitespace());
  };
  ASSIGN_OR_RETURN(CheckPlan plan, dcfs::PlanCheck(named, workspace, query));
  RETURN_IF_ERROR(dcfs::RunBazel(gate, workspace, dcfs::BuildArguments(plan),
                                 dcfs::Capture::kNothing)
                      .status());
  std::vector<std::string> info = {"info", "bazel-bin"};
  ASSIGN_OR_RETURN(std::string bin, dcfs::RunBazel(gate, workspace, info,
                                                   dcfs::Capture::kStdout));
  Sources sources;
  for (const std::string &path : plan.scope) {
    // A generated file has no text here, and no function names either.
    absl::StatusOr<std::string> text =
        dcfs::ReadFileToString(absl::StrCat(workspace, "/", path));
    if (text.ok()) {
      sources.try_emplace(path, *std::move(text));
    }
  }
  ASSIGN_OR_RETURN(StyleLists lists, ReadLists(workspace));
  ASSIGN_OR_RETURN(
      dcfs::LintFindings found,
      dcfs::ReadLintFindings(
          dcfs::TidyOutputs(absl::StripAsciiWhitespace(bin), plan.units),
          lists.macros, sources));
  ASSIGN_OR_RETURN(std::vector<std::string> problems,
                   dcfs::JudgeFiles(found, lists, sources, plan.scope));
  for (std::string_view problem : problems) {
    absl::FPrintF(stderr, "%s\n", problem);
  }
  absl::PrintF(
      "style_check: %d translation unit(s), %d file(s) judged, %d "
      "problem(s)\n",
      plan.units.size(), plan.scope.size(), problems.size());
  return problems.size();
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  absl::StatusOr<size_t> problems = Check(args);
  if (!problems.ok()) {
    absl::FPrintF(stderr, "style_check: %s\n", problems.status().ToString());
    return 1;
  }
  return *problems == 0 ? 0 : 1;
}
