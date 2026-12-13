// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Checks a slice of a step branch for test-first evidence (tools/test_first.h):
//
//   bazel run //tools:test_first_tool -- --first=REV --last=REV
//       --test_graph=FILE --test_list=FILE --bazel_gate=FILE
//       [--fixes_test=LABEL[,LABEL...]] [--bazel_flag=FLAG[,FLAG...]]
//       [--workspace=DIR] [--buildozer=PROGRAM]
//   bazel run //tools:test_first_tool -- --non_test_files --first=REV
//
// Run it from the lane that holds the branch (the work tree must be clean).
// It prints the report the merge record quotes; the exit code is 0 for an
// accepted slice and 3 for a rejected one. 2 (usage, or the check could not be
// made) and 1 (a flag Abseil does not know) mean there is no verdict.

#include <string>
#include <string_view>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "tools/process_runner.h"
#include "tools/test_first_cli.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units
// (absl::FindCommandLineFlag).
ABSL_FLAG(std::string, first, "",
          "The slice's first commit: only tests and their evidence, and the "
          "tests must fail there.");
ABSL_FLAG(std::string, last, "",
          "The slice's last commit: the tests must pass there.");
ABSL_FLAG(std::vector<std::string>, bazel_flag, {},
          "Flags for `bazel test`, comma-separated (the flag is not "
          "cumulative: the last occurrence wins).");
ABSL_FLAG(std::string, test_graph, "",
          "The genquery output //tools:test_graph (the rules the tests reach); "
          "`bazel run` passes it.");
ABSL_FLAG(std::string, test_list, "",
          "The genquery output //tools:test_list (the test targets); `bazel "
          "run` passes it.");
ABSL_FLAG(std::string, bazel_gate, "",
          "The gate, tools/agents/bazel_gate.py, which runs the tool's `bazel "
          "test` (with premerge.py beside it); `bazel run` passes it.");
ABSL_FLAG(std::string, workspace, "",
          "The checkout to work in (default: $BUILD_WORKSPACE_DIRECTORY, "
          "which `bazel run` sets, else the current directory).");
ABSL_FLAG(std::string, buildozer, "buildozer",
          "The buildozer program that reads the BUILD files the first commit "
          "changes: a name searched on PATH, or a path (`bazel run` passes the "
          "pinned one, //third_party/buildozer).");
ABSL_FLAG(std::vector<std::string>, fixes_test, {},
          "The existing tests a `Fixes-test:` trailer names, comma-separated; "
          "they run at --first with the tests it changes (alone, if it "
          "changes none) and each must fail there.");
ABSL_FLAG(std::vector<std::string>, tests_only_files, {},
          "The test files of --first that only commits changing no code "
          "touch, comma-separated: their tests run but need not each fail "
          "(the range needs one failing test, and every test that ran an "
          "added or changed case must fail).");
ABSL_FLAG(std::string, bazel_log, "",
          "A file to append Bazel's whole output of the run at --first to.");
ABSL_FLAG(bool, non_test_files, false,
          "Print the files --first changes that are neither tests nor their "
          "evidence, one per line, and check nothing (tools/history_gate.sh "
          "splits a commit by them).");
// NOLINTEND(misc-use-internal-linkage)

namespace {

// The value of `name` in the environment `envp` (main's third argument), or "".
std::string Env(char **envp, std::string_view name) {
  for (; *envp != nullptr; ++envp) {
    std::string_view entry = *envp;
    if (absl::ConsumePrefix(&entry, name) && absl::ConsumePrefix(&entry, "=")) {
      return std::string(entry);
    }
  }
  return "";
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv, char **envp) {
  absl::SetProgramUsageMessage(dcfs::test_first::kUsage);
  const std::vector<char *> rest = absl::ParseCommandLine(argc, argv);
  if (rest.size() > 1) {
    absl::FPrintF(stderr, "%s", dcfs::test_first::kUsage);
    return 2;
  }
  dcfs::test_first::ToolArgs args = {
      .first = absl::GetFlag(FLAGS_first),
      .last = absl::GetFlag(FLAGS_last),
      .bazel_flags = absl::GetFlag(FLAGS_bazel_flag),
      .workspace = absl::GetFlag(FLAGS_workspace),
      .buildozer = absl::GetFlag(FLAGS_buildozer),
      .test_graph = absl::GetFlag(FLAGS_test_graph),
      .test_list = absl::GetFlag(FLAGS_test_list),
      .bazel_gate = absl::GetFlag(FLAGS_bazel_gate),
      .fixes_test = absl::GetFlag(FLAGS_fixes_test),
      .tests_only_files = absl::GetFlag(FLAGS_tests_only_files),
      .bazel_log = absl::GetFlag(FLAGS_bazel_log),
      .non_test_files = absl::GetFlag(FLAGS_non_test_files)};
  if (args.workspace.empty()) {
    args.workspace = Env(envp, "BUILD_WORKSPACE_DIRECTORY");
  }
  dcfs::test_first::ProcessRunner runner(Env(envp, "PATH"));
  const dcfs::test_first::ToolResult result =
      dcfs::test_first::RunTool(args, runner);
  absl::PrintF("%s", result.out);
  absl::FPrintF(stderr, "%s", result.err);
  return result.exit_code;
}
