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
  // The gate, tools/agents/bazel_gate.py (and premerge.py beside it), which
  // runs the tool's `bazel test`; relative to the directory the command was
  // started in, like `buildozer`. A tool with none has no verdict.
  std::string bazel_gate;
  // The tests a `Fixes-test:` trailer names, which must fail at `first`
  // (Options::fixes_test).
  std::vector<std::string> fixes_test;
  // The test files only tests-only commits change (Options::tests_only_files).
  std::vector<std::string> tests_only_files;
  // The tests-only files whose red does not count in this question.
  std::vector<std::string> uncounted_files;
  // The files the question judges (Options::required_files).
  bool question_mode = false;
  std::vector<std::string> required_files;
  // The trees `--non_test_files` and `--file_sides` judge the guest scripts by
  // (empty: the commit and its parent): the range's TIP, and BASE.
  std::string tip;
  std::string base;
  // A file Bazel's whole output of the first run is appended to, so that a
  // refusal can be read (the history gate keeps it); empty: not kept.
  std::string bazel_log;
  // Prints the files `first` changes that are no tests (NonTestFiles), one per
  // line, instead of checking a slice; needs neither `last` nor the files.
  bool non_test_files = false;
  // Prints each file `first` changes with its side (FileSides), `SIDE<TAB>PATH`
  // per line, for a refusal to show why a commit is code.
  bool file_sides = false;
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
    "[--fixes_test=LABEL[,LABEL...]] [--tests_only_files=PATH[,PATH...]] "
    "[--uncounted_files=PATH[,PATH...]] "
    "[--question_mode] [--required_files=PATH[,PATH...]] "
    "[--bazel_log=FILE] "
    "[--bazel_flag=FLAG[,FLAG...]] [--workspace=DIR] [--buildozer=PROGRAM]\n"
    "       test_first_tool --non_test_files --first=REV [--tip=REV] "
    "[--base=REV] "
    "[--workspace=DIR]\n"
    "       test_first_tool --file_sides --first=REV [--tip=REV] [--base=REV] "
    "[--workspace=DIR]\n";

ToolResult RunTool(const ToolArgs &args, CommandRunner &runner);

}  // namespace dcfs::test_first

#endif  // DCFS_TOOLS_TEST_FIRST_CLI_H_
