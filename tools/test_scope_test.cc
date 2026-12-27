// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every package that defines a test is a test root of //tools:test_graph:
// listed in TEST_ROOT_PACKAGES (tools/test_roots.bzl) with an `every_test`
// suite, which is the genquery's scope. A package with tests that is in
// neither would fall outside the graph //tools:test_graph reads.
//
// Run over the BUILD files of //tools:all_build_files, which Bazel puts in
// the runfiles tree (the working directory) and nothing else: no git and no
// real checkout. //tools:tree_files_test says they are the tracked ones. The
// tests are what the pinned buildozer reports as a `*_test` or a
// `test_suite`.
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;

constexpr std::string_view kRootsFile = "tools/test_roots.bzl";
constexpr std::string_view kRootsOpen = "TEST_ROOT_PACKAGES = [";
constexpr std::string_view kEveryTest = "name = \"every_test\"";

std::string Env(std::string_view name) { return RequiredVariable(name); }

// The output of `argv` when it exits 0; the exit code and output otherwise.
absl::StatusOr<std::string> Capture(ProcessRunner &runner,
                                    const std::vector<std::string> &argv) {
  absl::StatusOr<CommandResult> result = runner.Run(argv);
  if (!result.ok()) return result.status();
  if (result->exit_code != 0) {
    return absl::InternalError(absl::StrCat(
        argv[0], " exited ", result->exit_code, ": ", result->output));
  }
  return std::move(result->output);
}

// The quoted package names between `TEST_ROOT_PACKAGES = [` and its `]`.
std::vector<std::string> RootPackages(std::string_view bzl) {
  std::vector<std::string> roots;
  bool inside = false;
  for (std::string_view line : absl::StrSplit(bzl, '\n')) {
    if (line == kRootsOpen) {
      inside = true;
    } else if (inside && line == "]") {
      break;
    } else if (inside) {
      line = absl::StripAsciiWhitespace(line);
      if (absl::ConsumePrefix(&line, "\"") &&
          absl::ConsumeSuffix(&line, "\",")) {
        roots.emplace_back(line);
      }
    }
  }
  return roots;
}

// Whether buildozer's `print kind label` lines name a test, or a test_suite
// other than every_test itself and //:presubmit, which holds tests of other
// packages alone.
bool DefinesTests(std::string_view printed) {
  for (std::string_view line : absl::StrSplit(printed, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (words.size() != 2 || words[1] == "//:presubmit" ||
        absl::EndsWith(words[1], ":every_test")) {
      continue;
    }
    if (absl::EndsWith(words[0], "_test") || words[0] == "test_suite") {
      return true;
    }
  }
  return false;
}

// The BUILD.bazel files under the working directory, as `pkg/BUILD.bazel`,
// sorted.
std::vector<std::string> BuildFiles() {
  std::vector<std::string> found;
  for (const std::filesystem::directory_entry &entry :
       std::filesystem::recursive_directory_iterator(".")) {
    if (entry.path().filename() == "BUILD.bazel") {
      found.push_back(entry.path().lexically_normal().string());
    }
  }
  absl::c_sort(found);
  return found;
}

TEST(TestScopeTest, EveryPackageWithTestsIsATestRoot) {
  ProcessRunner runner(Env("PATH"));
  ASSERT_OK_AND_ASSIGN(std::string buildozer,
                       syscalls::realpath(Env("BUILDOZER")));

  ASSERT_OK_AND_ASSIGN(std::string bzl,
                       Capture(runner, {"cat", std::string(kRootsFile)}));
  std::vector<std::string> roots = RootPackages(bzl);
  ASSERT_FALSE(roots.empty()) << kRootsFile << " lists no TEST_ROOT_PACKAGES";
  std::vector<std::string> builds = BuildFiles();
  ASSERT_FALSE(builds.empty()) << "no BUILD.bazel file in the runfiles";

  std::vector<std::string> failures;
  for (const std::string &build : builds) {
    std::string package(absl::StripSuffix(build, "BUILD.bazel"));
    package = std::string(absl::StripSuffix(package, "/"));
    // A BUILD file buildozer cannot read is a failure, not a package with no
    // tests: the check would pass on a package it never examined.
    absl::StatusOr<std::string> printed = Capture(
        runner,
        {buildozer, "-root_dir", std::filesystem::current_path().string(),
         "print kind label", absl::StrCat("//", package, ":*")});
    if (!printed.ok()) {
      failures.push_back(absl::StrCat(build, ": ", printed.status()));
    } else if (!DefinesTests(*printed)) {
      continue;
    } else if (!absl::c_linear_search(roots, package)) {
      failures.push_back(absl::StrCat(
          build,
          " defines tests but its package is not in TEST_ROOT_PACKAGES; fix: "
          "add the package to TEST_ROOT_PACKAGES in tools/test_roots.bzl"));
    } else {
      absl::StatusOr<std::string> text =
          Capture(runner, {"cat", std::string(build)});
      if (!text.ok() || !absl::StrContains(*text, kEveryTest)) {
        failures.push_back(
            absl::StrCat(build,
                         " defines no test_suite every_test; fix: add "
                         "test_suite(name = \"every_test\") to the "
                         "BUILD file: with no tests it holds the "
                         "package's tests (tools/test_roots.bzl)"));
      }
    }
  }
  for (const std::string &root : roots) {
    if (!absl::c_linear_search(
            builds, root.empty() ? "BUILD.bazel"
                                 : absl::StrCat(root, "/BUILD.bazel"))) {
      failures.push_back(
          absl::StrCat("TEST_ROOT_PACKAGES lists ", root,
                       ", whose BUILD.bazel is not among the declared "
                       "ones (TREE_PACKAGES, tools/tree_files.bzl); fix: "
                       "remove it from TEST_ROOT_PACKAGES, or declare its "
                       "package in TREE_PACKAGES"));
    }
  }
  EXPECT_THAT(failures, IsEmpty());
}

}  // namespace
}  // namespace dcfs
