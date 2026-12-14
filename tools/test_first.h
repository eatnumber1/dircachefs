// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The test-first check (plan step 25.52): a slice's first commit changes only
// tests, with which the failing capture and the change's own row may ride, and
// the tests that commit adds or changes fail there. That they pass at the
// slice's last commit is the history gate's AFTER run of the whole tree
// (tools/history_gate.sh). The logic only; the git and Bazel processes are run
// by a CommandRunner, so the unit tests script them.
#ifndef DCFS_TOOLS_TEST_FIRST_H_
#define DCFS_TOOLS_TEST_FIRST_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs::test_first {

struct CommandResult {
  int exit_code = 0;
  std::string output;  // standard output and standard error together
};

// Runs `argv` (a program found on PATH, then its arguments) to the end. A
// non-zero exit code is a result; an error Status means the program could not
// be run.
class CommandRunner {
 public:
  // Copyable and movable: the fakes of test_first_test.cc are values.
  CommandRunner() = default;
  CommandRunner(const CommandRunner &) = default;
  CommandRunner &operator=(const CommandRunner &) = default;
  CommandRunner(CommandRunner &&) = default;
  CommandRunner &operator=(CommandRunner &&) = default;
  virtual ~CommandRunner() = default;
  virtual absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) = 0;
};

// Whether `path` is a test file: a test source (`*_test.{cc,py,sh,bzl}`, a
// guest test's own script, a model checker's known-bug or limitation spec), its
// data (testdata/, the expected-outcome lists and budgets the QEMU tests read,
// the clang-query and clang-tidy fixtures of tools/style_matchers/) or its
// Bazel target. Everything else is code, including the helpers and harness
// under test/ and testonly/ (russ, 2026-12-13: "I thought we were a TDD
// project. What have you been doing if not tests first?"). The one list of what
// counts is in test_first.cc; a guest script is taken for a test here, and a
// helper when another script names it (FileSides, NonTestFiles). A first commit
// may also carry evidence, which is no test file (test_first.cc, IsEvidence).
bool IsTestFile(std::string_view path);

// Whether `path` is in the test area: a test file, or anything else under
// test/ or a testonly/ directory (the helpers and harness, which are code for
// the history gate's BEFORE stage).
bool IsTestArea(std::string_view path);

// The files the weakens check reads for a deleted case or a changed expected
// value: the set IsTestFile named before the gate split test code from harness,
// unchanged (a MODULE.bazel or lock bump is no expectation).
bool IsWeakensTestFile(std::string_view path);

// The failing tests named in the output of `bazel test --test_output=errors`:
// Google Test cases, unittest cases and Bazel's own summary lines (a target
// that failed, timed out or did not build), each once, in output order.
std::vector<std::string> ParseFailures(std::string_view output);

// The targets that passed, named by Bazel's summary lines (cached or not).
std::vector<std::string> ParsePassed(std::string_view output);

// A statement of a BUILD file that calls a rule or a macro, as buildozer's
// print commands give it. buildozer reads the file as syntax, not as Bazel
// loads it: a macro call is one rule of the macro's kind, with no generated
// rules, and the package need not load. A call whose name is no string literal
// is none (UnnamedCall).
struct BuildRule {
  std::string kind;  // the function called
  std::string name;
  std::string text;        // the statement and its comments (`print rule`)
  std::string visibility;  // as printed (`[//a:__pkg__]`); empty if not set
  bool testonly = false;
  int startline = 0;  // where the statement starts and ends in the file
  int endline = 0;
  std::vector<std::string> attributes;  // the names the statement sets
  // For a filegroup only: its srcs when a plain list (`print srcs`), and each
  // other attribute as `name = value` lines.
  std::optional<std::vector<std::string>> srcs;
  std::string other_attributes;
  // For a new filegroup that is not testonly: what depends on it and is
  // neither a test nor testonly, as `Check` asks Bazel; unset when not asked.
  // A new filegroup only tests use (none) may be added by a tests-only commit.
  std::optional<std::vector<std::string>> non_test_users;
};

// The rules of the BUILD file of `package` ("" for the root's) in the tree
// checked out, read with the `buildozer` program's print commands. An error
// Status is a file buildozer cannot read or parse.
absl::StatusOr<std::vector<BuildRule>> ReadBuildFile(
    CommandRunner &runner, const std::string &buildozer,
    std::string_view package);

// A call of a BUILD file that buildozer lists among its calls (`print kind
// startline endline`) but that is no BuildRule: its name is no string literal,
// as in a list comprehension (`name = "t_%s" % case`) or a `for` block, so
// `print label` prints nothing for it; or buildozer labels it by its package
// alone (`//p` for a rule named after package p, or the implicit name it gives
// the one unnamed call of a file). Which rules it makes buildozer cannot
// tell: when a first commit changes code of the file outside its named rules,
// `Check` reads them from Bazel's evaluation of the file (`bazel query`).
struct UnnamedCall {
  std::string kind;
  int startline = 0;
  int endline = 0;
};

// The calls of the BUILD file of `package` that are none of `rules` (the
// file's, as ReadBuildFile reads them) and may make rules: `package`,
// `exports_files`, `glob` and `select` make none. An error Status is a file
// buildozer cannot read, or a line of its listing that cannot be read.
absl::StatusOr<std::vector<UnnamedCall>> ReadUnnamedCalls(
    CommandRunner &runner, const std::string &buildozer,
    std::string_view package, std::span<const BuildRule> rules);

// Why the build file's rules before and after a commit may not change in a
// tests-only commit: a rule that is new, changed or removed and is neither a
// *_test, a test_suite nor testonly, and any rule whose visibility changed. A
// filegroup may gain or lose test files in its srcs (as `is_test` says;
// IsTestFile by default), and a new one whose `non_test_users` is empty is test
// data. `package` qualifies the rule names in the reasons.
std::vector<std::string> BuildRuleViolations(
    std::span<const BuildRule> before, std::span<const BuildRule> after,
    std::string_view package = "",
    absl::FunctionRef<bool(std::string_view)> is_test = IsTestFile);

struct Options {
  std::string first;  // the slice's first commit (any revision git resolves)
  std::string last;   // the slice's last commit
  std::vector<std::string> bazel_flags;  // added to `bazel test`
  // The command that runs Bazel: the program and the arguments before `test`
  // (and before `query`, for a BUILD file whose calls buildozer cannot name).
  // The tool's is the gate (`python3 -I bazel_gate.py bazel`), so that the
  // host-wide admission covers its `bazel test` (tools/agents/README.md,
  // "bazel_gate"). No default, as plain `bazel` would be the ungated client;
  // `Check` refuses an empty one (no verdict).
  std::vector<std::string> bazel;
  // The buildozer program (a name searched on PATH, or a path) that reads the
  // BUILD files of the packages the first commit changes.
  std::string buildozer = "buildozer";
  // The tests of the repository, as Bazel built them before the tool ran
  // (//tools:test_graph and //tools:test_list; tools/test_graph.h).
  std::string test_graph;
  std::string test_list;
  // The existing tests a `Fixes-test:` trailer of the range names: they run
  // with the slice's own at `first`, and each must fail there (a name that is
  // no test, or is a test of the slice's own, is refused). With no test file
  // in `first` they are the only tests run.
  std::vector<std::string> fixes_test;
  // The test files of the slice that only commits changing no code touch
  // (tests-only commits): their targets run with the rest but are not each
  // required to fail; a file also changed by a code commit is not listed.
  std::vector<std::string> tests_only_files;
  // Of the tests-only files, those a product commit's tests are (the harness
  // question runs them): a target that reads only these and is red there does
  // not count as the question's red; the product question must show it.
  std::vector<std::string> uncounted_files;
  // The question mode of the history gate: the first commit is the tip's tree
  // with one kind of the range's code put back as BASE has it. `required_files`
  // are the files the question judges (the tests, their data and BUILD files
  // the range adds or changes; none, for a range that only fixes named tests):
  // the other files that differ from BASE are at the tip and no concern of the
  // check; a target that cannot build there, or whose package does not load,
  // is red for want of the code put back (counted only if it holds a case the
  // range adds or changes, or is a test the range adds). Not in question mode:
  // the check of a slice of tests (tests-first by hand).
  bool question_mode = false;
  std::vector<std::string> required_files;
};

enum class Outcome { kNotRun, kPassed, kTestsFailed, kBuildFailed };

// What `bazel test` did at one commit.
struct Stage {
  std::string commit;
  Outcome outcome = Outcome::kNotRun;
  std::vector<std::string> failing;
  std::vector<std::string> passed;  // targets that passed (a mixed run)
  std::vector<std::string> failed;  // targets whose tests ran and failed
  // Targets Bazel's summary says failed to build, and those that timed out or
  // had no status: each judged by its own line, whatever the others did.
  std::vector<std::string> failed_to_build;
  std::vector<std::string> unfinished;
  // Targets a run that exited 0 did not list while a tag filter was set: not
  // run (excluded by the filter), never named passed.
  std::vector<std::string> excluded;
  // Targets Bazel skipped as incompatible with the configuration (see
  // ParseIncompatible in test_first.cc): neither passed nor failed.
  std::vector<std::string> skipped;
  std::vector<std::string> errors;  // the first of Bazel's ERROR: lines
  std::string output;               // all of Bazel's output of the run(s)
};

struct Report {
  std::vector<std::string> reasons;  // why the slice is rejected
  std::string first;                 // full commit ids
  std::string last;
  // The tests that own the first commit's test files.
  std::vector<std::string> targets;
  // The targets the first stage ran: the history gate has each run again at
  // the tip and requires it to pass there.
  std::vector<std::string> ran;
  Stage at_first;
  // How each own target that ran is red at the first commit: by a case that
  // failed, or only by the build (summary line FAILED TO BUILD and an error
  // that names its own files), which proves less: any name BASE lacks does it.
  std::vector<std::string> red_by_case;
  std::vector<std::string> red_by_build;
  // Targets that could not build and hold no case of the range: red, but not
  // counted, they do not satisfy the question.
  std::vector<std::string> red_uncounted;
  // Targets that failed while their test.xml shows every case passing (a step
  // after the cases, such as a trace check, failed): on a question's tree that
  // is for want of the code put back, so they are red by case, with the first
  // line of their output that says why, when there is one.
  std::vector<std::string> red_outside_cases;
  // The changed cases a question saw red, and those that failed in no target
  // of it: the history gate judges them across questions (a case must be red in
  // some question).
  std::vector<std::string> cases_red;
  std::vector<std::string> cases_not_failed;
  absl::btree_map<std::string, std::string> outside_line;
  // Why each of them does not count ("it holds no case of the range", "it is
  // red through the error of a dependency").
  absl::btree_map<std::string, std::string> uncounted_why;
  // Targets that passed having run a case the range adds or changes (or are a
  // test the range adds): a question does not refuse them, the history gate
  // does when no question made them red.
  std::vector<std::string> passed_with_cases;
  // The first error of the build, and the line that says why each target did
  // not build.
  std::string first_error;
  absl::btree_map<std::string, std::string> build_errors;
  // The question could not judge anything: no target owns a file it asks about,
  // none holds a case the range adds, or a package does not load.
  bool judged_nothing = false;
  // Targets that failed, when the cases the slice changes are known and none of
  // them failed: red, but not by anything the range changed.
  std::vector<std::string> red_in_unchanged_cases;

  bool Accepted() const { return reasons.empty(); }
};

// Bazel 9.2.0's exit code TESTS_FAILED, as its ExitCode enum gives it. Read
// from the local install (docs/plan/notes/magic-numbers-2026-10-23.md, "Exit
// codes and mask sources").
inline constexpr int kBazelTestsFailed = 3;
// git's exit code for a fatal error, such as `git show` of a path that is not
// in the revision: measured on git 2.43.0 (the same note).
inline constexpr int kGitFatal = 128;
// The width of the commit ids a report prints: chosen, 12 hex digits.
inline constexpr std::size_t kShortIdLength = 12;

// The files `commit` changes that are neither test files (IsTestFile) nor the
// evidence a tests-only commit may carry (test_first.cc, IsEvidence), in the
// order git lists them: what tools/history_gate.sh keeps out of the tests-only
// half when it splits a commit. Runs only git and needs no clean work tree.
absl::StatusOr<std::vector<std::string>> NonTestFiles(
    CommandRunner &runner, const std::string &commit,
    const std::string &tip = "", const std::string &base = "");

// The side each file `commit` changes is on, for a refusal to show: "product
// code", "harness code" (code under test/ or a testonly/ directory,
// formal/*.bzl and formal/trace_validate.sh: helpers, runners, macros), "test
// source", "test data", "build file", "evidence" or "docs" (the gate treats
// *.md and docs/ as no behaviour). The side of a test file is IsTestFile's, a
// guest script that no test names (and only tests' scripts source) excepted (it
// is code). `tip` and `base` are the trees the guest scripts are judged by,
// once for a whole range; they default to `commit` and its parent.
struct FileSide {
  std::string side;
  std::string path;
};
absl::StatusOr<std::vector<FileSide>> FileSides(CommandRunner &runner,
                                                const std::string &commit,
                                                const std::string &tip = "",
                                                const std::string &base = "");

// Checks the slice from the first commit to the last. Needs a clean work tree
// and leaves it on the commit it started on. An error Status means the check
// could not be made; a slice that fails it is a Report that is rejected.
absl::StatusOr<Report> Check(CommandRunner &runner, const Options &options);

// As above, and fills `bazel_output` with the output of the Bazel run the
// check made, whether it succeeds or fails: an error after Bazel ran leaves
// the output behind here.
absl::StatusOr<Report> Check(CommandRunner &base, const Options &options,
                             std::string &bazel_output);

// The report as the text a merge record quotes.
std::string FormatReport(const Report &report);

}  // namespace dcfs::test_first

#endif  // DCFS_TOOLS_TEST_FIRST_H_
