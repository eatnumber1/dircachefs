// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files handed to the tree checks are the files git tracks: the declared
// lists (tools/tree_files.bzl) against `git ls-files` of the real checkout, so
// a package missing from them or an untracked file in a glob fails. modules/ is
// left out: each module there is a Bazel module of its own. The one
// check that asks git: `external` and local. The lists are the variables
// BUILD_FILES, CPP_FILES, GUEST_FILES (test/qemu/guest), PROTO_FILES,
// QUERY_FILES (tools/style_matchers/*.query), RULE_FILES and DOC_FILES; and
// ALL_FILES_MANIFEST (every name) and CONTENT_FILES_MANIFEST (the files of
// the CONTENT_PATTERNS kinds, as opposed to LEFT_OUT_PATTERNS: basename
// endings `*.md` and exact names).
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::string_view kRulesDirectory = "docs/rules/";
constexpr std::string_view kGuestDirectory = "test/qemu/guest/";
constexpr std::string_view kMatcherDirectory = "tools/style_matchers/";
// Directories that hold Bazel modules of their own.
constexpr std::string_view kModuleDirectories[] = {"modules/",
                                                   "test/non_root_module/"};
constexpr std::string_view kFormatIgnore = ".clang-format-ignore";

std::string Env(std::string_view name) { return RequiredVariable(name); }

// The paths in the environment variable `name`, without a leading `./`.
absl::btree_set<std::string> Declared(std::string_view name) {
  absl::btree_set<std::string> paths;
  for (std::string_view path :
       absl::StrSplit(Env(name), absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    absl::ConsumePrefix(&path, "./");
    paths.emplace(path);
  }
  return paths;
}

// The paths the manifest file named by the environment variable `name` lists,
// one per line.
absl::btree_set<std::string> DeclaredInFile(std::string_view name) {
  absl::StatusOr<std::string> manifest = ReadFileToString(Env(name));
  EXPECT_THAT(manifest, absl_testing::IsOk());
  absl::btree_set<std::string> paths;
  for (std::string_view line :
       absl::StrSplit(manifest.value_or(""), '\n', absl::SkipEmpty())) {
    paths.emplace(line);
  }
  return paths;
}

// Whether the basename of `path` is one of the space-separated `patterns`: an
// ending (`*.md`) or an exact name (`init`).
bool MatchesKind(std::string_view path,
                 const std::vector<std::string> &patterns) {
  size_t slash = path.rfind('/');
  std::string_view name =
      slash == std::string_view::npos ? path : path.substr(slash + 1);
  for (std::string_view pattern : patterns) {
    if (absl::ConsumePrefix(&pattern, "*") ? absl::EndsWith(name, pattern)
                                           : name == pattern) {
      return true;
    }
  }
  return false;
}

std::vector<std::string> Patterns(std::string_view variable) {
  return absl::StrSplit(Env(variable), absl::ByAnyChar(" \n"),
                        absl::SkipEmpty());
}

bool IsBuildFile(std::string_view path) {
  return path == "BUILD.bazel" || absl::EndsWith(path, "/BUILD.bazel") ||
         path == "BUILD" || absl::EndsWith(path, "/BUILD");
}

bool IsCppFile(std::string_view path) {
  return absl::EndsWith(path, ".cc") || absl::EndsWith(path, ".h") ||
         absl::EndsWith(path, ".c");
}

// A matcher's query file: *.query directly in tools/style_matchers.
bool IsQueryFile(std::string_view path) {
  return absl::ConsumePrefix(&path, kMatcherDirectory) &&
         absl::EndsWith(path, ".query") && !absl::StrContains(path, '/');
}

bool IsFormatIgnoreFile(std::string_view path) {
  return path == kFormatIgnore ||
         absl::EndsWith(path, absl::StrCat("/", kFormatIgnore));
}

bool IsProtoFile(std::string_view path) {
  return absl::EndsWith(path, ".proto");
}

// How to fix a difference in one declared list: the way to add a tracked
// file the list lacks, and the way to drop a declared file that is not
// tracked. Each list is declared by its own target or env line.
struct Fix {
  std::string_view added;
  std::string_view removed;
};

// BUILD_FILES and CPP_FILES: the packages' tree_files() calls, listed in
// TREE_PACKAGES (tools/tree_files.bzl).
constexpr Fix kPackageFix = {
    .added =
        "add its package to TREE_PACKAGES and call tree_files() in its "
        "BUILD file (tools/tree_files.bzl)",
    .removed = "git add the file, or delete it (tools/tree_files.bzl)"};
// ALL_FILES_MANIFEST: the names of every file of a kind in CONTENT_FILES or
// LEFT_OUT_FILES (tools/tree_files.bzl), and CONTENT_FILES_MANIFEST the files
// of the first. A file of another kind is tracked and not declared.
constexpr Fix kAllFix = {
    .added =
        "add its kind to CONTENT_FILES (a check opens it) or LEFT_OUT_FILES "
        "(none does) in tools/tree_files.bzl, or do not track it; or add its "
        "package to TREE_PACKAGES",
    .removed = "git add the file, or delete it (tools/tree_files.bzl)"};
// PROTO_FILES: the env of //tools:tree_files_test in tools/BUILD.bazel, which
// names none, and its data.
constexpr Fix kProtoFix = {
    .added =
        "add the .proto to the data of //tools:tree_files_test and to "
        "PROTO_FILES in tools/BUILD.bazel (rootpaths for a list)",
    .removed =
        "git add the file, or delete it and its label in the data and "
        "PROTO_FILES of //tools:tree_files_test (tools/BUILD.bazel)"};
// DOC_FILES: docs_for_totw in BUILD.bazel, and .claude/settings.json. The
// wanted list is Tracked(documents), a subset of the declared list, so no
// tracked file is missing from it and `added` never prints.
constexpr Fix kDocFix = {
    .added = "",
    .removed =
        "git add the file, or remove its label from docs_for_totw in "
        "BUILD.bazel or from DOC_FILES in tools/BUILD.bazel"};
// GUEST_FILES: tree_guest in test/qemu/BUILD.bazel globs guest/**. A tracked
// file it misses is in the index but not in the tree, or below a BUILD file
// that ends the glob's package.
constexpr Fix kGuestFix = {
    .added =
        "tree_guest's glob in test/qemu/BUILD.bazel missed it: restore "
        "the file or git rm it, or remove the BUILD file below "
        "test/qemu/guest/ that stops the glob",
    .removed =
        "git add the file, or delete it (tree_guest in "
        "test/qemu/BUILD.bazel globs guest/**)"};
// RULE_FILES: rule_files in BUILD.bazel globs docs/rules/**, as GUEST does.
constexpr Fix kRuleFix = {
    .added =
        "rule_files' glob in BUILD.bazel missed it: restore the file or "
        "git rm it, or remove the BUILD file below docs/rules/ that stops "
        "the glob",
    .removed =
        "git add the file, or delete it (rule_files in BUILD.bazel "
        "globs docs/rules/**)"};
// QUERY_FILES: matchers in tools/style_matchers/BUILD.bazel globs *.query,
// which does not recurse.
constexpr Fix kQueryFix = {
    .added =
        "matchers' glob in tools/style_matchers/BUILD.bazel missed it: "
        "restore the file or git rm it",
    .removed =
        "git add the file, or delete it (matchers in "
        "tools/style_matchers/BUILD.bazel globs *.query)"};

// The differences between a declared list and the tracked files it should
// equal, one line each.
std::vector<std::string> Differences(
    const absl::btree_set<std::string> &declared,
    const absl::btree_set<std::string> &wanted, const Fix &fix) {
  std::vector<std::string> found;
  for (const std::string &path : wanted) {
    if (!declared.contains(path)) {
      found.push_back(
          absl::StrCat(path, ": tracked and not declared; fix: ", fix.added));
    }
  }
  for (const std::string &path : declared) {
    if (!wanted.contains(path)) {
      found.push_back(
          absl::StrCat(path, ": declared and not tracked; fix: ", fix.removed));
    }
  }
  return found;
}

// Each list kind's fix clauses, spelled out: a rewording of one of the
// constants fails here.

TEST(DifferencesFixTest, PackageFixIsSpelledOut) {
  EXPECT_THAT(
      Differences({"a"}, {"a", "b"}, kPackageFix),
      ElementsAre("b: tracked and not declared; fix: "
                  "add its package to TREE_PACKAGES and call tree_files() in "
                  "its BUILD file (tools/tree_files.bzl)"));
  EXPECT_THAT(
      Differences({"a", "b"}, {"a"}, kPackageFix),
      ElementsAre("b: declared and not tracked; fix: "
                  "git add the file, or delete it (tools/tree_files.bzl)"));
}

TEST(DifferencesFixTest, ProtoFixIsSpelledOut) {
  EXPECT_THAT(
      Differences({"a"}, {"a", "b"}, kProtoFix),
      ElementsAre(
          "b: tracked and not declared; fix: "
          "add the .proto to the data of //tools:tree_files_test and to "
          "PROTO_FILES in tools/BUILD.bazel (rootpaths for a list)"));
  EXPECT_THAT(
      Differences({"a", "b"}, {"a"}, kProtoFix),
      ElementsAre(
          "b: declared and not tracked; fix: "
          "git add the file, or delete it and its label in the data and "
          "PROTO_FILES of //tools:tree_files_test (tools/BUILD.bazel)"));
}

TEST(DifferencesFixTest, GuestFixIsSpelledOut) {
  EXPECT_THAT(
      Differences({"a"}, {"a", "b"}, kGuestFix),
      ElementsAre("b: tracked and not declared; fix: "
                  "tree_guest's glob in test/qemu/BUILD.bazel missed it: "
                  "restore the file or git rm it, or remove the BUILD file "
                  "below test/qemu/guest/ that stops the glob"));
  EXPECT_THAT(Differences({"a", "b"}, {"a"}, kGuestFix),
              ElementsAre("b: declared and not tracked; fix: "
                          "git add the file, or delete it (tree_guest in "
                          "test/qemu/BUILD.bazel globs guest/**)"));
}

TEST(DifferencesFixTest, RuleFixIsSpelledOut) {
  EXPECT_THAT(Differences({"a"}, {"a", "b"}, kRuleFix),
              ElementsAre("b: tracked and not declared; fix: "
                          "rule_files' glob in BUILD.bazel missed it: restore "
                          "the file or git rm it, or remove the BUILD file "
                          "below docs/rules/ that stops the glob"));
  EXPECT_THAT(Differences({"a", "b"}, {"a"}, kRuleFix),
              ElementsAre("b: declared and not tracked; fix: "
                          "git add the file, or delete it (rule_files in "
                          "BUILD.bazel globs docs/rules/**)"));
}

TEST(DifferencesFixTest, QueryFixIsSpelledOut) {
  EXPECT_THAT(Differences({"a"}, {"a", "b"}, kQueryFix),
              ElementsAre("b: tracked and not declared; fix: "
                          "matchers' glob in tools/style_matchers/BUILD.bazel "
                          "missed it: restore the file or git rm it"));
  EXPECT_THAT(Differences({"a", "b"}, {"a"}, kQueryFix),
              ElementsAre("b: declared and not tracked; fix: "
                          "git add the file, or delete it (matchers in "
                          "tools/style_matchers/BUILD.bazel globs *.query)"));
}

TEST(DifferencesFixTest, DocFixIsSpelledOut) {
  EXPECT_THAT(Differences({"a", "b"}, {"a"}, kDocFix),
              ElementsAre("b: declared and not tracked; fix: "
                          "git add the file, or remove its label from "
                          "docs_for_totw in BUILD.bazel or from DOC_FILES in "
                          "tools/BUILD.bazel"));
}

// Whether `path` may be a capture that nobody has read yet: what the notes'
// directory holds besides notes and scripts (NOTES in tools/tree_files.bzl).
bool IsCapture(std::string_view path) {
  return absl::StartsWith(path, "docs/plan/notes/") &&
         !absl::EndsWith(path, ".md") && !absl::EndsWith(path, ".py");
}

// What git tracks and what the packages declare, read once for all the cases:
// some 8,000 names each, and a git for each case took minutes on a loaded
// machine.
struct Lists {
  std::vector<std::string> content_patterns;
  std::vector<std::string> left_out_patterns;
  absl::btree_set<std::string> all_declared;
  absl::btree_set<std::string> content_declared;
  absl::StatusOr<ProgramRun> git;
  absl::btree_set<std::string> tracked;
};

// The paths that `git ls-files` printed, but those of the modules of their own
// (.bazelignore): they are in none of this module's packages.
absl::btree_set<std::string> TrackedPaths(std::string_view output) {
  absl::btree_set<std::string> paths;
  for (std::string_view path :
       absl::StrSplit(output, '\n', absl::SkipEmpty())) {
    if (absl::c_none_of(kModuleDirectories, [&](std::string_view directory) {
          return absl::StartsWith(path, directory);
        })) {
      paths.emplace(path);
    }
  }
  return paths;
}

// Asks git in the checkout, where the process stays.
absl::StatusOr<ProgramRun> AskGit() {
  ASSIGN_OR_RETURN(std::string module, syscalls::realpath(Env("MODULE_BAZEL")));
  RETURN_IF_ERROR(syscalls::chdir(module.substr(0, module.rfind('/'))));
  std::vector<std::string> argv = {"git", "ls-files"};
  return RunProgram("/usr/bin/git", argv, Capture::kStdout);
}

Lists ReadLists() {
  // In this order: the manifests are runfiles, read before AskGit leaves
  // their directory.
  Lists lists = {
      .content_patterns = Patterns("CONTENT_PATTERNS"),
      .left_out_patterns = Patterns("LEFT_OUT_PATTERNS"),
      .all_declared = DeclaredInFile("ALL_FILES_MANIFEST"),
      .content_declared = DeclaredInFile("CONTENT_FILES_MANIFEST"),
      .git = AskGit(),
      .tracked = {},
  };
  if (lists.git.ok()) lists.tracked = TrackedPaths(lists.git->output);
  return lists;
}

const Lists &TheLists() {
  static const absl::NoDestructor<Lists> kLists(ReadLists());
  return *kLists;
}

class TreeFilesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(TheLists().git, absl_testing::IsOk());
    ASSERT_EQ(TheLists().git->wait_status, 0);
  }

  // The tracked files that satisfy `wanted`.
  template <typename Predicate>
  absl::btree_set<std::string> Tracked(Predicate wanted) const {
    absl::btree_set<std::string> chosen;
    for (const std::string &path : TheLists().tracked) {
      if (wanted(path)) chosen.insert(path);
    }
    return chosen;
  }
};

TEST(TrackedPathsTest, AModuleOfItsOwnIsLeftOut) {
  EXPECT_THAT(TrackedPaths("modules/example/BUILD.bazel\nmodules/README.md\n"
                           "modules.cc\ntools/modules/a.cc\n"
                           "test/non_root_module/MODULE.bazel\n"),
              ElementsAre("modules.cc", "tools/modules/a.cc"));
}

TEST(DifferencesTest, EqualListsReportNothing) {
  EXPECT_THAT(Differences({"a", "b"}, {"b", "a"}, kPackageFix), IsEmpty());
  EXPECT_THAT(Differences({}, {}, kPackageFix), IsEmpty());
}

TEST(DifferencesTest, ATrackedFileThatIsNotDeclaredIsReported) {
  EXPECT_THAT(
      Differences({"a"}, {"a", "b"}, kPackageFix),
      ElementsAre("b: tracked and not declared; fix: add its package to "
                  "TREE_PACKAGES and call tree_files() in its BUILD file "
                  "(tools/tree_files.bzl)"));
}

TEST(DifferencesTest, ADeclaredFileThatIsNotTrackedIsReported) {
  EXPECT_THAT(
      Differences({"a", "b"}, {"a"}, kPackageFix),
      ElementsAre(
          "b: declared and not tracked; fix: git add the file, or delete "
          "it (tools/tree_files.bzl)"));
}

TEST(DifferencesTest, BothKindsAreReportedAndOrderAndRepeatsDoNotMatter) {
  std::vector<std::string> declared_in_order = {"c", "x", "c", "a"};
  std::vector<std::string> tracked_in_order = {"y", "a", "c", "y"};
  EXPECT_THAT(
      Differences({declared_in_order.begin(), declared_in_order.end()},
                  {tracked_in_order.begin(), tracked_in_order.end()},
                  kPackageFix),
      ElementsAre(
          "y: tracked and not declared; fix: add its package to "
          "TREE_PACKAGES and call tree_files() in its BUILD file "
          "(tools/tree_files.bzl)",
          "x: declared and not tracked; fix: git add the file, or delete "
          "it (tools/tree_files.bzl)"));
}

// Bazel's //... leaves out what TrackedPaths does. ReadLists went to the
// checkout.
TEST_F(TreeFilesTest, BazelIgnoresTheModulesOfTheirOwn) {
  absl::StatusOr<std::string> ignored = ReadFileToString(".bazelignore");
  ASSERT_THAT(ignored, absl_testing::IsOk());
  std::vector<std::string> lines = absl::StrSplit(*ignored, '\n');
  for (std::string_view directory : kModuleDirectories) {
    EXPECT_THAT(lines, Contains(absl::StripSuffix(directory, "/")));
  }
}

TEST_F(TreeFilesTest, EveryBuildFileIsDeclared) {
  // A new package: add it to TREE_PACKAGES (tools/tree_files.bzl) and call
  // tree_files() in its BUILD file.
  EXPECT_THAT(
      Differences(Declared("BUILD_FILES"), Tracked(IsBuildFile), kPackageFix),
      IsEmpty());
}

// The files //tools:repo_shape_test reads: the name of every tracked file, so
// a file of a new kind fails here, and the content of the kinds a check opens.
TEST_F(TreeFilesTest, EveryTrackedFileIsDeclared) {
  const auto &content = TheLists().content_patterns;
  const auto &left_out = TheLists().left_out_patterns;
  EXPECT_THAT(
      Differences(TheLists().all_declared,
                  Tracked([&content, &left_out](const std::string &path) {
                    return MatchesKind(path, content) ||
                           MatchesKind(path, left_out);
                  }),
                  kAllFix),
      IsEmpty());
}

TEST_F(TreeFilesTest, EveryTrackedFileOfAContentKindIsStaged) {
  const auto &content = TheLists().content_patterns;
  EXPECT_THAT(Differences(TheLists().content_declared,
                          Tracked([&content](const std::string &path) {
                            return MatchesKind(path, content) &&
                                   !IsCapture(path);
                          }),
                          kAllFix),
              IsEmpty());
}

// Nothing of the kinds left out is staged (no capture goes to an executor).
TEST_F(TreeFilesTest, NoFileOfAnotherKindIsStaged) {
  for (const std::string &path : TheLists().content_declared) {
    EXPECT_TRUE(MatchesKind(path, TheLists().content_patterns)) << path;
    EXPECT_FALSE(IsCapture(path)) << path;
  }
}

TEST_F(TreeFilesTest, EveryCppFileIsDeclared) {
  EXPECT_THAT(
      Differences(Declared("CPP_FILES"), Tracked(IsCppFile), kPackageFix),
      IsEmpty());
}

TEST_F(TreeFilesTest, EveryProtoFileIsDeclared) {
  EXPECT_THAT(
      Differences(Declared("PROTO_FILES"), Tracked(IsProtoFile), kProtoFix),
      IsEmpty());
}

TEST_F(TreeFilesTest, EveryStyleMatcherQueryIsDeclared) {
  EXPECT_THAT(
      Differences(Declared("QUERY_FILES"), Tracked(IsQueryFile), kQueryFix),
      IsEmpty());
}

// clang-format reads a .clang-format-ignore file of the directories above each
// file, and //tools:format_test is handed the C and C++ files and no such
// file: one would make `bazel run //tools:format` and the test disagree.
TEST_F(TreeFilesTest, NoTrackedFileTellsClangFormatToIgnoreFiles) {
  EXPECT_THAT(Tracked(IsFormatIgnoreFile), IsEmpty())
      << "fix: remove the tracked .clang-format-ignore file from the tree, so "
         "clang-format and //tools:format agree about the files";
}

TEST_F(TreeFilesTest, EveryGuestFileIsDeclared) {
  EXPECT_THAT(
      Differences(Declared("GUEST_FILES"), Tracked([](const std::string &path) {
                    return absl::StartsWith(path, kGuestDirectory);
                  }),
                  kGuestFix),
      IsEmpty());
}

TEST_F(TreeFilesTest, EveryRuleFileIsDeclared) {
  EXPECT_THAT(
      Differences(Declared("RULE_FILES"), Tracked([](const std::string &path) {
                    return absl::StartsWith(path, kRulesDirectory);
                  }),
                  kRuleFix),
      IsEmpty());
}

TEST_F(TreeFilesTest, TheDocumentsAndSettingsAreTracked) {
  absl::btree_set<std::string> documents = Declared("DOC_FILES");
  EXPECT_THAT(Differences(documents, Tracked([&](const std::string &path) {
                            return documents.contains(path);
                          }),
                          kDocFix),
              IsEmpty());
}

}  // namespace
}  // namespace dcfs
