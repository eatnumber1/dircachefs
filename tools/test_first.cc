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
      Capture(runner, {"git", "diff-tree", "--no-commit-id", "--name-status",
                       "-r", "--no-renames", "--root", commit}));
  return ParseChanges(text);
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
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.starts_with("//") && !line.starts_with("@")) continue;
    std::vector<std::string_view> words =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    if (words.size() > 2 && !absl::c_linear_search(skipped, words[0]) &&
        ((words[1] == "FAILED" && words[2] == "TO") ||
         (words[1] == "NO" && words[2] == "STATUS"))) {
      return true;
    }
  }
  return false;
}

absl::Status Detach(CommandRunner &runner, const std::string &commit) {
  return Capture(runner, {"git", "checkout", "-q", "--detach", commit})
      .status();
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
  Stage stage = {.commit = commit,
                 .outcome = outcome,
                 .failing = ParseFailures(result.output),
                 .passed = ParsePassed(result.output),
                 .failed = ParseFailedTargets(result.output),
                 .skipped = ParseIncompatible(result.output),
                 .errors = ErrorLines(result.output)};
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
  // The `*_test` rules the BUILD files add, but not the manual helpers that run
  // no test source of the slice. The test graph is main's, so it has no entry
  // for them.
  std::vector<AddedTest> added;
  // The checkout's top directory, set when the build failed: Bazel reports a
  // BUILD file's lines by its absolute path.
  std::string toplevel;
  // The names of the targets each package's BUILD file adds or changes.
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> touched;
  // The names of every statement of each package's BUILD file at the first
  // commit, touched or not.
  absl::flat_hash_map<std::string, absl::flat_hash_set<std::string>> statements;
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

// Records in `changes` the test targets of `after` that are new against
// `before`, and where Bazel reports an error in each.
absl::Status AddedTests(CommandRunner &runner, const std::string &buildozer,
                        std::span<const BuildRule> before,
                        std::span<const BuildRule> after,
                        std::string_view package,
                        const std::vector<std::string> &source_labels,
                        BuildChanges &changes) {
  for (const BuildRule &rule : after) {
    if (!rule.kind.ends_with("_test") ||
        absl::c_any_of(before, [&](const BuildRule &old) {
          return old.name == rule.name;
        })) {
      continue;
    }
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
    changes.added.push_back(std::move(added));
  }
  return absl::OkStatus();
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
      Capture(runner, {"git", "diff-tree", "-p", "-U0", "--no-commit-id",
                       "--no-renames", "--root", first, "--", path}));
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

// The double-quoted strings of a printed value: a string, a list or a select.
std::vector<std::string> QuotedStrings(std::string_view value) {
  std::vector<std::string> strings;
  std::vector<std::string_view> parts = absl::StrSplit(value, '"');
  for (size_t i = 1; i < parts.size(); i += 2) {
    strings.emplace_back(parts[i]);
  }
  return strings;
}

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

// The rules Bazel evaluates the BUILD file of `package` to, in the tree
// checked out, through the caller's command for Bazel (the gate admits a
// query without waiting: tools/agents/bazel_gate.py, LIGHT). An error Status
// is a package that does not load, or an output that cannot be read.
absl::StatusOr<std::vector<EvaluatedRule>> EvaluateBuildFile(
    CommandRunner &runner, const Options &options, std::string_view package) {
  std::vector<std::string> argv = options.bazel;
  argv.insert(argv.end(), {"query", "--output=build", "--noshow_progress",
                           absl::StrCat("kind(rule, //", package, ":*)")});
  ASSIGN_OR_RETURN(std::string output, Capture(runner, std::move(argv)));
  return ParseEvaluatedRules(output);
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
                    BuildChanges &changes) {
  then = UnnamedRules(std::move(then), was);
  now = UnnamedRules(std::move(now), is);
  absl::c_move(
      BuildRuleViolations(AsBuildRules(then), AsBuildRules(now), package),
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
absl::Status JudgeUnnamedCalls(
    CommandRunner &runner, const Options &options, const std::string &first,
    const std::vector<std::string> &evaluate,
    const absl::flat_hash_set<std::string> &at_parent,
    absl::flat_hash_map<std::string, PackageFile> &before,
    absl::flat_hash_map<std::string, PackageFile> &after, bool want_touched,
    const std::vector<std::string> &source_labels, BuildChanges &changes);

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
    absl::c_move(BuildRuleViolations(was.rules, is.rules, package),
                 std::back_inserter(changes.reasons));
    RETURN_IF_ERROR(AddedTests(runner, options.buildozer, was.rules, is.rules,
                               package, source_labels, changes));
    ASSIGN_OR_RETURN(bool evaluated, ReadBuildDiff(runner, first, package, was,
                                                   is, want_touched, changes));
    if (evaluated) evaluate.push_back(package);
    for (const BuildRule &rule : is.rules) {
      changes.statements[package].insert(rule.name);
    }
  }
  RETURN_IF_ERROR(JudgeUnnamedCalls(runner, options, first, evaluate, at_parent,
                                    before, after, want_touched, source_labels,
                                    changes));
  return changes;
}

absl::Status JudgeUnnamedCalls(
    CommandRunner &runner, const Options &options, const std::string &first,
    const std::vector<std::string> &evaluate,
    const absl::flat_hash_set<std::string> &at_parent,
    absl::flat_hash_map<std::string, PackageFile> &before,
    absl::flat_hash_map<std::string, PackageFile> &after, bool want_touched,
    const std::vector<std::string> &source_labels, BuildChanges &changes) {
  if (evaluate.empty()) return absl::OkStatus();
  // One query of each package at the first commit, and one at the parent of
  // each that had its BUILD file there.
  absl::flat_hash_map<std::string, std::vector<EvaluatedRule>> now;
  absl::flat_hash_map<std::string, std::vector<EvaluatedRule>> then;
  for (const std::string &package : evaluate) {
    ASSIGN_OR_RETURN(now[package], EvaluateBuildFile(runner, options, package));
  }
  if (absl::c_any_of(evaluate, [&](const std::string &package) {
        return at_parent.contains(package);
      })) {
    ASSIGN_OR_RETURN(std::string parent, ParentOf(runner, first));
    RETURN_IF_ERROR(Detach(runner, parent));
    for (const std::string &package : evaluate) {
      if (!at_parent.contains(package)) continue;
      ASSIGN_OR_RETURN(then[package],
                       EvaluateBuildFile(runner, options, package));
    }
    RETURN_IF_ERROR(Detach(runner, first));
  }
  for (const std::string &package : evaluate) {
    JudgeEvaluated(package, before[package], after[package],
                   std::move(then[package]), std::move(now[package]),
                   want_touched, source_labels, changes);
  }
  return absl::OkStatus();
}

struct Owners {
  std::vector<std::string> all;  // the tests that read any of the files
  std::vector<std::string> own;  // those whose own source is among them
  // New test targets main's graph lacks, that own a file of the slice.
  std::vector<std::string> added;
  std::vector<std::string> loading;  // packages that load a Starlark test file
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
std::optional<CaseSet> ChangedCasesOf(CommandRunner &runner,
                                      const std::string &first,
                                      const std::string &file,
                                      std::string &why) {
  bool python = file.ends_with(".py");
  std::optional<std::string> diff =
      Output(runner, {"git", "diff-tree", "-p", "-U0", "--no-commit-id",
                      "--no-renames", "--root", first, "--", file});
  std::optional<std::string> content =
      Output(runner, {"git", "show", absl::StrCat(first, ":", file)});
  if (!diff.has_value() || !content.has_value()) {
    why = absl::StrCat(diff.has_value() ? "git show" : "git diff-tree", " of ",
                       file, " failed");
    return std::nullopt;
  }
  std::vector<std::string_view> lines = absl::StrSplit(*content, '\n');
  std::vector<CaseRange> ranges =
      python ? UnittestRanges(lines) : GoogleTestRanges(lines);
  CaseSet cases;
  for (const auto &[from, to] : ChangedRanges(*diff, python)) {
    for (const CaseRange &range : ranges) {
      if (range.first <= to && from <= range.last) cases.insert(range.name);
    }
  }
  return cases;
}

// The cases the first commit adds or changes (those whose header, name or body
// the diff touches) in the test sources it changes; none if a diff or a file
// cannot be read, or the diff touches no case.
std::optional<CaseSet> ChangedCases(CommandRunner &runner,
                                    const Changes &changes,
                                    const std::string &first,
                                    std::string &why) {
  CaseSet cases;
  for (const std::string &file : changes.files) {
    if (!IsCaseSource(file) ||
        absl::c_linear_search(changes.starlark_files, file)) {
      continue;
    }
    std::optional<CaseSet> of_file = ChangedCasesOf(runner, first, file, why);
    if (!of_file.has_value()) return std::nullopt;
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

// What the first commit's cases and the passing own targets' runs say, read
// only when a passing own target needs it (JudgeFirst).
CaseEvidence GatherCases(CommandRunner &runner,
                         const std::optional<std::string> &testlogs,
                         const std::string &testlogs_why,
                         const Changes &changes, const Owners &owners,
                         const Report &report) {
  CaseEvidence evidence;
  std::vector<std::string> passed;
  for (const std::string &target : owners.own) {
    if (absl::c_linear_search(report.at_first.passed, target)) {
      passed.push_back(target);
    }
  }
  if (passed.empty()) return evidence;
  if (report.at_first.outcome != Outcome::kTestsFailed ||
      !changes.starlark_files.empty()) {
    evidence.unknown[""] =
        report.at_first.outcome != Outcome::kTestsFailed
            ? "the first run ended in a build failure, not failing tests"
            : "the slice changes a Starlark test file";
    return evidence;
  }
  if (!testlogs.has_value()) {
    evidence.unknown[""] = testlogs_why;
    return evidence;
  }
  std::string why;
  evidence.changed = ChangedCases(runner, changes, report.first, why);
  if (!evidence.changed.has_value()) {
    evidence.unknown[""] = why;
    return evidence;
  }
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
void RefuseCasesThatDidNotFail(const CaseSet &changed, const Stage &stage,
                               Report &report) {
  CaseSet failed;
  for (const std::string &name : stage.failing) {
    failed.insert(BaseCase(name));
  }
  for (const std::string &name : changed) {
    if (absl::c_any_of(failed, [&](const std::string &failed_name) {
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
    if (!absl::c_linear_search(stage.passed, target)) continue;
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
    RefuseCasesThatDidNotFail(*evidence.changed, stage, report);
  }
  return refused;
}

// What the first stage says against the slice.
void JudgeFirst(const Changes &changes, const Owners &owners,
                const BuildChanges &build, const CaseEvidence &evidence,
                Report &report) {
  const Stage &stage = report.at_first;
  if (stage.outcome == Outcome::kBuildFailed &&
      !NamesSomethingOf(stage.errors, changes.files,
                        SliceTargets(changes, owners, build),
                        AllSites(build))) {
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
  // A build failure naming the slice's test file is the accepted red; a run
  // that ended in failing tests must show each own owner failing (a Starlark
  // slice's targets are refused below).
  if (stage.outcome == Outcome::kTestsFailed &&
      changes.starlark_files.empty()) {
    RefuseTargetsThatDidNotFail(owners.own, stage, report);
  }
  // A Starlark test file is owned by every test of the packages that load it,
  // so a failure of one the slice did not add (it may fail already, or from
  // the file's change alone) proves nothing about the slice's tests.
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
  // Credit goes to a target, not a case, and only to one whose tests ran and
  // failed.
  if (!absl::c_any_of(stage.failed, [&](const std::string &label) {
        return AddedOrGeneratedBySlice(label, owners, build);
      })) {
    report.reasons.emplace_back(
        "no test the slice adds fails at the first commit (a test the "
        "statements of its BUILD files add or change must fail there)");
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
  std::vector<std::string> targets;
  for (const std::string &target : owners.all) {
    if (absl::c_linear_search(own, target)) targets.push_back(target);
  }
  return targets;
}

// The graphs of the tests at the first commit (main's, as the tool was given
// it) and at the last.
struct Graphs {
  const TestGraph &first;
  const TestGraph &last;
};

// A file the commits after the first change (the code), by its label: one
// they delete is read at the first commit, the rest at the last.
struct CodeFile {
  std::string path;
  std::string label;  // empty for a file in no package
  bool deleted = false;
  bool no_package = false;
};

// The files of the code; a file in no package has no label (`no_package`).
absl::StatusOr<std::vector<CodeFile>> FilesOfTheCode(CommandRunner &runner,
                                                     const Report &report) {
  ASSIGN_OR_RETURN(
      std::string text,
      Capture(runner, {"git", "diff", "--name-status", "--no-renames",
                       report.first, report.last}));
  ASSIGN_OR_RETURN(std::vector<Change> changed, ParseChanges(text));
  std::vector<CodeFile> files;
  for (const Change &change : changed) {
    bool deleted = change.status == 'D';
    absl::StatusOr<std::string> label =
        LabelOf(runner, deleted ? report.first : report.last, change.path);
    if (absl::IsInvalidArgument(label.status())) {
      files.push_back(
          {.path = change.path, .deleted = deleted, .no_package = true});
      continue;
    }
    if (!label.ok()) return label.status();
    files.push_back(
        {.path = change.path, .label = *std::move(label), .deleted = deleted});
  }
  return files;
}

// The labels of the `files` that are deleted, or of those that are not.
std::vector<std::string> LabelsOf(const std::vector<CodeFile> &files,
                                  bool deleted) {
  std::vector<std::string> labels;
  for (const CodeFile &file : files) {
    if (file.deleted == deleted && !file.no_package) {
      labels.push_back(file.label);
    }
  }
  return labels;
}

// The tests of the code at the last commit: from its graph, which has the
// tests and dependencies the code adds; for a deleted file, which that graph
// lacks, its readers at the first commit that the last still has.
absl::StatusOr<std::vector<std::string>> TestsOfTheCodeAtLast(
    CommandRunner &runner, const Graphs &graphs, const Report &report) {
  ASSIGN_OR_RETURN(std::vector<CodeFile> files, FilesOfTheCode(runner, report));
  std::vector<std::string> tests =
      graphs.last.TestsReading(LabelsOf(files, false));
  for (std::string &test : graphs.first.TestsReading(LabelsOf(files, true))) {
    // A test reads itself: it is still a test at the last commit.
    if (!graphs.last.TestsReading({test}).empty() &&
        !absl::c_linear_search(tests, test)) {
      tests.push_back(std::move(test));
    }
  }
  absl::c_sort(tests);
  return tests;
}

// Adds the tests of the code to the targets of the last commit: a change of
// the code must not break a test that reads it, though the slice's test files
// are not among that test's inputs. They run there only, once.
absl::Status AddTestsOfTheCode(CommandRunner &runner, const Graphs &graphs,
                               Report &report) {
  ASSIGN_OR_RETURN(std::vector<std::string> code,
                   TestsOfTheCodeAtLast(runner, graphs, report));
  for (std::string &test : code) {
    if (!absl::c_linear_search(report.targets, test)) {
      report.targets.push_back(std::move(test));
    }
  }
  absl::c_sort(report.targets);
  return absl::OkStatus();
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
  return red;
}

// Runs the tests at both commits of the slice, detached from the branch; the
// report is filled in as far as it got. The first runs the slice's own tests;
// the last runs every test that reads a file of the slice, test or code. A
// slice refused at the first commit is not tested at the last.
absl::Status RunStages(CommandRunner &runner, const Graphs &graphs,
                       const Options &options, const Changes &changes,
                       Report &report) {
  const TestGraph &graph = graphs.first;
  RETURN_IF_ERROR(Detach(runner, report.first));
  ASSIGN_OR_RETURN(
      BuildChanges build,
      BuildFileViolations(runner, graph, options, report.first,
                          changes.build_packages, changes.source_labels,
                          !changes.starlark_files.empty()));
  report.reasons = std::move(build.reasons);
  if (!report.reasons.empty()) return absl::OkStatus();
  ASSIGN_OR_RETURN(Owners owners, FindOwners(runner, graph, changes, build));
  report.targets = owners.all;
  if (report.targets.empty()) {
    report.reasons.emplace_back(
        "no test target owns the test files of the first commit");
    return absl::OkStatus();
  }
  std::vector<std::string> own = OwnTargets(changes, owners, build);
  // The cases an own target ran are read from its test.xml: the old ones go.
  std::string testlogs_why = "the slice changes a Starlark test file";
  std::optional<std::string> testlogs =
      changes.starlark_files.empty()
          ? ClearTestXml(runner, options, own, testlogs_why)
          : std::nullopt;
  std::vector<std::string> red = RedTargets(graph, changes, owners, build, own);
  if (red.empty()) {
    report.reasons.emplace_back(
        "no test target holds a case or a test the first commit adds or "
        "changes, and no test lists a file it changes itself (a macro, a "
        "helper or a file its tests reach only through others): add a test, "
        "a No-behaviour-change trailer, or name the failing test with "
        "Fixes-test:");
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(report.at_first, Test(runner, report.first, options, red));
  if (report.at_first.outcome == Outcome::kBuildFailed) {
    ASSIGN_OR_RETURN(build.toplevel,
                     Capture(runner, {"git", "rev-parse", "--show-toplevel"}));
  }
  if (DropSkippedOwners(changes, build, owners, report)) {
    return absl::OkStatus();
  }
  JudgeFirst(
      changes, owners, build,
      GatherCases(runner, testlogs, testlogs_why, changes, owners, report),
      report);
  if (report.at_first.errors.size() > kErrorsQuoted) {
    report.at_first.errors.resize(kErrorsQuoted);
  }
  if (!report.reasons.empty()) return absl::OkStatus();
  RETURN_IF_ERROR(AddTestsOfTheCode(runner, graphs, report));
  RETURN_IF_ERROR(Detach(runner, report.last));
  ASSIGN_OR_RETURN(report.at_last,
                   Test(runner, report.last, options, report.targets));
  if (report.at_last.outcome != Outcome::kPassed) {
    report.reasons.emplace_back(
        "the tests still fail at the last commit (they must pass there)");
  }
  // A skip never counts as a pass for a test that ran at the first commit: it
  // may have turned incompatible inside the slice. One that first runs here (a
  // reader that is not the slice's own, or a test of the code) is dropped, as
  // a skip at the first commit drops it (DropSkippedOwners).
  for (const std::string &target : report.at_last.skipped) {
    if (!absl::c_linear_search(red, target)) continue;
    report.reasons.push_back(absl::StrCat(
        target,
        " was skipped as incompatible with the configuration at the last "
        "commit, so it was not shown to pass there (run it under its "
        "config)"));
  }
  return absl::OkStatus();
}

// The files every target of the build may read, in the root: a change of one
// can change any test.
constexpr std::array<std::string_view, 4> kGlobalBuildInputs = {
    "MODULE.bazel", "MODULE.bazel.lock", ".bazelrc", ".bazelversion"};

// Every test of the repository: Bazel's `//...` leaves out the tests tagged
// manual, and the one test the history gate's tree checks leave out too, the
// PyPI lock check (tools/history_gate.sh, TREE_CHECKS), which moves with PyPI.
// `--` first, so that the exclusion is no flag.
std::vector<std::string> EveryTest() {
  return {"--", "//...", "-//tools/embeddings:requirements.test"};
}

// Whether `file` is one every test may read: one in the root that configures
// the build, or one in no Bazel package.
bool IsGlobalInput(const CodeFile &file) {
  return file.no_package ||
         absl::c_linear_search(kGlobalBuildInputs, file.path);
}

// Whether the commit changes a file that every test may read.
bool ChangesAGlobalInput(const std::vector<CodeFile> &files) {
  return absl::c_any_of(files, IsGlobalInput);
}

// Whether a global input is all the commit changes (a .bzl file no BUILD file
// loads is one too, `unloaded_starlark`: only MODULE.bazel can use it; one a
// BUILD file loads is not, its loaders' tests are known). Then any test is
// affected, and a named test need read nothing in particular.
bool ChangesOnlyGlobalInputs(const std::vector<CodeFile> &files,
                             bool unloaded_starlark) {
  return absl::c_all_of(files, [&](const CodeFile &file) {
    return IsGlobalInput(file) ||
           (unloaded_starlark && file.path.ends_with(".bzl"));
  });
}

// The packages whose tests the commit's build files can change, or that every
// test may be affected: those of the BUILD files it changes; for a BUILD file
// it deletes, the nearest package above, which now holds its files (none above:
// they are in no package); and those that load a .bzl file it changes, directly
// or through other .bzl files (found at the commit checked out), a .bzl file
// that no BUILD file loads being one only MODULE.bazel can use.
struct ChangedPackages {
  std::vector<std::string> packages;
  bool every_test = false;
};

// Records the package that now holds the files of the BUILD file `path` the
// commit deletes.
absl::Status AddPackageAbove(CommandRunner &runner, const std::string &last,
                             const std::string &path,
                             ChangedPackages &changed) {
  absl::StatusOr<std::string> above = LabelOf(runner, last, path);
  if (absl::IsInvalidArgument(above.status())) {
    changed.every_test = true;
    return absl::OkStatus();
  }
  if (!above.ok()) return above.status();
  changed.packages.push_back(above->substr(2, above->find(':') - 2));
  return absl::OkStatus();
}

absl::StatusOr<ChangedPackages> FindChangedPackages(
    CommandRunner &runner, const std::string &last,
    const std::vector<CodeFile> &files) {
  ChangedPackages changed;
  std::vector<std::string> starlark;
  for (const CodeFile &file : files) {
    if (file.deleted && IsBuildFile(file.path)) {
      RETURN_IF_ERROR(AddPackageAbove(runner, last, file.path, changed));
    }
    if (file.deleted) continue;
    if (IsBuildFile(file.path)) {
      changed.packages.push_back(PackageOfBuildFile(file.path));
    }
    if (file.path.ends_with(".bzl")) starlark.push_back(file.path);
  }
  if (starlark.empty()) return changed;
  ASSIGN_OR_RETURN(std::vector<std::string> loading,
                   LoadingPackages(runner, starlark));
  if (loading.empty()) changed.every_test = true;
  changed.packages.insert(changed.packages.end(), loading.begin(),
                          loading.end());
  return changed;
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

// A named test is refused before any run when the commit is no cause of its
// failure: it is the commit's own test (its sources, or a data or golden file
// it lists, change in the commit, which could edit it to pass: its own cases
// must fail at the parent, as any commit's, and need no name), or it is not
// among `affected`, the tests that read what the commit changes
// (`any_test_affected`: the commit changes nothing but files every test reads).
void RefuseNamesTheCommitDoesNotFix(const TestGraph &last,
                                    const Options &options,
                                    const Changes &changes,
                                    const std::vector<std::string> &affected,
                                    bool any_test_affected, Report &report) {
  // Its sources, or any data or golden file it lists, change in the commit.
  std::vector<std::string> own = last.TestsWithSource(changes.source_labels);
  AddTargets(own, last.TestsListing(changes.labels));
  for (const std::string &name : options.fixes_test) {
    if (absl::c_linear_search(own, name)) {
      report.reasons.push_back(absl::StrCat(
          name,
          " names a test whose own sources the commit changes: it is the "
          "commit's own test; it needs no Fixes-test"));
    } else if (!any_test_affected && !absl::c_linear_search(affected, name)) {
      report.reasons.push_back(absl::StrCat(
          name,
          " reads none of the files the commit changes, so the change cannot "
          "be what fixes it (Fixes-test: names a test the change affects)"));
    }
  }
}

// The red stage of a `Fixes-test:` commit (Options::fixes_test), the only one a
// green-only commit may have: the named tests run alone at the first commit,
// and each must fail there. Leaves the reasons in `report`.
absl::Status RunFixesRed(CommandRunner &runner, const Options &options,
                         Report &report) {
  RETURN_IF_ERROR(Detach(runner, report.first));
  ASSIGN_OR_RETURN(report.at_first,
                   Test(runner, report.first, options, options.fixes_test));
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
  return absl::OkStatus();
}

// What the green stage runs: `targets`, or every test; each named test too, so
// that a manual test `//...` leaves out, or a skipped one, is not credited
// without a pass.
std::vector<std::string> GreenRun(const Options &options,
                                  std::vector<std::string> targets,
                                  bool every_test) {
  if (every_test) targets = EveryTest();
  for (const std::string &name : options.fixes_test) {
    if (!absl::c_linear_search(targets, name)) targets.push_back(name);
  }
  return targets;
}

// A named test must pass at the last commit: a skip or a missing verdict is
// no pass.
void RequireNamesPassed(const Options &options, Report &report) {
  for (const std::string &name : options.fixes_test) {
    if (absl::c_linear_search(report.at_last.passed, name)) continue;
    report.reasons.push_back(absl::StrCat(
        name,
        " did not pass at the last commit (Fixes-test: names it; it must "
        "pass there, not be skipped, fail or not run)"));
  }
}

// The one stage of a commit that changes no behaviour (Options::green_only),
// run at the last commit: every test that reads a test file it changes, every
// test that reads the code it changes, the tests of the packages whose BUILD
// files or macros it changes and those that reach their rules, and, if it
// changes a file every test may read (a .bzl file no BUILD file loads
// included), every test, once, through the last commit's graph, which has the
// tests and dependencies it adds. With `fixes_test` the named tests run alone
// at the first commit first, and run here too. Nothing else runs at the first
// commit, and no fallback; no test may fail.
absl::Status RunGreenStage(CommandRunner &runner, const Graphs &graphs,
                           const Options &options, const Changes &changes,
                           Report &report) {
  RefuseNamesOfNoTest(graphs.first, options, report);
  if (!report.reasons.empty()) return absl::OkStatus();
  RETURN_IF_ERROR(Detach(runner, report.last));
  ASSIGN_OR_RETURN(Owners owners,
                   FindOwners(runner, graphs.last, changes, BuildChanges{}));
  report.targets = std::move(owners.all);
  RETURN_IF_ERROR(AddTestsOfTheCode(runner, graphs, report));
  ASSIGN_OR_RETURN(std::vector<CodeFile> files, FilesOfTheCode(runner, report));
  ASSIGN_OR_RETURN(ChangedPackages changed,
                   FindChangedPackages(runner, report.last, files));
  AddTargets(report.targets, graphs.last.TestsOfPackages(changed.packages));
  AddTargets(report.targets,
             graphs.last.TestsReachingPackages(changed.packages));
  bool every_test = changed.every_test || ChangesAGlobalInput(files);
  RefuseNamesTheCommitDoesNotFix(
      graphs.last, options, changes, report.targets,
      every_test && ChangesOnlyGlobalInputs(files, changed.every_test), report);
  if (!report.reasons.empty()) return absl::OkStatus();
  if (!options.fixes_test.empty()) {
    RETURN_IF_ERROR(RunFixesRed(runner, options, report));
    if (!report.reasons.empty()) return absl::OkStatus();
    RETURN_IF_ERROR(Detach(runner, report.last));
  }
  std::vector<std::string> run = GreenRun(options, report.targets, every_test);
  if (every_test) report.targets = {"//..."};
  AddTargets(report.targets, options.fixes_test);
  if (run.empty()) return absl::OkStatus();
  ASSIGN_OR_RETURN(report.at_last, Test(runner, report.last, options, run));
  if (report.at_last.outcome != Outcome::kPassed) {
    report.reasons.emplace_back(
        "the tests fail at the last commit (they must pass there)");
  }
  RequireNamesPassed(options, report);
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
absl::Status AddChange(CommandRunner &runner, const Change &change,
                       Changes &changes, Report &report) {
  const bool starlark = change.path.ends_with(".bzl");
  if (!IsTestFile(change.path)) {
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

// What the first commit touches: a reason in `report` for each file that is
// neither a test file nor evidence (IsEvidence), or for no file at all, and the
// test files a target can own.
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

absl::StatusOr<std::vector<std::string>> NonTestFiles(
    CommandRunner &runner, const std::string &commit) {
  ASSIGN_OR_RETURN(std::vector<Change> changed, ChangedFiles(runner, commit));
  std::vector<std::string> files;
  for (const Change &change : changed) {
    if (IsTestFile(change.path)) continue;
    ASSIGN_OR_RETURN(bool evidence, IsEvidence(runner, commit, change));
    if (!evidence) files.push_back(change.path);
  }
  return files;
}

namespace {

// What the commits of the check touch, or none when `report` carries the
// reasons the first commit is refused. A green-only commit is classified whole,
// at the last commit: its test files find the tests that read them, and the
// code that is no test file is no refusal.
absl::StatusOr<std::optional<Changes>> ClassifyForCheck(CommandRunner &runner,
                                                        const Options &options,
                                                        Report &report) {
  if (options.green_only) {
    Report whole = {.first = report.last};
    return ClassifyFirstCommit(runner, whole);
  }
  ASSIGN_OR_RETURN(Changes changes, ClassifyFirstCommit(runner, report));
  if (!report.reasons.empty()) return std::nullopt;
  if (changes.labels.empty() && changes.starlark_files.empty()) {
    report.reasons.emplace_back(
        "the first commit changes no test file (only build files, deletions "
        "or evidence)");
    return std::nullopt;
  }
  return changes;
}

}  // namespace

absl::StatusOr<Report> Check(CommandRunner &runner, const Options &options) {
  // Nothing to default to: the plain `bazel` that an empty command would mean
  // is the ungated client (docs/rules/process/parallelism-and-budget.md), and
  // an empty argv would run `test` itself as the program.
  if (options.bazel.empty()) {
    return InvalidArgumentErrorBuilder()
           << "no command to run Bazel (Options::bazel is empty)";
  }
  if (!options.fixes_test.empty() && !options.green_only) {
    return InvalidArgumentErrorBuilder()
           << "Options::fixes_test needs green_only: only a commit judged "
              "alone has its red stage named";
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
  std::optional<TestGraph> last_graph;
  if (!options.last_test_graph.empty() || !options.last_test_list.empty()) {
    ASSIGN_OR_RETURN(last_graph, TestGraph::Parse(options.last_test_graph,
                                                  options.last_test_list));
  }
  ASSIGN_OR_RETURN(std::string branch, CurrentBranch(runner));
  Graphs graphs = {.first = graph, .last = last_graph ? *last_graph : graph};
  absl::Status ran =
      options.green_only
          ? RunGreenStage(runner, graphs, options, *changes, report)
          : RunStages(runner, graphs, options, *changes, report);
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
