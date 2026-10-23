// SPDX-License-Identifier: MIT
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
// A new test needs its Bazel target, so the build files are allowed; the
// reviewer reads that diff (docs/plan/process.md, rule-reviewed-slices).
constexpr std::string_view kBuildFile = "BUILD.bazel";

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
    case 3:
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

// The rules of `bazel query //package:all --output=build` at the commit
// checked out.
absl::StatusOr<std::string> QueryBuild(CommandRunner &runner,
                                       const std::string &package) {
  return Capture(
      runner, {"bazel", "query", "--keep_going", "--output=build", "--color=no",
               "--curses=no", absl::StrCat("//", package, ":all")});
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

// The rules of the packages that had a build file at the parent, queried there.
// The commit checked out is `first` again on return.
absl::StatusOr<absl::flat_hash_map<std::string, std::string>> RulesAtParent(
    CommandRunner &runner, const std::string &first,
    const std::vector<std::string> &packages) {
  absl::flat_hash_map<std::string, std::string> before;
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
    ASSIGN_OR_RETURN(before[package], QueryBuild(runner, package));
  }
  RETURN_IF_ERROR(Detach(runner, first));
  return before;
}

// One hunk of `git diff -U0` of a BUILD file.
struct Hunk {
  int first = 0;  // the first line it covers in the new file; for a deletion,
                  // the line before the deleted ones
  int last = 0;   // the last line it covers in the new file
  bool deletion = false;  // lines were removed and none added
  bool code = false;      // a line added or removed is not blank or a comment
};

// The hunks of `git diff -U0`.
std::vector<Hunk> ParseHunks(std::string_view diff);

// The targets of a package that the first commit adds or changes, by name: the
// rules of every statement (macro call) that a hunk of the BUILD file touches
// and that made a rule new or different from the parent's. Rules whose text
// changed only through a .bzl a statement loads are not touched: the ruling is
// "BUILD statements add or change" (25.83 round 3, H1). `build_text` is the
// BUILD file at the first commit. Defined with the rule reader below.
std::vector<std::string> TouchedTargets(std::string_view before,
                                        std::string_view after,
                                        std::string_view build_text,
                                        const std::vector<Hunk> &hunks);

// What the build files of the packages that changed say in the first commit.
struct BuildChanges {
  std::vector<std::string> reasons;  // a rule that may not change there
  // The names of the targets each package's BUILD file adds or changes.
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> touched;
};

// What the build files of `packages` say in the first commit against its
// parent: a reason for each rule that may not change in a tests-only commit,
// and the targets they add or change. A package that does not load at the
// first commit is an error (no verdict): its rules are unknown.
// The commit checked out is the first commit, and is again on return.
absl::StatusOr<BuildChanges> BuildFileViolations(
    CommandRunner &runner, const std::string &first,
    const std::vector<std::string> &packages, bool want_touched) {
  BuildChanges changes;
  absl::flat_hash_map<std::string, std::string> after;
  for (const std::string &package : packages) {
    ASSIGN_OR_RETURN(after[package], QueryBuild(runner, package));
  }
  ASSIGN_OR_RETURN(auto before, RulesAtParent(runner, first, packages));
  for (const std::string &package : packages) {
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
    ASSIGN_OR_RETURN(
        std::string text,
        Capture(runner, {"git", "show", absl::StrCat(first, ":", path)}));
    for (std::string &name : TouchedTargets(before[package], after[package],
                                            text, ParseHunks(diff))) {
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
  if (result.exit_code == 3) {
    ASSIGN_OR_RETURN(answered,
                     OnlyTouchedPackagesFailed(runner, result.output, touched));
  }
  if (!answered) {
    return InternalErrorBuilder()
           << "`" << absl::StrJoin(argv, " ") << "` exit " << result.exit_code
           << ": " << result.output;
  }
  QueryResult found = {.partial = result.exit_code == 3};
  for (std::string_view line :
       absl::StrSplit(result.output, '\n', absl::SkipEmpty())) {
    line = absl::StripAsciiWhitespace(line);
    if (line.starts_with("//") || line.starts_with("@")) {
      found.targets.emplace_back(line);
    }
  }
  return found;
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
      BuildFileViolations(runner, report.first, changes.build_packages,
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

std::string_view Short(std::string_view commit) { return commit.substr(0, 12); }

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
  std::string_view rest = line;
  if (!absl::ConsumePrefix(&rest, "FAIL: ") &&
      !absl::ConsumePrefix(&rest, "ERROR: ")) {
    return {};
  }
  const size_t open = rest.find(" (");
  if (open == std::string_view::npos || !rest.ends_with(')')) return {};
  if (rest.substr(0, open).find_first_of(" /:") != std::string_view::npos) {
    return {};
  }
  return rest.substr(open + 2, rest.size() - open - 3);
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

struct Rule {
  std::string kind;
  std::string generator;
  std::string visibility;
  std::string body;  // without comments, which carry line numbers
  bool testonly = false;
  int line = 0;  // where its statement starts in the BUILD file; 0 if unknown
};

// The value of `  attribute = value,` in a rule's line, or empty.
std::string_view AttributeValue(std::string_view line,
                                std::string_view attribute) {
  line = absl::StripAsciiWhitespace(line);
  if (!absl::ConsumePrefix(&line, attribute)) return {};
  if (!absl::ConsumePrefix(&line, " = ")) return {};
  absl::ConsumeSuffix(&line, ",");
  return line;
}

std::string Unquoted(std::string_view value) {
  return std::string(absl::StripPrefix(absl::StripSuffix(value, "\""), "\""));
}

// Reads a rule line by line from `bazel query --output=build`.
class RuleReader {
 public:
  void Line(std::string_view line) {
    line = absl::StripAsciiWhitespace(line);
    // The location of the macro call shifts with every line added above it.
    if (line.starts_with("generator_location = ")) return;
    absl::StrAppend(&rule_.body, line, "\n");
    if (collecting_visibility_) {
      absl::StrAppend(&rule_.visibility, "\n", line);
      collecting_visibility_ = !line.starts_with("]");
      return;
    }
    if (std::string_view n = AttributeValue(line, "name"); !n.empty()) {
      name_ = Unquoted(n);
    }
    if (std::string_view g = AttributeValue(line, "generator_name");
        !g.empty()) {
      rule_.generator = Unquoted(g);
    }
    if (std::string_view v = AttributeValue(line, "testonly"); !v.empty()) {
      rule_.testonly = v == "True" || v == "1";
    }
    if (std::string_view v = AttributeValue(line, "visibility"); !v.empty()) {
      rule_.visibility = std::string(line);
      collecting_visibility_ = v == "[";
    }
  }

  void Begin(std::string_view kind, int line) {
    rule_ = Rule{.kind = std::string(kind), .line = line};
    name_.clear();
    collecting_visibility_ = false;
  }
  const std::string &name() const { return name_; }
  const Rule &rule() const { return rule_; }

 private:
  Rule rule_;
  std::string name_;
  bool collecting_visibility_ = false;
};

// The line of the BUILD file in a rule's first comment of `bazel query
// --output=build`, "# /abs/pkg/BUILD.bazel:12:5": the statement (a macro call,
// for a generated rule) that made it; 0 for any other comment. Text, because
// the location is not an attribute: only `generator_location` is, for a macro's
// rules and not for a direct call. `--output=location` prints the same
// location, but would cost another query per package for what the output
// compared here already holds (rule-authoritative-model: the model is
// Bazel's, read from its own output, not re-derived from the BUILD file).
int StatementLine(std::string_view comment) {
  if (!absl::ConsumePrefix(&comment, "# /") ||
      absl::StrContains(comment, ' ')) {
    return 0;
  }
  const std::vector<std::string_view> parts = absl::StrSplit(comment, ':');
  int line = 0;
  if (parts.size() < 3 || !parts[parts.size() - 3].ends_with(kBuildFile) ||
      !absl::SimpleAtoi(parts[parts.size() - 2], &line)) {
    return 0;
  }
  return line;
}

absl::btree_map<std::string, Rule> ParseRules(std::string_view output) {
  absl::btree_map<std::string, Rule> rules;
  RuleReader reader;
  bool inside = false;
  int statement_line = 0;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    line = absl::StripTrailingAsciiWhitespace(line);
    if (line.starts_with("#")) {
      if (const int at = StatementLine(line); at > 0) statement_line = at;
      continue;
    }
    if (line.empty()) continue;
    if (!inside) {
      inside = absl::ConsumeSuffix(&line, "(");
      if (inside) reader.Begin(line, std::exchange(statement_line, 0));
    } else if (line == ")") {
      rules[reader.name()] = reader.rule();
      inside = false;
    } else {
      reader.Line(line);
    }
  }
  return rules;
}

// Whether a rule may change in a tests-only commit: a test, a test_suite (it
// lists tests), testonly, or generated by a test (the files a test macro
// makes).
bool IsTestRule(const Rule &rule,
                const absl::btree_map<std::string, Rule> &known) {
  if (rule.kind.ends_with("_test") || rule.kind == "test_suite" ||
      rule.testonly) {
    return true;
  }
  const auto generator = known.find(rule.generator);
  return generator != known.end() && generator->second.kind.ends_with("_test");
}

// The lines of a rule body, with the srcs list on one line (`srcs = ["a",
// "b"],`) made into its opening line and one `srcs:"entry",` line per entry.
std::vector<std::string> BodyEntries(std::string_view body) {
  std::vector<std::string> entries;
  for (std::string_view line : absl::StrSplit(body, '\n')) {
    constexpr std::string_view kOpen = "srcs = [";
    if (!line.starts_with(kOpen) || !line.ends_with("],")) {
      entries.emplace_back(line);
      continue;
    }
    entries.emplace_back(kOpen);
    const std::string_view list =
        line.substr(kOpen.size(), line.size() - kOpen.size() - 2);
    if (list.empty()) continue;
    for (std::string_view entry : absl::StrSplit(list, ", ")) {
      entries.push_back(absl::StrCat("srcs:", entry, ","));
    }
  }
  return entries;
}

// Whether two rule bodies differ only in srcs entries that are test files (a
// glob of sources gains or loses a test file with the commit that adds or
// removes it).
bool OnlyTestFileEntriesDiffer(std::string_view before,
                               std::string_view after) {
  absl::btree_map<std::string_view, int> changes;
  const std::vector<std::string> old_entries = BodyEntries(before);
  const std::vector<std::string> new_entries = BodyEntries(after);
  for (const std::string &line : old_entries) --changes[line];
  for (const std::string &line : new_entries) ++changes[line];
  return absl::c_all_of(changes, [](const auto &change) {
    if (change.second == 0) return true;
    std::string_view entry = absl::StripSuffix(change.first, ",");
    return absl::ConsumePrefix(&entry, "srcs:") && entry.starts_with("\"") &&
           IsTestFile(absl::StrReplaceAll(
               absl::StripPrefix(Unquoted(entry), "//"), {{":", "/"}}));
  });
}

std::string_view ChangeOf(bool was, bool is) {
  if (!was) return "new";
  return is ? "changed" : "removed";
}

// Why a changed rule is not allowed in a tests-only commit, or empty: `was`
// and `is` are the rule before and after (null when it is new or removed).
std::string RuleViolation(const std::string &label, const Rule *was,
                          const Rule *is,
                          const absl::btree_map<std::string, Rule> &old_rules,
                          const absl::btree_map<std::string, Rule> &known) {
  const Rule &rule = is != nullptr ? *is : *was;
  const bool in_both = was != nullptr && is != nullptr;
  if (in_both && was->visibility != is->visibility) {
    return absl::StrCat(label, " changes visibility");
  }
  if (in_both && is->kind == "filegroup" && was->kind == is->kind &&
      OnlyTestFileEntriesDiffer(was->body, is->body)) {
    return "";
  }
  if (!IsTestRule(rule, known)) {
    return absl::StrCat(label, " (", rule.kind, ") is ",
                        ChangeOf(was != nullptr, is != nullptr),
                        " and is neither a test nor testonly");
  }
  if (in_both && !IsTestRule(*was, old_rules)) {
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
std::vector<Hunk> ParseHunks(std::string_view diff) {
  std::vector<Hunk> hunks;
  for (std::string_view line : absl::StrSplit(diff, '\n')) {
    if (absl::ConsumePrefix(&line, "@@ ")) {
      const size_t plus = line.find(" +");
      if (plus == std::string_view::npos) continue;
      line.remove_prefix(plus + 2);
      line = line.substr(0, line.find(' '));
      const std::vector<std::string_view> numbers = absl::StrSplit(line, ',');
      Hunk hunk;
      int count = 1;
      if (!absl::SimpleAtoi(numbers[0], &hunk.first) ||
          (numbers.size() > 1 && !absl::SimpleAtoi(numbers[1], &count))) {
        continue;
      }
      hunk.deletion = count == 0;
      hunk.last = hunk.first + std::max(count, 1) - 1;
      hunks.push_back(hunk);
    } else if (!hunks.empty() &&
               (line.starts_with("+") || line.starts_with("-"))) {
      hunks.back().code = hunks.back().code || IsCodeLine(line.substr(1));
    }
  }
  return hunks;
}

// The last line of the statement that starts at `start`. Bazel does not say
// where a statement ends and its syntax tree is not exposed, so the BUILD text
// is read, by buildifier's layout (the repository's BUILD files are formatted
// by it): a statement's lines are indented or are a closing `)`, so it ends
// before the next line that starts at column 0 with anything else (a comment,
// an assignment, the next call), or before the next statement's start in
// `starts`, and does not include the blank lines before that.
int StatementEnd(const std::vector<std::string_view> &lines,
                 const absl::btree_set<int> &starts, int start) {
  const auto next = starts.upper_bound(start);
  const int limit =
      next == starts.end() ? static_cast<int>(lines.size()) : *next - 1;
  int last = start;
  for (int at = start + 1; at <= limit; ++at) {
    const std::string_view text = lines[at - 1];
    if (text.empty() ||
        absl::ascii_isspace(static_cast<unsigned char>(text[0]))) {
      // Blank lines and indented ones: the latter belong to the statement.
      if (!absl::StripAsciiWhitespace(text).empty()) last = at;
    } else if (text[0] == ')') {
      last = at;
    } else {
      break;
    }
  }
  return last;
}

// Whether a hunk with code lies in the lines `first` to `last`. A deletion
// lies in them if lines on both sides of it do.
bool Touches(const std::vector<Hunk> &hunks, int first, int last) {
  return absl::c_any_of(hunks, [&](const Hunk &hunk) {
    if (!hunk.code) return false;
    if (hunk.deletion) return hunk.first >= first && hunk.first < last;
    return hunk.first <= last && hunk.last >= first;
  });
}

std::vector<std::string> TouchedTargets(std::string_view before,
                                        std::string_view after,
                                        std::string_view build_text,
                                        const std::vector<Hunk> &hunks) {
  const absl::btree_map<std::string, Rule> old_rules = ParseRules(before);
  const absl::btree_map<std::string, Rule> new_rules = ParseRules(after);
  const std::vector<std::string_view> lines = absl::StrSplit(build_text, '\n');
  absl::btree_set<int> starts;
  for (const auto &entry : new_rules) {
    if (entry.second.line > 0) starts.insert(entry.second.line);
  }
  absl::flat_hash_set<int> changed;
  for (const auto &[name, rule] : new_rules) {
    const auto was = old_rules.find(name);
    const bool same = was != old_rules.end() && was->second.body == rule.body;
    if (rule.line > 0 && !same &&
        Touches(hunks, rule.line, StatementEnd(lines, starts, rule.line))) {
      changed.insert(rule.line);
    }
  }
  std::vector<std::string> touched;
  for (const auto &[name, rule] : new_rules) {
    if (changed.contains(rule.line)) touched.push_back(name);
  }
  return touched;
}

}  // namespace

bool IsTestFile(std::string_view path) {
  return IsBuildFile(path) || IsTestSource(path) || IsStarlarkTest(path) ||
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

std::vector<std::string> BuildRuleViolations(std::string_view before,
                                             std::string_view after,
                                             std::string_view package) {
  const absl::btree_map<std::string, Rule> old_rules = ParseRules(before);
  const absl::btree_map<std::string, Rule> new_rules = ParseRules(after);
  absl::btree_map<std::string, Rule> known = old_rules;
  for (const auto &[name, rule] : new_rules) known[name] = rule;
  std::vector<std::string> violations;
  for (const auto &[name, rule] : known) {
    const auto was = old_rules.find(name);
    const auto is = new_rules.find(name);
    const bool in_both = was != old_rules.end() && is != new_rules.end();
    if (in_both && was->second.body == is->second.body) continue;
    const std::string label =
        package.empty() ? name : absl::StrCat("//", package, ":", name);
    if (std::string violation = RuleViolation(
            label, was != old_rules.end() ? &was->second : nullptr,
            is != new_rules.end() ? &is->second : nullptr, old_rules, known);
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
