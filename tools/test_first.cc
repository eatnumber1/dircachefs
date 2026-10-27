// SPDX-License-Identifier: MIT
#include "tools/test_first.h"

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

namespace dcfs::test_first {
namespace {

// What a slice's first commit may change (the one list).
constexpr std::array<std::string_view, 3> kTestSuffixes = {
    "_test.cc", "_test.py", "_test.sh"};
// A Starlark test file (skylib unittest and analysistest suites): the
// repository's own convention (tools/warnings/flags_test.bzl) and the one in
// Bazel's testing guide ("mypkg/myrules_test.bzl"). It is not a test source: no
// target has it in srcs, so its owners are the tests of the packages that load
// it (`rbuildfiles`), where `rdeps` reports an error (a .bzl file is no
// target, "not declared in package").
constexpr std::string_view kStarlarkTestSuffix = "_test.bzl";
// Directories that hold only tests, their data or test-only helpers.
constexpr std::array<std::string_view, 2> kTestDirectories = {"testdata",
                                                              "testonly"};
// Trees that are tests throughout: the QEMU suite and its guest scripts, and
// the TLA+ configurations of known bugs and limitations.
constexpr std::array<std::string_view, 3> kTestTrees = {
    "test/", "formal/known_bugs/", "formal/limitations/"};
// The fixtures of the clang-query matchers and of clang-tidy
// (tools/style_matchers/BUILD.bazel globs every .cc there as input of the style
// checks' tests): `*_bad.cc`, `*_good.cc` and `tidy_*.cc`. The `.query` files
// beside them are the matchers themselves, not tests.
constexpr std::string_view kFixtureTree = "tools/style_matchers/";
constexpr std::string_view kFixtureSuffix = ".cc";
// A new test needs its Bazel target, so the build files are allowed; the
// reviewer reads that diff (docs/plan/process.md, rule-reviewed-slices).
constexpr std::string_view kBuildFile = "BUILD.bazel";
// The one kind of rule whose srcs may change alone, by test files.
constexpr std::string_view kFilegroup = "filegroup";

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

// A test's own source, as against its data and helpers.
bool IsTestSource(std::string_view path) {
  return absl::c_any_of(kTestSuffixes, [&](std::string_view suffix) {
    return path.ends_with(suffix);
  });
}

bool HasDirectory(std::string_view path, std::string_view directory) {
  return absl::StrContains(absl::StrCat("/", path),
                           absl::StrCat("/", directory, "/"));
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
  std::vector<std::string> files;           // paths
  std::vector<std::string> labels;          // their Bazel labels
  std::vector<std::string> source_labels;   // the labels of the test sources
  std::vector<std::string> starlark_files;  // Starlark test files, no label
  std::vector<std::string>
      build_packages;  // packages whose BUILD.bazel changed
};

absl::StatusOr<std::vector<Change>> ChangedFiles(CommandRunner &runner,
                                                 const std::string &commit) {
  ASSIGN_OR_RETURN(
      std::string text,
      Capture(runner, {"git", "diff-tree", "--no-commit-id", "--name-status",
                       "-r", "--no-renames", "--root", commit}));
  std::vector<Change> changes;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    const size_t tab = line.find('\t');
    if (tab != 1) {
      return InternalErrorBuilder()
             << "unreadable line of git diff-tree: " << line;
    }
    changes.push_back({.status = line[0], .path = std::string(line.substr(2))});
  }
  return changes;
}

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

absl::StatusOr<Outcome> OutcomeOf(const CommandResult &result) {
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

// Bazel's "ERROR: ..." lines.
std::vector<std::string> ErrorLines(std::string_view output) {
  std::vector<std::string> errors;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.starts_with("ERROR: ")) errors.emplace_back(line);
  }
  return errors;
}

// The targets whose tests ran and failed, by Bazel's summary lines "//pkg:t
// FAILED in 0.3s" (also "(cached)" and "FAILED in 2 out of 3 in ..."). A
// target that did not build, timed out or has no status is not among them.
std::vector<std::string> ParseFailedTargets(std::string_view output) {
  std::vector<std::string> names;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.starts_with("//") && !line.starts_with("@")) continue;
    const std::vector<std::string_view> words =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    const size_t verdict = words.size() > 1 && words[1] == "(cached)" ? 2 : 1;
    if (words.size() > verdict + 1 && words[verdict] == "FAILED" &&
        words[verdict + 1] == "in") {
      names.emplace_back(words[0]);
    }
  }
  return names;
}

absl::Status Detach(CommandRunner &runner, const std::string &commit) {
  return Capture(runner, {"git", "checkout", "-q", "--detach", commit})
      .status();
}

// `bazel test` of `targets` at the commit checked out.
absl::StatusOr<Stage> Test(CommandRunner &runner, const std::string &commit,
                           const Options &options,
                           const std::vector<std::string> &targets) {
  std::vector<std::string> argv = {"bazel",        "test",
                                   "--keep_going", "--test_output=errors",
                                   "--color=no",   "--curses=no"};
  argv.insert(argv.end(), options.bazel_flags.begin(),
              options.bazel_flags.end());
  argv.insert(argv.end(), targets.begin(), targets.end());
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  ASSIGN_OR_RETURN(Outcome outcome, OutcomeOf(result));
  return Stage{.commit = commit,
               .outcome = outcome,
               .failing = ParseFailures(result.output),
               .passed = ParsePassed(result.output),
               .failed = ParseFailedTargets(result.output),
               .errors = ErrorLines(result.output)};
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

// The rules of the packages that had a build file at the parent, read there.
// The commit checked out is `first` again on return.
absl::StatusOr<absl::flat_hash_map<std::string, std::vector<BuildRule>>>
RulesAtParent(CommandRunner &runner, const Options &options,
              const std::string &first,
              const std::vector<std::string> &packages) {
  absl::flat_hash_map<std::string, std::vector<BuildRule>> before;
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
                     ReadBuildFile(runner, options.buildozer, package));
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
};

// The hunks of `git diff -U0`.
std::vector<Hunk> ParseHunks(std::string_view diff);

// The targets of a package that the first commit adds or changes, by name: the
// statements (rules and macro calls) that a hunk of the BUILD file touches and
// that are new or different from the parent's. A statement whose text did not
// change is not touched, though a .bzl it loads did: the ruling is "BUILD
// statements add or change" (25.83 round 3, H1). Defined with the rule logic
// below.
std::vector<std::string> TouchedTargets(std::span<const BuildRule> before,
                                        std::span<const BuildRule> after,
                                        const std::vector<Hunk> &hunks);

// Asks Bazel what uses each filegroup of `after` that is new against `before`
// and not testonly, and records the users that are neither tests nor testonly
// in its `non_test_users`. Defined with the queries below.
absl::Status ReadFilegroupUsers(CommandRunner &runner, std::string_view package,
                                std::span<const BuildRule> before,
                                std::span<BuildRule> after);

// What the build files of the packages that changed say in the first commit.
struct BuildChanges {
  std::vector<std::string> reasons;  // a rule that may not change there
  // The names of the targets each package's BUILD file adds or changes.
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> touched;
};

// What the build files of `packages` say in the first commit against its
// parent: a reason for each rule that may not change in a tests-only commit,
// and the targets they add or change. The files are read as syntax, so a
// package that does not load at the first commit is reviewed like any other;
// one that does not parse is an error (no verdict).
// The commit checked out is the first commit, and is again on return.
absl::StatusOr<BuildChanges> BuildFileViolations(
    CommandRunner &runner, const Options &options, const std::string &first,
    const std::vector<std::string> &packages, bool want_touched) {
  BuildChanges changes;
  absl::flat_hash_map<std::string, std::vector<BuildRule>> after;
  for (const std::string &package : packages) {
    ASSIGN_OR_RETURN(after[package],
                     ReadBuildFile(runner, options.buildozer, package));
  }
  ASSIGN_OR_RETURN(auto before,
                   RulesAtParent(runner, options, first, packages));
  for (const std::string &package : packages) {
    RETURN_IF_ERROR(
        ReadFilegroupUsers(runner, package, before[package], after[package]));
    absl::c_move(BuildRuleViolations(before[package], after[package], package),
                 std::back_inserter(changes.reasons));
    if (!want_touched) continue;
    const std::string path = package.empty()
                                 ? std::string(kBuildFile)
                                 : absl::StrCat(package, "/", kBuildFile);
    // The diff of the first commit is against its parent.
    ASSIGN_OR_RETURN(
        std::string diff,
        Capture(runner, {"git", "diff-tree", "-p", "-U0", "--no-commit-id",
                         "--no-renames", "--root", first, "--", path}));
    for (std::string &name :
         TouchedTargets(before[package], after[package], ParseHunks(diff))) {
      changes.touched[package].insert(std::move(name));
    }
  }
  return changes;
}

struct Owners {
  std::vector<std::string> all;      // the tests that read any of the files
  std::vector<std::string> own;      // those whose own source is among them
  std::vector<std::string> loading;  // packages that load a Starlark test file
  bool partial = false;              // some package did not load
};

struct QueryResult {
  std::vector<std::string> targets;
  bool partial = false;  // some package did not load
};

// The package an error line (after "ERROR: ") says did not load: by name
// ("error loading package 'p'", "no such package 'p'"), or by the BUILD file
// the error is in ("p/BUILD.bazel:9:1: ..."), which Bazel gives as an absolute
// path, so that directory is absolute too. Bazel has no structured form of this
// for `query`, so the error lines are all there is to read.
std::optional<std::string> PackageOfError(std::string_view line) {
  constexpr std::array<std::string_view, 2> kByName = {
      "error loading package '", "no such package '"};
  for (const std::string_view marker : kByName) {
    const size_t at = line.find(marker);
    if (at == std::string_view::npos) continue;
    const std::string_view rest = line.substr(at + marker.size());
    const size_t end = rest.find('\'');
    if (end == std::string_view::npos) continue;
    return std::string(absl::StripPrefix(rest.substr(0, end), "//"));
  }
  const std::string_view location = line.substr(0, line.find(':'));
  if (!IsBuildFile(location)) return std::nullopt;
  return PackageOfBuildFile(location);
}

// The packages the error lines of `output` say did not load.
std::vector<std::string> UnloadedPackages(std::string_view output) {
  std::vector<std::string> packages;
  for (const std::string &error : ErrorLines(output)) {
    std::optional<std::string> package = PackageOfError(
        std::string_view(error).substr(std::string_view("ERROR: ").size()));
    if (package.has_value()) packages.push_back(*std::move(package));
  }
  return packages;
}

// Whether the output of a query that exited 3 names packages that did not load,
// and the slice touches all of them. A BUILD file named by its absolute path is
// in the package under the workspace root, which `bazel info` gives (only asked
// when there is one); outside the workspace it is no touched package.
absl::StatusOr<bool> OnlyTouchedPackagesFailed(
    CommandRunner &runner, std::string_view output,
    std::span<const std::string> touched) {
  std::vector<std::string> unloaded = UnloadedPackages(output);
  if (unloaded.empty() || touched.empty()) return false;
  if (absl::c_any_of(unloaded, [](const std::string &package) {
        return package.starts_with('/');
      })) {
    ASSIGN_OR_RETURN(std::string workspace,
                     Capture(runner, {"bazel", "info", "workspace"}));
    for (std::string &package : unloaded) {
      if (package == workspace) {
        package.clear();
      } else if (package.starts_with(absl::StrCat(workspace, "/"))) {
        package.erase(0, workspace.size() + 1);
      }
    }
  }
  return absl::c_all_of(unloaded, [&](const std::string &package) {
    return absl::c_linear_search(touched, package);
  });
}

// Runs `bazel query`; the output is the answer when it exits 0, and also when
// it exits 3 (Bazel answered from the packages that did load) if every package
// that failed to load is one of `touched`, the packages the slice itself
// changes: a rule of those may need what a later commit adds. A package the
// slice does not touch failing to load is no verdict, as is any exit 3 when
// `touched` is empty.
absl::StatusOr<QueryResult> RunQuery(CommandRunner &runner,
                                     const std::vector<std::string> &argv,
                                     std::span<const std::string> touched) {
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  bool answered = result.exit_code == 0;
  if (result.exit_code == kBazelPartialAnalysis) {
    ASSIGN_OR_RETURN(answered,
                     OnlyTouchedPackagesFailed(runner, result.output, touched));
  }
  if (!answered) {
    return InternalErrorBuilder()
           << "`" << absl::StrJoin(argv, " ") << "` exit " << result.exit_code
           << ": " << result.output;
  }
  QueryResult found = {.partial = result.exit_code == kBazelPartialAnalysis};
  for (std::string_view line :
       absl::StrSplit(result.output, '\n', absl::SkipEmpty())) {
    line = absl::StripAsciiWhitespace(line);
    if (line.starts_with("//") || line.starts_with("@")) {
      found.targets.emplace_back(line);
    }
  }
  return found;
}

absl::Status ReadFilegroupUsers(CommandRunner &runner, std::string_view package,
                                std::span<const BuildRule> before,
                                std::span<BuildRule> after) {
  for (BuildRule &rule : after) {
    const bool is_new = !absl::c_any_of(
        before, [&](const BuildRule &old) { return old.name == rule.name; });
    if (rule.kind != kFilegroup || rule.testonly || !is_new) continue;
    const std::string label = absl::StrCat("//", package, ":", rule.name);
    // One level of rdeps is what depends on the filegroup; the tests (a
    // test_suite expands to its members) and testonly targets are removed.
    const std::string expression =
        absl::StrCat("rdeps(//..., ", label, ", 1) - ", label,
                     " - tests(//...) - attr(testonly, 1, //...)");
    ASSIGN_OR_RETURN(
        QueryResult users,
        RunQuery(runner,
                 {"bazel", "query", "--keep_going", "--output=label",
                  "--color=no", "--curses=no", expression},
                 std::vector<std::string>{std::string(package)}));
    rule.non_test_users = std::move(users.targets);
  }
  return absl::OkStatus();
}

// The test targets that own `labels` (those that read them) and every test of
// `packages`, found at the commit checked out. Any test rule counts, as Bazel
// has it.
absl::StatusOr<QueryResult> Query(CommandRunner &runner,
                                  const std::vector<std::string> &labels,
                                  const std::vector<std::string> &packages,
                                  std::span<const std::string> touched) {
  std::vector<std::string> parts;
  parts.reserve(2);
  if (!labels.empty()) {
    // `tests` expands a test_suite to all its members, so the readers are
    // intersected with it, not wrapped by it.
    parts.push_back(absl::StrCat("tests(//...) ^ rdeps(//..., set(",
                                 absl::StrJoin(labels, " "), "))"));
  }
  if (!packages.empty()) {
    std::vector<std::string> alls;
    alls.reserve(packages.size());
    for (const std::string &package : packages) {
      alls.push_back(absl::StrCat("//", package, ":all"));
    }
    parts.push_back(absl::StrCat("tests(", absl::StrJoin(alls, " + "), ")"));
  }
  if (parts.empty()) return QueryResult{};
  const std::string expression =
      parts.size() == 1 ? parts[0]
                        : absl::StrCat("(", parts[0], ") + ", parts[1]);
  return RunQuery(runner,
                  {"bazel", "query", "--keep_going", "--output=label",
                   "--color=no", "--curses=no", expression},
                  touched);
}

// The packages whose BUILD files load `files`, directly or through other .bzl
// files, found at the commit checked out. `rbuildfiles` needs the universe and
// takes its files as a comma-separated list (`rbuildfiles(a b)` is a syntax
// error). It is no verdict when a package does not load.
absl::StatusOr<QueryResult> LoadingPackages(
    CommandRunner &runner, const std::vector<std::string> &files) {
  ASSIGN_OR_RETURN(
      QueryResult labels,
      RunQuery(runner,
               {"bazel", "query", "--keep_going", "--universe_scope=//...",
                "--output=label", "--color=no", "--curses=no",
                absl::StrCat("rbuildfiles(", absl::StrJoin(files, ","), ")")},
               {}));
  QueryResult found;
  for (const std::string &label : labels.targets) {
    // Only this repository's BUILD.bazel files can load its .bzl files.
    const size_t colon = label.find(':');
    if (!label.starts_with("//") || colon == std::string::npos ||
        std::string_view(label).substr(colon + 1) != kBuildFile) {
      return InternalErrorBuilder()
             << "unexpected label in the output of rbuildfiles: " << label;
    }
    std::string package = label.substr(2, colon - 2);
    if (!absl::c_linear_search(found.targets, package)) {
      found.targets.push_back(std::move(package));
    }
  }
  return found;
}

// The packages the first commit changes a test file or a BUILD file of; a
// Starlark test file adds none, as a Starlark slice tolerates no package that
// fails to load.
std::vector<std::string> TouchedPackages(const Changes &changes) {
  absl::btree_set<std::string> packages(changes.build_packages.begin(),
                                        changes.build_packages.end());
  for (const std::string &label : changes.labels) {
    // Labels are built by `LabelOf` as "//package:name".
    const size_t colon = label.find(':');
    packages.insert(label.substr(2, colon - 2));
  }
  return {packages.begin(), packages.end()};
}

// The owners of the test files. For a `*_test.bzl`, every test of every
// package that loads it: no target reads a .bzl file, so they cannot be
// narrowed to the tests that use what it defines, and which of them the slice
// itself adds is judged by `JudgeFirst`.
absl::StatusOr<Owners> FindOwners(CommandRunner &runner,
                                  const Changes &changes) {
  Owners owners;
  const bool starlark = !changes.starlark_files.empty();
  if (starlark) {
    ASSIGN_OR_RETURN(QueryResult loading,
                     LoadingPackages(runner, changes.starlark_files));
    owners.loading = std::move(loading.targets);
  }
  // A package the slice touches that does not load at the first commit is
  // tolerated only for the other test files, whose owners are then looked for
  // at the last commit.
  const std::vector<std::string> touched =
      starlark ? std::vector<std::string>() : TouchedPackages(changes);
  ASSIGN_OR_RETURN(QueryResult all,
                   Query(runner, changes.labels, owners.loading, touched));
  owners.all = std::move(all.targets);
  owners.partial = all.partial;
  if (!starlark && changes.source_labels.size() == changes.labels.size()) {
    owners.own = owners.all;
  } else if (!changes.source_labels.empty()) {
    ASSIGN_OR_RETURN(QueryResult own,
                     Query(runner, changes.source_labels, {}, touched));
    owners.own = std::move(own.targets);
    owners.partial = owners.partial || own.partial;
  }
  return owners;
}

bool NamesSomethingOfTheSlice(const std::vector<std::string> &errors,
                              const Changes &changes,
                              const std::vector<std::string> &targets) {
  return absl::c_any_of(errors, [&](const std::string &error) {
    return absl::c_any_of(changes.files,
                          [&](const std::string &file) {
                            return Mentions(error, file);
                          }) ||
           absl::c_any_of(targets, [&](const std::string &target) {
             return Mentions(error, target);
           });
  });
}

// Whether `label` is a target of a loading package whose BUILD file the first
// commit changed, that one of its statements adds or changes. Names are
// compared whole.
bool AddedByTheSlice(const std::string &label, const Owners &owners,
                     const BuildChanges &build) {
  const size_t colon = label.find(':');
  if (!label.starts_with("//") || colon == std::string::npos) return false;
  const std::string package = label.substr(2, colon - 2);
  const auto touched = build.touched.find(package);
  return absl::c_linear_search(owners.loading, package) &&
         touched != build.touched.end() &&
         touched->second.contains(label.substr(colon + 1));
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

// A reason for each of the slice's targets that timed out, failed to build,
// had no status or was not run at the first commit (one that passed is refused
// by its own reason): every target of the slice must fail there, not only one.
void RefuseTargetsThatDidNotFail(const std::vector<std::string> &targets,
                                 const Stage &stage, Report &report) {
  for (const std::string &target : targets) {
    if (absl::c_linear_search(stage.failed, target) ||
        absl::c_linear_search(stage.passed, target)) {
      continue;
    }
    report.reasons.push_back(absl::StrCat(
        target,
        " did not fail at the first commit, though the slice adds or changes "
        "it (it timed out, failed to build, had no status or was not run; it "
        "must fail there)"));
  }
}

// What the first stage says against the slice.
void JudgeFirst(const Changes &changes, const Owners &owners,
                const BuildChanges &build, Report &report) {
  const Stage &stage = report.at_first;
  if (stage.outcome == Outcome::kBuildFailed &&
      !NamesSomethingOfTheSlice(stage.errors, changes,
                                SliceTargets(changes, owners, build))) {
    report.reasons.emplace_back(
        "the build failed at the first commit with errors that name no test "
        "file or target of the slice");
  }
  bool own_passed = false;
  for (const std::string &target : owners.own) {
    if (!absl::c_linear_search(stage.passed, target)) continue;
    own_passed = true;
    report.reasons.push_back(
        absl::StrCat(target,
                     " passed at the first commit, though its own source "
                     "changed there (it must fail there)"));
  }
  if (stage.outcome == Outcome::kPassed && !own_passed) {
    report.reasons.emplace_back(
        "every test passed at the first commit (one must fail there)");
  }
  // A Starlark test file is owned by every test of the packages that load it,
  // so a failure of one the slice did not add (it may fail already, or from
  // the file's change alone) proves nothing about the slice's tests
  // (orchestrator's ruling, 25.83 round 3, H1).
  if (changes.starlark_files.empty()) return;
  for (const std::string &target : stage.passed) {
    if (!AddedByTheSlice(target, owners, build)) continue;
    report.reasons.push_back(
        absl::StrCat(target,
                     " passed at the first commit, though the slice adds or "
                     "changes it (it must fail there)"));
  }
  RefuseTargetsThatDidNotFail(SliceTargets(changes, owners, build), stage,
                              report);
  // H1 credits a target, not a case, and only one whose tests ran and failed.
  if (!absl::c_any_of(stage.failed, [&](const std::string &label) {
        return AddedByTheSlice(label, owners, build);
      })) {
    report.reasons.emplace_back(
        "no test the slice adds fails at the first commit (a test the "
        "statements of its BUILD files add or change must fail there)");
  }
}

// Runs the tests at both commits of the slice, detached from the branch; the
// report is filled in as far as it got.
absl::Status RunStages(CommandRunner &runner, const Options &options,
                       const Changes &changes, Report &report) {
  RETURN_IF_ERROR(Detach(runner, report.first));
  ASSIGN_OR_RETURN(
      BuildChanges build,
      BuildFileViolations(runner, options, report.first, changes.build_packages,
                          !changes.starlark_files.empty()));
  report.reasons = std::move(build.reasons);
  if (!report.reasons.empty()) return absl::OkStatus();
  ASSIGN_OR_RETURN(Owners owners, FindOwners(runner, changes));
  if (owners.partial) {
    // A rule of a package the slice touches does not load at the first commit
    // (it needs what the code adds): the tests are found at the last commit
    // and fail to build at the first.
    RETURN_IF_ERROR(Detach(runner, report.last));
    ASSIGN_OR_RETURN(owners, FindOwners(runner, changes));
    RETURN_IF_ERROR(Detach(runner, report.first));
  }
  report.targets = owners.all;
  if (report.targets.empty()) {
    report.reasons.emplace_back(
        "no test target owns the test files of the first commit");
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(report.at_first,
                   Test(runner, report.first, options, report.targets));
  JudgeFirst(changes, owners, build, report);
  if (report.at_first.errors.size() > kErrorsQuoted) {
    report.at_first.errors.resize(kErrorsQuoted);
  }
  RETURN_IF_ERROR(Detach(runner, report.last));
  ASSIGN_OR_RETURN(report.at_last,
                   Test(runner, report.last, options, report.targets));
  if (report.at_last.outcome != Outcome::kPassed) {
    report.reasons.emplace_back(
        "the tests still fail at the last commit (they must pass there)");
  }
  return absl::OkStatus();
}

// Records one changed file of the first commit in `changes`, or a reason in
// `report` when it may not change there.
absl::Status AddChange(CommandRunner &runner, const Change &change,
                       Changes &changes, Report &report) {
  const bool starlark = change.path.ends_with(".bzl");
  if (!IsTestFile(change.path)) {
    report.reasons.push_back(absl::StrCat("the first commit touches ",
                                          change.path,
                                          ", which is not a test file"));
  } else if (change.status == 'D' && starlark) {
    report.reasons.push_back(
        absl::StrCat("deleting a Starlark test file is no tests-first slice (",
                     change.path, ")"));
  } else if (change.status == 'D') {
    // A deleted file has no target to query.
  } else if (starlark) {
    // Any .bzl file here is a test file (a `*_test.bzl`, or one under
    // testonly/) and no target.
    changes.starlark_files.push_back(change.path);
    changes.files.push_back(change.path);
  } else if (IsBuildFile(change.path)) {
    changes.build_packages.push_back(PackageOfBuildFile(change.path));
  } else {
    ASSIGN_OR_RETURN(std::string label,
                     LabelOf(runner, report.first, change.path));
    if (IsTestSource(change.path)) changes.source_labels.push_back(label);
    changes.labels.push_back(std::move(label));
    changes.files.push_back(change.path);
  }
  return absl::OkStatus();
}

// What the first commit touches: a reason in `report` for each file that is not
// a test file (or for no file at all), and the test files a target can own.
absl::StatusOr<Changes> ClassifyFirstCommit(CommandRunner &runner,
                                            Report &report) {
  ASSIGN_OR_RETURN(std::vector<Change> changed,
                   ChangedFiles(runner, report.first));
  if (changed.empty()) {
    report.reasons.emplace_back("the first commit touches no file");
  }
  Changes changes;
  for (const Change &change : changed) {
    RETURN_IF_ERROR(AddChange(runner, change, changes, report));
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
  if (stage.outcome == Outcome::kNotRun) return;
  absl::StrAppend(&text, "at ", when, " (", Short(stage.commit),
                  "): ", Describe(stage.outcome), "\n");
  for (const std::string &name : stage.failing) {
    absl::StrAppend(&text, "  failing: ", name, "\n");
  }
  for (const std::string &name : stage.passed) {
    absl::StrAppend(&text, "  passed at ", when, ": ", name, "\n");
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
  if (!line.starts_with("//") && !line.starts_with("@")) return {};
  const std::vector<std::string_view> words =
      absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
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

// Whether a rule may change in a tests-only commit: a test, a test_suite (it
// lists tests) or testonly. A macro call is a rule of the macro's kind, so the
// files a test macro makes are covered by its name.
bool IsTestRule(const BuildRule &rule) {
  return rule.kind.ends_with("_test") || rule.kind == "test_suite" ||
         rule.testonly;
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
bool OnlyTestFileEntriesDiffer(const BuildRule &was, const BuildRule &is,
                               std::string_view package) {
  if (!was.srcs.has_value() || !is.srcs.has_value() ||
      was.other_attributes != is.other_attributes) {
    return false;
  }
  absl::btree_map<std::string_view, int> changes;
  for (const std::string &entry : *was.srcs) --changes[entry];
  for (const std::string &entry : *is.srcs) ++changes[entry];
  return absl::c_all_of(changes, [&](const auto &change) {
    return change.second == 0 || IsTestFile(SrcPath(change.first, package));
  });
}

std::string_view ChangeOf(bool was, bool is) {
  if (!was) return "new";
  return is ? "changed" : "removed";
}

// Why a changed rule is not allowed in a tests-only commit, or empty: `was`
// and `is` are the rule before and after (null when it is new or removed).
std::string RuleViolation(const std::string &label, const BuildRule *was,
                          const BuildRule *is, std::string_view package) {
  const BuildRule &rule = is != nullptr ? *is : *was;
  const bool in_both = was != nullptr && is != nullptr;
  if (in_both && was->visibility != is->visibility) {
    return absl::StrCat(label, " changes visibility");
  }
  if (in_both && is->kind == kFilegroup && was->kind == is->kind &&
      OnlyTestFileEntriesDiffer(*was, *is, package)) {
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

// Whether a diff line's text is blank or a comment (it has no `+` or `-`).
bool IsCodeLine(std::string_view text) {
  text = absl::StripAsciiWhitespace(text);
  return !text.empty() && !text.starts_with("#");
}

// Git has no structured form of a diff: `git diff -U0` prints the hunks in
// its documented unified format (git-diff(1), "Generating patch text with
// -p"), `@@ -12,3 +14,5 @@` then the `-` and `+` lines, which is read here.
// The new file's side is a first line and a count (one when omitted).
std::optional<Hunk> ParseHunkHeader(std::string_view line) {
  const size_t plus = line.find(" +");
  if (plus == std::string_view::npos) return std::nullopt;
  line.remove_prefix(plus + 2);
  line = line.substr(0, line.find(' '));
  const std::vector<std::string_view> numbers = absl::StrSplit(line, ',');
  Hunk hunk;
  int count = 1;
  if (!absl::SimpleAtoi(numbers[0], &hunk.first) ||
      (numbers.size() > 1 && !absl::SimpleAtoi(numbers[1], &count))) {
    return std::nullopt;
  }
  hunk.deletion = count == 0;
  return hunk;
}

// Records a `+` or `-` line of a hunk; `added` counts the `+` lines before it.
void ReadHunkLine(std::string_view line, Hunk &hunk, int &added) {
  const bool plus = line.starts_with("+");
  if (!plus && !line.starts_with("-")) return;
  if (IsCodeLine(line.substr(1))) hunk.code.push_back(hunk.first + added);
  if (plus) ++added;
}

std::vector<Hunk> ParseHunks(std::string_view diff) {
  std::vector<Hunk> hunks;
  int added = 0;  // the lines the hunk being read has added so far
  for (std::string_view line : absl::StrSplit(diff, '\n')) {
    if (absl::ConsumePrefix(&line, "@@ ")) {
      if (std::optional<Hunk> hunk = ParseHunkHeader(line)) {
        hunks.push_back(*hunk);
        added = 0;
      }
    } else if (!hunks.empty()) {
      ReadHunkLine(line, hunks.back(), added);
    }
  }
  return hunks;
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
         (path.starts_with("formal/MC_") && path.ends_with(".cfg")) ||
         (path.starts_with(kFixtureTree) && path.ends_with(kFixtureSuffix)) ||
         absl::c_any_of(kTestDirectories,
                        [&](std::string_view directory) {
                          return HasDirectory(path, directory);
                        }) ||
         absl::c_any_of(kTestTrees, [&](std::string_view tree) {
           return path.starts_with(tree);
         });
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

std::vector<std::string> BuildRuleViolations(std::span<const BuildRule> before,
                                             std::span<const BuildRule> after,
                                             std::string_view package) {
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
            RuleViolation(label, old_rule, new_rule, package);
        !violation.empty()) {
      violations.push_back(std::move(violation));
    }
  }
  return violations;
}

std::vector<std::string> ParsePassed(std::string_view output) {
  std::vector<std::string> names;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.starts_with("//") && !line.starts_with("@")) continue;
    const std::vector<std::string_view> words =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    const bool passed =
        words.size() > 1 &&
        (words[1] == "PASSED" ||
         (words[1] == "(cached)" && words.size() > 2 && words[2] == "PASSED"));
    if (passed) names.emplace_back(words[0]);
  }
  return names;
}

absl::StatusOr<Report> Check(CommandRunner &runner, const Options &options) {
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

  ASSIGN_OR_RETURN(Changes changes, ClassifyFirstCommit(runner, report));
  if (!report.reasons.empty()) return report;
  if (changes.labels.empty() && changes.starlark_files.empty()) {
    report.reasons.emplace_back(
        "the first commit changes no test file, only build files or deletions");
    return report;
  }

  ASSIGN_OR_RETURN(std::string branch, CurrentBranch(runner));
  absl::Status ran = RunStages(runner, options, changes, report);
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

std::string FormatReport(const Report &report) {
  std::string text = absl::StrCat(
      "test-first: ", report.Accepted() ? "ACCEPTED" : "REJECTED",
      "\nslice: ", Short(report.first), "..", Short(report.last), "\n");
  if (!report.targets.empty()) {
    absl::StrAppend(&text, "targets: ", absl::StrJoin(report.targets, ", "),
                    "\n");
  }
  AppendStage(text, "first", report.at_first);
  AppendStage(text, "last", report.at_last);
  for (const std::string &reason : report.reasons) {
    absl::StrAppend(&text, "rejected: ", reason, "\n");
  }
  return text;
}

}  // namespace dcfs::test_first
