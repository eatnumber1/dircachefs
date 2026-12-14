// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_first.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"
#include "tools/test_graph.h"

namespace dcfs::test_first {
namespace {

// The suffixes of a test's source file. They begin the lists of the test
// files a slice's first commit may change (IsTestFile); the evidence that may
// ride with those files is IsEvidence's.
constexpr std::array<std::string_view, 3> kTestSuffixes = {
    "_test.cc", "_test.py", "_test.sh"};
// A Starlark test file (skylib unittest and analysistest suites): the
// repository's own convention (tools/warnings/flags_test.bzl) and the one in
// Bazel's testing guide ("mypkg/myrules_test.bzl"). It is not a test source: no
// target has it in srcs, so its owners are the tests of the packages that load
// it (`rbuildfiles`), where `rdeps` reports an error (a .bzl file is no
// target, "not declared in package").
constexpr std::string_view kStarlarkTestSuffix = "_test.bzl";
// Directories that hold only test data (russ, 2026-12-13: "I thought we were a
// TDD project. What have you been doing if not tests first?"): the code that
// gives a verdict, test infrastructure under test/ and testonly/ included, is
// code, and BEFORE leaves it on BASE.
constexpr std::string_view kDataDirectory = "testdata";
// The trees whose files are the test itself: the TLA+ configurations of known
// bugs and limitations.
constexpr std::array<std::string_view, 2> kSpecTrees = {"formal/known_bugs/",
                                                        "formal/limitations/"};
// The QEMU suite's tree and its guest scripts.
constexpr std::string_view kQemuTree = "test/";
// What the weakens check calls test code (IsWeakensTestFile): the set it had
// before the gate split test code from harness, kept exactly.
constexpr std::array<std::string_view, 2> kWeakensDirectories = {"testdata",
                                                                 "testonly"};
constexpr std::array<std::string_view, 3> kWeakensTrees = {
    "test/", "formal/known_bugs/", "formal/limitations/"};
constexpr std::string_view kGuestTree = "test/qemu/guest/";
constexpr std::string_view kShellSuffix = ".sh";
// What a Starlark test file loads: skylib's unit and analysis testing
// (lib/unittest.bzl) or its diff_test. A `*_test.bzl` that loads neither is a
// macro that makes tests (test/qemu/qemu_test.bzl), which is code.
constexpr std::string_view kUnittestLoad = "@bazel_skylib//lib:unittest.bzl";
constexpr std::string_view kDiffTestLoad = "@bazel_skylib//rules:diff_test.bzl";
// Expectation tables outside test/ that tests read and nothing else does: the
// pynfs baseline of expected failures, and the traces and model-check
// configurations of formal/trace_tests/.
constexpr std::string_view kPynfsBaseline = "third_party/pynfs/baseline.txt";
constexpr std::string_view kTraceTests = "formal/trace_tests/";
constexpr std::string_view kFormalTree = "formal/";
constexpr std::string_view kTraceValidate = "formal/trace_validate.sh";
// The scripts every guest script sources, and the image's own.
constexpr std::string_view kGuestLibrary = "lib.sh";
constexpr std::string_view kGuestLibrarySuffix = "_lib.sh";
constexpr std::string_view kGuestInit = "init";
// The expected-outcome lists and budgets the QEMU tests read, by suffix and by
// file name, under test/: test data, which the weakens check reads for a
// loosened entry (F1520).
constexpr std::array<std::string_view, 10> kDataSuffixes = {
    ".expected_failures",
    ".notrun",
    ".backing_failures",
    ".backing_divergences",
    ".expected_divergences",
    ".excluded",
    ".slow",
    ".skipped_reasons",
    ".checks",
    ".golden"};
constexpr std::array<std::string_view, 5> kDataNames = {
    "io_budgets.txt", "cpu_budgets.txt", "request_budgets.txt",
    "syscall_budgets.txt", "test_needs.txt"};
// The fixtures of the clang-query matchers and of clang-tidy
// (tools/style_matchers/BUILD.bazel globs every .cc there as input of the style
// checks' tests): `*_bad.cc`, `*_good.cc` and `tidy_*.cc`. The `.query` files
// beside them are the matchers themselves, not tests.
constexpr std::string_view kFixtureTree = "tools/style_matchers/";
constexpr std::string_view kFixtureSuffix = ".cc";
// A new test needs its Bazel target, so the build files are allowed; the
// reviewer reads that diff (docs/plan/process.md, rule-reviewed-slices).
constexpr std::string_view kBuildFile = "BUILD.bazel";
// The call that loads a Starlark file in a BUILD file or another .bzl.
constexpr std::string_view kLoadCall = "load(";
// The one kind of rule whose srcs may change alone, by test files.
constexpr std::string_view kFilegroup = "filegroup";
// The calls of a BUILD file that make no rule, so an unnamed one hides none:
// Bazel's functions for BUILD files `package`, `exports_files`, `glob` and
// `select` (https://bazel.build/reference/be/functions).
constexpr std::array<std::string_view, 4> kRulelessCalls = {
    "package", "exports_files", "glob", "select"};
// The words of a line of `buildozer print kind startline endline`.
constexpr size_t kCallFields = 3;

bool IsBuildFile(std::string_view path) {
  return path.substr(path.rfind('/') + 1) == kBuildFile;
}

// The package directory of a BUILD file path ("" for the root's).
std::string PackageOfBuildFile(std::string_view path) {
  return std::string(path.substr(0, path.size() > kBuildFile.size()
                                        ? path.size() - kBuildFile.size() - 1
                                        : 0));
}

bool IsStarlarkTest(std::string_view path) {
  return path.ends_with(kStarlarkTestSuffix);
}

// A test's own source, as against its data and helpers: a file whose own
// content is the test.
bool IsTestSource(std::string_view path) {
  return absl::c_any_of(kTestSuffixes, [&](std::string_view suffix) {
    return path.ends_with(suffix);
  });
}

bool HasDirectory(std::string_view path, std::string_view directory) {
  return absl::StrContains(absl::StrCat("/", path),
                           absl::StrCat("/", directory, "/"));
}

bool IsGuestScriptCandidate(std::string_view path) {
  if (!path.starts_with(kGuestTree) || !path.ends_with(kShellSuffix)) {
    return false;
  }
  std::string_view name = path.substr(kGuestTree.size());
  return !absl::StrContains(name, '/') && name != kGuestLibrary &&
         !name.ends_with(kGuestLibrarySuffix) && name != kGuestInit;
}

bool IsTestData(std::string_view path) {
  if (HasDirectory(path, kDataDirectory) || path == kPynfsBaseline) return true;
  if (path.starts_with(kTraceTests)) {
    return path.ends_with(".log") || path.ends_with(".cfg");
  }
  if (!path.starts_with(kQemuTree)) return false;
  std::string_view name = path.substr(path.rfind('/') + 1);
  return absl::c_linear_search(kDataNames, name) ||
         absl::c_any_of(kDataSuffixes, [&](std::string_view suffix) {
           return name.ends_with(suffix);
         });
}

// The macros and launcher glue of the trace tests of formal/ (formal/trace.bzl
// defines the tla_trace_test rule, formal/trace_validate.sh runs the check):
// harness code, as test/qemu/qemu_test.bzl is, not product.
bool IsFormalHarness(std::string_view path) {
  if (!path.starts_with(kFormalTree)) return false;
  std::string_view rest = path.substr(kFormalTree.size());
  return (rest.ends_with(".bzl") && !absl::StrContains(rest, '/')) ||
         path == kTraceValidate;
}

// A character that can continue a name; a dot continues it only when a name
// character follows.
bool IsNameCharacter(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_' ||
         c == '-' || c == '+';
}

// What can follow a name and continue it: besides the name characters, the
// ones Bazel allows in a target name (`//dcfs:foo/bar`, `a=b`, `a,b`, `a@b`,
// `a~b`), so a longer target is another name.
bool ContinuesName(char c) {
  return IsNameCharacter(c) || absl::StrContains("/=,@~", c);
}

// Whether `text` names `name`, as a whole on the right and as a suffix on the
// left: `//dcfs:foo` is not in `//dcfs:foo_bar` or `//dcfs:foo/bar`, nor
// `dcfs/foo_test.cc` in `dcfs/foo_test.cc.orig` or `olddcfs/foo_test.cc`, but
// it is in `/w/dcfs/foo_test.cc` and `x/dcfs/foo_test.cc` (an absolute path
// names the file so; the left side is a name's end, not a path's start). A name
// may be followed by the end of a sentence, a colon (`file.cc:3:1`) or a quote.
bool Mentions(std::string_view text, std::string_view name) {
  for (size_t at = text.find(name); at != std::string_view::npos;
       at = text.find(name, at + 1)) {
    const bool starts =
        at == 0 || (!IsNameCharacter(text[at - 1]) && text[at - 1] != '.');
    const std::string_view rest = text.substr(at + name.size());
    const bool continues =
        !rest.empty() &&
        (ContinuesName(rest[0]) ||
         (rest[0] == '.' && rest.size() > 1 && IsNameCharacter(rest[1])));
    if (starts && !continues) return true;
  }
  return false;
}

// The output of a command that has to succeed, without the final newline.
absl::StatusOr<std::string> Capture(CommandRunner &runner,
                                    std::vector<std::string> argv) {
  const std::string line = absl::StrJoin(argv, " ");
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  if (result.exit_code != 0) {
    return InternalErrorBuilder() << "`" << line << "` exit "
                                  << result.exit_code << ": " << result.output;
  }
  return std::string(absl::StripTrailingAsciiWhitespace(result.output));
}

constexpr size_t kErrorsQuoted = 5;

struct Change {
  char status;  // A, M, D, T ...
  std::string path;
};

// The test files of a first commit.
struct Changes {
  std::vector<std::string> files;   // paths
  std::vector<std::string> labels;  // their Bazel labels
  // The label of each file of `files`, in step with it: empty for a Starlark
  // test file, which has none.
  std::vector<std::string> file_labels;
  std::vector<std::string> source_labels;   // the labels of the test sources
  std::vector<std::string> starlark_files;  // Starlark test files, no label
  std::vector<std::string> added_files;     // the files the commit adds
  std::vector<std::string>
      build_packages;  // packages whose BUILD.bazel changed
};

// The lines of `git diff-tree --name-status` or `git diff --name-status`.
absl::StatusOr<std::vector<Change>> ParseChanges(std::string_view text) {
  std::vector<Change> changes;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    size_t tab = line.find('\t');
    if (tab != 1) {
      return InternalErrorBuilder()
             << "unreadable line of git diff-tree: " << line;
    }
    changes.push_back({.status = line[0], .path = std::string(line.substr(2))});
  }
  return changes;
}

absl::StatusOr<std::vector<Change>> ChangedFiles(CommandRunner &runner,
                                                 const std::string &commit) {
  ASSIGN_OR_RETURN(
      std::string text,
      Capture(runner, {"git", "-c", "core.quotePath=false", "diff-tree",
                       "--no-commit-id", "--name-status", "-r", "--no-renames",
                       "--root", commit}));
  return ParseChanges(text);
}

// The names (basenames) of the guest scripts that a test positively names at
// the tree `rev`: `guest_script = "guest/NAME.sh"` and `e2e_script = "NAME.sh"`
// of the BUILD files and macros under test/, and the keys of a dict of scripts
// the BUILD file runs (TRACED_GUEST_SCRIPTS). Nothing else makes a guest script
// a test's own: a helper that no test names is code, however it is sourced.
absl::StatusOr<absl::btree_set<std::string>> NamedGuestScripts(
    CommandRunner &runner, const std::string &rev) {
  std::string pattern = absl::StrCat(
      R"((guest_script|e2e_script)[[:space:]]*=[[:space:]]*"[A-Za-z0-9_./-]+)",
      R"(\.sh"|^[[:space:]]*"[a-z0-9_]+":[[:space:]]*dict\()");
  std::vector<std::string> argv = {"git",
                                   "grep",
                                   "-h",
                                   "-o",
                                   "-E",
                                   pattern,
                                   rev,
                                   "--",
                                   ":(glob)test/**/BUILD.bazel",
                                   ":(glob)test/**/*.bzl"};
  ASSIGN_OR_RETURN(CommandResult grep, runner.Run(argv));
  // Exit 1 is no line at all.
  if (grep.exit_code > 1) {
    return InternalErrorBuilder()
           << "git grep of the guest tests failed: " << grep.output;
  }
  absl::btree_set<std::string> names;
  for (std::string_view line : absl::StrSplit(grep.output, '\n')) {
    size_t close = line.rfind('"');
    if (close == std::string_view::npos || close == 0) continue;
    size_t open = line.rfind('"', close - 1);
    if (open == std::string_view::npos) continue;
    std::string_view quoted = line.substr(open + 1, close - open - 1);
    quoted = quoted.substr(quoted.rfind('/') + 1);
    names.insert(quoted.ends_with(kShellSuffix)
                     ? std::string(quoted)
                     : absl::StrCat(quoted, kShellSuffix));
  }
  return names;
}

// A character a file name does not start after or end before: the word the
// name is in would be another one (my_lib.sh, xfstests.shard.awk). The same
// reading as test/qemu/guest_closure.cc's NamesHere.
bool InScriptWord(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_' ||
         c == '.' || c == '-';
}

bool LineNamesScript(std::string_view line, std::string_view name) {
  for (size_t at = line.find(name); at != std::string_view::npos;
       at = line.find(name, at + 1)) {
    size_t end = at + name.size();
    if ((at == 0 || !InScriptWord(line[at - 1])) &&
        (end == line.size() || !InScriptWord(line[end]))) {
      return true;
    }
  }
  return false;
}

// The guest scripts of the tree `rev` that are only the bodies of tests: named
// by no test, but named (in a line that is not a comment) by scripts that are
// all tests' own and by nothing else (not guest/lib.sh, guest/init or a
// *_lib.sh): idle.sh is what idle_long.sh and idle_short.sh source. Applied
// once, over the scripts `named` tests name. One that a library or the image
// also names is a helper (systemd_install.sh, which init names).
struct Sourcing {
  absl::btree_set<std::string> files;
  // The scripts that name each script in a line that is not a comment.
  absl::btree_map<std::string, absl::btree_set<std::string>> namers;
};

// Reads the output of `git grep -e ""` of the guest scripts at `prefix`.
Sourcing ReadSourcing(std::string_view output, std::string_view prefix) {
  Sourcing sourcing;
  std::vector<std::pair<std::string, std::string>> lines;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (!absl::ConsumePrefix(&line, prefix)) continue;
    size_t colon = line.find(':');
    if (colon == std::string_view::npos) continue;
    std::string file(line.substr(0, colon));
    std::string_view text =
        absl::StripLeadingAsciiWhitespace(line.substr(colon + 1));
    sourcing.files.insert(file);
    if (!text.starts_with("#")) lines.emplace_back(file, std::string(text));
  }
  for (const auto &[from, text] : lines) {
    for (const std::string &name : sourcing.files) {
      if (name != from && name != kGuestInit && LineNamesScript(text, name)) {
        sourcing.namers[name].insert(from);
      }
    }
  }
  return sourcing;
}

absl::StatusOr<absl::btree_set<std::string>> GuestScriptBodies(
    CommandRunner &runner, const std::string &rev,
    const absl::btree_set<std::string> &named) {
  std::vector<std::string> argv = {"git",
                                   "grep",
                                   "-I",
                                   "--no-color",
                                   "-e",
                                   "",
                                   rev,
                                   "--",
                                   ":(glob)test/qemu/guest/*.sh",
                                   "test/qemu/guest/init"};
  ASSIGN_OR_RETURN(CommandResult grep, runner.Run(argv));
  if (grep.exit_code > 1) {
    return InternalErrorBuilder()
           << "git grep of the guest scripts failed: " << grep.output;
  }
  Sourcing sourcing =
      ReadSourcing(grep.output, absl::StrCat(rev, ":", kGuestTree));
  absl::btree_set<std::string> bodies;
  for (const auto &[name, from] : sourcing.namers) {
    bool library = name == kGuestLibrary || name.ends_with(kGuestLibrarySuffix);
    if (named.contains(name) || library) continue;
    if (absl::c_all_of(from, [&](const std::string &namer) {
          return named.contains(namer);
        })) {
      bodies.insert(name);
    }
  }
  return bodies;
}

// Whether `text` has a `load(` statement whose first argument is `label`: a
// label named in a comment or a docstring is no load.
bool LoadsLabel(std::string_view text, std::string_view label) {
  constexpr std::string_view kLoad = "load(";
  for (size_t pos = 0; pos < text.size();) {
    size_t end = text.find('\n', pos);
    if (end == std::string_view::npos) end = text.size();
    std::string_view line = text.substr(pos, end - pos);
    size_t indent = line.find_first_not_of(" \t");
    if (indent != std::string_view::npos &&
        line.substr(indent).starts_with(kLoad)) {
      std::string_view rest = absl::StripLeadingAsciiWhitespace(
          text.substr(pos + indent + kLoad.size()));
      if (!rest.empty() && (rest[0] == '"' || rest[0] == '\'')) {
        char quote = rest[0];
        rest.remove_prefix(1);
        if (rest.substr(0, rest.find(quote)) == label) return true;
      }
    }
    pos = end + 1;
  }
  return false;
}

// The trees a classification reads: the range's TIP, where a script is named by
// a test or is not, and BASE, for a file the range deletes. Decided once for
// the whole range, so that how the commits split it picks no side.
struct Trees {
  std::string tip;
  std::string base;
};

// Which side of the test-first rule each file of a commit is on. Pure
// classification is IsTestFile's; two things only the tree can say refine it:
// a `*_test.bzl` is a test only if it loads a test framework (the QEMU
// suite's macros are named like tests), and a guest script is a test's own
// only if a test names it (NamedGuestScripts) in the tree of the TIP, or of
// BASE when the range deletes it. The tree is read lazily, once.
class SideJudge {
 public:
  SideJudge(CommandRunner &runner, std::string commit, Trees trees)
      : runner_(runner), commit_(std::move(commit)), trees_(std::move(trees)) {}

  absl::StatusOr<bool> IsTest(const Change &change) {
    if (!IsTestFile(change.path)) return false;
    if (IsStarlarkTest(change.path)) {
      // The macros of the QEMU suite are named like tests (qemu_test.bzl):
      // only a file that loads a test framework is a test.
      ASSIGN_OR_RETURN(
          std::string text,
          Capture(runner_,
                  {"git", "show",
                   absl::StrCat(commit_, change.status == 'D' ? "^" : "", ":",
                                change.path)}));
      return LoadsLabel(text, kUnittestLoad) || LoadsLabel(text, kDiffTestLoad);
    }
    if (!IsGuestScriptCandidate(change.path) || IsTestSource(change.path)) {
      return true;
    }
    return IsNamedGuestScript(change.path, change.status == 'D');
  }

  // Whether the guest script `path` is some test's own, at the tree of the TIP
  // (of BASE for a deleted one).
  absl::StatusOr<bool> IsNamedGuestScript(std::string_view path, bool deleted) {
    const std::string &tree = deleted ? trees_.base : trees_.tip;
    std::optional<absl::btree_set<std::string>> &named =
        deleted ? at_base_ : at_tip_;
    if (!named.has_value()) {
      ASSIGN_OR_RETURN(named, NamedGuestScripts(runner_, tree));
    }
    std::string name(path.substr(kGuestTree.size()));
    if (named->contains(name)) return true;
    // Not named by a test: still a test's own if it is only the body of some.
    std::optional<absl::btree_set<std::string>> &bodies =
        deleted ? bodies_base_ : bodies_tip_;
    if (!bodies.has_value()) {
      ASSIGN_OR_RETURN(bodies, GuestScriptBodies(runner_, tree, *named));
    }
    return bodies->contains(name);
  }

  // IsTest for a path alone, for the callers that list files without a status;
  // an error of the tree is kept and returned by `status()`.
  bool IsTestPath(std::string_view path) {
    absl::StatusOr<bool> is_test =
        IsTest({.status = 'M', .path = std::string(path)});
    if (!is_test.ok()) {
      if (status_.ok()) status_ = is_test.status();
      return false;
    }
    return *is_test;
  }
  absl::Status status() const { return status_; }

 private:
  CommandRunner &runner_;
  std::string commit_;
  Trees trees_;
  std::optional<absl::btree_set<std::string>> at_tip_;
  std::optional<absl::btree_set<std::string>> at_base_;
  std::optional<absl::btree_set<std::string>> bodies_tip_;
  std::optional<absl::btree_set<std::string>> bodies_base_;
  absl::Status status_;
};

// The Bazel label of `path` in `commit`: the package is the nearest directory
// with a BUILD.bazel.
absl::StatusOr<std::string> LabelOf(CommandRunner &runner,
                                    const std::string &commit,
                                    std::string_view path) {
  std::string_view directory = path;
  while (!directory.empty()) {
    const size_t slash = directory.rfind('/');
    directory = slash == std::string_view::npos ? std::string_view()
                                                : directory.substr(0, slash);
    const std::string build = directory.empty()
                                  ? std::string(kBuildFile)
                                  : absl::StrCat(directory, "/", kBuildFile);
    const std::vector<std::string> argv = {"git", "cat-file", "-e",
                                           absl::StrCat(commit, ":", build)};
    ASSIGN_OR_RETURN(CommandResult found, runner.Run(argv));
    if (found.exit_code == 0) {
      const std::string_view inside =
          directory.empty() ? path : path.substr(directory.size() + 1);
      return absl::StrCat("//", directory, ":", inside);
    }
  }
  return InvalidArgumentErrorBuilder()
         << path << " is in no Bazel package at " << commit;
}

// Whether the gate (tools/agents/bazel_gate.py) failed to run Bazel: it prints
// a line that starts `bazel_gate: ` before any output of Bazel and exits 1,
// which is also the code of a failed build. Judged as a build failure, its
// refusal would be an accepted red at the first commit.
bool GateFailed(const CommandResult &result) {
  constexpr std::string_view kGatePrefix = "bazel_gate: ";
  return result.exit_code == 1 &&
         absl::StripLeadingAsciiWhitespace(result.output)
             .starts_with(kGatePrefix);
}

absl::StatusOr<Outcome> OutcomeOf(const CommandResult &result) {
  if (GateFailed(result)) {
    return InternalErrorBuilder()
           << "the gate could not run `bazel test`: " << result.output;
  }
  switch (result.exit_code) {
    case 0:
      return Outcome::kPassed;
    case 1:
      return Outcome::kBuildFailed;
    case kBazelTestsFailed:
      return Outcome::kTestsFailed;
    default:
      return InternalErrorBuilder() << "`bazel test` exit " << result.exit_code
                                    << ": " << result.output;
  }
}

// The opening line of a failing test's log in `bazel test --test_output=errors`
// and the line of exactly 80 equal signs that closes it.
constexpr std::string_view kTestLogOpening =
    "==================== Test output for ";

std::vector<std::string_view> SplitLines(std::string_view text) {
  return absl::StrSplit(text, '\n');
}

// Whether `lines[at]` ends a test log: exactly 80 equal signs (Python's
// unittest prints 70 inside a log), then a line of Bazel's own or the end,
// and no other such line before the next log opens or the output ends. A log
// may print Bazel-shaped text, footers included (this tool's tests do), so
// only the last footer before the next log or the end closes the block. Known
// limit until F1534 (the Build Event Protocol): a log that contains an opening
// line ("==== Test output for ...") is not told apart, whether after a Bazel
// tail or before its own block.
bool ClosesTestLog(const std::vector<std::string_view> &lines, size_t at) {
  constexpr size_t kRuleWidth = 80;
  auto is_footer = [&](std::string_view line) {
    return line.size() == kRuleWidth &&
           line.find_first_not_of('=') == std::string_view::npos;
  };
  if (!is_footer(lines[at])) return false;
  bool first = true;
  for (size_t next = at + 1; next < lines.size(); ++next) {
    std::string_view line = lines[next];
    if (line.starts_with(kTestLogOpening)) break;
    if (is_footer(line)) return false;
    if (first && !absl::StripAsciiWhitespace(line).empty()) {
      first = false;
      // Between two failing logs Bazel prints the verdict line of the next
      // ("FAIL: //pkg:b (Exit 1) (see .../test.log)").
      constexpr std::array<std::string_view, 9> kBazelLines = {
          "INFO: ",   "ERROR: ",  "WARNING: ", "Executed ",  "Target ",
          "FAIL: //", "PASS: //", "FLAKY: //", "TIMEOUT: //"};
      if (!absl::c_any_of(kBazelLines,
                          [&](std::string_view prefix) {
                            return line.starts_with(prefix);
                          }) &&
          !(line.starts_with("[") && absl::StrContains(line, " / "))) {
        return false;
      }
    }
  }
  return true;
}

std::string StripTestLogs(std::string_view output) {
  std::string outside;
  bool in_log = false;
  std::vector<std::string_view> lines = SplitLines(output);
  for (size_t at = 0; at < lines.size(); ++at) {
    if (in_log) {
      in_log = !ClosesTestLog(lines, at);
    } else if (lines[at].starts_with(kTestLogOpening)) {
      in_log = true;
    } else {
      absl::StrAppend(&outside, lines[at], "\n");
    }
  }
  return outside;
}

// The log `bazel test` printed for `target`: the lines between its opening and
// its closing line, of each shard when it ran sharded ("Test output for //t
// (shard 1 of 2):"); empty when it printed none. A shard's own test.xml is not
// read: a known limit until F1534.
std::string TestLogOf(std::string_view output, const std::string &target) {
  std::string opening = absl::StrCat(kTestLogOpening, target);
  std::string log;
  std::vector<std::string_view> lines = SplitLines(output);
  for (size_t at = 0; at < lines.size(); ++at) {
    std::string_view rest = lines[at];
    if (!absl::ConsumePrefix(&rest, opening) ||
        !(rest.starts_with(":") || rest.starts_with(" (shard "))) {
      continue;
    }
    for (++at; at < lines.size() && !ClosesTestLog(lines, at); ++at) {
      absl::StrAppend(&log, lines[at], "\n");
    }
  }
  return log;
}

// Bazel's "ERROR: ..." lines.
std::vector<std::string> ErrorLines(std::string_view output) {
  std::vector<std::string> errors;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.starts_with("ERROR: ")) errors.emplace_back(line);
  }
  return errors;
}

// The words of one of Bazel's summary lines, "//pkg:t   PASSED in 0.3s",
// without the note that says results came from the cache: "(cached)", or for a
// sharded test with only some shards cached "(3/4 cached)". Empty for another
// line.
std::vector<std::string_view> SummaryWords(std::string_view line) {
  line = absl::StripAsciiWhitespace(line);
  if (!line.starts_with("//") && !line.starts_with("@")) return {};
  std::vector<std::string_view> words =
      absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
  if (words.size() > 1 && words[1].starts_with("(")) {
    auto last = std::find_if(
        words.begin() + 1, words.end(),
        [](std::string_view word) { return word.ends_with("cached)"); });
    if (last != words.end()) words.erase(words.begin() + 1, last + 1);
  }
  return words;
}

// The targets whose tests ran and failed, by Bazel's summary lines "//pkg:t
// FAILED in 0.3s" (also "(cached)" and "FAILED in 2 out of 3 in ..."). A
// target that did not build, timed out or has no status is not among them.
std::vector<std::string> ParseFailedTargets(std::string_view output) {
  std::vector<std::string> names;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    std::vector<std::string_view> words = SummaryWords(line);
    if (words.size() > 2 && words[1] == "FAILED" && words[2] == "in") {
      names.emplace_back(words[0]);
    }
  }
  return names;
}

// The targets whose summary line says `first second` after the name: "FAILED
// TO BUILD", "NO STATUS", or `first` alone (second empty) as "TIMEOUT".
std::vector<std::string> TargetsWithVerdict(std::string_view output,
                                            std::string_view first,
                                            std::string_view second) {
  std::vector<std::string> names;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    std::vector<std::string_view> words = SummaryWords(line);
    if (words.size() > 1 && words[1] == first &&
        (second.empty() || (words.size() > 2 && words[2] == second))) {
      names.emplace_back(words[0]);
    }
  }
  return names;
}

// The target a line names as incompatible, in either prefix (the platforms page
// prints the notice with `ERROR:`); empty for another line or a name that is no
// label.
std::string_view IncompatibleName(std::string_view text) {
  constexpr std::string_view kNotice =
      " is incompatible and cannot be built, but was explicitly requested";
  std::string_view line = absl::StripAsciiWhitespace(text);
  line = absl::StripPrefix(absl::StripPrefix(line, "WARNING: "), "ERROR: ");
  if (!absl::ConsumePrefix(&line, "Target ")) return {};
  size_t at = line.find(kNotice);
  if (at == std::string_view::npos) return {};
  std::string_view name = line.substr(0, at);
  return name.starts_with("//") || name.starts_with("@") ? name
                                                         : std::string_view();
}

// The targets Bazel reports as incompatible with the configuration
// (`target_compatible_with`) though explicitly requested, by its notice "Target
// //pkg:t is incompatible and cannot be built, but was explicitly requested."
// Bazel's platforms documentation (https://bazel.build/extending/platforms,
// "Skipping incompatible targets") makes that an error unless
// `--skip_incompatible_explicit_targets` skips it "silently"; the tool does not
// pass the flag, as a silent skip names no target. Without it `bazel test
// --keep_going` names each one, runs the others and exits 1 (Bazel 9.2.0).
std::vector<std::string> ParseIncompatible(std::string_view output) {
  std::vector<std::string> names;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    std::string_view name = IncompatibleName(line);
    if (!name.empty() && !absl::c_linear_search(names, name)) {
      names.emplace_back(name);
    }
  }
  return names;
}

// Bazel's own consequences of the notice, which say nothing else went wrong:
// not an error of another reason. The notice itself is one.
bool IsIncompatibleConsequence(std::string_view error) {
  constexpr std::array<std::string_view, 3> kConsequences = {
      "ERROR: command succeeded, but not all targets were analyzed",
      "ERROR: Build did NOT complete successfully",
      "ERROR: No test targets were found, yet testing was requested"};
  return !IncompatibleName(error).empty() ||
         absl::c_linear_search(kConsequences, error);
}

// Whether a target other than `skipped` has the summary line "FAILED TO BUILD"
// or "NO STATUS": the build broke there, whatever else Bazel printed.
bool AnotherTargetDidNotBuild(std::string_view output,
                              const std::vector<std::string> &skipped) {
  std::vector<std::string_view> lines = absl::StrSplit(output, '\n');
  return absl::c_any_of(lines, [&](std::string_view line) {
    std::vector<std::string_view> words = SummaryWords(line);
    return words.size() > 2 && !absl::c_linear_search(skipped, words[0]) &&
           ((words[1] == "FAILED" && words[2] == "TO") ||
            (words[1] == "NO" && words[2] == "STATUS"));
  });
}

absl::Status Detach(CommandRunner &runner, const std::string &commit) {
  return Capture(runner, {"git", "checkout", "-q", "--detach", commit})
      .status();
}

// A run that exits 0 passed every target it was given, though Bazel prints no
// line for one it did not execute (it ends "Executed 0 out of 2 tests: 2 tests
// pass."): name those as passed.
void NameUnlistedAsPassed(const std::vector<std::string> &targets,
                          bool tag_filtered, Stage &stage) {
  for (const std::string &target : targets) {
    bool listed = absl::c_linear_search(stage.passed, target) ||
                  absl::c_linear_search(stage.skipped, target) ||
                  absl::c_linear_search(stage.unfinished, target);
    if (listed) continue;
    // Under a tag filter an unlisted target may be one the filter excluded.
    (tag_filtered ? stage.excluded : stage.passed).push_back(target);
  }
}

// `bazel test` of `targets` at the commit checked out.
absl::StatusOr<Stage> Test(CommandRunner &runner, const std::string &commit,
                           const Options &options,
                           const std::vector<std::string> &targets) {
  std::vector<std::string> argv = options.bazel;
  argv.insert(argv.end(), {"test", "--keep_going", "--test_output=errors",
                           "--color=no", "--curses=no"});
  argv.insert(argv.end(), options.bazel_flags.begin(),
              options.bazel_flags.end());
  argv.insert(argv.end(), targets.begin(), targets.end());
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  ASSIGN_OR_RETURN(Outcome outcome, OutcomeOf(result));
  // Bazel's own lines decide which targets passed and failed; the cases a
  // failed target failed come from its own log alone.
  std::string outside = StripTestLogs(result.output);
  Stage stage = {.commit = commit,
                 .outcome = outcome,
                 .failing = ParseFailures(outside),
                 .passed = ParsePassed(outside),
                 .failed = ParseFailedTargets(outside),
                 .failed_to_build = TargetsWithVerdict(outside, "FAILED", "TO"),
                 .unfinished = TargetsWithVerdict(outside, "TIMEOUT", ""),
                 .skipped = ParseIncompatible(outside),
                 .errors = ErrorLines(outside),
                 .output = result.output};
  for (const std::string &target : stage.failed) {
    for (const std::string &name :
         ParseFailures(TestLogOf(result.output, target))) {
      if (!name.starts_with("//") &&
          !absl::c_linear_search(stage.failing, name)) {
        stage.failing.push_back(name);
      }
    }
  }
  absl::c_move(TargetsWithVerdict(outside, "NO", "STATUS"),
               std::back_inserter(stage.unfinished));
  if (outcome == Outcome::kPassed) {
    bool tag_filtered =
        absl::c_any_of(options.bazel_flags, [](const auto &flag) {
          return absl::StrContains(flag, "--test_tag_filters");
        });
    NameUnlistedAsPassed(targets, tag_filtered, stage);
  }
  if (stage.skipped.empty()) return stage;
  // The notice makes the build fail (exit 1) though nothing else did: judge
  // what is left. An error of another reason stays, and with it the failure.
  std::erase_if(stage.errors, IsIncompatibleConsequence);
  if (outcome == Outcome::kBuildFailed && stage.errors.empty() &&
      !AnotherTargetDidNotBuild(result.output, stage.skipped)) {
    stage.outcome =
        stage.failing.empty() ? Outcome::kPassed : Outcome::kTestsFailed;
  }
  return stage;
}

// What buildozer says about the statements of a BUILD file, which it reads as
// syntax: it does not evaluate the file, so a package that Bazel cannot load is
// read like any other (a macro call is one rule, of the macro's kind, and
// there are no generated rules). `print` only reads; the tool runs no command
// that edits a file.
struct ListedRule {
  std::string kind;
  std::string label;
  int startline = 0;
  int endline = 0;
  std::vector<std::string> attributes;  // the names the statement sets
};

// A line of `print kind label startline endline attrs`: `cc_test //p:t 4 12
// [name srcs]`. A label has no space, and the attributes are the last word. A
// statement with no `name` (exports_files, package) has the package's label
// alone, `exports_files //p 8 8 []`.
absl::StatusOr<ListedRule> ParseListedRule(std::string_view line) {
  // The fields of the `buildozer print kind label startline endline attrs`
  // line, by index. MaxSplits leaves the attributes as the rest of the line.
  constexpr size_t kFields = 5;
  constexpr size_t kStartField = 2;
  constexpr size_t kEndField = 3;
  constexpr size_t kAttributesField = 4;
  const std::vector<std::string_view> words =
      absl::StrSplit(line, absl::MaxSplits(' ', static_cast<int>(kFields) - 1));
  ListedRule rule;
  if (words.size() != kFields || !words[1].starts_with("//") ||
      !absl::SimpleAtoi(words[kStartField], &rule.startline) ||
      !absl::SimpleAtoi(words[kEndField], &rule.endline) ||
      !words[kAttributesField].starts_with('[') ||
      !words[kAttributesField].ends_with(']')) {
    return InternalErrorBuilder() << "unreadable line of buildozer: " << line;
  }
  rule.kind = std::string(words[0]);
  rule.label = std::string(words[1]);
  const std::vector<std::string_view> names = absl::StrSplit(
      words[kAttributesField].substr(1, words[kAttributesField].size() - 2),
      ' ', absl::SkipEmpty());
  rule.attributes.assign(names.begin(), names.end());
  return rule;
}

// The statements of a listing that are rules: one with no `name`
// (exports_files, package) has no `:name` in its label and nothing to compare
// before and after.
absl::StatusOr<std::vector<ListedRule>> ListedRules(std::string_view listing) {
  std::vector<ListedRule> rules;
  for (std::string_view line :
       absl::StrSplit(listing, '\n', absl::SkipEmpty())) {
    ASSIGN_OR_RETURN(ListedRule listed, ParseListedRule(line));
    if (absl::StrContains(listed.label, ':')) {
      rules.push_back(std::move(listed));
    }
  }
  return rules;
}

// `buildozer print <what> <label>`: the value of an attribute as buildozer
// prints it (a list as `[a b]`), or the statement's text with `rule`. Only
// attributes the statement sets are asked for: buildozer reports a missing one
// as a warning on standard error, which the runner would mix into the value.
absl::StatusOr<std::string> Print(CommandRunner &runner,
                                  const std::string &buildozer,
                                  std::string_view what,
                                  const std::string &label) {
  return Capture(runner, {buildozer, absl::StrCat("print ", what), label});
}

// The entries of a list buildozer printed as `[a b]`; none for any other
// value (an expression such as a `glob`).
std::optional<std::vector<std::string>> PrintedList(std::string_view value) {
  if (!absl::ConsumePrefix(&value, "[") || !absl::ConsumeSuffix(&value, "]")) {
    return std::nullopt;
  }
  const std::vector<std::string_view> entries =
      absl::StrSplit(value, ' ', absl::SkipEmpty());
  return std::vector<std::string>(entries.begin(), entries.end());
}

// The first commit's parent, or empty for a root commit.
absl::StatusOr<std::string> ParentOf(CommandRunner &runner,
                                     const std::string &commit) {
  ASSIGN_OR_RETURN(
      std::string history,
      Capture(runner, {"git", "rev-list", "--parents", "-n", "1", commit}));
  const std::vector<std::string_view> words =
      absl::StrSplit(history, ' ', absl::SkipEmpty());
  return words.size() > 1 ? std::string(words[1]) : std::string();
}

// The build file of `package` in `commit`: whether it has one.
absl::StatusOr<bool> HasBuildFile(CommandRunner &runner,
                                  const std::string &commit,
                                  const std::string &package) {
  const std::vector<std::string> argv = {
      "git", "cat-file", "-e",
      absl::StrCat(commit, ":",
                   package.empty() ? std::string(kBuildFile)
                                   : absl::StrCat(package, "/", kBuildFile))};
  ASSIGN_OR_RETURN(CommandResult found, runner.Run(argv));
  return found.exit_code == 0;
}

// The statements of a BUILD file buildozer lists: its rules, and the calls
// that are none of them.
struct PackageFile {
  std::vector<BuildRule> rules;
  std::vector<UnnamedCall> unnamed;
};

absl::StatusOr<PackageFile> ReadPackageFile(CommandRunner &runner,
                                            const std::string &buildozer,
                                            std::string_view package) {
  PackageFile file;
  ASSIGN_OR_RETURN(file.rules, ReadBuildFile(runner, buildozer, package));
  ASSIGN_OR_RETURN(file.unnamed,
                   ReadUnnamedCalls(runner, buildozer, package, file.rules));
  return file;
}

// The BUILD files of the packages that had one at the parent, read there.
// The commit checked out is `first` again on return.
absl::StatusOr<absl::flat_hash_map<std::string, PackageFile>> RulesAtParent(
    CommandRunner &runner, const Options &options, const std::string &first,
    const std::vector<std::string> &packages) {
  absl::flat_hash_map<std::string, PackageFile> before;
  ASSIGN_OR_RETURN(std::string parent, ParentOf(runner, first));
  if (parent.empty()) return before;
  std::vector<std::string> existing;
  for (const std::string &package : packages) {
    ASSIGN_OR_RETURN(bool has, HasBuildFile(runner, parent, package));
    if (has) existing.push_back(package);
  }
  if (existing.empty()) return before;
  RETURN_IF_ERROR(Detach(runner, parent));
  for (const std::string &package : existing) {
    ASSIGN_OR_RETURN(before[package],
                     ReadPackageFile(runner, options.buildozer, package));
  }
  RETURN_IF_ERROR(Detach(runner, first));
  return before;
}

// One hunk of `git diff -U0` of a BUILD file.
struct Hunk {
  int first = 0;  // the first line it covers in the new file; for a deletion,
                  // the line before the deleted ones
  bool deletion = false;  // lines were removed and none added
  // The lines that are code (not blank, not a comment), in the new file: each
  // added one, and `first` for each removed one. Removed lines have no line of
  // their own; those of a replacement stand where its added lines do.
  std::vector<int> code;
  // The first line it removes in the old file; for an addition alone, the
  // line after which it adds.
  int old_first = 0;
  // The same code lines, each in its own file: an added one in the new file,
  // a removed one in the old.
  std::vector<int> added_code;
  std::vector<int> removed_code;
};

// The hunks of `git diff -U0`. An error Status is a hunk header that cannot be
// read: the lines of that hunk are unknown.
absl::StatusOr<std::vector<Hunk>> ParseHunks(std::string_view diff);

// The code lines of `hunks` that lie in no rule of their own side, a removed
// one in `before` and an added one in `after`, or in an unnamed call of it (a
// comprehension may share a line with a rule): `path:LINE`, and `path:LINE at
// the parent` for a removed one. Defined with the rule logic below.
std::vector<std::string> CodeOutsideRules(const std::vector<Hunk> &hunks,
                                          const PackageFile &before,
                                          const PackageFile &after,
                                          std::string_view path);

// The targets of a package that the first commit adds or changes, by name: the
// statements (rules and macro calls) that a hunk of the BUILD file touches and
// that are new or different from the parent's. A statement whose text did not
// change is not touched, though a .bzl it loads did. Defined with the rule
// logic below.
std::vector<std::string> TouchedTargets(std::span<const BuildRule> before,
                                        std::span<const BuildRule> after,
                                        const std::vector<Hunk> &hunks);

// Records what uses each filegroup of `after` that is new against `before` and
// not testonly (and is neither a test nor testonly) in its `non_test_users`.
// Defined with the owners below.
void ReadFilegroupUsers(const TestGraph &graph, std::string_view package,
                        std::span<const BuildRule> before,
                        std::span<BuildRule> after);

// A test target the first commit adds to a BUILD file.
struct AddedTest {
  std::string label;
  // Where Bazel reports an error in it: `pkg/BUILD.bazel:LINE` for each line
  // of its statement.
  std::vector<std::string> sites;
  // The labels its attributes name (srcs, data, a macro's config ...).
  std::vector<std::string> reads;
};

// What the build files of the packages that changed say in the first commit.
struct BuildChanges {
  std::vector<std::string> reasons;  // a rule that may not change there
  // The packages whose BUILD file does not load on the tree, by package, with
  // the line of the error: in a question their targets are red for want of the
  // code put back; for a slice of tests the range is refused (`reasons`).
  absl::flat_hash_map<std::string, std::string> unloadable;
  // The targets of those packages the question holds, by label, with the line.
  absl::flat_hash_map<std::string, std::string> unloadable_targets;
  // The question mode (Options::required_files): the tree is the tip's.
  bool tip_tree = false;
  // The kind of each named statement of the BUILD files at the first commit,
  // by label: which targets a Starlark test file's symbols make.
  absl::flat_hash_map<std::string, std::string> kinds;
  // The `*_test` rules the BUILD files add, but not the manual helpers that run
  // no test source of the slice. The test graph is main's, so it has no entry
  // for them.
  std::vector<AddedTest> added;
  // The `*_test` rules the BUILD files change (they existed with another
  // statement): FindOwners moves into `added` those that gain a changed file.
  std::vector<AddedTest> changed_tests;
  // The checkout's top directory, set when the build failed: Bazel reports a
  // BUILD file's lines by its absolute path.
  std::string toplevel;
  // The names of the targets each package's BUILD file adds or changes.
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> touched;
  // The names of every statement of each package's BUILD file at the first
  // commit, touched or not.
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> statements;
  // The names of the statements of each package's BUILD file that are new or
  // whose text differs from the parent's, in any slice (`touched` is only read
  // for a Starlark one). The statement's own name: a target a macro makes is
  // not among them.
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> changed;
};

// The label that `entry`, a value of an attribute of a rule in `package`,
// names: `//p:f`, `//p/f` (the target f of package p/f), `:f` and `f`.
std::string LabelOfEntry(std::string_view entry, std::string_view package) {
  if (absl::ConsumePrefix(&entry, "//")) {
    if (absl::StrContains(entry, ':')) return absl::StrCat("//", entry);
    size_t slash = entry.rfind('/');
    return absl::StrCat(
        "//", entry, ":",
        entry.substr(slash == std::string_view::npos ? 0 : slash + 1));
  }
  absl::ConsumePrefix(&entry, ":");
  return absl::StrCat("//", package, ":", entry);
}

// The values of an attribute as buildozer prints it: the entries of a list, or
// the one word of a string; none for an expression (a glob, a concatenation).
std::vector<std::string> PrintedValues(std::string_view value) {
  if (std::optional<std::vector<std::string>> list = PrintedList(value)) {
    return *std::move(list);
  }
  if (value.empty() || absl::StrContains(value, ' ')) return {};
  return {std::string(value)};
}

// The attributes of a test that name files: only these credit a target with a
// changed file. An attribute such as `args` or `tags` may mention one without
// reading it. It is a list because a macro names its files by its own
// attributes: `tlc_test` reads its model by `config` and `spec`, and
// `tla_trace_log_test` its trace by `log` (formal/trace.bzl). A new macro
// attribute is added here by a reviewed change; until then a slice that names
// its file only there is rejected, which is the safe side.
constexpr std::array<std::string_view, 5> kFileAttributes = {
    "srcs", "data", "config", "spec", "log"};

// Reads a new test of `package`: its tags and the labels its file attributes
// name, from the syntax buildozer prints. Sets `manual` for a test tagged
// manual, a helper that another target runs (the tags are those of the
// statement: a name or a comment that says "manual" does not make it one).
absl::Status ReadAddedTest(CommandRunner &runner, const std::string &buildozer,
                           const BuildRule &rule, std::string_view package,
                           AddedTest &added, bool &manual) {
  for (const std::string &attribute : rule.attributes) {
    bool tags = attribute == "tags";
    if (!tags && !absl::c_linear_search(kFileAttributes, attribute)) continue;
    ASSIGN_OR_RETURN(std::string value,
                     Print(runner, buildozer, attribute, added.label));
    if (tags) {
      std::optional<std::vector<std::string>> list = PrintedList(value);
      manual = list.has_value() && absl::c_linear_search(*list, "manual");
      continue;
    }
    for (const std::string &entry : PrintedValues(value)) {
      added.reads.push_back(LabelOfEntry(entry, package));
    }
  }
  return absl::OkStatus();
}

// What `rule` was before: absent (new), the same text (left alone) or changed.
enum class Was { kAbsent, kSame, kChanged };

Was WasRule(std::span<const BuildRule> before, const BuildRule &rule) {
  auto old = absl::c_find_if(before, [&](const BuildRule &candidate) {
    return candidate.name == rule.name;
  });
  if (old == before.end()) return Was::kAbsent;
  return old->text == rule.text ? Was::kSame : Was::kChanged;
}

// Records in `changes` the test targets of `after` that are new against
// `before`, and where Bazel reports an error in each.
absl::Status AddedTests(CommandRunner &runner, const std::string &buildozer,
                        std::span<const BuildRule> before,
                        std::span<const BuildRule> after,
                        std::string_view package,
                        const std::vector<std::string> &source_labels,
                        BuildChanges &changes) {
  for (const BuildRule &rule : after) {
    if (!rule.kind.ends_with("_test")) continue;
    Was was = WasRule(before, rule);
    if (was == Was::kSame) continue;
    AddedTest added = {.label = absl::StrCat("//", package, ":", rule.name)};
    bool manual = false;
    RETURN_IF_ERROR(
        ReadAddedTest(runner, buildozer, rule, package, added, manual));
    // A manual helper is skipped unless it runs a test source of the slice.
    if (manual && !absl::c_any_of(added.reads, [&](const std::string &label) {
          return absl::c_linear_search(source_labels, label);
        })) {
      continue;
    }
    for (int line = rule.startline; line <= rule.endline; ++line) {
      added.sites.push_back(
          absl::StrCat(package.empty() ? "" : absl::StrCat(package, "/"),
                       kBuildFile, ":", line));
    }
    (was == Was::kChanged ? changes.changed_tests : changes.added)
        .push_back(std::move(added));
  }
  return absl::OkStatus();
}

// The double-quoted strings of a printed value or a statement: a string, a list
// or a select.
std::vector<std::string> QuotedStrings(std::string_view value) {
  std::vector<std::string> strings;
  std::vector<std::string_view> parts = absl::StrSplit(value, '"');
  for (size_t i = 1; i < parts.size(); i += 2) {
    strings.emplace_back(parts[i]);
  }
  return strings;
}

// What the first commit's diff of the BUILD file of `package` says: the
// targets it adds or changes when `want_touched`, and whether the rules it
// makes must be read from Bazel's evaluation of the file: it has calls
// buildozer cannot name, at either commit, and the commit changes its code
// outside the named rules, where it may add, change or remove their rules.
// `was` and `is` are the file before and after.
absl::StatusOr<bool> ReadBuildDiff(CommandRunner &runner,
                                   const std::string &first,
                                   const std::string &package,
                                   const PackageFile &was,
                                   const PackageFile &is, bool want_touched,
                                   BuildChanges &changes) {
  bool unnamed = !was.unnamed.empty() || !is.unnamed.empty();
  if (!want_touched && !unnamed) return false;
  std::string path = package.empty() ? std::string(kBuildFile)
                                     : absl::StrCat(package, "/", kBuildFile);
  // The diff of the first commit is against its parent.
  ASSIGN_OR_RETURN(
      std::string diff,
      Capture(runner,
              {"git", "-c", "core.quotePath=false", "diff-tree", "-p", "-U0",
               "--no-commit-id", "--no-renames", "--root", first, "--", path}));
  ASSIGN_OR_RETURN(std::vector<Hunk> hunks, ParseHunks(diff));
  bool evaluate = unnamed && !CodeOutsideRules(hunks, was, is, path).empty();
  if (want_touched) {
    for (std::string &name : TouchedTargets(was.rules, is.rules, hunks)) {
      changes.touched[package].insert(std::move(name));
    }
  }
  return evaluate;
}

// A rule as Bazel evaluated the BUILD file that makes it, as
// `bazel query --output=build` prints it
// (https://bazel.build/query/language#output-build): each rule a comprehension,
// a `for` block or a macro makes is one, with the attributes the call set,
// the macro's `generator_*` among them.
struct EvaluatedRule {
  std::string kind;  // the rule class (a macro's rule, not the macro)
  std::string name;
  // The `name` of the macro call that made it; empty for a rule called in the
  // BUILD file itself.
  std::string generator_name;
  // The `kind(` line and the printed attributes, but for
  // `generator_location`: a line that moved alone is no change.
  std::string definition;
  std::string visibility;  // as printed; empty when not set
  bool testonly = false;
  bool manual = false;  // tagged manual
  int line = 0;         // where in the BUILD file the call that made it starts
  // The strings of its file attributes (kFileAttributes): the labels it reads,
  // absolute as Bazel prints them.
  std::vector<std::string> reads;
};

// The parts of `PATH:LINE:COLUMN` split at its colons, at least.
constexpr size_t kLocationParts = 3;

// The line of `# PATH:LINE:COLUMN`, the comment Bazel prints before a rule
// for the place of its call; 0 for another line.
int LocationLine(std::string_view comment) {
  if (!absl::ConsumePrefix(&comment, "# ")) return 0;
  std::vector<std::string_view> parts = absl::StrSplit(comment, ':');
  int line = 0;
  if (parts.size() < kLocationParts ||
      !absl::SimpleAtoi(parts[parts.size() - 2], &line)) {
    return 0;
  }
  return line;
}

// Whether `line` opens a rule of the output: `kind(` at the start of a line.
bool OpensARule(std::string_view line) {
  return absl::ConsumeSuffix(&line, "(") && !line.empty() &&
         absl::c_all_of(line, IsNameCharacter);
}

// Reads the attribute line `  name = value,` of a rule into `rule`; false for
// a line of another shape.
bool ReadEvaluatedAttribute(std::string_view line, EvaluatedRule &rule) {
  std::string_view text = line;
  if (!absl::ConsumePrefix(&line, "  ")) return false;
  size_t equals = line.find(" = ");
  if (equals == std::string_view::npos || equals == 0) return false;
  std::string_view attribute = line.substr(0, equals);
  std::string_view value = line.substr(equals + std::string_view(" = ").size());
  absl::ConsumeSuffix(&value, ",");
  if (attribute == "generator_location") return true;
  absl::StrAppend(&rule.definition, text, "\n");
  std::vector<std::string> strings = QuotedStrings(value);
  if (attribute == "name" || attribute == "generator_name") {
    if (strings.size() != 1) return false;
    (attribute == "name" ? rule.name : rule.generator_name) = strings[0];
  } else if (attribute == "testonly") {
    rule.testonly = value == "True" || value == "1";
  } else if (attribute == "visibility") {
    rule.visibility = value;
  } else if (attribute == "tags") {
    rule.manual = absl::c_linear_search(strings, "manual");
  } else if (absl::c_linear_search(kFileAttributes, attribute)) {
    rule.reads.insert(rule.reads.end(), strings.begin(), strings.end());
  }
  return true;
}

// The rules of the output of `bazel query --output=build`. Lines outside a
// rule (Bazel's own, on standard error, and the comments that say where a
// rule was made) are skipped. An error Status is a rule that cannot be read.
absl::StatusOr<std::vector<EvaluatedRule>> ParseEvaluatedRules(
    std::string_view output) {
  std::vector<EvaluatedRule> rules;
  std::optional<EvaluatedRule> rule;
  std::string_view previous;
  auto unreadable = [](std::string_view what) {
    return InternalErrorBuilder()
           << "unreadable output of bazel query: " << what;
  };
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (!rule.has_value()) {
      if (OpensARule(line)) {
        rule.emplace();
        rule->kind = std::string(line.substr(0, line.size() - 1));
        // The kind is part of the definition: a test that turns into a
        // binary with the same attributes changed.
        rule->definition = absl::StrCat(line, "\n");
        rule->line = LocationLine(previous);
      }
      previous = line;
      continue;
    }
    if (line == ")") {
      if (rule->name.empty()) return unreadable("a rule with no name");
      rules.push_back(*std::move(rule));
      rule.reset();
      continue;
    }
    if (!ReadEvaluatedAttribute(line, *rule)) return unreadable(line);
  }
  if (rule.has_value()) return unreadable("a rule that does not end");
  return rules;
}

// Whether the text of a failed Bazel command says what is wrong with the tree:
// a package that does not load, a target that does not analyse, a compile or
// link error. Anything else (the admission tool refusing, a server that died,
// a key, a timeout) is no fact about the tree: no verdict.
// Whether a line carries a compiler or linker diagnostic of the tree: a
// `file:line:col: error:` of a compiler, an `undefined reference`, or the
// linker's own `ld.lld: error:`.
bool HasDiagnostic(std::string_view text) {
  if (absl::StrContains(text, "undefined reference") ||
      absl::StrContains(text, "ld.lld: error:")) {
    return true;
  }
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    for (size_t at = line.find(": error:"); at != std::string_view::npos;
         at = line.find(": error:", at + 1)) {
      // `path:12:3: error:`: digits before the colon, after another colon.
      if (at > 0 &&
          absl::ascii_isdigit(static_cast<unsigned char>(line[at - 1]))) {
        return true;
      }
    }
    if (absl::StrContains(line, "fatal error:") &&
        absl::StrContains(line, ".h")) {
      return true;
    }
  }
  return false;
}

// One action (or load, or analysis) that failed, as Bazel prints it: an
// `ERROR: <where>: <what> failed: <why>` line and the lines of the action's own
// output after it (its diagnostics), up to the next ERROR, INFO, summary or
// test log.
struct FailedAction {
  std::string line;
  std::string diagnostics;
  bool open = true;
};

// The ERROR lines of Bazel that end a run and say nothing of any action.
bool IsRunSummary(std::string_view line) {
  return absl::StrContains(line, "Build did NOT complete successfully") ||
         absl::StrContains(line, "command succeeded, but there were errors") ||
         absl::StrContains(line, "command succeeded, but not all targets") ||
         absl::StrContains(line, "Couldn't start the build") ||
         absl::StrContains(line, "Evaluation of query") ||
         absl::StrContains(line, "contains an error and its package is in") ||
         absl::StrContains(line, "No test targets were found");
}

bool EndsActionOutput(std::string_view line) {
  return line.starts_with("INFO:") || line.starts_with("WARNING:") ||
         line.starts_with("FAIL:") || line.starts_with("//") ||
         line.starts_with("Executed ") || line.starts_with("There were ") ||
         line.starts_with("Target ") || line.starts_with("FAILED:");
}

// The failed actions of a run's output. The logs of failing tests (the blocks
// between "==== Test output for" and a line of equal signs) are no action's:
// they are never read for markers of the tree or of the infrastructure.

std::vector<FailedAction> FailedActions(std::string_view output) {
  std::vector<FailedAction> actions;
  bool in_test_log = false;
  std::vector<std::string_view> lines = SplitLines(output);
  for (size_t at = 0; at < lines.size(); ++at) {
    std::string_view line = lines[at];
    if (in_test_log) {
      in_test_log = !ClosesTestLog(lines, at);
    } else if (line.starts_with("==================== Test output for")) {
      in_test_log = true;
    } else if (line.starts_with("ERROR: ")) {
      if (!IsRunSummary(line)) actions.push_back({.line = std::string(line)});
    } else if (!actions.empty() && actions.back().open) {
      if (EndsActionOutput(line)) {
        actions.back().open = false;
      } else {
        absl::StrAppend(&actions.back().diagnostics, line, "\n");
      }
    }
  }
  return actions;
}

enum class FailureKind { kTree, kInfrastructure, kUnknown };

// What one failed action says: of the infrastructure when its own reason (the
// text after "failed:") is one (the executor, a lost input, a kill, a
// deadline); of the tree when it is a package that does not load, a target that
// does not analyse, a missing input, or its own output carries a compiler or
// linker diagnostic; anything else says nothing.
FailureKind ClassifyAction(const FailedAction &action) {
  constexpr std::array<std::string_view, 9> kInfrastructure = {
      "(Exit 34)",
      "Remote Execution Failure",
      "UNAVAILABLE",
      "DEADLINE_EXCEEDED",
      "RESOURCE_EXHAUSTED",
      "Lost inputs",
      "Exec failed due to IOException",
      "Killed",
      "PERMISSION_DENIED"};
  constexpr std::array<std::string_view, 18> kTree = {
      "error loading package",
      "package contains errors",
      "no such package",
      "no such target",
      "no such attribute",
      "Analysis of target",
      "missing input file",
      "Traceback",
      "Error in ",
      "does not contain symbol",
      "cannot load",
      "Every .bzl file must have a corresponding package",
      "is invalid because",
      "is not a package",
      "Unable to find package",
      "input file(s) do not exist",
      "errors encountered resolving select() keys",
      "Visibility error"};
  std::string_view line = action.line;
  constexpr std::string_view kFailedMarker = " failed: ";
  size_t failed = line.find(kFailedMarker);
  std::string_view reason = failed == std::string_view::npos
                                ? line
                                : line.substr(failed + kFailedMarker.size());
  if (absl::c_any_of(kInfrastructure, [&](std::string_view marker) {
        return absl::StrContains(reason, marker);
      })) {
    return FailureKind::kInfrastructure;
  }
  std::string text = absl::StrCat(action.line, "\n", action.diagnostics);
  if (HasDiagnostic(action.diagnostics) || HasDiagnostic(action.line) ||
      absl::c_any_of(kTree, [&](std::string_view marker) {
        return absl::StrContains(text, marker);
      })) {
    return FailureKind::kTree;
  }
  return FailureKind::kUnknown;
}

// Whether the output of a failed Bazel command says, action by action, that the
// tree is wrong: there is a failed action and each is of the tree. Anything
// else (the admission tool, a server, a key, an action whose reason is not
// known) is no verdict.
bool IsTreeError(std::string_view text) {
  std::vector<FailedAction> actions = FailedActions(text);
  return !actions.empty() &&
         absl::c_all_of(actions, [](const FailedAction &action) {
           return ClassifyAction(action) == FailureKind::kTree;
         });
}

// The line of Bazel's text that says what is wrong: a Starlark error's own
// line ("Error: file ... does not contain symbol ..."), else the first
// "ERROR:" line that is no traceback header, else the first line.
std::string FirstErrorLine(std::string_view text) {
  std::string_view first_error;
  std::string_view first_line;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty()) continue;
    if (first_line.empty()) first_line = line;
    if (line.starts_with("Error: ")) return std::string(line);
    if (first_error.empty() && line.starts_with("ERROR: ") &&
        !absl::StrContains(line, "Traceback")) {
      first_error = line;
    }
  }
  return std::string(first_error.empty() ? first_line : first_error);
}

// The rules Bazel evaluates the BUILD file of `package` to, in the tree
// checked out, through the caller's command for Bazel (the gate admits a
// query without waiting: tools/agents/bazel_gate.py, LIGHT). An error Status
// is a package that does not load, or an output that cannot be read.
absl::StatusOr<std::vector<EvaluatedRule>> EvaluateBuildFile(
    CommandRunner &runner, const Options &options, std::string_view package) {
  std::vector<std::string> argv = options.bazel;
  argv.insert(argv.end(), {"query", "--output=build", "--noshow_progress",
                           absl::StrCat("kind(rule, //", package, ":*)")});
  ASSIGN_OR_RETURN(CommandResult queried, runner.Run(argv));
  if (queried.exit_code != 0) {
    // The package does not load on this tree: a fact about the range. Any other
    // failure of the query is no verdict.
    if (IsTreeError(queried.output)) {
      return absl::FailedPreconditionError(queried.output);
    }
    return InternalErrorBuilder()
           << "bazel query of //" << package << ":* failed, exit "
           << queried.exit_code << ": " << FirstErrorLine(queried.output);
  }
  return ParseEvaluatedRules(
      absl::StripTrailingAsciiWhitespace(queried.output));
}

// The refusal for a package whose BUILD file does not load on the tree the
// question holds, with the error line: the range's BUILD file uses something
// that only its own macro or rule change adds, which that tree lacks.
// The text of Bazel's failure a FAILED_PRECONDITION status of EvaluateBuildFile
// carries, without the name of the code.
std::string BazelText(const absl::Status &status) {
  std::string text = status.ToString();
  std::string_view view = text;
  absl::ConsumePrefix(&view, "FAILED_PRECONDITION: ");
  return std::string(view);
}

std::string BuildDoesNotLoad(std::string_view package, std::string_view error) {
  return absl::StrCat(
      "the BUILD file of package ", package,
      " does not load on the tree of the question (", FirstErrorLine(error),
      "): the range uses in a BUILD file something its own macro or rule "
      "change adds; land that macro or rule change first, by itself "
      "(No-behaviour-change if it has a default that changes nothing), then "
      "this range");
}

// The rules of `evaluated` that no named statement of `file`, the BUILD file
// at the same commit, makes (by its name, or as the macro call that generated
// it): the statements are judged by their text, these by their evaluation.
std::vector<EvaluatedRule> UnnamedRules(std::vector<EvaluatedRule> evaluated,
                                        const PackageFile &file) {
  absl::flat_hash_set<std::string_view> statements;
  for (const BuildRule &rule : file.rules) statements.insert(rule.name);
  std::erase_if(evaluated, [&](const EvaluatedRule &rule) {
    return statements.contains(rule.name) ||
           statements.contains(rule.generator_name);
  });
  return evaluated;
}

// The names of the rules of `after` that are new or whose definition differs
// from `before`'s, and of those of `before` that `after` lacks.
std::vector<std::string> ChangedRules(std::span<const EvaluatedRule> before,
                                      std::span<const EvaluatedRule> after) {
  absl::flat_hash_map<std::string_view, const EvaluatedRule *> was;
  for (const EvaluatedRule &rule : before) was[rule.name] = &rule;
  absl::flat_hash_set<std::string_view> present;
  std::vector<std::string> changed;
  for (const EvaluatedRule &rule : after) {
    present.insert(rule.name);
    auto old = was.find(rule.name);
    if (old == was.end() || old->second->definition != rule.definition) {
      changed.push_back(rule.name);
    }
  }
  for (const EvaluatedRule &rule : before) {
    if (!present.contains(rule.name)) changed.push_back(rule.name);
  }
  return changed;
}

// The rules as BuildRuleViolations judges them: the definition is the text.
std::vector<BuildRule> AsBuildRules(std::span<const EvaluatedRule> evaluated) {
  std::vector<BuildRule> rules;
  rules.reserve(evaluated.size());
  for (const EvaluatedRule &rule : evaluated) {
    rules.push_back({.kind = rule.kind,
                     .name = rule.name,
                     .text = rule.definition,
                     .visibility = rule.visibility,
                     .testonly = rule.testonly});
  }
  return rules;
}

// Where Bazel reports an error in a rule made at `line` of the BUILD file of
// `package`: each line of the unnamed call of `file` that holds it, or that
// line alone.
std::vector<std::string> SitesOfCall(const PackageFile &file,
                                     std::string_view package, int line) {
  int first = line;
  int last = line;
  for (const UnnamedCall &call : file.unnamed) {
    if (line >= call.startline && line <= call.endline) {
      first = call.startline;
      last = call.endline;
    }
  }
  std::vector<std::string> sites;
  for (int at = first; at <= last; ++at) {
    sites.push_back(
        absl::StrCat(package.empty() ? "" : absl::StrCat(package, "/"),
                     kBuildFile, ":", at));
  }
  return sites;
}

// Judges the rules of the BUILD file of `package` that no named statement
// makes, by Bazel's evaluation of the file at the parent (`then`) and at the
// first commit (`now`), as the named ones are judged by their text: a reason
// for each that may not change in a tests-only commit, the targets the commit
// adds or changes when `want_touched`, and its new tests.
void JudgeEvaluated(std::string_view package, const PackageFile &was,
                    const PackageFile &is, std::vector<EvaluatedRule> then,
                    std::vector<EvaluatedRule> now, bool want_touched,
                    const std::vector<std::string> &source_labels,
                    absl::FunctionRef<bool(std::string_view)> is_test,
                    BuildChanges &changes) {
  then = UnnamedRules(std::move(then), was);
  now = UnnamedRules(std::move(now), is);
  absl::c_move(BuildRuleViolations(AsBuildRules(then), AsBuildRules(now),
                                   package, is_test),
               std::back_inserter(changes.reasons));
  if (want_touched) {
    for (std::string &name : ChangedRules(then, now)) {
      changes.touched[std::string(package)].insert(std::move(name));
    }
  }
  for (const EvaluatedRule &rule : now) {
    if (!rule.kind.ends_with("_test") ||
        absl::c_any_of(then, [&](const EvaluatedRule &old) {
          return old.name == rule.name;
        })) {
      continue;
    }
    // A manual helper is skipped unless it runs a test source of the slice,
    // as AddedTests skips one.
    if (rule.manual &&
        !absl::c_any_of(rule.reads, [&](const std::string &label) {
          return absl::c_linear_search(source_labels, label);
        })) {
      continue;
    }
    changes.added.push_back(
        {.label = absl::StrCat("//", package, ":", rule.name),
         .sites = SitesOfCall(is, package, rule.line),
         .reads = rule.reads});
  }
}

// Judges by Bazel's evaluation (JudgeEvaluated, one query of each package at
// each commit) the BUILD files of `evaluate`: their calls buildozer cannot
// name may add, change or remove rules, as the first commit changes code
// outside their named rules. A package Bazel cannot load is an error (no
// verdict). `at_parent` are the packages with a BUILD file at the parent.
// A package that does not load: in a question its targets are red for want of
// the code put back; for a slice of tests the range is refused.
void NoteUnloadable(const Options &options, const std::string &package,
                    const absl::Status &status, BuildChanges &changes) {
  if (options.question_mode) {
    changes.unloadable[package] = FirstErrorLine(BazelText(status));
  } else {
    changes.reasons.push_back(BuildDoesNotLoad(package, BazelText(status)));
  }
}

absl::Status JudgeUnnamedCalls(
    CommandRunner &runner, const Options &options, const std::string &first,
    const std::vector<std::string> &evaluate,
    const absl::flat_hash_set<std::string> &at_parent,
    absl::flat_hash_map<std::string, PackageFile> &before,
    absl::flat_hash_map<std::string, PackageFile> &after, bool want_touched,
    const std::vector<std::string> &source_labels,
    absl::FunctionRef<bool(std::string_view)> is_test, BuildChanges &changes);

// What the build files of `packages` say in the first commit against its
// parent: a reason for each rule that may not change in a tests-only commit,
// and the targets they add or change. The files are read as syntax, so a
// package that does not load at the first commit is reviewed like any other;
// one that does not parse is an error (no verdict). A file whose unnamed
// calls may make other rules is also evaluated (JudgeUnnamedCalls). The
// commit checked out is the first commit, and is again on return.
absl::StatusOr<BuildChanges> BuildFileViolations(
    CommandRunner &runner, const TestGraph &graph, const Options &options,
    const std::string &first, const std::vector<std::string> &packages,
    const std::vector<std::string> &source_labels, bool want_touched) {
  BuildChanges changes;
  SideJudge judge(runner, first,
                  {.tip = options.last, .base = absl::StrCat(first, "^")});
  auto is_test = [&](std::string_view path) { return judge.IsTestPath(path); };
  absl::flat_hash_map<std::string, PackageFile> after;
  for (const std::string &package : packages) {
    ASSIGN_OR_RETURN(after[package],
                     ReadPackageFile(runner, options.buildozer, package));
  }
  ASSIGN_OR_RETURN(auto before,
                   RulesAtParent(runner, options, first, packages));
  absl::flat_hash_set<std::string> at_parent;
  for (const auto &[package, file] : before) at_parent.insert(package);
  std::vector<std::string> evaluate;
  for (const std::string &package : packages) {
    const PackageFile &was = before[package];
    PackageFile &is = after[package];
    ReadFilegroupUsers(graph, package, was.rules, is.rules);
    absl::c_move(BuildRuleViolations(was.rules, is.rules, package, is_test),
                 std::back_inserter(changes.reasons));
    RETURN_IF_ERROR(AddedTests(runner, options.buildozer, was.rules, is.rules,
                               package, source_labels, changes));
    ASSIGN_OR_RETURN(bool evaluated, ReadBuildDiff(runner, first, package, was,
                                                   is, want_touched, changes));
    if (evaluated) evaluate.push_back(package);
    for (const BuildRule &rule : is.rules) {
      changes.statements[package].insert(rule.name);
      changes.kinds[absl::StrCat("//", package, ":", rule.name)] = rule.kind;
      if (!absl::c_any_of(was.rules, [&](const BuildRule &old) {
            return old.name == rule.name && old.text == rule.text;
          })) {
        changes.changed[package].insert(rule.name);
      }
    }
  }
  RETURN_IF_ERROR(JudgeUnnamedCalls(runner, options, first, evaluate, at_parent,
                                    before, after, want_touched, source_labels,
                                    is_test, changes));
  RETURN_IF_ERROR(judge.status());
  return changes;
}

absl::Status JudgeUnnamedCalls(
    CommandRunner &runner, const Options &options, const std::string &first,
    const std::vector<std::string> &evaluate,
    const absl::flat_hash_set<std::string> &at_parent,
    absl::flat_hash_map<std::string, PackageFile> &before,
    absl::flat_hash_map<std::string, PackageFile> &after, bool want_touched,
    const std::vector<std::string> &source_labels,
    absl::FunctionRef<bool(std::string_view)> is_test, BuildChanges &changes) {
  if (evaluate.empty()) return absl::OkStatus();
  // One query of each package at the first commit, and one at the parent of
  // each that had its BUILD file there.
  absl::flat_hash_map<std::string, std::vector<EvaluatedRule>> now;
  absl::flat_hash_map<std::string, std::vector<EvaluatedRule>> then;
  for (const std::string &package : evaluate) {
    absl::StatusOr<std::vector<EvaluatedRule>> evaluated =
        EvaluateBuildFile(runner, options, package);
    if (absl::IsFailedPrecondition(evaluated.status())) {
      NoteUnloadable(options, package, evaluated.status(), changes);
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(now[package], std::move(evaluated));
  }
  if (absl::c_any_of(evaluate, [&](const std::string &package) {
        return at_parent.contains(package);
      })) {
    ASSIGN_OR_RETURN(std::string parent, ParentOf(runner, first));
    RETURN_IF_ERROR(Detach(runner, parent));
    for (const std::string &package : evaluate) {
      if (!at_parent.contains(package)) continue;
      absl::StatusOr<std::vector<EvaluatedRule>> evaluated =
          EvaluateBuildFile(runner, options, package);
      if (absl::IsFailedPrecondition(evaluated.status())) {
        NoteUnloadable(options, package, evaluated.status(), changes);
        RETURN_IF_ERROR(Detach(runner, first));
        return absl::OkStatus();
      }
      ASSIGN_OR_RETURN(then[package], std::move(evaluated));
    }
    RETURN_IF_ERROR(Detach(runner, first));
  }
  for (const std::string &package : evaluate) {
    JudgeEvaluated(package, before[package], after[package],
                   std::move(then[package]), std::move(now[package]),
                   want_touched, source_labels, is_test, changes);
  }
  return absl::OkStatus();
}

struct Owners {
  std::vector<std::string> all;  // the tests that read any of the files
  std::vector<std::string> own;  // those whose own source is among them
  // New test targets main's graph lacks, that own a file of the slice.
  std::vector<std::string> added;
  std::vector<std::string> loading;  // packages that load a Starlark test file
  // The own and added targets that only tests-only commits' files make own
  // (Options::tests_only_files): they run, and need not fail. The files, too.
  std::vector<std::string> lenient;
  std::vector<std::string> lenient_files;
  // The changed test files each test reads (any depth), by target: an error of
  // the build names a target's own files, not another target's.
  absl::flat_hash_map<std::string, std::vector<std::string>> files_read;
  // The targets whose rule kind a changed Starlark test file defines: it is the
  // case source of those alone (it is read by every owner).
  std::vector<std::string> starlark_dependents;
};

// Records in the `non_test_users` of each filegroup of `after` that is new
// against `before` and not testonly the rules that use it and are neither tests
// nor testonly. The graph holds only what the tests reach: a user the tests
// never reach would be a rule the first commit changes, which it may not.
void ReadFilegroupUsers(const TestGraph &graph, std::string_view package,
                        std::span<const BuildRule> before,
                        std::span<BuildRule> after) {
  for (BuildRule &rule : after) {
    const bool is_new = !absl::c_any_of(
        before, [&](const BuildRule &old) { return old.name == rule.name; });
    if (rule.kind != kFilegroup || rule.testonly || !is_new) continue;
    rule.non_test_users =
        graph.NonTestUsers(absl::StrCat("//", package, ":", rule.name));
  }
}

// The first string of `text` between double quotes.
std::optional<std::string_view> FirstQuoted(std::string_view text) {
  size_t open = text.find('"');
  size_t close =
      open == std::string_view::npos ? open : text.find('"', open + 1);
  if (close == std::string_view::npos) return std::nullopt;
  return text.substr(open + 1, close - open - 1);
}

// The file a label in a load() of `file` names, relative to the repository's
// root; empty for the label of another repository (or one with no package).
std::string FileOfLabel(std::string_view file, std::string_view label) {
  if (absl::ConsumePrefix(&label, ":")) {
    size_t slash = file.rfind('/');
    return slash == std::string_view::npos
               ? std::string(label)
               : absl::StrCat(file.substr(0, slash + 1), label);
  }
  if (!absl::ConsumePrefix(&label, "//")) return "";
  size_t colon = label.find(':');
  if (colon == std::string_view::npos) return "";
  return colon == 0 ? std::string(label.substr(1))
                    : absl::StrCat(label.substr(0, colon), "/",
                                   label.substr(colon + 1));
}

// A line of `git grep -n` that matched `load(`: `path:LINE:text`.
struct GrepMatch {
  std::string file;
  int number = 0;
  std::string_view after_call;  // what follows `load(`
};

std::optional<GrepMatch> ParseGrepMatch(std::string_view line) {
  size_t colon = line.find(':');
  size_t second =
      colon == std::string_view::npos ? colon : line.find(':', colon + 1);
  if (second == std::string_view::npos) return std::nullopt;
  GrepMatch match;
  if (!absl::SimpleAtoi(line.substr(colon + 1, second - colon - 1),
                        &match.number)) {
    return std::nullopt;
  }
  size_t call = line.find(kLoadCall, second);
  if (call == std::string_view::npos) return std::nullopt;
  match.file = std::string(line.substr(0, colon));
  match.after_call = line.substr(call + kLoadCall.size());
  return match;
}

// The repository's Starlark loads at the commit checked out: for each file
// (a BUILD.bazel or a .bzl), the files its load() statements name. A load
// statement is read as syntax: the first string after `load(`, on that line or
// the next (buildifier breaks the line after the parenthesis for a long one).
// Labels of other repositories name no file of this one.
absl::StatusOr<absl::btree_map<std::string, std::vector<std::string>>>
ReadLoads(CommandRunner &runner) {
  std::vector<std::string> argv = {"git", "grep",  "-n",
                                   "-A1", "-e",    std::string(kLoadCall),
                                   "--",  "*.bzl", "*BUILD.bazel"};
  ASSIGN_OR_RETURN(CommandResult found, runner.Run(argv));
  // `git grep` exits 1 when nothing matches.
  if (found.exit_code != 0 && found.exit_code != 1) {
    return InternalErrorBuilder()
           << "`" << absl::StrJoin(argv, " ") << "` exit " << found.exit_code
           << ": " << found.output;
  }
  absl::btree_map<std::string, std::vector<std::string>> loads;
  std::string file;            // the file of the load waiting for its label
  std::string context_prefix;  // what a context line of it starts with
  for (std::string_view line : absl::StrSplit(found.output, '\n')) {
    std::string_view text;
    if (!context_prefix.empty() && line.starts_with(context_prefix)) {
      text = line.substr(context_prefix.size());
    } else if (std::optional<GrepMatch> match = ParseGrepMatch(line)) {
      file = match->file;
      context_prefix = absl::StrCat(file, "-", match->number + 1, "-");
      text = match->after_call;
    } else {
      continue;
    }
    std::optional<std::string_view> label = FirstQuoted(text);
    if (!label.has_value()) continue;
    // A label on this line leaves nothing waiting for the next one.
    context_prefix.clear();
    std::string target = FileOfLabel(file, *label);
    if (!target.empty()) loads[file].push_back(std::move(target));
  }
  return loads;
}

// The packages whose BUILD files load `files`, directly or through other .bzl
// files, found at the commit checked out (where `bazel query` would say
// `rbuildfiles`).
absl::StatusOr<std::vector<std::string>> LoadingPackages(
    CommandRunner &runner, const std::vector<std::string> &files) {
  ASSIGN_OR_RETURN(auto loads, ReadLoads(runner));
  absl::btree_set<std::string> reached(files.begin(), files.end());
  for (bool grew = true; grew;) {
    grew = false;
    for (const auto &[loader, targets] : loads) {
      if (reached.contains(loader)) continue;
      if (absl::c_any_of(targets, [&](const std::string &target) {
            return reached.contains(target);
          })) {
        reached.insert(loader);
        grew = true;
      }
    }
  }
  absl::btree_set<std::string> packages;
  for (const std::string &file : reached) {
    if (!IsBuildFile(file)) continue;
    packages.insert(PackageOfBuildFile(file));
  }
  return std::vector<std::string>(packages.begin(), packages.end());
}

// Defined with the judgement below.
bool AddedByTheSlice(const std::string &label, const Owners &owners,
                     const BuildChanges &build);

// The tests of `build.added` that own a changed file or are the slice's, and
// every test of `build.changed_tests` (the range changes its statement) that
// reads a changed test source at the tip: by its statement at the tip, not by
// what BASE's graph credited to it (a cc_test gaining a new .cc, an sh_test
// whose srcs switch to a new script, even if it keeps a changed data file the
// graph credits). A rule the range leaves alone is the graph's.
void OwnAddedTests(const Changes &changes, const BuildChanges &build,
                   Owners &owners) {
  for (const AddedTest &test : build.added) {
    bool reads = absl::c_any_of(test.reads, [&](const std::string &label) {
      return absl::c_linear_search(changes.labels, label);
    });
    if (absl::c_linear_search(owners.all, test.label) ||
        (!reads && !AddedByTheSlice(test.label, owners, build))) {
      continue;
    }
    owners.added.push_back(test.label);
    owners.all.push_back(test.label);
  }
  for (const AddedTest &test : build.changed_tests) {
    // Whatever changed file it reads at the tip makes it an owner; a changed
    // test source makes it an own target.
    auto reads = [&](const std::vector<std::string> &labels) {
      return absl::c_any_of(test.reads, [&](const std::string &label) {
        return absl::c_linear_search(labels, label);
      });
    };
    if (!reads(changes.labels)) continue;
    if (!absl::c_linear_search(owners.all, test.label)) {
      owners.all.push_back(test.label);
    }
    if (reads(changes.source_labels) &&
        !absl::c_linear_search(owners.own, test.label)) {
      owners.own.push_back(test.label);
    }
  }
}

// The owners of the test files. For a `*_test.bzl`, every test of every
// package that loads it: no target reads a .bzl file, so they cannot be
// narrowed to the tests that use what it defines, and which of them the slice
// itself adds is judged by `JudgeFirst`.
//
// A test target the first commit adds is not in the graph (it is main's), so
// the new test targets of the BUILD files it changes are owners too: those
// whose attributes name a changed file, and, for a Starlark test file, those of
// the packages that load it.
absl::StatusOr<Owners> FindOwners(CommandRunner &runner, const TestGraph &graph,
                                  const Changes &changes,
                                  const BuildChanges &build) {
  Owners owners;
  if (!changes.starlark_files.empty()) {
    ASSIGN_OR_RETURN(owners.loading,
                     LoadingPackages(runner, changes.starlark_files));
  }
  owners.all = graph.TestsReading(changes.labels);
  for (std::string &test : graph.TestsOfPackages(owners.loading)) {
    if (!absl::c_linear_search(owners.all, test)) {
      owners.all.push_back(std::move(test));
    }
  }
  absl::c_sort(owners.all);
  owners.own = graph.TestsWithSource(changes.source_labels);
  OwnAddedTests(changes, build, owners);
  absl::c_sort(owners.all);
  return owners;
}

// Whether an error names one of `files`, `targets` or `sites`.
bool NamesSomethingOf(const std::vector<std::string> &errors,
                      const std::vector<std::string> &files,
                      const std::vector<std::string> &targets,
                      const std::vector<std::string> &sites) {
  return absl::c_any_of(errors, [&](const std::string &error) {
    return absl::c_any_of(files,
                          [&](const std::string &file) {
                            return Mentions(error, file);
                          }) ||
           absl::c_any_of(targets,
                          [&](const std::string &target) {
                            return Mentions(error, target);
                          }) ||
           absl::c_any_of(sites, [&](const std::string &site) {
             return Mentions(error, site);
           });
  });
}

// Splits `//package:name` into its package and name; whether it is one.
bool SplitLabel(std::string_view label, std::string_view &package,
                std::string_view &name) {
  size_t colon = label.find(':');
  if (!label.starts_with("//") || colon == std::string_view::npos) return false;
  package = label.substr(2, colon - 2);
  name = label.substr(colon + 1);
  return true;
}

// Whether `label` is a target of a loading package whose BUILD file the first
// commit changed, that one of its statements adds or changes. Names are
// compared whole.
bool AddedByTheSlice(const std::string &label, const Owners &owners,
                     const BuildChanges &build) {
  std::string_view package;
  std::string_view name;
  if (!SplitLabel(label, package, name)) return false;
  auto touched = build.touched.find(package);
  return absl::c_linear_search(owners.loading, package) &&
         touched != build.touched.end() && touched->second.contains(name);
}

// The longest of the `statements` that `name` starts with followed by `_`, or
// empty. The empty sentinel keeps the choice free of order-dependent branches.
std::string_view LongestMaker(
    std::string_view name, const absl::flat_hash_set<std::string> &statements) {
  std::vector<std::string_view> makers = {std::string_view()};
  for (const std::string &statement : statements) {
    if (name.size() > statement.size() && name.starts_with(statement) &&
        name[statement.size()] == '_') {
      makers.push_back(statement);
    }
  }
  return *absl::c_max_element(makers,
                              [](std::string_view a, std::string_view b) {
                                return a.size() < b.size();
                              });
}

// Whether `label` is `AddedByTheSlice`, or is named `<statement>_<rest>`,
// where `<statement>` is a statement of its package that the first commit adds
// or changes and the name is itself no statement of the BUILD file: a macro
// makes tests under its own name, which buildozer cannot see (F643). Only a
// failure is credited, and one failure is enough: the generated tests that pass
// at the first commit are not the slice's, so this is not used to require a
// test to fail. A statement the slice leaves alone (a hand-written
// `x_util_test` beside the touched `x`) is not generated by it.
bool AddedOrGeneratedBySlice(const std::string &label, const Owners &owners,
                             const BuildChanges &build) {
  if (AddedByTheSlice(label, owners, build)) return true;
  std::string_view package;
  std::string_view name;
  if (!SplitLabel(label, package, name)) return false;
  auto touched = build.touched.find(package);
  if (!absl::c_linear_search(owners.loading, package) ||
      touched == build.touched.end()) {
    return false;
  }
  const auto &statements = build.statements.at(package);
  if (statements.contains(name)) return false;
  // The longest statement the name starts with, then `_`, made the test, and
  // must be one the slice touched: a macro it leaves alone (x_util beside the
  // touched x) makes x_util_case.
  std::string_view maker = LongestMaker(name, statements);
  return touched->second.contains(maker);
}

// The tests that are the slice's own: those that read its test sources, and,
// for a Starlark test file, the targets its BUILD statements add or change (the
// other tests of the loading packages are not).
std::vector<std::string> SliceTargets(const Changes &changes,
                                      const Owners &owners,
                                      const BuildChanges &build) {
  if (changes.starlark_files.empty()) return owners.all;
  std::vector<std::string> targets = owners.own;
  for (const std::string &target : owners.all) {
    if (AddedByTheSlice(target, owners, build) &&
        !absl::c_linear_search(targets, target)) {
      targets.push_back(target);
    }
  }
  return targets;
}

// The lines Bazel reports an error in the new test `test` at, by the absolute
// path of the BUILD file.
std::vector<std::string> SitesOf(const AddedTest &test,
                                 const BuildChanges &build);

// Whether `target` has a line in Bazel's summary: it passed, failed, did not
// build, timed out or was skipped.
bool HasSummaryLine(const std::string &target, const Stage &stage) {
  return absl::c_linear_search(stage.passed, target) ||
         absl::c_linear_search(stage.failed, target) ||
         absl::c_linear_search(stage.failed_to_build, target) ||
         absl::c_linear_search(stage.unfinished, target) ||
         absl::c_linear_search(stage.skipped, target);
}

// Whether `target` could not be built on a question's tree: its package does
// not load, it failed to build, or the build failed in analysis without a line
// for it. (Only the question mode asks: the tip builds, so this is for want of
// the code put back.)
bool BuildBroke(const std::string &target, const BuildChanges &build,
                const Stage &stage) {
  if (build.unloadable_targets.contains(target)) return true;
  if (absl::c_linear_search(stage.failed_to_build, target)) return true;
  return stage.outcome == Outcome::kBuildFailed &&
         !HasSummaryLine(target, stage);
}

// Whether `target` is red at the first commit by its own outcome of the build:
// its summary line says "FAILED TO BUILD" (Bazel prints it for every test
// target whose build failed under --keep_going; a missing or other line is not
// that), and an error of the run names a changed file the target itself reads
// (Owners::files_read), its label or its lines of a BUILD file (as
// NewTestFailed does for a new test). A target that timed out, had no status,
// was flaky or skipped is not, nor one whose tests ran (they are judged by
// their cases). Each target is judged by itself: another target's error does
// not make it red.
bool RedByBuild(const std::string &target, const Owners &owners,
                const BuildChanges &build, const Stage &stage) {
  // The tree is the tip's with some code put back: the tip builds, so what does
  // not build here fails for want of that code, whatever the error names.
  if (build.tip_tree) return BuildBroke(target, build, stage);
  if (!absl::c_linear_search(stage.failed_to_build, target)) return false;
  std::vector<std::string> files;
  if (auto read = owners.files_read.find(target);
      read != owners.files_read.end()) {
    files = read->second;
  }
  std::vector<std::string> sites;
  for (const AddedTest &test : build.added) {
    if (test.label == target) sites = SitesOf(test, build);
  }
  return NamesSomethingOf(stage.errors, files, {target}, sites);
}

// A reason for each of the slice's targets that timed out, had no status, was
// not run or failed to build without an error that names it at the first
// commit (one that passed is refused by its own reason): every target of the
// slice must fail there, not only one. A `lenient` target need not.
void RefuseTargetsThatDidNotFail(const std::vector<std::string> &targets,
                                 const BuildChanges &build,
                                 const Owners &owners, const Stage &stage,
                                 Report &report) {
  for (const std::string &target : targets) {
    if (absl::c_linear_search(stage.failed, target) ||
        absl::c_linear_search(stage.passed, target) ||
        absl::c_linear_search(owners.lenient, target) ||
        RedByBuild(target, owners, build, stage)) {
      continue;
    }
    report.reasons.push_back(absl::StrCat(
        target,
        " did not fail at the first commit, though the slice adds or changes "
        "it (it timed out, failed to build, had no status or was not run; it "
        "must fail there)"));
  }
}

// The lines Bazel reports an error in the new test `test` at, by the absolute
// path of the BUILD file: another package's BUILD file has the same line.
std::vector<std::string> SitesOf(const AddedTest &test,
                                 const BuildChanges &build) {
  std::vector<std::string> sites;
  sites.reserve(test.sites.size());
  for (const std::string &site : test.sites) {
    sites.push_back(absl::StrCat(build.toplevel, "/", site));
  }
  return sites;
}

// The changed files that the new test `test` reads.
std::vector<std::string> FilesRead(const AddedTest &test,
                                   const Changes &changes) {
  // `labels` hold the files that are no Starlark files, in order.
  std::vector<std::string> files;
  size_t label = 0;
  for (const std::string &file : changes.files) {
    if (absl::c_linear_search(changes.starlark_files, file)) continue;
    if (absl::c_linear_search(test.reads, changes.labels[label++])) {
      files.push_back(file);
    }
  }
  return files;
}

// Whether the new test `test` failed at the first commit: its tests ran and
// failed, or the build failed with an error that names it (its label, its lines
// of the BUILD file or a changed file it reads). A target that timed out, had
// no status or was not run did not fail.
// JudgeAddedTests handles passing tests before calling this.
bool NewTestFailed(const AddedTest &test, const Changes &changes,
                   const BuildChanges &build, const Stage &stage) {
  if (absl::c_linear_search(stage.failed, test.label)) return true;
  return stage.outcome == Outcome::kBuildFailed &&
         NamesSomethingOf(stage.errors, FilesRead(test, changes), {test.label},
                          SitesOf(test, build));
}

// The lines of every new test of the BUILD files, by absolute path.
std::vector<std::string> AllSites(const BuildChanges &build) {
  std::vector<std::string> sites;
  for (const AddedTest &test : build.added) {
    absl::c_move(SitesOf(test, build), std::back_inserter(sites));
  }
  return sites;
}

// A reason for each new test the first commit adds that passed there, or did
// not fail (see NewTestFailed); whether one passed. A Starlark slice judges the
// targets its statements add in `JudgeFirst`.
bool JudgeAddedTests(const Changes &changes, const Owners &owners,
                     const BuildChanges &build, Report &report) {
  const Stage &stage = report.at_first;
  bool passed = false;
  for (const AddedTest &test : build.added) {
    if (!absl::c_linear_search(owners.added, test.label) ||
        absl::c_linear_search(owners.lenient, test.label) ||
        (!changes.starlark_files.empty() &&
         AddedByTheSlice(test.label, owners, build))) {
      continue;
    }
    if (absl::c_linear_search(stage.passed, test.label)) {
      passed = true;
      report.reasons.push_back(
          absl::StrCat(test.label,
                       " passed at the first commit, though the slice adds it "
                       "(it must fail there)"));
    } else if (!NewTestFailed(test, changes, build, stage)) {
      report.reasons.push_back(absl::StrCat(
          test.label,
          " did not fail at the first commit, though the slice adds it (it "
          "timed out, failed to build without an error that names it, had no "
          "status or was not run; it must fail there)"));
    }
  }
  return passed;
}

// A test case a slice adds or changes, and the cases a target ran, by name:
// "Suite.Case" for Google Test, "Class.test_name" for unittest.
using CaseSet = absl::btree_set<std::string>;

// What the first commit says about its cases, and what the targets that passed
// there ran. A target that shares the changed source but selects other cases
// (a --gtest_filter in its args) passes there honestly, if it ran none of the
// changed cases. `changed` unset or a target missing from `ran` means the cases
// are unknown, and the strict rule stands: a passing own target is refused.
struct CaseEvidence {
  std::optional<CaseSet> changed;
  absl::btree_map<std::string, CaseSet> ran;
  // Why the cases are unknown, by target ("" for the slice's own cases): said
  // in the refusal, so that the strict rule never applies in silence.
  absl::btree_map<std::string, std::string> unknown;
  // The changed cases of the files whose own target failed to build, with an
  // error that names it: they are red by the build, and need no failing case.
  CaseSet red_by_build;
  // The changed cases of each changed case source, by file; a file the check
  // could not read is absent (the question mode fills it for every target).
  absl::btree_map<std::string, CaseSet> by_file;
  // The changed shell files whose code (not a comment or a blank line) the
  // commit changes, or that it adds.
  absl::btree_set<std::string> shell_code;
  // The failed targets whose test.xml shows no case failing.
  absl::btree_set<std::string> failed_outside;
  // The cases each failed target's test.xml names as failed (if it has one).
  absl::btree_map<std::string, CaseSet> failed_cases;
  // The cases each failed target's test.xml shows running (when it has one): a
  // case that ran and passed there is not made red by that target's failure.
  absl::btree_map<std::string, CaseSet> failed_ran;
};

// "Suite.Case" of a Google Test name as a run prints it: a value-parameterised
// one is "Prefix/Suite.Case/0", a typed one "Suite/0.Case".
std::string BaseCase(std::string_view name) {
  constexpr size_t kParameterisedParts = 3;
  constexpr size_t kTypedParts = 2;
  if (!absl::StrContains(name, '/')) return std::string(name);
  std::vector<std::string_view> parts = absl::StrSplit(name, '/');
  if (parts.size() == kParameterisedParts) return std::string(parts[1]);
  size_t dot = parts.back().find('.');
  if (parts.size() == kTypedParts && dot != std::string_view::npos &&
      absl::c_all_of(parts.back().substr(0, dot), absl::ascii_isdigit)) {
    return absl::StrCat(parts[0], parts.back().substr(dot));
  }
  return std::string(name);
}

// Whether the case `ran` of a run is the case `changed` of the diff: the same
// name, or one that ends with it after a dot (a unittest's module path).
bool IsCase(std::string_view ran, std::string_view changed) {
  return ran == changed ||
         (ran.size() > changed.size() && ran.ends_with(changed) &&
          ran[ran.size() - changed.size() - 1] == '.');
}

// The name of the Google Test case a line starts, "Suite.Case" of
// `TEST_F(Suite, Case) {`; empty for any other line.
std::string GoogleTestCase(std::string_view header) {
  constexpr std::array<std::string_view, 4> kMacros = {"TEST_F(", "TEST_P(",
                                                       "TEST(", "TYPED_TEST("};
  for (std::string_view macro : kMacros) {
    if (!absl::ConsumePrefix(&header, macro)) continue;
    std::vector<std::string_view> args =
        absl::StrSplit(header.substr(0, header.find(')')), ',');
    if (args.size() < 2) return {};
    return absl::StrCat(absl::StripAsciiWhitespace(args[0]), ".",
                        absl::StripAsciiWhitespace(args[1]));
  }
  return {};
}

// A case of a source file: its name and its lines, first to last.
struct CaseRange {
  std::string name;
  int first = 0;
  int last = 0;
};

size_t IndentOf(std::string_view line) {
  return line.size() - absl::StripLeadingAsciiWhitespace(line).size();
}

// The cases of a C++ file: a TEST header at the start of a line, to the first
// line that is only `}` or `};` (where clang-format ends a test body).
std::vector<CaseRange> GoogleTestRanges(
    const std::vector<std::string_view> &lines) {
  std::vector<CaseRange> ranges;
  for (size_t at = 0; at < lines.size(); ++at) {
    // A header may wrap after the comma: join the next line.
    std::string joined(lines[at]);
    if (lines[at].starts_with("TEST") && at + 1 < lines.size() &&
        !absl::StrContains(joined, ')')) {
      absl::StrAppend(&joined, lines[at + 1]);
    }
    std::string name = GoogleTestCase(joined);
    if (name.empty()) continue;
    size_t end = at;
    while (end + 1 < lines.size() && lines[end] != "}" && lines[end] != "};") {
      ++end;
    }
    ranges.push_back({.name = std::move(name),
                      .first = static_cast<int>(at) + 1,
                      .last = static_cast<int>(end) + 1});
  }
  return ranges;
}

// The last line of the method that starts at line `at`: the one before the next
// that is not blank and is indented no deeper than the `def`.
size_t MethodEnd(const std::vector<std::string_view> &lines, size_t at) {
  size_t end = at;
  while (end + 1 < lines.size() &&
         (absl::StripAsciiWhitespace(lines[end + 1]).empty() ||
          IndentOf(lines[end + 1]) > IndentOf(lines[at]))) {
    ++end;
  }
  while (end > at && absl::StripAsciiWhitespace(lines[end]).empty()) --end;
  return end;
}

// The test methods of a Python file, `Class.test_name`.
std::vector<CaseRange> UnittestRanges(
    const std::vector<std::string_view> &lines) {
  std::vector<CaseRange> ranges;
  std::string current_class;
  size_t class_indent = 0;
  for (size_t at = 0; at < lines.size(); ++at) {
    std::string_view text = absl::StripLeadingAsciiWhitespace(lines[at]);
    if (absl::ConsumePrefix(&text, "class ")) {
      current_class = std::string(text.substr(0, text.find_first_of("(:")));
      class_indent = IndentOf(lines[at]);
      continue;
    }
    absl::ConsumePrefix(&text, "async ");
    if (!absl::ConsumePrefix(&text, "def test_")) continue;
    if (IndentOf(lines[at]) <= class_indent) current_class.clear();
    // The decorators above the `def` are part of the method.
    size_t first = at;
    while (
        first > 0 &&
        absl::StripLeadingAsciiWhitespace(lines[first - 1]).starts_with('@')) {
      --first;
    }
    ranges.push_back(
        {.name = absl::StrCat(current_class, current_class.empty() ? "" : ".",
                              "test_", text.substr(0, text.find('('))),
         .first = static_cast<int>(first) + 1,
         .last = static_cast<int>(MethodEnd(lines, at)) + 1});
  }
  return ranges;
}

// The lines a hunk header, "@@ -a,b +c,d @@", adds or changes in the new file:
// c to c + d - 1 (d is one if left out). A hunk that only deletes follows line
// c. Unset for a line that is no hunk header.
std::optional<std::pair<int, int>> HunkLines(std::string_view header) {
  size_t plus = header.find('+');
  if (plus == std::string_view::npos) return std::nullopt;
  std::string_view side = header.substr(plus + 1);
  side = side.substr(0, side.find(' '));
  std::vector<std::string_view> parts = absl::StrSplit(side, ',');
  int start = 0;
  int count = 1;
  if (!absl::SimpleAtoi(parts[0], &start) ||
      (parts.size() > 1 && !absl::SimpleAtoi(parts[1], &count))) {
    return std::nullopt;
  }
  return std::pair(start, std::max(start, start + count - 1));
}

// Whether a line a diff removes was the header of a case.
bool IsCaseHeader(std::string_view line, bool python) {
  std::string_view text = absl::StripLeadingAsciiWhitespace(line);
  absl::ConsumePrefix(&text, "async ");
  return python ? text.starts_with("def test_") : !GoogleTestCase(line).empty();
}

// The lines of one hunk of `git diff -U0` (its header, then its lines) that it
// adds or changes in the new file. A hunk that only deletes the header of a
// case changes no case that stays.
std::optional<std::pair<int, int>> ChangedLines(std::string_view hunk,
                                                bool python) {
  std::vector<std::string_view> lines = absl::StrSplit(hunk, '\n');
  std::optional<std::pair<int, int>> range = HunkLines(lines[0]);
  bool adds = absl::c_any_of(
      lines, [](std::string_view line) { return line.starts_with('+'); });
  bool removes_header = absl::c_any_of(lines, [&](std::string_view line) {
    return line.starts_with('-') && IsCaseHeader(line.substr(1), python);
  });
  if (!adds && removes_header) return std::nullopt;
  return range;
}

// The lines `git diff -U0` adds or changes in the new file, as ranges.
std::vector<std::pair<int, int>> ChangedRanges(std::string_view diff,
                                               bool python) {
  std::vector<std::pair<int, int>> ranges;
  // The text before the first "@@ " is the diff's own header.
  std::vector<std::string_view> hunks =
      absl::StrSplit(diff, absl::ByString("\n@@ "));
  for (std::string_view hunk : std::span(hunks).subspan(1)) {
    if (std::optional<std::pair<int, int>> range = ChangedLines(hunk, python)) {
      ranges.push_back(*range);
    }
  }
  return ranges;
}

// The result of a command, or none if it could not run or failed.
std::optional<std::string> Output(CommandRunner &runner,
                                  const std::vector<std::string> &argv) {
  absl::StatusOr<CommandResult> result = runner.Run(argv);
  if (!result.ok() || result->exit_code != 0) return std::nullopt;
  return std::move(result->output);
}

bool IsCaseSource(std::string_view path) {
  return path.ends_with(".cc") || path.ends_with(".cpp") ||
         path.ends_with(".cxx") || path.ends_with(".py");
}

// The names of the cases of `file` at the first commit that its diff touches;
// none if the diff or the file cannot be read.
constexpr size_t kPrefixAndQuote = 2;
constexpr size_t kLongestRawDelimiter = 16;

// The end of the C++ string, character or raw-string literal that starts at
// `at` (its quote).
size_t CppLiteralEnd(std::string_view text, size_t at) {
  char quote = text[at];
  if (quote == '"' && at > 0 && text[at - 1] == 'R') {
    // R"delim( ... )delim"
    size_t open = text.find('(', at);
    if (open != std::string_view::npos &&
        open - at <= kLongestRawDelimiter + 1) {
      std::string close =
          absl::StrCat(")", text.substr(at + 1, open - at - 1), "\"");
      size_t end = text.find(close, open);
      if (end != std::string_view::npos) return end + close.size();
    }
  }
  size_t i = at + 1;
  while (i < text.size() && text[i] != quote && text[i] != '\n') {
    i += text[i] == '\\' ? kPrefixAndQuote : 1;
  }
  return std::min(i + 1, text.size());
}

size_t LineEnd(std::string_view text, size_t at) {
  return std::min(text.find('\n', at), text.size());
}

bool IsIdentifierChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// The end of the preprocessing number that starts at `at` (a digit): its
// letters, digits and dots, `'` between digits (a digit separator, 1'000) and a
// sign after an exponent (1e+5). Only inside such a number is `'` a separator.
size_t PpNumberEnd(std::string_view text, size_t at) {
  size_t i = at;
  while (i < text.size()) {
    char c = text[i];
    bool separator =
        c == '\'' && i + 1 < text.size() &&
        absl::ascii_isalnum(static_cast<unsigned char>(text[i + 1]));
    bool exponent_sign = (c == '+' || c == '-') && i > at &&
                         absl::StrContains("eEpP", text[i - 1]);
    if (IsIdentifierChar(c) || c == '.' || exponent_sign) {
      ++i;
    } else if (separator) {
      i += kPrefixAndQuote;
    } else {
      break;
    }
  }
  return i;
}

// Whether a number starts at `at`: a digit that is no part of an identifier.
bool StartsNumber(std::string_view text, size_t at) {
  if (!absl::ascii_isdigit(static_cast<unsigned char>(text[at]))) return false;
  return at == 0 || !IsIdentifierChar(text[at - 1]);
}

// What starts at `at` in C++: a comment (dropped), a literal or number (kept
// byte for byte), or neither (`end` is `at`).
enum class TokenKind { kNone, kComment, kLiteral };

struct Token {
  size_t end = 0;
  TokenKind kind = TokenKind::kNone;
};

Token CppTokenAt(std::string_view text, size_t at) {
  char c = text[at];
  if (text.substr(at, kPrefixAndQuote) == "//") {
    return {.end = LineEnd(text, at), .kind = TokenKind::kComment};
  }
  if (text.substr(at, kPrefixAndQuote) == "/*") {
    size_t end = text.find("*/", at + kPrefixAndQuote);
    return {.end = end == std::string_view::npos ? text.size()
                                                 : end + kPrefixAndQuote,
            .kind = TokenKind::kComment};
  }
  if (c == '"' || c == '\'') {
    return {.end = CppLiteralEnd(text, at), .kind = TokenKind::kLiteral};
  }
  if (StartsNumber(text, at)) {
    return {.end = PpNumberEnd(text, at), .kind = TokenKind::kLiteral};
  }
  return {.end = at, .kind = TokenKind::kNone};
}

// Puts the one space a skipped run of whitespace or comment stands for.
void AppendPendingSpace(std::string &code, bool &pending_space) {
  if (pending_space && !code.empty()) code.push_back(' ');
  pending_space = false;
}

// C++ `text` without its comments, every run of whitespace outside a literal
// one space (a string, character or raw-string literal is kept byte for byte,
// a comment inside one is no comment): what the code of a case says, as a
// comparison of two versions sees it.
std::string CppCodeOf(std::string_view text) {
  std::string code;
  bool pending_space = false;
  size_t at = 0;
  while (at < text.size()) {
    Token token = CppTokenAt(text, at);
    if (token.kind == TokenKind::kNone) {
      if (absl::ascii_isspace(static_cast<unsigned char>(text[at]))) {
        pending_space = true;
      } else {
        AppendPendingSpace(code, pending_space);
        code.push_back(text[at]);
      }
      ++at;
    } else if (token.kind == TokenKind::kComment) {
      pending_space = true;
      at = token.end;
    } else {
      AppendPendingSpace(code, pending_space);
      code.append(text.substr(at, token.end - at));
      at = token.end;
    }
  }
  return code;
}

// The text of the lines first..last (1-based) of `lines`.
std::string LinesText(const std::vector<std::string_view> &lines, int first,
                      int last) {
  std::vector<std::string_view> body;
  size_t until = std::min(static_cast<size_t>(std::max(last, 0)), lines.size());
  for (size_t at = static_cast<size_t>(std::max(first, 1)); at <= until; ++at) {
    body.push_back(lines[at - 1]);
  }
  return absl::StrJoin(body, "\n");
}

// Whether the case `now` has other code than the case of that name in
// `old_ranges` (none: it is new). Comments, blank lines and whitespace apart, a
// case changed iff its text differs from the old one.
bool CaseCodeChanged(const CaseRange &now,
                     const std::vector<std::string_view> &lines,
                     const std::vector<CaseRange> &old_ranges,
                     const std::vector<std::string_view> &old_lines,
                     bool python) {
  auto old = absl::c_find_if(old_ranges, [&](const CaseRange &range) {
    return range.name == now.name;
  });
  if (old == old_ranges.end()) return true;
  std::string text = LinesText(lines, now.first, now.last);
  std::string before = LinesText(old_lines, old->first, old->last);
  // Python is compared byte for byte (indentation is syntax); C++ with its
  // comments and the whitespace between tokens left out.
  return python ? text != before : CppCodeOf(text) != CppCodeOf(before);
}

// The cases of `file` (as `lines`) that `ranges` of the diff touch and whose
// code changed against the file before the commit (`before`; none: all do).
CaseSet TouchedCasesWithNewCode(const std::vector<std::pair<int, int>> &changed,
                                const std::vector<std::string_view> &lines,
                                const std::optional<std::string> &before,
                                bool python) {
  auto ranges_of = [&](const std::vector<std::string_view> &text) {
    return python ? UnittestRanges(text) : GoogleTestRanges(text);
  };
  std::vector<std::string_view> old_lines;
  if (before.has_value()) old_lines = absl::StrSplit(*before, '\n');
  std::vector<CaseRange> ranges = ranges_of(lines);
  std::vector<CaseRange> old_ranges =
      before.has_value() ? ranges_of(old_lines) : std::vector<CaseRange>{};
  CaseSet cases;
  for (const auto &[from, to] : changed) {
    for (const CaseRange &range : ranges) {
      if (range.first <= to && from <= range.last &&
          CaseCodeChanged(range, lines, old_ranges, old_lines, python)) {
        cases.insert(range.name);
      }
    }
  }
  return cases;
}

std::optional<CaseSet> ChangedCasesOf(CommandRunner &runner,
                                      const std::string &first,
                                      const std::string &file,
                                      std::string &why) {
  bool python = file.ends_with(".py");
  std::optional<std::string> diff = Output(
      runner, {"git", "-c", "core.quotePath=false", "diff-tree", "-p", "-U0",
               "--no-commit-id", "--no-renames", "--root", first, "--", file});
  std::optional<std::string> content =
      Output(runner, {"git", "show", absl::StrCat(first, ":", file)});
  if (!diff.has_value() || !content.has_value()) {
    why = absl::StrCat(diff.has_value() ? "git show" : "git diff-tree", " of ",
                       file, " failed");
    return std::nullopt;
  }
  // The file before the commit: none for a file the commit adds, which has
  // every case changed.
  std::optional<std::string> before =
      Output(runner, {"git", "show", absl::StrCat(first, "^:", file)});
  std::vector<std::string_view> lines = absl::StrSplit(*content, '\n');
  return TouchedCasesWithNewCode(ChangedRanges(*diff, python), lines, before,
                                 python);
}

// The cases the first commit adds or changes (those whose header, name or body
// the diff touches) in the test sources it changes, and by file in `by_file`;
// none if a diff or a file cannot be read, or the diff touches no case.
std::optional<CaseSet> ChangedCases(
    CommandRunner &runner, const Changes &changes, const Owners &owners,
    const std::string &first, std::string &why,
    absl::btree_map<std::string, CaseSet> &by_file, bool with_lenient) {
  CaseSet cases;
  for (const std::string &file : changes.files) {
    // A file only tests-only commits change need not have its cases fail (a
    // question still asks which cases it changes: they make a build red).
    if (!IsCaseSource(file) ||
        absl::c_linear_search(changes.starlark_files, file) ||
        (!with_lenient && absl::c_linear_search(owners.lenient_files, file))) {
      continue;
    }
    std::optional<CaseSet> of_file = ChangedCasesOf(runner, first, file, why);
    if (!of_file.has_value()) return std::nullopt;
    by_file[file] = *of_file;
    cases.merge(*of_file);
  }
  if (cases.empty()) {
    why = "no changed case found in the test sources of the slice";
    return std::nullopt;
  }
  return cases;
}

// The value of the attribute `name` of an XML tag; empty if it has none.
std::string_view XmlAttribute(std::string_view tag, std::string_view name) {
  std::string key = absl::StrCat(" ", name, "=\"");
  size_t at = tag.find(key);
  if (at == std::string_view::npos) return {};
  tag.remove_prefix(at + key.size());
  return tag.substr(0, tag.find('"'));
}

// The cases named by the test.xml of a target: those of a Google Test run's
// log (`[ RUN      ] Suite.Case`, a colour code after the bracket that
// Bazel's log shows as `?[m`), which the XML of a binary that writes none of
// its own (a QEMU guest's) keeps in its system-out, and the `classname.name`
// of each `<testcase>` of one that does.
CaseSet CasesInXml(std::string_view xml) {
  CaseSet cases;
  constexpr std::string_view kRun = "[ RUN      ] ";
  for (size_t at = xml.find(kRun); at != std::string_view::npos;
       at = xml.find(kRun, at + 1)) {
    std::string_view rest = xml.substr(at + kRun.size());
    while ((rest.starts_with('\x1b') || rest.starts_with('?')) &&
           absl::StrContains(rest, 'm')) {
      rest.remove_prefix(rest.find('m') + 1);
    }
    rest = rest.substr(0, rest.find_first_of(" \t\r\n\x1b<"));
    if (!rest.empty()) cases.insert(BaseCase(rest));
  }
  for (size_t at = xml.find("<testcase "); at != std::string_view::npos;
       at = xml.find("<testcase ", at + 1)) {
    std::string_view tag = xml.substr(at, xml.find('>', at) - at);
    // Bazel's own testcase has the target's path for a name and no classname.
    std::string_view classname = XmlAttribute(tag, "classname");
    std::string_view name = XmlAttribute(tag, "name");
    if (classname.empty() || name.empty()) continue;
    cases.insert(BaseCase(absl::StrCat(classname, ".", name)));
  }
  return cases;
}

// The path of the test.xml of `target` under `testlogs`; none for a target
// that is no label of the main repository.
std::optional<std::string> TestXmlPath(const std::string &testlogs,
                                       const std::string &target) {
  if (!target.starts_with("//")) return std::nullopt;
  std::string path = target.substr(2);
  size_t colon = path.find(':');
  if (colon == std::string::npos) return std::nullopt;
  path[colon] = '/';
  return absl::StrCat(testlogs, "/", path, "/test.xml");
}

// The directory of the test logs of the runs `options` makes, as `bazel info`
// gives it under the same flags (the `bazel-testlogs` link of the workspace
// may point at another configuration's), after removing the test.xml of each of
// `targets` from it, so that a test.xml found after the run is the run's and
// no earlier one's (a cached or remote result that wrote none leaves none).
// None if Bazel cannot say or a file cannot be removed: the cases are then
// unknown.
std::optional<std::string> ClearTestXml(CommandRunner &runner,
                                        const Options &options,
                                        const std::vector<std::string> &targets,
                                        std::string &why) {
  std::vector<std::string> argv = options.bazel;
  argv.emplace_back("info");
  argv.insert(argv.end(), options.bazel_flags.begin(),
              options.bazel_flags.end());
  argv.emplace_back("bazel-testlogs");
  std::optional<std::string> info = Output(runner, argv);
  if (!info.has_value()) {
    why = "`bazel info bazel-testlogs` failed";
    return std::nullopt;
  }
  // The output holds stderr too (Bazel's progress and warnings, the gate's
  // notices): the path is the last line that is
  // an absolute path ending in /testlogs (<output path>/<config>/testlogs).
  std::string testlogs;
  for (std::string_view line : absl::StrSplit(*info, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.starts_with('/') && line.ends_with("/testlogs")) {
      testlogs = std::string(line);
    }
  }
  if (testlogs.empty()) {
    why = "`bazel info bazel-testlogs` printed no absolute path";
    return std::nullopt;
  }
  for (const std::string &target : targets) {
    std::optional<std::string> path = TestXmlPath(testlogs, target);
    if (!path.has_value() || !Output(runner, {"rm", "-f", *path}).has_value()) {
      why = absl::StrCat("cannot remove the test.xml of ", target);
      return std::nullopt;
    }
  }
  return testlogs;
}

// The cases `target` ran at the first commit, read from the test.xml its run
// wrote under `testlogs`; none if there is none or it names no case.
std::optional<CaseSet> RanCases(CommandRunner &runner,
                                const std::string &testlogs,
                                const std::string &target, std::string &why) {
  std::optional<std::string> path = TestXmlPath(testlogs, target);
  if (!path.has_value()) {
    why = absl::StrCat("no test.xml path for ", target);
    return std::nullopt;
  }
  std::optional<std::string> xml = Output(runner, {"cat", *path});
  if (!xml.has_value()) {
    why = absl::StrCat("no test.xml for ", target, " at ", *path,
                       " (the run wrote none)");
    return std::nullopt;
  }
  CaseSet cases = CasesInXml(*xml);
  if (cases.empty()) {
    why = absl::StrCat("the test.xml of ", target, " at ", *path,
                       " names no case (", xml->size(), " bytes)");
    return std::nullopt;
  }
  return cases;
}

// The changed cases of the files that have a target red by the build
// (RedByBuild): they need no failing case. The files are in the order of their
// labels (no Starlark file here).
CaseSet CasesRedByBuild(const TestGraph &graph, const Changes &changes,
                        const Owners &owners, const BuildChanges &build,
                        const Stage &stage,
                        const absl::btree_map<std::string, CaseSet> &by_file) {
  CaseSet red;
  for (size_t at = 0; at < changes.files.size(); ++at) {
    auto of_file = by_file.find(changes.files[at]);
    if (of_file == by_file.end()) continue;
    if (changes.file_labels[at].empty()) continue;
    std::vector<std::string> targets =
        graph.TestsWithSource({changes.file_labels[at]});
    if (absl::c_any_of(targets, [&](const std::string &target) {
          return RedByBuild(target, owners, build, stage);
        })) {
      red.insert(of_file->second.begin(), of_file->second.end());
    }
  }
  return red;
}

// What the first commit's cases and the passing own targets' runs say, read
// only when a passing own target needs it (JudgeFirst).
// The names a Starlark file defines at its top level, without a leading
// underscore: the functions and rules its loaders may call.
std::vector<std::string> StarlarkSymbols(std::string_view text) {
  std::vector<std::string> symbols;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (absl::ConsumePrefix(&line, "def ")) {
      line = line.substr(0, line.find('('));
    } else {
      size_t equals = line.find(" = ");
      if (equals == std::string_view::npos || line.empty() ||
          !absl::ascii_isalpha(static_cast<unsigned char>(line[0]))) {
        continue;
      }
      line = line.substr(0, equals);
    }
    if (!line.empty() && line[0] != '_' && !absl::StrContains(line, ' ')) {
      symbols.emplace_back(line);
    }
  }
  return symbols;
}

// The targets whose statement calls a symbol one of the Starlark test files of
// the slice defines.
std::vector<std::string> DependentsOfStarlark(CommandRunner &runner,
                                              const Changes &changes,
                                              const BuildChanges &build,
                                              const std::string &first) {
  std::vector<std::string> symbols;
  for (const std::string &file : changes.starlark_files) {
    absl::StatusOr<std::string> text =
        Capture(runner, {"git", "show", absl::StrCat(first, ":", file)});
    if (text.ok()) {
      absl::c_move(StarlarkSymbols(*text), std::back_inserter(symbols));
    }
  }
  std::vector<std::string> dependents;
  for (const auto &[label, kind] : build.kinds) {
    if (absl::c_linear_search(symbols, kind)) dependents.push_back(label);
  }
  return dependents;
}

// Only the targets a Starlark test file makes have cases that file may change:
// those are set aside as unknown, and the others are judged by their own.
void SetAsideStarlarkTargets(CommandRunner &runner, const Changes &changes,
                             const BuildChanges &build,
                             const std::string &first,
                             std::vector<std::string> &passed,
                             CaseEvidence &evidence) {
  std::vector<std::string> dependents =
      DependentsOfStarlark(runner, changes, build, first);
  std::erase_if(passed, [&](const std::string &target) {
    if (!absl::c_linear_search(dependents, target)) return false;
    evidence.unknown[target] = "the slice changes a Starlark test file";
    return true;
  });
}

// The own targets that passed at the first commit.
std::vector<std::string> PassedOwners(const Owners &owners,
                                      const Report &report) {
  std::vector<std::string> passed;
  for (const std::string &target : owners.own) {
    if (absl::c_linear_search(report.at_first.passed, target)) {
      passed.push_back(target);
    }
  }
  return passed;
}

// The shell tests among the changed files that the commit changes (a shell
// file is compared byte for byte: a heredoc or a quote may make a comment
// data), and those it adds.
absl::btree_set<std::string> ShellFilesWithCodeChanged(
    CommandRunner &runner, const Changes &changes, const std::string &first) {
  absl::btree_set<std::string> code;
  for (const std::string &file : changes.files) {
    if (!file.ends_with(".sh")) continue;
    std::optional<std::string> before =
        Output(runner, {"git", "show", absl::StrCat(first, "^:", file)});
    std::optional<std::string> now =
        Output(runner, {"git", "show", absl::StrCat(first, ":", file)});
    if (absl::c_linear_search(changes.added_files, file) ||
        !before.has_value() || !now.has_value() || *before != *now) {
      code.insert(file);
    }
  }
  return code;
}

// The names of the cases a test.xml shows failing: the `[  FAILED  ]
// Suite.Case` lines of its log (not the summary's "1 test, listed below:").
CaseSet FailedCasesInXml(std::string_view xml) {
  CaseSet cases;
  constexpr std::string_view kFailed = "[  FAILED  ] ";
  for (size_t at = xml.find(kFailed); at != std::string_view::npos;
       at = xml.find(kFailed, at + 1)) {
    std::string_view rest = xml.substr(at + kFailed.size());
    rest = rest.substr(0, rest.find_first_of(" \t\r\n\x1b<"));
    if (absl::StrContains(rest, '.')) cases.insert(BaseCase(rest));
  }
  return cases;
}

// What the test.xml of each failed target says: which cases failed (for the
// attribution of the failure to the range's cases), and, when none did while
// the target failed, that a step after its cases (a trace check) failed it.
void ReadFailedTargets(CommandRunner &runner, const std::string &testlogs,
                       const std::vector<std::string> &failed,
                       CaseEvidence &evidence) {
  for (const std::string &target : failed) {
    std::optional<std::string> path = TestXmlPath(testlogs, target);
    if (!path.has_value()) continue;
    std::optional<std::string> xml = Output(runner, {"cat", *path});
    if (!xml.has_value()) continue;
    evidence.failed_ran[target] = CasesInXml(*xml);
    CaseSet cases = FailedCasesInXml(*xml);
    bool marked = absl::StrContains(*xml, "<failure") ||
                  absl::StrContains(*xml, "<error");
    if (cases.empty() && !marked) evidence.failed_outside.insert(target);
    if (!cases.empty()) evidence.failed_cases[target] = std::move(cases);
  }
}

// What a question needs whether its targets passed or not: which targets hold
// a case of the range, and which failed outside their cases.
void GatherQuestionEvidence(CommandRunner &runner,
                            const std::optional<std::string> &testlogs,
                            const Changes &changes, const Owners &owners,
                            const Report &report, CaseEvidence &evidence) {
  std::string why;
  evidence.changed = ChangedCases(runner, changes, owners, report.first, why,
                                  evidence.by_file, true);
  evidence.shell_code =
      ShellFilesWithCodeChanged(runner, changes, report.first);
  if (testlogs.has_value()) {
    ReadFailedTargets(runner, *testlogs, report.at_first.failed, evidence);
  }
}

CaseEvidence GatherCases(CommandRunner &runner, const TestGraph &graph,
                         const std::optional<std::string> &testlogs,
                         const std::string &testlogs_why,
                         const Changes &changes, const Owners &owners,
                         const BuildChanges &build, const Report &report) {
  CaseEvidence evidence;
  if (build.tip_tree) {
    GatherQuestionEvidence(runner, testlogs, changes, owners, report, evidence);
  }
  std::vector<std::string> passed = PassedOwners(owners, report);
  if (passed.empty()) return evidence;
  // A target's own test.xml says which cases it ran, whatever the others did:
  // a run that ended in a build failure (some other target) has it too.
  if (report.at_first.outcome != Outcome::kTestsFailed &&
      report.at_first.outcome != Outcome::kBuildFailed) {
    evidence.unknown[""] = "the first run passed, with no failing tests";
    return evidence;
  }
  if (!changes.starlark_files.empty() && !build.tip_tree) {
    evidence.unknown[""] = "the slice changes a Starlark test file";
    return evidence;
  }
  if (!changes.starlark_files.empty()) {
    SetAsideStarlarkTargets(runner, changes, build, report.first, passed,
                            evidence);
    if (passed.empty()) return evidence;
  }
  if (!testlogs.has_value()) {
    evidence.unknown[""] = testlogs_why;
    return evidence;
  }
  std::string why;
  absl::btree_map<std::string, CaseSet> by_file;
  evidence.changed =
      ChangedCases(runner, changes, owners, report.first, why, by_file, false);
  if (!evidence.changed.has_value()) {
    evidence.unknown[""] = why;
    return evidence;
  }
  evidence.red_by_build =
      CasesRedByBuild(graph, changes, owners, build, report.at_first, by_file);
  for (const std::string &target : passed) {
    if (std::optional<CaseSet> ran = RanCases(runner, *testlogs, target, why)) {
      evidence.ran.emplace(target, *std::move(ran));
    } else {
      evidence.unknown[target] = why;
    }
  }
  return evidence;
}

// The changed cases among those `target` ran; unset when either is unknown.
std::optional<std::vector<std::string>> ChangedCasesRun(
    const CaseEvidence &evidence, const std::string &target) {
  auto ran = evidence.ran.find(target);
  if (!evidence.changed.has_value() || ran == evidence.ran.end()) {
    return std::nullopt;
  }
  std::vector<std::string> run;
  for (const std::string &changed : *evidence.changed) {
    if (absl::c_any_of(ran->second, [&](const std::string &name) {
          return IsCase(name, changed);
        })) {
      run.push_back(changed);
    }
  }
  return run;
}

// A reason for each changed case that failed in no target at the first commit.
void RefuseCasesThatDidNotFail(const CaseSet &changed, const CaseSet &built,
                               const Stage &stage, Report &report) {
  CaseSet failed;
  for (const std::string &name : stage.failing) {
    failed.insert(BaseCase(name));
  }
  for (const std::string &name : changed) {
    if (built.contains(name) ||
        absl::c_any_of(failed, [&](const std::string &failed_name) {
          return IsCase(failed_name, name);
        })) {
      continue;
    }
    report.reasons.push_back(absl::StrCat(
        name,
        " did not fail at the first commit in any target that ran it, "
        "though the slice adds or changes it (it must fail there)"));
  }
}

// Why the cases of `target` are unknown: its own reason, else the slice's.
std::string WhyUnknown(const CaseEvidence &evidence,
                       const std::string &target) {
  for (const std::string &key : {target, std::string()}) {
    if (auto at = evidence.unknown.find(key); at != evidence.unknown.end()) {
      return at->second;
    }
  }
  return "not read";
}

// A reason for each own target that passed at the first commit, unless it ran
// none of the cases the slice adds or changes: it selects other cases of the
// source, and passes honestly. Those cases must then fail where they ran.
// Whether one was refused.
bool JudgeOwnsThatPassed(const Owners &owners, const CaseEvidence &evidence,
                         Report &report) {
  const Stage &stage = report.at_first;
  bool refused = false;
  bool selects_other_cases = false;
  for (const std::string &target : owners.own) {
    if (!absl::c_linear_search(stage.passed, target) ||
        absl::c_linear_search(owners.lenient, target)) {
      continue;
    }
    std::optional<std::vector<std::string>> run =
        ChangedCasesRun(evidence, target);
    if (run.has_value() && run->empty()) {
      selects_other_cases = true;
      continue;
    }
    refused = true;
    report.reasons.push_back(absl::StrCat(
        target,
        " passed at the first commit, though its own source changed there",
        run.has_value()
            ? absl::StrCat(" and it ran ", absl::StrJoin(*run, ", "))
            : absl::StrCat(" (cases unknown: ", WhyUnknown(evidence, target),
                           ")"),
        " (it must fail there)"));
  }
  if (selects_other_cases && evidence.changed.has_value()) {
    RefuseCasesThatDidNotFail(*evidence.changed, evidence.red_by_build, stage,
                              report);
  }
  return refused;
}

// A build failure is no verdict by itself: unless a test failed, one own
// target must have failed to build with an error that names it or a test file
// of the slice.
void RefuseWhenNothingIsRed(const Changes &changes, const Owners &owners,
                            const BuildChanges &build, Report &report) {
  const Stage &stage = report.at_first;
  if (!stage.failed.empty()) return;
  if (absl::c_any_of(owners.own, [&](const std::string &target) {
        return RedByBuild(target, owners, build, stage);
      })) {
    return;
  }
  for (const AddedTest &test : build.added) {
    if (absl::c_linear_search(owners.added, test.label) &&
        NewTestFailed(test, changes, build, stage)) {
      return;
    }
  }
  report.reasons.emplace_back(
      "no test of the slice failed at the first commit: none failed to build "
      "with an error that names it or a test file of the slice (a test must "
      "fail there)");
}

// What the first stage says against a Starlark slice's targets: the tests the
// statements of its BUILD files add or change.
void JudgeStarlarkTargets(const Changes &changes, const Owners &owners,
                          const BuildChanges &build, Report &report) {
  const Stage &stage = report.at_first;
  // A Starlark test file is owned by every test of the packages that load it,
  // so a failure of one the slice did not add (it may fail already, or from
  // the file's change alone) proves nothing about the slice's tests.
  for (const std::string &target : stage.passed) {
    if (!AddedByTheSlice(target, owners, build)) continue;
    report.reasons.push_back(
        absl::StrCat(target,
                     " passed at the first commit, though the slice adds or "
                     "changes it (it must fail there)"));
  }
  RefuseTargetsThatDidNotFail(SliceTargets(changes, owners, build), build,
                              owners, stage, report);
  // Credit goes to a target, not a case, and only to one whose tests ran and
  // failed, or that failed to build with an error that names it or a test file
  // of the slice.
  if (!absl::c_any_of(owners.all,
                      [&](const std::string &label) {
                        return AddedOrGeneratedBySlice(label, owners, build) &&
                               (absl::c_linear_search(stage.failed, label) ||
                                RedByBuild(label, owners, build, stage));
                      }) &&
      !absl::c_any_of(stage.failed, [&](const std::string &label) {
        return AddedOrGeneratedBySlice(label, owners, build);
      })) {
    report.reasons.emplace_back(
        "no test the slice adds fails at the first commit (a test the "
        "statements of its BUILD files add or change must fail there)");
  }
}

// What the first stage says against the slice.
void JudgeFirst(const Changes &changes, const Owners &owners,
                const BuildChanges &build, const CaseEvidence &evidence,
                Report &report) {
  const Stage &stage = report.at_first;
  bool names_nothing =
      stage.outcome == Outcome::kBuildFailed && !build.tip_tree &&
      !NamesSomethingOf(stage.errors, changes.files,
                        SliceTargets(changes, owners, build), AllSites(build));
  if (names_nothing) {
    report.reasons.emplace_back(
        "the build failed at the first commit with errors that name no test "
        "file or target of the slice");
  }
  bool own_passed = JudgeAddedTests(changes, owners, build, report);
  own_passed = JudgeOwnsThatPassed(owners, evidence, report) || own_passed;
  if (stage.outcome == Outcome::kPassed && !own_passed) {
    report.reasons.emplace_back(
        "every test passed at the first commit (one must fail there)");
  }
  // Each own target is judged by its own outcome, whatever the others did: it
  // failed (a case, or the build, with an error naming a test file of the
  // slice or it), or it passed and ran none of the cases the slice adds or
  // changes (above). A Starlark slice's targets are refused below.
  bool ended_badly = stage.outcome == Outcome::kTestsFailed ||
                     (stage.outcome == Outcome::kBuildFailed && !names_nothing);
  if (ended_badly && changes.starlark_files.empty()) {
    RefuseTargetsThatDidNotFail(owners.own, build, owners, stage, report);
  }
  if (stage.outcome == Outcome::kBuildFailed && !names_nothing &&
      changes.starlark_files.empty()) {
    RefuseWhenNothingIsRed(changes, owners, build, report);
  }
  if (!changes.starlark_files.empty()) {
    JudgeStarlarkTargets(changes, owners, build, report);
  }
}

// The cases `target` failed: those its own test.xml names; else those its own
// log in the run's output names (none for a shell test, or when the log was not
// printed). Never the cases of the run: another target's failures are not its.
std::vector<std::string> FailedCaseNames(const CaseEvidence &evidence,
                                         const Stage &stage,
                                         const std::string &target) {
  std::vector<std::string> names;
  if (auto own = evidence.failed_cases.find(target);
      own != evidence.failed_cases.end()) {
    names.assign(own->second.begin(), own->second.end());
  }
  if (names.empty()) {
    for (const std::string &name :
         ParseFailures(TestLogOf(stage.output, target))) {
      if (!name.starts_with("//")) names.push_back(name);
    }
  }
  return names;
}

// Whether a case of the failed `names` is one the range adds or changes.
bool ChangedCaseFailed(const CaseEvidence &evidence,
                       const std::vector<std::string> &names) {
  if (!evidence.changed.has_value()) return true;
  return absl::c_any_of(names, [&](const std::string &name) {
    return absl::c_any_of(*evidence.changed, [&](const std::string &changed) {
      return IsCase(name, changed);
    });
  });
}

// Records how each own target that ran is red: by a case that failed, or by
// the build (RedByBuild), which proves less, since any name the base lacks
// fails a build. The gate prints both (Report::red_by_build).
void NoteHowRed(const Owners &owners, const BuildChanges &build,
                const CaseEvidence &evidence, Report &report) {
  const Stage &stage = report.at_first;
  for (const std::string &target : report.ran) {
    if (absl::c_linear_search(stage.failed, target)) {
      // When the cases the slice changes are known, a failure of cases it does
      // not change is not the slice's red: it is said so, not counted as one.
      // Only the target's own cases count; one that names none (a shell test)
      // is red by case.
      std::vector<std::string> names = FailedCaseNames(evidence, stage, target);
      bool changed_failed = names.empty() || ChangedCaseFailed(evidence, names);
      (changed_failed ? report.red_by_case : report.red_in_unchanged_cases)
          .push_back(target);
    } else if (RedByBuild(target, owners, build, stage)) {
      report.red_by_build.push_back(target);
    }
  }
}

// The files a question's run read for `target`, as paths.
std::vector<std::string> FilesOf(const std::string &target,
                                 const Owners &owners) {
  auto read = owners.files_read.find(target);
  return read == owners.files_read.end() ? std::vector<std::string>{}
                                         : read->second;
}

// The names an error of the build may call `target` by: its label, its path
// (`pkg/name`, as in "RunfilesTree pkg/name.runfiles") and the labels of the
// files it reads.
std::vector<std::string> NamesOf(const std::string &target,
                                 const std::vector<std::string> &files) {
  std::vector<std::string> names = {target};
  std::string_view package;
  std::string_view name;
  if (SplitLabel(target, package, name)) {
    names.push_back(absl::StrCat(package, "/", name, ".runfiles"));
    names.push_back(absl::StrCat(package, "/", name));
  }
  for (const std::string &file : files) {
    size_t slash = file.rfind('/');
    if (slash != std::string::npos) {
      names.push_back(absl::StrCat("//", file.substr(0, slash), ":",
                                   file.substr(slash + 1)));
    }
  }
  return names;
}

// Whether the 1-based `package` of `text` is named exactly: followed by a colon
// or the end of its line (so "test" is not the "test/qemu" of "package contains
// errors: test/qemu: ...").
bool NamesPackageExactly(std::string_view text, std::string_view marker) {
  for (size_t at = text.find(marker); at != std::string_view::npos;
       at = text.find(marker, at + 1)) {
    std::string_view rest = text.substr(at + marker.size());
    if (rest.empty() || rest.front() == ':' || rest.front() == '\n') {
      return true;
    }
  }
  return false;
}

// The path of the first `File "..."` line of a load Traceback in `text`: the
// file evaluated "in <toplevel>"; the frames below it are its callees'.
std::string_view FirstTracebackFile(std::string_view text) {
  constexpr std::string_view kFile = "File \"";
  size_t at = text.find(kFile);
  if (at == std::string_view::npos) return {};
  std::string_view rest = text.substr(at + kFile.size());
  return rest.substr(0, rest.find('"'));
}

// Whether `text` says the package `package` fails to load: an error that names
// the package ("error loading package 'p'", "package contains errors: p"), or a
// load Traceback whose first File is a BUILD or .bzl file directly in that
// package of the workspace at `toplevel`.
bool NamesFailedPackage(std::string_view text, std::string_view package,
                        std::string_view toplevel) {
  if (package.empty()) return false;
  if (absl::StrContains(
          text, absl::StrCat("error loading package '", package, "'")) ||
      NamesPackageExactly(text,
                          absl::StrCat("package contains errors: ", package))) {
    return true;
  }
  if (toplevel.empty() || !absl::StrContains(text, "Traceback")) return false;
  std::string directory = absl::StrCat(toplevel, "/", package, "/");
  std::string_view file = FirstTracebackFile(text);
  if (!file.starts_with(directory)) return false;
  std::string_view name = file.substr(directory.size());
  return !absl::StrContains(name, '/') &&
         (name == "BUILD.bazel" || name.ends_with(".bzl"));
}

// The first line of the failed action that says the package of `target` does
// not load (it has no line of its own for every target of that package).
std::string LoadFailureOfPackage(const std::string &target,
                                 const BuildChanges &build,
                                 const Stage &stage) {
  std::string_view package;
  std::string_view name;
  if (!SplitLabel(target, package, name)) return "";
  for (const FailedAction &action : FailedActions(stage.output)) {
    std::string text = absl::StrCat(action.line, "\n", action.diagnostics);
    if (NamesFailedPackage(text, package, build.toplevel)) return action.line;
  }
  return "";
}

// The first error of the run that names `target`, a file it reads or one of its
// BUILD lines; "" when none does (it fails through a dependency).
std::string NamingError(const std::string &target, const Owners &owners,
                        const BuildChanges &build, const Stage &stage) {
  if (auto at = build.unloadable_targets.find(target);
      at != build.unloadable_targets.end()) {
    return at->second;
  }
  std::vector<std::string> files = FilesOf(target, owners);
  std::vector<std::string> names = NamesOf(target, files);
  for (const std::string &error : stage.errors) {
    if (NamesSomethingOf({error}, files, names, {})) return error;
  }
  return LoadFailureOfPackage(target, build, stage);
}

// Whether the failure to build `target` is its own: its package did not load,
// or an error of the run names it, one of its files or its package (see
// NamingError). An analysis failure that names other targets is a dependency's.
bool BrokeByItself(const std::string &target, const Owners &owners,
                   const BuildChanges &build, const Stage &stage) {
  return !NamingError(target, owners, build, stage).empty();
}

// Whether `file` holds a case the range adds or changes: it is added, or a case
// in it is added or changed, or (a shell test, whose cases cannot be read) its
// code is. A comment-only edit holds none.
bool FileHoldsCase(const std::string &file, const Changes &changes,
                   const CaseEvidence &evidence) {
  if (absl::c_linear_search(changes.added_files, file)) return true;
  // A Starlark test file has no cases to compare: any change of it holds one.
  if (absl::c_linear_search(changes.starlark_files, file)) return true;
  if (auto cases = evidence.by_file.find(file);
      cases != evidence.by_file.end()) {
    return !cases->second.empty();
  }
  return evidence.shell_code.contains(file);
}

// Whether `target` is a test the range adds: a new target, or one whose test
// sources the range all adds (a new test of new code cannot build without it).
bool IsAddedTest(const std::string &target, const Owners &owners,
                 const Changes &changes) {
  if (absl::c_linear_search(owners.added, target)) return true;
  bool any = false;
  for (const std::string &file : FilesOf(target, owners)) {
    if (!IsCaseSource(file) && !file.ends_with(".sh")) continue;
    if (!absl::c_linear_search(changes.added_files, file)) return false;
    any = true;
  }
  return any;
}

// Whether `target` holds a case of the range: it reads a file that holds one.
// Whether a failure of `target` as a whole (outside its cases, or naming none)
// satisfies the changed case `name`: the cases its test.xml shows RAN (a
// "[ RUN ]" line, whatever the result), or every one when it lists none or
// there is none. It satisfies none it never ran (a filtered target).
bool WholeFailureSatisfies(const CaseEvidence &evidence,
                           const std::string &target, const std::string &name) {
  auto ran = evidence.failed_ran.find(target);
  if (ran == evidence.failed_ran.end() || ran->second.empty()) return true;
  return absl::c_any_of(ran->second, [&](const std::string &ran_case) {
    return IsCase(ran_case, name);
  });
}

// Whether `target` holds a change of the range that its whole failure makes
// red: a changed case it ran (WholeFailureSatisfies), or another change a
// file holds (a new file, a Starlark file, a shell script's code).
bool HoldsCase(const std::string &target, const Owners &owners,
               const Changes &changes, const CaseEvidence &evidence) {
  return absl::c_any_of(FilesOf(target, owners), [&](const std::string &file) {
    auto cases = evidence.by_file.find(file);
    if (cases != evidence.by_file.end() && !cases->second.empty()) {
      return absl::c_any_of(cases->second, [&](const std::string &name) {
        return WholeFailureSatisfies(evidence, target, name);
      });
    }
    return FileHoldsCase(file, changes, evidence);
  });
}

// The targets a question requires to be red: the own targets that are not
// lenient, the tests the range adds, and those a Fixes-test names.
std::vector<std::string> RequiredTargets(const Options &options,
                                         const Owners &owners,
                                         const std::vector<std::string> &own) {
  std::vector<std::string> required = own;
  absl::c_copy(owners.added, std::back_inserter(required));
  std::erase_if(required, [&](const std::string &target) {
    return absl::c_linear_search(owners.lenient, target);
  });
  absl::c_sort(required);
  required.erase(std::ranges::unique(required).begin(), required.end());
  for (const std::string &name : options.fixes_test) {
    if (!absl::c_linear_search(required, name)) required.push_back(name);
  }
  return required;
}

// A target that could not build: counted as a red by build only if it is an
// added test, or it holds a case of the range and its own error names it; else
// it is listed as not counted, with why.
bool JudgeUnbuilt(const std::string &target, const Options &options,
                  const Owners &owners, const Changes &changes,
                  const BuildChanges &build, const CaseEvidence &evidence,
                  Report &report) {
  const Stage &stage = report.at_first;
  std::string naming = NamingError(target, owners, build, stage);
  bool added = IsAddedTest(target, owners, changes);
  bool fixes = absl::c_linear_search(options.fixes_test, target);
  bool holds = added || fixes || HoldsCase(target, owners, changes, evidence);
  bool own = added || BrokeByItself(target, owners, build, stage);
  if (holds && own) {
    std::string first = stage.errors.empty() ? "" : stage.errors.front();
    report.build_errors[target] = naming.empty() ? first : naming;
    report.red_by_build.push_back(target);
    return true;
  }
  report.red_uncounted.push_back(target);
  if (!holds) {
    report.uncounted_why[target] = "it holds no case of the range";
    report.build_errors[target] = naming;
  } else {
    report.uncounted_why[target] =
        "it is red through the error of a dependency";
    report.build_errors[target] =
        stage.errors.empty() ? ""
                             : absl::StrCat("through: ", stage.errors.front());
  }
  return false;
}

// Whether `target` is a product commit's test: its case sources (the test files
// it reads that hold cases) are among the product commits' tests, whatever else
// it reads (its BUILD rule, a data file another commit changes).
bool ReadsOnlyUncountedFiles(const std::string &target, const Owners &owners,
                             const Options &options) {
  std::vector<std::string> sources;
  for (const std::string &file : FilesOf(target, owners)) {
    // A Starlark test file is a case source of the targets of the rules it
    // defines only; every owner reads it.
    bool starlark_source =
        file.ends_with(".bzl") &&
        absl::c_linear_search(owners.starlark_dependents, target);
    if (IsCaseSource(file) || file.ends_with(".sh") || starlark_source) {
      sources.push_back(file);
    }
  }
  return !sources.empty() &&
         absl::c_all_of(sources, [&](const std::string &file) {
           return absl::c_linear_search(options.uncounted_files, file);
         });
}

// The first line of `target`'s own test log in `output` that says why it
// failed: an "INVALID:" line, else the first non-blank one; "" without a log.
std::string FirstFailureLine(std::string_view output,
                             const std::string &target) {
  std::string_view first;
  std::string log = TestLogOf(output, target);
  for (std::string_view line : SplitLines(log)) {
    if (absl::StrContains(line, "INVALID:")) return std::string(line);
    if (first.empty() && !absl::StripAsciiWhitespace(line).empty()) {
      first = line;
    }
  }
  return std::string(first);
}

// A target that failed while its test.xml shows every case passing: on a
// question's tree that is for want of the code put back (the tip passes), so it
// is red by case if it holds a case of the range, and not counted if not.
bool JudgeFailedOutsideItsCases(const std::string &target,
                                const Options &options, const Owners &owners,
                                const Changes &changes,
                                const CaseEvidence &evidence, Report &report) {
  bool holds = IsAddedTest(target, owners, changes) ||
               absl::c_linear_search(options.fixes_test, target) ||
               HoldsCase(target, owners, changes, evidence);
  if (holds) {
    report.red_outside_cases.push_back(target);
    report.outside_line[target] =
        FirstFailureLine(report.at_first.output, target);
    return true;
  }
  report.red_uncounted.push_back(target);
  report.uncounted_why[target] = "it holds no case of the range";
  return false;
}

// A target that failed: red by case (a failing case of the range's, or only of
// cases it does not change), or, if its cases passed, see
// JudgeFailedOutsideItsCases.
bool JudgeFailed(const std::string &target, const Options &options,
                 const Owners &owners, const Changes &changes,
                 const CaseEvidence &evidence, Report &report) {
  if (evidence.failed_outside.contains(target)) {
    return JudgeFailedOutsideItsCases(target, options, owners, changes,
                                      evidence, report);
  }
  std::vector<std::string> names =
      FailedCaseNames(evidence, report.at_first, target);
  if (names.empty()) {
    // Which cases failed is unknown (a shell test, or no log): the failure is
    // red by case if the target holds a change of the range, else not counted.
    bool holds = IsAddedTest(target, owners, changes) ||
                 absl::c_linear_search(options.fixes_test, target) ||
                 HoldsCase(target, owners, changes, evidence);
    if (!holds) {
      report.red_uncounted.push_back(target);
      report.uncounted_why[target] = "it holds no case of the range";
      return false;
    }
    report.red_by_case.push_back(target);
    return true;
  }
  (ChangedCaseFailed(evidence, names) ? report.red_by_case
                                      : report.red_in_unchanged_cases)
      .push_back(target);
  return true;
}

// What a question says of one required target (see JudgeQuestion); true when
// the target is a counted red, and `selects_other_cases` is set when it passed
// without a case of the range.
bool JudgeRequired(const std::string &target, const Options &options,
                   const Owners &owners, const Changes &changes,
                   const BuildChanges &build, const CaseEvidence &evidence,
                   bool lenient, bool &selects_other_cases, Report &report) {
  const Stage &stage = report.at_first;
  if (ReadsOnlyUncountedFiles(target, owners, options) &&
      (absl::c_linear_search(stage.failed, target) ||
       BuildBroke(target, build, stage))) {
    // A product commit's test: whatever fails it here, the product question
    // must show its changed case fail for want of the product.
    report.red_uncounted.push_back(target);
    report.uncounted_why[target] =
        "it is a product commit's test: the product question must show it fail";
    return false;
  }
  if (absl::c_linear_search(stage.failed, target)) {
    return JudgeFailed(target, options, owners, changes, evidence, report);
  }
  if (BuildBroke(target, build, stage)) {
    return JudgeUnbuilt(target, options, owners, changes, build, evidence,
                        report);
  }
  if (lenient) return false;  // it need not fail: passing is no refusal
  if (absl::c_linear_search(stage.excluded, target)) {
    report.reasons.push_back(
        absl::StrCat(target,
                     " was not run (excluded by the run's tag filter); it must "
                     "fail at the first commit"));
  } else if (!absl::c_linear_search(stage.passed, target)) {
    report.reasons.push_back(absl::StrCat(
        target,
        " did not finish at the first commit (it timed out, had no status "
        "or was not run; it must fail there)"));
  } else if (absl::c_linear_search(options.fixes_test, target)) {
    report.reasons.push_back(absl::StrCat(
        target, " passed at the first commit, though Fixes-test: names it",
        " (it must fail there)"));
  } else if (ChangedCasesRun(evidence, target)
                 .value_or(std::vector<std::string>{""})
                 .empty() &&
             !absl::c_linear_search(owners.added, target)) {
    selects_other_cases = true;
  } else {
    report.passed_with_cases.push_back(target);
  }
  return false;
}

// Adds to `red` the changed cases of the files of `target`, which failed as a
// whole (outside its cases, or naming none), that the failure satisfies.
void InsertCasesOfFiles(const std::string &target, const Owners &owners,
                        const CaseEvidence &evidence, CaseSet &red) {
  for (const std::string &file : FilesOf(target, owners)) {
    auto cases = evidence.by_file.find(file);
    if (cases == evidence.by_file.end()) continue;
    for (const std::string &name : cases->second) {
      if (WholeFailureSatisfies(evidence, target, name)) red.insert(name);
    }
  }
}

// The changed cases a question saw red: those of files whose target failed to
// build; those a failed target names among its own failed cases (its test.xml,
// else the run's output); and those a target holds that failed with no case
// named (a shell test, no log) or outside its cases (a trace check).
CaseSet CasesRedInQuestion(const Owners &owners, const CaseEvidence &evidence,
                           const Report &report) {
  CaseSet red = evidence.red_by_build;
  if (!evidence.changed.has_value()) return red;
  for (const std::string &target : report.at_first.failed) {
    std::vector<std::string> names =
        FailedCaseNames(evidence, report.at_first, target);
    if (!names.empty() && !evidence.failed_outside.contains(target)) {
      for (const std::string &changed : *evidence.changed) {
        if (absl::c_any_of(names, [&](const std::string &name) {
              return IsCase(name, changed);
            })) {
          red.insert(changed);
        }
      }
    } else {
      InsertCasesOfFiles(target, owners, evidence, red);
    }
  }
  return red;
}

// Reports the changed cases that are red in the question, and, when a target
// passed without running any of them (it selects other cases), those that
// failed nowhere in it: the history gate decides across questions.
void ReportChangedCases(const CaseSet &changed, const CaseSet &red,
                        bool selects_other_cases, Report &report) {
  for (const std::string &name : changed) {
    if (red.contains(name)) {
      report.cases_red.push_back(name);
    } else if (selects_other_cases) {
      report.cases_not_failed.push_back(name);
    }
  }
}

// What a question says of each target it judges. A required target that failed
// is red; one that could not build is red by build, counted only if it holds a
// case of the range; one that passed having run such a case is not refused here
// (another question may make it red: the history gate decides). The question
// needs one counted red, or a Fixes-test target failing.
void JudgeQuestion(const Options &options, const Owners &owners,
                   const Changes &changes, const std::vector<std::string> &own,
                   const BuildChanges &build, const CaseEvidence &evidence,
                   Report &report) {
  bool counted = false;
  bool selects_other_cases = false;
  std::vector<std::string> targets = RequiredTargets(options, owners, own);
  size_t required = targets.size();
  // A target that need not fail (a tests-only commit's) still counts when it
  // does: lenient means only that passing is no refusal.
  for (const std::string &target : own) {
    if (absl::c_linear_search(owners.lenient, target) &&
        !absl::c_linear_search(targets, target)) {
      targets.push_back(target);
    }
  }
  for (size_t at = 0; at < targets.size(); ++at) {
    counted =
        JudgeRequired(targets[at], options, owners, changes, build, evidence,
                      at >= required, selects_other_cases, report) ||
        counted;
  }
  if (evidence.changed.has_value()) {
    ReportChangedCases(*evidence.changed,
                       CasesRedInQuestion(owners, evidence, report),
                       selects_other_cases, report);
  }
  if (!counted && report.reasons.empty()) {
    report.reasons.emplace_back(absl::StrCat(
        "no required target of the question is red: none failed, and none "
        "that could not build holds a case the range adds or changes (",
        report.red_uncounted.size(), " red by build but not counted, ",
        report.passed_with_cases.size(), " passed having run such a case)"));
  }
}

// Removes the owners that were skipped from `owners` and `targets`: they were
// shown neither to fail nor to pass, so the slice is judged by the others.
void DropSkipped(const std::vector<std::string> &skipped, Owners &owners,
                 std::vector<std::string> &targets) {
  auto is_skipped = [&](const std::string &target) {
    return absl::c_linear_search(skipped, target);
  };
  std::erase_if(owners.all, is_skipped);
  std::erase_if(owners.own, is_skipped);
  std::erase_if(owners.added, is_skipped);
  std::erase_if(targets, is_skipped);
}

// Drops the owners skipped at the first commit and says whether the slice has
// no verdict then: every owner was skipped, or a skipped one is the slice's
// own.
bool DropSkippedOwners(const Changes &changes, const BuildChanges &build,
                       Owners &owners, Report &report) {
  std::vector<std::string> skipped = report.at_first.skipped;
  if (skipped.empty()) return false;
  // SliceTargets is every owner for a slice without Starlark, whose data
  // readers are not its own.
  std::vector<std::string> own = changes.starlark_files.empty()
                                     ? owners.own
                                     : SliceTargets(changes, owners, build);
  own.insert(own.end(), owners.added.begin(), owners.added.end());
  // A tests-only target need not fail, so skipping it refuses nothing.
  std::erase_if(own, [&](const std::string &target) {
    return absl::c_linear_search(owners.lenient, target);
  });
  DropSkipped(skipped, owners, report.targets);
  if (report.targets.empty()) {
    // No stage ran a test: leave it "not run" rather than "passed".
    report.at_first.outcome = Outcome::kNotRun;
    report.reasons.push_back(absl::StrCat(
        "every owner of the test files was incompatible with the "
        "configuration and skipped (",
        absl::StrJoin(skipped, ", "),
        "): nothing was shown to fail at the first commit, so there is no "
        "verdict (run with the configuration they need)"));
    return true;
  }
  // Only an owner that is not the slice's own may be dropped: the slice is
  // about the tests it owns, and the others would judge it in their place.
  for (const std::string &target : skipped) {
    if (!absl::c_linear_search(own, target)) continue;
    report.reasons.push_back(absl::StrCat(
        target,
        " is a test of the slice and was skipped as incompatible with the "
        "configuration, so it was not shown to fail at the first commit "
        "(run it under its config)"));
  }
  return !report.reasons.empty();
}

bool IsChangedCaseSource(const Changes &changes, const std::string &file) {
  auto at = absl::c_find(changes.files, file);
  return at != changes.files.end() && IsCaseSource(file) &&
         absl::c_linear_search(changes.source_labels,
                               changes.file_labels[at - changes.files.begin()]);
}

// The tests the slice adds or changes, in the order of `owners.all`: those
// whose own source it changes, the new ones, and, for a Starlark test file,
// the targets its statements add or change. The other owners read a file the
// slice changes but are not its own: a test of its own fails at the first
// commit or the slice is refused, so they would show nothing there, and they
// run once, at the last commit.
std::vector<std::string> OwnTargets(const Changes &changes,
                                    const Owners &owners,
                                    const BuildChanges &build) {
  std::vector<std::string> own = owners.own;
  own.insert(own.end(), owners.added.begin(), owners.added.end());
  if (!changes.starlark_files.empty()) {
    absl::c_move(SliceTargets(changes, owners, build), std::back_inserter(own));
  }
  if (build.tip_tree) {
    // A test that RUNS a changed test source without listing it (a trace test
    // over an initramfs that embeds the binary built from it) judges its cases
    // too: it reads the source through its inputs.
    // Only a changed case source that is a test's own source counts, not a
    // helper or a script every guest test shares (lib.sh in an initramfs).
    for (const auto &[target, files] : owners.files_read) {
      if (absl::c_any_of(files, [&](const std::string &file) {
            return IsChangedCaseSource(changes, file);
          })) {
        own.push_back(target);
      }
    }
  }
  std::vector<std::string> targets;
  for (const std::string &target : owners.all) {
    if (absl::c_linear_search(own, target)) targets.push_back(target);
  }
  return targets;
}

// The targets the red stage runs: the slice's own, and the tests a touched
// macro statement generates (a failure of one is credited, though none is
// required to fail, AddedOrGeneratedBySlice); with neither (a data file or a
// fixture its tests read), the tests that list a changed file themselves, one
// of which must fail: the tests that reach it through others, the loaders of a
// .bzl file and the readers of the code do not stand in for a failure.
std::vector<std::string> RedTargets(const TestGraph &graph,
                                    const Changes &changes,
                                    const Owners &owners,
                                    const BuildChanges &build,
                                    std::vector<std::string> red) {
  for (const std::string &target : owners.all) {
    if (AddedOrGeneratedBySlice(target, owners, build) &&
        !absl::c_linear_search(red, target)) {
      red.push_back(target);
    }
  }
  if (red.empty()) red = graph.TestsListing(changes.labels);
  if (red.empty()) {
    // A statement the range changes lists the changed files it reads itself.
    for (const AddedTest &test : build.changed_tests) {
      if (absl::c_any_of(test.reads, [&](const std::string &label) {
            return absl::c_linear_search(changes.labels, label);
          })) {
        red.push_back(test.label);
      }
    }
  }
  return red;
}

// Adds each of `more` to `targets` that is not among them, and sorts.
void AddTargets(std::vector<std::string> &targets,
                std::vector<std::string> more) {
  for (std::string &target : more) {
    if (!absl::c_linear_search(targets, target)) {
      targets.push_back(std::move(target));
    }
  }
  absl::c_sort(targets);
}

// A named test (Options::fixes_test) is refused before any run when it is no
// test at the first commit.
void RefuseNamesOfNoTest(const TestGraph &graph, const Options &options,
                         Report &report) {
  for (const std::string &name : options.fixes_test) {
    if (!absl::c_linear_search(graph.TestsReading({name}), name)) {
      report.reasons.push_back(
          absl::StrCat(name,
                       " names no test at the first commit (Fixes-test: names "
                       "existing tests)"));
    }
  }
}

// A named test is refused before any run when it is the slice's own test: its
// sources, or a data or golden file it lists, change in the slice, which could
// edit it to pass (its own cases must fail first, as any slice's, and need no
// name).
void RefuseNamesOfOwnTests(const TestGraph &graph, const Options &options,
                           const Changes &changes, Report &report) {
  std::vector<std::string> own = graph.TestsWithSource(changes.source_labels);
  AddTargets(own, graph.TestsListing(changes.labels));
  for (const std::string &name : options.fixes_test) {
    if (!absl::c_linear_search(own, name)) continue;
    report.reasons.push_back(absl::StrCat(
        name,
        " names a test whose own sources the slice changes: it is the "
        "slice's own test; it needs no Fixes-test"));
  }
}

// A reason for each test a `Fixes-test:` trailer names that did not fail at the
// first commit.
void RequireNamesFailed(const Options &options, Report &report) {
  for (const std::string &name : options.fixes_test) {
    if (absl::c_linear_search(report.at_first.failed, name)) continue;
    bool passed = absl::c_linear_search(report.at_first.passed, name);
    report.reasons.push_back(absl::StrCat(
        name, passed ? " passed" : " did not fail",
        " at the first commit, though Fixes-test: names it (it must fail "
        "there",
        passed ? ")"
               : "; it timed out, failed to build, had no status or was not "
                 "run)"));
  }
}

// The targets that read the changed file `label`: those of BASE's graph, or,
// for a file the range adds that no test of BASE reads, the own targets whose
// BUILD statement the range changes (the statement is what attaches it), in its
// package. A new test's own file is that test's, not another target's. An error
// naming the file makes them red by build; a statement the range leaves alone,
// or another package's target, is not.
std::vector<std::string> ReadersOf(const TestGraph &graph,
                                   const std::string &label,
                                   const Owners &owners,
                                   const BuildChanges &build) {
  std::vector<std::string> readers = graph.TestsReading({label});
  if (!readers.empty()) return readers;
  std::string_view package;
  std::string_view name;
  auto reads = [&](const AddedTest &test) {
    return absl::c_linear_search(test.reads, label);
  };
  // A statement the range changes reads exactly what it says at the tip.
  for (const AddedTest &test : build.changed_tests) {
    if (reads(test)) readers.push_back(test.label);
  }
  if (!readers.empty() || !SplitLabel(label, package, name) ||
      absl::c_any_of(build.added, reads)) {
    return readers;
  }
  auto changed = build.changed.find(std::string(package));
  if (changed == build.changed.end()) return readers;
  for (const std::string &target : owners.own) {
    std::string_view target_package;
    std::string_view target_name;
    if (SplitLabel(target, target_package, target_name) &&
        target_package == package && changed->second.contains(target_name)) {
      readers.push_back(target);
    }
  }
  return readers;
}

// Records in `owners.files_read` the changed files each target reads: those of
// the test graph, a new test's own reads, and a Starlark file for every owner.
// A statement the range changes reads at the tip what its statement says.
void FillFilesReadOfChanged(const Changes &changes, const BuildChanges &build,
                            Owners &owners) {
  for (const AddedTest &test : build.changed_tests) {
    if (!absl::c_linear_search(owners.all, test.label)) continue;
    std::vector<std::string> &read = owners.files_read[test.label];
    for (std::string &file : FilesRead(test, changes)) {
      if (!absl::c_linear_search(read, file)) read.push_back(std::move(file));
    }
  }
}

void FillFilesRead(const TestGraph &graph, const Changes &changes,
                   const BuildChanges &build, Owners &owners) {
  size_t label = 0;
  for (const std::string &file : changes.files) {
    if (absl::c_linear_search(changes.starlark_files, file)) {
      for (const std::string &target : owners.all) {
        owners.files_read[target].push_back(file);
      }
      continue;
    }
    for (const std::string &target :
         ReadersOf(graph, changes.labels[label++], owners, build)) {
      owners.files_read[target].push_back(file);
    }
  }
  for (const AddedTest &test : build.added) {
    absl::c_move(FilesRead(test, changes),
                 std::back_inserter(owners.files_read[test.label]));
  }
  FillFilesReadOfChanged(changes, build, owners);
}

// Splits the changed files into the tests-only ones, recorded in `owners`, and
// the labels (and the test sources among them) of the required ones.
void SplitRequired(const Options &options, const Changes &changes,
                   Owners &owners, std::vector<std::string> &sources,
                   std::vector<std::string> &labels) {
  for (size_t at = 0; at < changes.files.size(); ++at) {
    if (absl::c_linear_search(options.tests_only_files, changes.files[at])) {
      owners.lenient_files.push_back(changes.files[at]);
      continue;
    }
    if (changes.file_labels[at].empty()) continue;
    labels.push_back(changes.file_labels[at]);
    if (absl::c_linear_search(changes.source_labels, changes.file_labels[at])) {
      sources.push_back(changes.file_labels[at]);
    }
  }
}

// Whether the new test `test` has its BUILD file changed only by tests-only
// commits and reads no file of `required_labels`.
bool IsTestsOnlyAddition(const AddedTest &test, const Options &options,
                         const std::vector<std::string> &required_labels) {
  std::string_view package;
  std::string_view name;
  if (!SplitLabel(test.label, package, name)) return false;
  std::string build_file = package.empty()
                               ? std::string(kBuildFile)
                               : absl::StrCat(package, "/", kBuildFile);
  return absl::c_linear_search(options.tests_only_files, build_file) &&
         !absl::c_any_of(test.reads, [&](const std::string &label) {
           return absl::c_linear_search(required_labels, label);
         });
}

// Marks in `owners` the own and added targets, and the files, that only
// tests-only commits change (Options::tests_only_files): a test there need not
// fail. A target any other file makes own stays required, and so does one
// whose BUILD file a code commit changes. A Starlark slice marks none.
void FindLenient(const TestGraph &graph, const Options &options,
                 const Changes &changes, const BuildChanges &build,
                 Owners &owners) {
  // (A Starlark test file of the range leaves a slice of tests no lenient
  // target, but a question has the files only other commits change.)
  if (options.tests_only_files.empty() ||
      (!changes.starlark_files.empty() && !options.question_mode)) {
    return;
  }
  std::vector<std::string> required_sources;
  std::vector<std::string> required_labels;
  SplitRequired(options, changes, owners, required_sources, required_labels);
  // A target stays required when a required file is its own source or any
  // file it reads (data, a helper, a guest library), as a new test does.
  std::vector<std::string> required = graph.TestsWithSource(required_sources);
  for (const std::string &label : required_labels) {
    absl::c_move(ReadersOf(graph, label, owners, build),
                 std::back_inserter(required));
  }
  for (const std::string &target : owners.own) {
    if (!absl::c_linear_search(required, target)) {
      owners.lenient.push_back(target);
    }
  }
  for (const AddedTest &test : build.added) {
    if (absl::c_linear_search(owners.added, test.label) &&
        IsTestsOnlyAddition(test, options, required_labels)) {
      owners.lenient.push_back(test.label);
    }
  }
}

// The one stage of a slice that changes no test file (Options::fixes_test
// names the tests): they run alone at the first commit, and each must fail
// there. Leaves the reasons in `report`.
absl::Status RunFixesOnly(CommandRunner &runner, const TestGraph &graph,
                          const Options &options, Report &report) {
  RefuseNamesOfNoTest(graph, options, report);
  if (!report.reasons.empty()) return absl::OkStatus();
  RETURN_IF_ERROR(Detach(runner, report.first));
  report.ran = options.fixes_test;
  ASSIGN_OR_RETURN(report.at_first,
                   Test(runner, report.first, options, options.fixes_test));
  RequireNamesFailed(options, report);
  return absl::OkStatus();
}

// Runs the slice's own tests at the first commit, detached from the branch,
// with the tests Options::fixes_test names; the report is filled in as far as
// it got. Nothing runs at the last commit: the history gate runs the whole
// tree there (tools/history_gate.sh, AFTER).
// The packages of the targets the question runs that do not load on its tree,
// with the line of the error: the targets of such a package cannot run, and are
// red for want of the code put back, like a compile error. An error that says
// nothing of the tree is no verdict.
absl::StatusOr<absl::btree_map<std::string, std::string>> UnloadablePackages(
    CommandRunner &runner, const Options &options,
    const std::vector<std::string> &targets) {
  absl::btree_set<std::string> packages;
  for (const std::string &target : targets) {
    std::string_view package;
    std::string_view name;
    if (SplitLabel(target, package, name)) packages.emplace(package);
  }
  absl::btree_map<std::string, std::string> unloadable;
  for (const std::string &package : packages) {
    absl::StatusOr<std::vector<EvaluatedRule>> loaded =
        EvaluateBuildFile(runner, options, package);
    if (absl::IsFailedPrecondition(loaded.status())) {
      unloadable[package] = FirstErrorLine(BazelText(loaded.status()));
    } else if (!loaded.ok()) {
      return loaded.status();
    }
  }
  return unloadable;
}

// Refuses with `reason`; in the question mode the question judged nothing.
void RefuseJudgingNothing(std::string reason, const BuildChanges &build,
                          Report &report) {
  report.reasons.push_back(std::move(reason));
  report.judged_nothing = build.tip_tree;
}

// Sets the question mode from the options and moves into the report what the
// BUILD files say against the slice: every refusal for a slice of tests, only a
// package that does not load for a question.
void TakeBuildReasons(const Options &options, BuildChanges &build,
                      Report &report) {
  build.tip_tree = options.question_mode;
  if (!build.tip_tree) report.reasons = std::move(build.reasons);
}

// The targets of `red` that can run on the question's tree: those of a package
// that does not load cannot, and are recorded in `build` as red for want of the
// code put back, with the line of the error.
absl::StatusOr<std::vector<std::string>> HoldUnloadable(
    CommandRunner &runner, const Options &options,
    const std::vector<std::string> &red, BuildChanges &build) {
  ASSIGN_OR_RETURN(auto unloadable, UnloadablePackages(runner, options, red));
  for (const auto &[package, line] : build.unloadable) {
    unloadable.emplace(package, line);
  }
  std::vector<std::string> run;
  for (const std::string &target : red) {
    std::string_view package;
    std::string_view name;
    auto at = SplitLabel(target, package, name)
                  ? unloadable.find(std::string(package))
                  : unloadable.end();
    if (at == unloadable.end()) {
      run.push_back(target);
    } else {
      build.unloadable_targets[target] = at->second;
    }
  }
  return run;
}

absl::Status CheckTreeFailure(const std::vector<std::string> &run,
                              const Stage &stage) {
  if (stage.outcome != Outcome::kBuildFailed) return absl::OkStatus();
  // A target left without a line (its analysis failed) or one that "failed to
  // build" may have failed for a dependency's action: every failed action of
  // the run must be the tree's, each by its own reason and diagnostics (a
  // failing test's log is read for neither).
  bool unexplained = absl::c_any_of(run, [&](const std::string &target) {
    return !HasSummaryLine(target, stage) ||
           absl::c_linear_search(stage.failed_to_build, target);
  });
  if (unexplained && !IsTreeError(stage.output)) {
    return InternalErrorBuilder()
           << "the build failed with a target left without a verdict, and "
              "no failed action of it is of the tree: "
           << (stage.errors.empty() ? "no error line" : stage.errors.front());
  }
  return absl::OkStatus();
}

// The verdict on the first commit's run: a question's, or a slice's.
void JudgeAtFirst(const Options &options, const Changes &changes,
                  const Owners &owners, const std::vector<std::string> &own,
                  const BuildChanges &build, const CaseEvidence &evidence,
                  Report &report) {
  if (build.tip_tree) {
    JudgeQuestion(options, owners, changes, own, build, evidence, report);
  } else {
    JudgeFirst(changes, owners, build, evidence, report);
    NoteHowRed(owners, build, evidence, report);
  }
  if (!report.at_first.errors.empty()) {
    report.first_error = report.at_first.errors.front();
  }
  if (report.at_first.errors.size() > kErrorsQuoted) {
    report.at_first.errors.resize(kErrorsQuoted);
  }
  if (!build.tip_tree) RequireNamesFailed(options, report);
}

// Runs `red` at the first commit, into `report.at_first`. A question holds
// back the targets of a package that does not load (red for want of the code
// put back) and refuses to judge a failure that says nothing of the tree.
absl::Status RunTests(CommandRunner &runner, const Options &options,
                      const std::vector<std::string> &red, BuildChanges &build,
                      Report &report) {
  std::vector<std::string> run = red;
  if (build.tip_tree) {
    ASSIGN_OR_RETURN(run, HoldUnloadable(runner, options, red, build));
  }
  if (run.empty()) {
    // Every target is of a package that does not load: nothing to run.
    report.at_first.commit = report.first;
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(report.at_first, Test(runner, report.first, options, run));
  if (build.tip_tree) return CheckTreeFailure(run, report.at_first);
  return absl::OkStatus();
}

absl::Status RunStages(CommandRunner &runner, const TestGraph &graph,
                       const Options &options, const Changes &changes,
                       Report &report) {
  RETURN_IF_ERROR(Detach(runner, report.first));
  ASSIGN_OR_RETURN(
      BuildChanges build,
      BuildFileViolations(runner, graph, options, report.first,
                          changes.build_packages, changes.source_labels,
                          !changes.starlark_files.empty()));
  // The question mode judges by the tests alone: the rules of a BUILD file are
  // at the tip as they are, and only a package that does not load is refused.
  TakeBuildReasons(options, build, report);
  if (!report.reasons.empty()) return absl::OkStatus();
  ASSIGN_OR_RETURN(Owners owners, FindOwners(runner, graph, changes, build));
  report.targets = owners.all;
  if (report.targets.empty()) {
    RefuseJudgingNothing(
        "no test target owns the test files of the first commit", build,
        report);
    return absl::OkStatus();
  }
  FindLenient(graph, options, changes, build, owners);
  FillFilesRead(graph, changes, build, owners);
  if (!changes.starlark_files.empty()) {
    owners.starlark_dependents =
        DependentsOfStarlark(runner, changes, build, report.first);
  }
  std::vector<std::string> own = OwnTargets(changes, owners, build);
  // The cases an own target ran are read from its test.xml: the old ones go.
  std::string testlogs_why = "the slice changes a Starlark test file";
  std::optional<std::string> testlogs =
      changes.starlark_files.empty() || build.tip_tree
          ? ClearTestXml(runner, options, own, testlogs_why)
          : std::nullopt;
  RefuseNamesOfNoTest(graph, options, report);
  RefuseNamesOfOwnTests(graph, options, changes, report);
  if (!report.reasons.empty()) return absl::OkStatus();
  std::vector<std::string> red = RedTargets(graph, changes, owners, build, own);
  AddTargets(red, options.fixes_test);
  if (red.empty()) {
    RefuseJudgingNothing(
        "no test target holds a case or a test the first commit adds or "
        "changes, and no test lists a file it changes itself (a macro, a "
        "helper or a file its tests reach only through others): add a test, "
        "a No-behaviour-change trailer, or name the failing test with "
        "Fixes-test:",
        build, report);
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(RunTests(runner, options, red, build, report));
  if (report.at_first.outcome == Outcome::kBuildFailed) {
    ASSIGN_OR_RETURN(build.toplevel,
                     Capture(runner, {"git", "rev-parse", "--show-toplevel"}));
  }
  if (DropSkippedOwners(changes, build, owners, report)) {
    return absl::OkStatus();
  }
  // What really ran: a target skipped as incompatible is not named.
  for (const std::string &target : red) {
    if (!absl::c_linear_search(report.at_first.skipped, target)) {
      report.ran.push_back(target);
    }
  }
  CaseEvidence evidence = GatherCases(runner, graph, testlogs, testlogs_why,
                                      changes, owners, build, report);
  JudgeAtFirst(options, changes, owners, own, build, evidence, report);
  return absl::OkStatus();
}

constexpr std::string_view kNotesTree = "docs/plan/notes/";
constexpr std::string_view kCapturesDirectory = "/captures/";
constexpr std::string_view kRowsTree = "docs/plan/followups/";
constexpr std::string_view kRowSuffix = ".tsv";
// The kinds of subject that name their row after them
// (docs/rules/style/commit-subject.md).
constexpr std::array<std::string_view, 4> kRowOwnedKinds = {
    "plan: ", "process: ", "notes: ", "agents: "};
// The ratchet lists of repo_shape's checks, tools/repo_shape_NAME.txt: data of
// tests only. tools/repo_shape.py reads them from the workspace, and nothing
// else does: no rule has them in `data` or `srcs`, so the test graph cannot
// say who reads them, and the history gate asks for this classification
// without one (tools/history_gate.sh). tools/style_checks_allow.txt is not
// among them: the py_binary //tools:style_check reads it too.
constexpr std::string_view kRepoShapeListPrefix = "tools/repo_shape_";
constexpr std::string_view kRepoShapeListSuffix = ".txt";
constexpr std::string_view kExitField = "exit: ";
constexpr std::string_view kHeaderEnd = "---";

// Whether `path` is a file of a captures directory of a note:
// docs/plan/notes/NAME/captures/FILE
// (docs/rules/process/evidence-from-captures.md, "Where it lives").
bool IsCapturePath(std::string_view path) {
  if (!absl::ConsumePrefix(&path, kNotesTree)) return false;
  size_t name_end = path.find('/');
  return name_end != std::string_view::npos && name_end != 0 &&
         path.substr(name_end).starts_with(kCapturesDirectory) &&
         path.size() > name_end + kCapturesDirectory.size();
}

// Whether the header of the capture `text` records an exit status other
// than 0: its field "exit: N" before the line that ends the header.
bool RecordsAFailure(std::string_view text) {
  bool failed = false;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line == kHeaderEnd) return failed;
    if (absl::ConsumePrefix(&line, kExitField)) {
      int status = 0;
      failed = absl::SimpleAtoi(line, &status) && status != 0;
    }
  }
  return false;
}

// Whether `name` is a follow-up row's: "F" and one or more digits.
bool IsRowName(std::string_view name) {
  return absl::ConsumePrefix(&name, "F") && !name.empty() &&
         absl::c_all_of(name,
                        [](unsigned char c) { return absl::ascii_isdigit(c); });
}

// Whether `path` is a ratchet list of repo_shape's checks, directly in tools/.
bool IsRepoShapeList(std::string_view path) {
  return absl::ConsumePrefix(&path, kRepoShapeListPrefix) &&
         absl::ConsumeSuffix(&path, kRepoShapeListSuffix) && !path.empty() &&
         !absl::StrContains(path, '/');
}

// Whether `subject` names the follow-up row `row` as its owner: "F<n>: " at
// its start, or right after the kind of a row-owned change
// (docs/rules/style/commit-subject.md).
bool OwnsRow(std::string_view subject, std::string_view row) {
  for (std::string_view kind : kRowOwnedKinds) {
    if (absl::ConsumePrefix(&subject, kind)) break;
  }
  return absl::ConsumePrefix(&subject, row) && subject.starts_with(": ");
}

// Whether `change` of the commit `first` is evidence that may ride with the
// tests: a capture whose header records a failure, the follow-up row the
// commit's subject names as its owner (docs/rules/style/test-first.md), or a
// ratchet list that only tests read (IsRepoShapeList). None changes behaviour,
// so the tests still fail against the code as it was.
absl::StatusOr<bool> IsEvidence(CommandRunner &runner, const std::string &first,
                                const Change &change) {
  if (change.status == 'D') return false;
  if (IsRepoShapeList(change.path)) return true;
  if (IsCapturePath(change.path)) {
    ASSIGN_OR_RETURN(std::string text,
                     Capture(runner, {"git", "show",
                                      absl::StrCat(first, ":", change.path)}));
    return RecordsAFailure(text);
  }
  std::string_view row = change.path;
  if (!absl::ConsumePrefix(&row, kRowsTree) ||
      !absl::ConsumeSuffix(&row, kRowSuffix)) {
    return false;
  }
  if (!IsRowName(row)) return false;
  ASSIGN_OR_RETURN(std::string subject,
                   Capture(runner, {"git", "log", "-1", "--format=%s", first}));
  return OwnsRow(subject, row);
}

// Records one changed file of the first commit in `changes`, or a reason in
// `report` when it may not change there.
absl::Status AddChange(CommandRunner &runner, SideJudge &judge, bool judged,
                       const Change &change, Changes &changes, Report &report) {
  const bool starlark = change.path.ends_with(".bzl");
  // In the question mode the files are the ones the gate asks about: tests.
  bool is_test = judged;
  if (!judged) {
    ASSIGN_OR_RETURN(is_test, judge.IsTest(change));
  }
  if (!is_test) {
    ASSIGN_OR_RETURN(bool evidence, IsEvidence(runner, report.first, change));
    if (!evidence) {
      report.reasons.push_back(absl::StrCat(
          "the first commit touches ", change.path,
          ", which is not a test file (nor a capture whose header records a "
          "failure, nor the row its subject names as its owner, nor a "
          "ratchet list only tests read)"));
    }
  } else if (change.status == 'D' && starlark) {
    report.reasons.push_back(
        absl::StrCat("deleting a Starlark test file is no tests-first slice (",
                     change.path, ")"));
  } else if (change.status == 'D') {
    // A deleted file has no target to query.
  } else if (starlark) {
    // Any .bzl file here is a `*_test.bzl` test file and no target.
    changes.starlark_files.push_back(change.path);
    changes.files.push_back(change.path);
    changes.file_labels.emplace_back();
  } else if (IsBuildFile(change.path)) {
    changes.build_packages.push_back(PackageOfBuildFile(change.path));
  } else {
    ASSIGN_OR_RETURN(std::string label,
                     LabelOf(runner, report.first, change.path));
    if (IsTestSource(change.path)) changes.source_labels.push_back(label);
    changes.file_labels.push_back(label);
    changes.labels.push_back(std::move(label));
    changes.files.push_back(change.path);
    if (change.status == 'A') changes.added_files.push_back(change.path);
  }
  return absl::OkStatus();
}

// What the first commit touches: a reason in `report` for each file that is
// neither a test file nor evidence (IsEvidence), or for no file at all, and the
// test files a target can own.
// The files of the first commit the check judges: those it changes (against
// BASE), and in the question mode only the required ones; the rest of what
// differs from BASE is at the tip, as the question holds it.
absl::StatusOr<std::vector<Change>> JudgedChanges(CommandRunner &runner,
                                                  const Options &options,
                                                  const std::string &first) {
  ASSIGN_OR_RETURN(std::vector<Change> changed, ChangedFiles(runner, first));
  if (!options.question_mode) return changed;
  std::erase_if(changed, [&](const Change &change) {
    return !absl::c_linear_search(options.required_files, change.path);
  });
  return changed;
}

absl::StatusOr<Changes> ClassifyFirstCommit(CommandRunner &runner,
                                            const Options &options,
                                            Report &report) {
  ASSIGN_OR_RETURN(std::vector<Change> changed,
                   JudgedChanges(runner, options, report.first));
  if (changed.empty()) {
    report.reasons.emplace_back("the first commit touches no file");
    report.judged_nothing = options.question_mode;
  }
  Changes changes;
  SideJudge judge(
      runner, report.first,
      {.tip = report.last, .base = absl::StrCat(report.first, "^")});
  for (const Change &change : changed) {
    RETURN_IF_ERROR(AddChange(runner, judge, options.question_mode, change,
                              changes, report));
  }
  return changes;
}

// The branch checked out, or the commit when the head is detached.
absl::StatusOr<std::string> CurrentBranch(CommandRunner &runner) {
  ASSIGN_OR_RETURN(
      std::string branch,
      Capture(runner, {"git", "rev-parse", "--abbrev-ref", "HEAD"}));
  if (branch != "HEAD") return branch;
  return Capture(runner, {"git", "rev-parse", "HEAD"});
}

// The commit id the report prints, at kShortIdLength (tools/test_first.h).
std::string_view Short(std::string_view commit) {
  return commit.substr(0, kShortIdLength);
}

std::string_view Describe(Outcome outcome) {
  switch (outcome) {
    case Outcome::kNotRun:
      return "not run";
    case Outcome::kPassed:
      return "passed";
    case Outcome::kTestsFailed:
      return "tests failed";
    case Outcome::kBuildFailed:
      return "build failed";
  }
  return "";
}

void AppendStage(std::string &text, std::string_view when, const Stage &stage) {
  // A stage whose targets were all skipped ran nothing: it has no verdict line.
  if (stage.outcome != Outcome::kNotRun) {
    absl::StrAppend(&text, "at ", when, " (", Short(stage.commit),
                    "): ", Describe(stage.outcome), "\n");
  } else if (stage.skipped.empty()) {
    return;
  }
  for (const std::string &name : stage.failing) {
    absl::StrAppend(&text, "  failing: ", name, "\n");
  }
  for (const std::string &name : stage.passed) {
    absl::StrAppend(&text, "  passed at ", when, ": ", name, "\n");
  }
  for (const std::string &name : stage.skipped) {
    absl::StrAppend(&text, "  skipped (incompatible): ", name, "\n");
  }
  for (const std::string &error : stage.errors) {
    absl::StrAppend(&text, "  error: ", error, "\n");
  }
  if (stage.outcome == Outcome::kBuildFailed) {
    absl::StrAppend(&text,
                    "  confirm the error names a symbol or target the code "
                    "commit adds\n");
  }
}

// The case named by a Google Test failure line, "[  FAILED  ] Suite.Case (3
// ms)", or by its summary's "[  FAILED  ] Suite.Case"; empty for any other
// line, and for the summary's count, "[  FAILED  ] 2 tests, listed below:".
std::string_view GoogleTestName(std::string_view line) {
  constexpr std::string_view kMarker = "[  FAILED  ] ";
  const size_t at = line.find(kMarker);
  if (at == std::string_view::npos) return {};
  std::string_view rest = line.substr(at + kMarker.size());
  rest = rest.substr(0, rest.find_first_of(" ,"));
  return !rest.empty() && !absl::ascii_isdigit(rest.front())
             ? rest
             : std::string_view();
}

// The case named by a unittest line, "FAIL: test_one (module.Class.test_one)"
// or "ERROR: ...". Bazel's own "ERROR: /path/BUILD:3:1: ..." lines are not.
std::string_view UnittestName(std::string_view line) {
  // The name is in the parentheses after it: " (" opens them, ")" closes them.
  constexpr std::string_view kOpen = " (";
  std::string_view rest = line;
  if (!absl::ConsumePrefix(&rest, "FAIL: ") &&
      !absl::ConsumePrefix(&rest, "ERROR: ")) {
    return {};
  }
  const size_t open = rest.find(kOpen);
  if (open == std::string_view::npos || !rest.ends_with(')')) return {};
  if (rest.substr(0, open).find_first_of(" /:") != std::string_view::npos) {
    return {};
  }
  return rest.substr(open + kOpen.size(),
                     rest.size() - open - kOpen.size() - 1);
}

// The target of Bazel's summary line, "//pkg:test   FAILED in 0.3s", "...
// TIMEOUT in ...", "... NO STATUS" or "... FAILED TO BUILD".
std::string_view BazelName(std::string_view line) {
  const std::vector<std::string_view> words = SummaryWords(line);
  const bool failed =
      words.size() > 1 &&
      (words[1] == "FAILED" || words[1] == "TIMEOUT" || words[1] == "NO");
  return failed ? words[0] : std::string_view();
}

// The rules by name; the last of two with one name is the one kept.
absl::btree_map<std::string_view, const BuildRule *> ByName(
    std::span<const BuildRule> rules) {
  absl::btree_map<std::string_view, const BuildRule *> by_name;
  for (const BuildRule &rule : rules) by_name[rule.name] = &rule;
  return by_name;
}

// Whether a rule may change in a tests-only commit: a test, a test_suite or a
// macro named *_test_suite (they list or make tests) or testonly. A macro call
// is a rule of the macro's kind, so the files a test macro makes are covered by
// its name.
bool IsTestRule(const BuildRule &rule) {
  return rule.kind.ends_with("_test") || rule.kind.ends_with("_test_suite") ||
         rule.kind == "test_suite" || rule.testonly;
}

// The repository path of a srcs entry of the package: `//p:f.cc` and `f.cc`
// (or `:f.cc`) in package p are both p/f.cc.
std::string SrcPath(std::string_view entry, std::string_view package) {
  if (absl::ConsumePrefix(&entry, "//")) {
    return absl::StrReplaceAll(entry, {{":", "/"}});
  }
  absl::ConsumePrefix(&entry, ":");
  return package.empty() ? std::string(entry)
                         : absl::StrCat(package, "/", entry);
}

// Whether two filegroups differ only in srcs entries that are test files (a
// list of sources gains or loses a test file with the commit that adds or
// removes it). Both srcs are plain lists and every other attribute is the same.
bool OnlyTestFileEntriesDiffer(
    const BuildRule &was, const BuildRule &is, std::string_view package,
    absl::FunctionRef<bool(std::string_view)> is_test) {
  if (!was.srcs.has_value() || !is.srcs.has_value() ||
      was.other_attributes != is.other_attributes) {
    return false;
  }
  absl::btree_map<std::string_view, int> changes;
  for (const std::string &entry : *was.srcs) --changes[entry];
  for (const std::string &entry : *is.srcs) ++changes[entry];
  return absl::c_all_of(changes, [&](const auto &change) {
    return change.second == 0 || is_test(SrcPath(change.first, package));
  });
}

std::string_view ChangeOf(bool was, bool is) {
  if (!was) return "new";
  return is ? "changed" : "removed";
}

// Why a changed rule is not allowed in a tests-only commit, or empty: `was`
// and `is` are the rule before and after (null when it is new or removed).
std::string RuleViolation(const std::string &label, const BuildRule *was,
                          const BuildRule *is, std::string_view package,
                          absl::FunctionRef<bool(std::string_view)> is_test) {
  const BuildRule &rule = is != nullptr ? *is : *was;
  const bool in_both = was != nullptr && is != nullptr;
  if (in_both && was->visibility != is->visibility) {
    return absl::StrCat(label, " changes visibility");
  }
  if (in_both && is->kind == kFilegroup && was->kind == is->kind &&
      OnlyTestFileEntriesDiffer(*was, *is, package, is_test)) {
    return "";
  }
  const bool test_data = was == nullptr && rule.kind == kFilegroup &&
                         rule.non_test_users.has_value() &&
                         rule.non_test_users->empty();
  if (test_data) return "";
  if (!IsTestRule(rule)) {
    std::string reason = absl::StrCat(label, " (", rule.kind, ") is ",
                                      ChangeOf(was != nullptr, is != nullptr),
                                      " and is neither a test nor testonly");
    if (rule.non_test_users.has_value() && !rule.non_test_users->empty()) {
      absl::StrAppend(&reason, ", and ",
                      absl::StrJoin(*rule.non_test_users, ", "), " uses it");
    }
    return reason;
  }
  if (in_both && !IsTestRule(*was)) {
    return absl::StrCat(label, " (", rule.kind,
                        ") was neither a test nor testonly before");
  }
  return "";
}

// Whether the text of a diff line, without its sign, is code: neither blank nor
// a comment.
bool IsCodeLine(std::string_view text) {
  text = absl::StripAsciiWhitespace(text);
  return !text.empty() && !text.starts_with("#");
}

// Git has no structured form of a diff: `git diff -U0` prints the hunks in
// its documented unified format (git-diff(1), "Generating patch text with
// -p"), `@@ -12,3 +14,5 @@` then the `-` and `+` lines, which is read here.
// Each side is a first line and a count (one when omitted): the old file's
// after `-`, the new file's after ` +`.
std::optional<Hunk> ParseHunkHeader(std::string_view line) {
  const size_t plus = line.find(" +");
  if (plus == std::string_view::npos) return std::nullopt;
  std::string_view old_side = line.substr(0, plus);
  line.remove_prefix(plus + 2);
  line = line.substr(0, line.find(' '));
  const std::vector<std::string_view> numbers = absl::StrSplit(line, ',');
  Hunk hunk;
  int count = 1;
  if (!absl::ConsumePrefix(&old_side, "-") ||
      !absl::SimpleAtoi(old_side.substr(0, old_side.find(',')),
                        &hunk.old_first) ||
      !absl::SimpleAtoi(numbers[0], &hunk.first) ||
      (numbers.size() > 1 && !absl::SimpleAtoi(numbers[1], &count))) {
    return std::nullopt;
  }
  hunk.deletion = count == 0;
  return hunk;
}

// Records a `+` or `-` line of a hunk; `added` and `removed` count the `+` and
// `-` lines before it.
void ReadHunkLine(std::string_view line, Hunk &hunk, int &added, int &removed) {
  const bool plus = line.starts_with("+");
  if (!plus && !line.starts_with("-")) return;
  if (IsCodeLine(line.substr(1))) {
    hunk.code.push_back(hunk.first + added);
    if (plus) {
      hunk.added_code.push_back(hunk.first + added);
    } else {
      hunk.removed_code.push_back(hunk.old_first + removed);
    }
  }
  ++(plus ? added : removed);
}

absl::StatusOr<std::vector<Hunk>> ParseHunks(std::string_view diff) {
  std::vector<Hunk> hunks;
  int added = 0;    // the lines the hunk being read has added so far
  int removed = 0;  // and removed
  for (std::string_view line : absl::StrSplit(diff, '\n')) {
    if (absl::ConsumePrefix(&line, "@@ ")) {
      std::optional<Hunk> hunk = ParseHunkHeader(line);
      if (!hunk.has_value()) {
        return InternalErrorBuilder()
               << "unreadable hunk header of git diff: @@ " << line;
      }
      hunks.push_back(*std::move(hunk));
      added = 0;
      removed = 0;
    } else if (!hunks.empty()) {
      ReadHunkLine(line, hunks.back(), added, removed);
    }
  }
  return hunks;
}

// Whether `line` lies in the lines of one of the rules of `file` and of none
// of its unnamed calls.
bool InARule(const PackageFile &file, int line) {
  auto in = [&](const auto &call) {
    return line >= call.startline && line <= call.endline;
  };
  return absl::c_any_of(file.rules, in) && absl::c_none_of(file.unnamed, in);
}

std::vector<std::string> CodeOutsideRules(const std::vector<Hunk> &hunks,
                                          const PackageFile &before,
                                          const PackageFile &after,
                                          std::string_view path) {
  std::vector<std::string> sites;
  for (const Hunk &hunk : hunks) {
    for (int line : hunk.removed_code) {
      if (!InARule(before, line)) {
        sites.push_back(absl::StrCat(path, ":", line, " at the parent"));
      }
    }
    for (int line : hunk.added_code) {
      if (!InARule(after, line)) sites.push_back(absl::StrCat(path, ":", line));
    }
  }
  return sites;
}

// Whether a line of code of a hunk lies in the lines `first` to `last`: a hunk
// that changes a comment there and code elsewhere does not touch them. A
// deletion lies in them if lines on both sides of it do.
bool Touches(const std::vector<Hunk> &hunks, int first, int last) {
  return absl::c_any_of(hunks, [&](const Hunk &hunk) {
    if (hunk.deletion) {
      return !hunk.code.empty() && hunk.first >= first && hunk.first < last;
    }
    return absl::c_any_of(
        hunk.code, [&](int line) { return line >= first && line <= last; });
  });
}

std::vector<std::string> TouchedTargets(std::span<const BuildRule> before,
                                        std::span<const BuildRule> after,
                                        const std::vector<Hunk> &hunks) {
  absl::flat_hash_map<std::string_view, const BuildRule *> was;
  for (const BuildRule &rule : before) was[rule.name] = &rule;
  std::vector<std::string> touched;
  for (const BuildRule &rule : after) {
    const auto old = was.find(rule.name);
    const bool same = old != was.end() && old->second->text == rule.text;
    if (!same && Touches(hunks, rule.startline, rule.endline)) {
      touched.push_back(rule.name);
    }
  }
  return touched;
}

}  // namespace

bool IsTestFile(std::string_view path) {
  return IsBuildFile(path) || IsTestSource(path) || IsStarlarkTest(path) ||
         IsGuestScriptCandidate(path) || IsTestData(path) ||
         (path.starts_with("formal/MC_") && path.ends_with(".cfg")) ||
         (path.starts_with(kFixtureTree) && path.ends_with(kFixtureSuffix)) ||
         absl::c_any_of(kSpecTrees, [&](std::string_view tree) {
           return path.starts_with(tree);
         });
}

bool IsWeakensTestFile(std::string_view path) {
  return IsBuildFile(path) || IsTestSource(path) || IsStarlarkTest(path) ||
         (path.starts_with("formal/MC_") && path.ends_with(".cfg")) ||
         (path.starts_with(kFixtureTree) && path.ends_with(kFixtureSuffix)) ||
         absl::c_any_of(kWeakensDirectories,
                        [&](std::string_view directory) {
                          return HasDirectory(path, directory);
                        }) ||
         absl::c_any_of(kWeakensTrees, [&](std::string_view tree) {
           return path.starts_with(tree);
         });
}

bool IsTestArea(std::string_view path) {
  return IsTestFile(path) || path.starts_with(kQemuTree) ||
         HasDirectory(path, "testonly") || IsFormalHarness(path);
}

std::vector<std::string> ParseFailures(std::string_view output) {
  std::vector<std::string> names;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    for (const std::string_view name :
         {GoogleTestName(line), UnittestName(line), BazelName(line)}) {
      if (!name.empty() && !absl::c_linear_search(names, name)) {
        names.emplace_back(name);
      }
    }
  }
  return names;
}

absl::StatusOr<std::vector<BuildRule>> ReadBuildFile(
    CommandRunner &runner, const std::string &buildozer,
    std::string_view package) {
  ASSIGN_OR_RETURN(
      std::string listing,
      Capture(runner, {buildozer, "print kind label startline endline attrs",
                       absl::StrCat("//", package, ":*")}));
  ASSIGN_OR_RETURN(std::vector<ListedRule> listed_rules, ListedRules(listing));
  std::vector<BuildRule> rules;
  for (const ListedRule &listed : listed_rules) {
    const auto sets = [&](std::string_view attribute) {
      return absl::c_linear_search(listed.attributes, attribute);
    };
    BuildRule &rule = rules.emplace_back();
    rule.kind = listed.kind;
    rule.name = listed.label.substr(listed.label.find(':') + 1);
    rule.startline = listed.startline;
    rule.endline = listed.endline;
    rule.attributes = listed.attributes;
    ASSIGN_OR_RETURN(rule.text, Print(runner, buildozer, "rule", listed.label));
    if (sets("visibility")) {
      ASSIGN_OR_RETURN(rule.visibility,
                       Print(runner, buildozer, "visibility", listed.label));
    }
    if (sets("testonly")) {
      ASSIGN_OR_RETURN(std::string testonly,
                       Print(runner, buildozer, "testonly", listed.label));
      rule.testonly = testonly == "True" || testonly == "1";
    }
    if (listed.kind != kFilegroup) continue;
    // The one kind whose srcs may change alone (RuleViolation): the rest of
    // its attributes are read one by one, to tell that nothing else changed
    // whatever the layout of the srcs list.
    for (const std::string &attribute : listed.attributes) {
      ASSIGN_OR_RETURN(std::string value,
                       Print(runner, buildozer, attribute, listed.label));
      if (attribute == "srcs") {
        rule.srcs = PrintedList(value);
      } else {
        absl::StrAppend(&rule.other_attributes, attribute, " = ", value, "\n");
      }
    }
  }
  return rules;
}

absl::StatusOr<std::vector<UnnamedCall>> ReadUnnamedCalls(
    CommandRunner &runner, const std::string &buildozer,
    std::string_view package, std::span<const BuildRule> rules) {
  ASSIGN_OR_RETURN(std::string listing,
                   Capture(runner, {buildozer, "print kind startline endline",
                                    absl::StrCat("//", package, ":*")}));
  // A call is a rule if one of `rules` has its kind and its lines; two calls
  // on one line are told apart by their kinds, and one rule is one call.
  absl::flat_hash_map<std::string, int> named;
  auto key = [](std::string_view kind, int start, int end) {
    return absl::StrCat(kind, " ", start, " ", end);
  };
  for (const BuildRule &rule : rules) {
    ++named[key(rule.kind, rule.startline, rule.endline)];
  }
  std::vector<UnnamedCall> unnamed;
  for (std::string_view line :
       absl::StrSplit(listing, '\n', absl::SkipEmpty())) {
    // `kind startline endline`. The kind has no space; it is empty for a
    // callee that is no name (`f()()`; build/rule.go's `Kind`).
    std::vector<std::string_view> words = absl::StrSplit(line, ' ');
    UnnamedCall call;
    if (words.size() != kCallFields ||
        !absl::SimpleAtoi(words[1], &call.startline) ||
        !absl::SimpleAtoi(words[2], &call.endline)) {
      return InternalErrorBuilder() << "unreadable line of buildozer: " << line;
    }
    call.kind = std::string(words[0]);
    auto rule = named.find(key(call.kind, call.startline, call.endline));
    if (rule != named.end() && rule->second > 0) {
      --rule->second;
    } else if (!absl::c_linear_search(kRulelessCalls, call.kind)) {
      unnamed.push_back(std::move(call));
    }
  }
  return unnamed;
}

std::vector<std::string> BuildRuleViolations(
    std::span<const BuildRule> before, std::span<const BuildRule> after,
    std::string_view package,
    absl::FunctionRef<bool(std::string_view)> is_test) {
  const absl::btree_map<std::string_view, const BuildRule *> old_rules =
      ByName(before);
  const absl::btree_map<std::string_view, const BuildRule *> new_rules =
      ByName(after);
  absl::btree_set<std::string_view> names;
  for (const auto &[name, rule] : old_rules) names.insert(name);
  for (const auto &[name, rule] : new_rules) names.insert(name);
  std::vector<std::string> violations;
  for (const std::string_view name : names) {
    const auto was = old_rules.find(name);
    const auto is = new_rules.find(name);
    const BuildRule *old_rule = was != old_rules.end() ? was->second : nullptr;
    const BuildRule *new_rule = is != new_rules.end() ? is->second : nullptr;
    if (old_rule != nullptr && new_rule != nullptr &&
        old_rule->text == new_rule->text) {
      continue;
    }
    const std::string label = package.empty()
                                  ? std::string(name)
                                  : absl::StrCat("//", package, ":", name);
    if (std::string violation =
            RuleViolation(label, old_rule, new_rule, package, is_test);
        !violation.empty()) {
      violations.push_back(std::move(violation));
    }
  }
  return violations;
}

std::vector<std::string> ParsePassed(std::string_view output) {
  std::vector<std::string> names;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    std::vector<std::string_view> words = SummaryWords(line);
    if (words.size() > 1 && words[1] == "PASSED") names.emplace_back(words[0]);
  }
  return names;
}

absl::StatusOr<std::vector<std::string>> NonTestFiles(CommandRunner &runner,
                                                      const std::string &commit,
                                                      const std::string &tip,
                                                      const std::string &base) {
  ASSIGN_OR_RETURN(std::vector<Change> changed, ChangedFiles(runner, commit));
  std::vector<std::string> files;
  SideJudge judge(runner, commit,
                  {.tip = tip.empty() ? commit : tip,
                   .base = base.empty() ? absl::StrCat(commit, "^") : base});
  for (const Change &change : changed) {
    ASSIGN_OR_RETURN(bool is_test, judge.IsTest(change));
    if (is_test) continue;
    ASSIGN_OR_RETURN(bool evidence, IsEvidence(runner, commit, change));
    if (!evidence) files.push_back(change.path);
  }
  return files;
}

namespace {

// The side of a file that is no test and no BUILD file: evidence, docs,
// harness code or product code.
absl::StatusOr<std::string_view> SideOfCode(CommandRunner &runner,
                                            const std::string &commit,
                                            const Change &change) {
  ASSIGN_OR_RETURN(bool evidence, IsEvidence(runner, commit, change));
  if (evidence) return "evidence";
  if (change.path.ends_with(".md") || change.path.starts_with("docs/")) {
    return "docs";
  }
  return IsTestArea(change.path) ? "harness code" : "product code";
}

}  // namespace

absl::StatusOr<std::vector<FileSide>> FileSides(CommandRunner &runner,
                                                const std::string &commit,
                                                const std::string &tip,
                                                const std::string &base) {
  ASSIGN_OR_RETURN(std::vector<Change> changed, ChangedFiles(runner, commit));
  std::vector<FileSide> sides;
  SideJudge judge(runner, commit,
                  {.tip = tip.empty() ? commit : tip,
                   .base = base.empty() ? absl::StrCat(commit, "^") : base});
  for (const Change &change : changed) {
    std::string_view side = "product code";
    ASSIGN_OR_RETURN(bool is_test, judge.IsTest(change));
    if (IsBuildFile(change.path)) {
      side = "build file";
    } else if (is_test && IsTestData(change.path)) {
      side = "test data";
    } else if (is_test) {
      side = "test source";
    } else {
      ASSIGN_OR_RETURN(side, SideOfCode(runner, commit, change));
    }
    sides.push_back({.side = std::string(side), .path = change.path});
  }
  return sides;
}

namespace {

// What the first commit touches, or none when `report` carries the reasons it
// is refused. A first commit with no test file is refused unless
// Options::fixes_test names the tests to run.
absl::StatusOr<std::optional<Changes>> ClassifyForCheck(CommandRunner &runner,
                                                        const Options &options,
                                                        Report &report) {
  if (!options.fixes_test.empty()) {
    // A slice that changes nothing runs the named tests alone.
    ASSIGN_OR_RETURN(std::vector<Change> changed,
                     JudgedChanges(runner, options, report.first));
    if (changed.empty()) return Changes{};
  }
  ASSIGN_OR_RETURN(Changes changes,
                   ClassifyFirstCommit(runner, options, report));
  if (!report.reasons.empty()) return std::nullopt;
  if (changes.labels.empty() && changes.starlark_files.empty() &&
      options.fixes_test.empty()) {
    report.reasons.emplace_back(
        "the first commit changes no test file (only build files, deletions "
        "or evidence)");
    report.judged_nothing = options.question_mode;
    return std::nullopt;
  }
  return changes;
}

}  // namespace

namespace {

// Runs the commands of another runner and appends the output of each Bazel
// command (one that starts with `bazel`, the query and info ones too) to
// `kept`, in the order run, under a line naming it.
class KeepingRunner : public CommandRunner {
 public:
  KeepingRunner(CommandRunner &inner, const std::vector<std::string> &bazel,
                std::string &kept)
      : inner_(inner), bazel_(bazel), kept_(kept) {}

  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    absl::StatusOr<CommandResult> result = inner_.Run(argv);
    if (result.ok() && !result->output.empty() && !bazel_.empty() &&
        argv.size() >= bazel_.size() &&
        std::ranges::equal(bazel_, argv.first(bazel_.size()))) {
      absl::StrAppend(
          &kept_, "$ ", absl::StrJoin(argv.subspan(bazel_.size() - 1), " "),
          "\n", result->output, result->output.ends_with('\n') ? "" : "\n");
    }
    return result;
  }

 private:
  CommandRunner &inner_;
  const std::vector<std::string> &bazel_;
  std::string &kept_;
};

}  // namespace

absl::StatusOr<Report> Check(CommandRunner &base, const Options &options,
                             std::string &bazel_output) {
  bazel_output.clear();
  KeepingRunner runner(base, options.bazel, bazel_output);
  // Nothing to default to: the plain `bazel` that an empty command would mean
  // is the ungated client (docs/rules/process/parallelism-and-budget.md), and
  // an empty argv would run `test` itself as the program.
  if (options.bazel.empty()) {
    return InvalidArgumentErrorBuilder()
           << "no command to run Bazel (Options::bazel is empty)";
  }
  ASSIGN_OR_RETURN(std::string dirty,
                   Capture(runner, {"git", "status", "--porcelain"}));
  if (!dirty.empty()) {
    return FailedPreconditionErrorBuilder()
           << "the work tree has uncommitted changes; commit or stash them:\n"
           << dirty;
  }
  Report report;
  ASSIGN_OR_RETURN(report.first,
                   Capture(runner, {"git", "rev-parse", "--verify",
                                    absl::StrCat(options.first, "^{commit}")}));
  ASSIGN_OR_RETURN(report.last,
                   Capture(runner, {"git", "rev-parse", "--verify",
                                    absl::StrCat(options.last, "^{commit}")}));
  const std::vector<std::string> ancestor_argv = {
      "git", "merge-base", "--is-ancestor", report.first, report.last};
  ASSIGN_OR_RETURN(CommandResult ancestry, runner.Run(ancestor_argv));
  if (ancestry.exit_code != 0) {
    return InvalidArgumentErrorBuilder()
           << options.first << " is not an ancestor of " << options.last;
  }

  ASSIGN_OR_RETURN(std::optional<Changes> changes,
                   ClassifyForCheck(runner, options, report));
  if (!changes.has_value()) return report;

  ASSIGN_OR_RETURN(TestGraph graph,
                   TestGraph::Parse(options.test_graph, options.test_list));
  ASSIGN_OR_RETURN(std::string branch, CurrentBranch(runner));
  bool no_test_files =
      changes->labels.empty() && changes->starlark_files.empty();
  absl::Status ran = no_test_files
                         ? RunFixesOnly(runner, graph, options, report)
                         : RunStages(runner, graph, options, *changes, report);
  const absl::Status restored =
      Capture(runner, {"git", "checkout", "-q", branch}).status();
  if (!ran.ok()) {
    if (restored.ok()) return ran;
    return absl::StatusBuilder(ran)
           << "; and restoring " << branch << " failed: " << restored;
  }
  RETURN_IF_ERROR(restored);
  return report;
}

absl::StatusOr<Report> Check(CommandRunner &runner, const Options &options) {
  std::string bazel_output;
  return Check(runner, options, bazel_output);
}

namespace {

// The line of the error that says why `target` did not build, as ": LINE".
std::string WhyNotBuilt(const Report &report, const std::string &target,
                        bool fall_back_to_first) {
  if (auto why = report.build_errors.find(target);
      why != report.build_errors.end() && !why->second.empty()) {
    return absl::StrCat(": ", why->second);
  }
  if (fall_back_to_first && !report.first_error.empty()) {
    return absl::StrCat(": ", report.first_error);
  }
  return "";
}

// The targets red by build (when accepted), those red by build that do not
// count, and those that passed having run a case of the range.
void AppendBuildReds(std::string &text, const Report &report) {
  if (report.Accepted()) {
    for (const std::string &target : report.red_by_build) {
      absl::StrAppend(&text, "red by build: ", target,
                      WhyNotBuilt(report, target, true), "\n");
    }
  }
  for (const std::string &target : report.red_uncounted) {
    auto why = report.uncounted_why.find(target);
    absl::StrAppend(
        &text, "red by build, but ",
        why == report.uncounted_why.end() ? "it holds no case of the range"
                                          : why->second,
        ": not counted: ", target, WhyNotBuilt(report, target, false), "\n");
  }
  for (const std::string &target : report.red_outside_cases) {
    auto line = report.outside_line.find(target);
    absl::StrAppend(
        &text, "red by case (the target failed outside its cases): ", target,
        line == report.outside_line.end() || line->second.empty()
            ? ""
            : absl::StrCat(": ", line->second),
        "\n");
  }
  for (const std::string &target : report.passed_with_cases) {
    absl::StrAppend(&text, "passed with a case of the range: ", target, "\n");
  }
  for (const std::string &name : report.cases_red) {
    absl::StrAppend(&text, "case red: ", name, "\n");
  }
  for (const std::string &name : report.cases_not_failed) {
    absl::StrAppend(&text, "case did not fail: ", name, "\n");
  }
}

}  // namespace

std::string FormatReport(const Report &report) {
  std::string text = absl::StrCat(
      "test-first: ", report.Accepted() ? "ACCEPTED" : "REJECTED",
      "\nslice: ", Short(report.first), "..", Short(report.last), "\n");
  if (!report.targets.empty()) {
    absl::StrAppend(&text, "targets: ", absl::StrJoin(report.targets, ", "),
                    "\n");
  }
  if (!report.ran.empty()) {
    absl::StrAppend(&text, "ran: ", absl::StrJoin(report.ran, " "), "\n");
  }
  AppendStage(text, "first", report.at_first);
  for (const std::string &reason : report.reasons) {
    absl::StrAppend(&text, "rejected: ", reason, "\n");
  }
  if (report.Accepted()) {
    for (const std::string &target : report.red_by_case) {
      absl::StrAppend(&text, "red by case: ", target, "\n");
    }
    for (const std::string &target : report.red_in_unchanged_cases) {
      absl::StrAppend(&text,
                      "red by case, but only in cases the range does not "
                      "change: ",
                      target, "\n");
    }
  }
  AppendBuildReds(text, report);
  if (report.judged_nothing) {
    absl::StrAppend(&text, "judged nothing: the question had no target to ",
                    "judge\n");
  }
  return text;
}

}  // namespace dcfs::test_first
