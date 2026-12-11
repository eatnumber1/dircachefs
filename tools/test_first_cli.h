// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The test-first command (tools/test_first_main.cc) without its flags and its
// process: what it does with the values the flags gave.
#ifndef DCFS_TOOLS_TEST_FIRST_CLI_H_
#define DCFS_TOOLS_TEST_FIRST_CLI_H_

#include <string>
#include <vector>

#include "tools/test_first.h"

namespace dcfs::test_first {

struct ToolArgs {
  std::string first;
  std::string last;
  std::vector<std::string> bazel_flags;
  std::string workspace;  // the directory to work in; empty: the current one
  // The buildozer program: a name searched on PATH, or a path, which is taken
  // relative to the directory the command was started in (not `workspace`).
  std::string buildozer = "buildozer";
  // The files of //tools:test_graph and //tools:test_list that Bazel built
  // before the tool ran; relative to the directory the command was started in,
  // like `buildozer`.
  std::string test_graph;
  std::string test_list;
  // The same of the last commit, given together or not at all; without them
  // the first commit's serve for the tests of the code
  // (Options::last_test_graph).
  std::string last_test_graph;
  std::string last_test_list;
  // The gate, tools/agents/bazel_gate.py (and premerge.py beside it), which
  // runs the tool's `bazel test`; relative to the directory the command was
  // started in, like `buildozer`. A tool with none has no verdict.
  std::string bazel_gate;
  // Judge `last` alone, a commit with a `No-behaviour-change:` trailer whose
  // parent is `first` (Options::green_only): nothing runs at `first`.
  bool green_only = false;
  // With `green_only`: the tests a `Fixes-test:` trailer names, which must
  // fail at `first` (Options::fixes_test).
  std::vector<std::string> fixes_test;
  // Prints the files `first` changes that are no tests (NonTestFiles), one per
  // line, instead of checking a slice; needs neither `last` nor the files.
  bool non_test_files = false;
};

// What the command writes and returns.
struct ToolResult {
  int exit_code = 0;  // 0 accepted, 3 rejected; 2: no verdict
  std::string out;    // the report, for standard output
  std::string err;    // the reason it could not be made, for standard error
};

inline constexpr char kUsage[] =
    "usage: test_first_tool --first=REV --last=REV "
    "--test_graph=FILE --test_list=FILE --bazel_gate=FILE "
    "[--last_test_graph=FILE --last_test_list=FILE] [--green_only "
    "[--fixes_test=LABEL[,LABEL...]]] "
    "[--bazel_flag=FLAG[,FLAG...]] [--workspace=DIR] [--buildozer=PROGRAM]\n"
    "       test_first_tool --non_test_files --first=REV [--workspace=DIR]\n";

ToolResult RunTool(const ToolArgs &args, CommandRunner &runner);

}  // namespace dcfs::test_first

#endif  // DCFS_TOOLS_TEST_FIRST_CLI_H_
