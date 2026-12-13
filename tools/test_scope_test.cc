// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every package that defines a test is a test root of //tools:test_graph:
// listed in TEST_ROOT_PACKAGES (tools/test_roots.bzl) with an `every_test`
// suite, which is the genquery's scope. A package with tests that is in
// neither would fall outside the graph test_first_tool reads.
//
// Run over the BUILD files of //tools:all_build_files, which Bazel puts in
// the runfiles tree (the working directory) and nothing else: no git and no
// real checkout. //tools:tree_files_test says they are the tracked ones. The
// tests are what the pinned buildozer reports as a `*_test` or a
// `test_suite`.
#include <cstdlib>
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
#include "dcfs/backing_syscalls.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/process_runner.h"

namespace dcfs::test_first {
namespace {

using ::testing::IsEmpty;

constexpr std::string_view kRootsFile = "tools/test_roots.bzl";
constexpr std::string_view kRootsOpen = "TEST_ROOT_PACKAGES = [";
constexpr std::string_view kEveryTest = "name = \"every_test\"";

std::string Env(const char *name) {
  const char *value = std::getenv(name);
  return value == nullptr ? "" : value;
}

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
// other than every_test itself.
bool DefinesTests(std::string_view printed) {
  for (std::string_view line : absl::StrSplit(printed, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (words.size() != 2 || absl::EndsWith(words[1], ":every_test")) continue;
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
      failures.push_back(absl::StrCat(build, ": ", printed.status().message()));
    } else if (!DefinesTests(*printed)) {
      continue;
    } else if (!absl::c_linear_search(roots, package)) {
      failures.push_back(absl::StrCat(
          build,
          " defines tests but its package is not in TEST_ROOT_PACKAGES"));
    } else {
      absl::StatusOr<std::string> text =
          Capture(runner, {"cat", std::string(build)});
      if (!text.ok() || !absl::StrContains(*text, kEveryTest)) {
        failures.push_back(
            absl::StrCat(build, " defines no test_suite every_test"));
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
                       "ones (TREE_PACKAGES, tools/tree_files.bzl)"));
    }
  }
  EXPECT_THAT(failures, IsEmpty());
}

}  // namespace
}  // namespace dcfs::test_first
