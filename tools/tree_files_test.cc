// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files handed to the tree checks are the files git tracks: the declared
// lists (tools/tree_files.bzl) against `git ls-files` of the real checkout, so
// a package missing from them or an untracked file in a glob fails. The one
// check that asks git: `external` and local. The lists are the environment
// variables BUILD_FILES, CPP_FILES, GUEST_FILES (everything under
// test/qemu/guest), PROTO_FILES, QUERY_FILES (tools/style_matchers/*.query),
// RULE_FILES and DOC_FILES.
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::test_first {
namespace {

using ::testing::IsEmpty;

constexpr size_t kReadSize = 4096;
constexpr std::string_view kRulesDirectory = "docs/rules/";
constexpr std::string_view kGuestDirectory = "test/qemu/guest/";
constexpr std::string_view kMatcherDirectory = "tools/style_matchers/";
constexpr std::string_view kFormatIgnore = ".clang-format-ignore";

std::string Env(const char *name) {
  const char *value = std::getenv(name);
  return value == nullptr ? "" : value;
}

// The paths in the environment variable `name`, without a leading `./`.
std::set<std::string> Declared(const char *name) {
  std::set<std::string> paths;
  for (std::string_view path :
       absl::StrSplit(Env(name), absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    absl::ConsumePrefix(&path, "./");
    paths.emplace(path);
  }
  return paths;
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

// The differences between a declared list and the tracked files it should
// equal, one line each.
std::vector<std::string> Differences(const std::set<std::string> &declared,
                                     const std::set<std::string> &wanted) {
  std::vector<std::string> found;
  for (const std::string &path : wanted) {
    if (!declared.contains(path)) {
      found.push_back(absl::StrCat(path, ": tracked and not declared"));
    }
  }
  for (const std::string &path : declared) {
    if (!wanted.contains(path)) {
      found.push_back(absl::StrCat(path, ": declared and not tracked"));
    }
  }
  return found;
}

class TreeFilesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::filesystem::current_path(
        std::filesystem::canonical(Env("MODULE_BAZEL")).parent_path());
    FILE *git = popen("git ls-files", "r");
    ASSERT_NE(git, nullptr);
    std::string listed;
    std::array<char, kReadSize> buffer;
    for (size_t n; (n = fread(buffer.data(), 1, buffer.size(), git)) > 0;) {
      listed.append(buffer.data(), n);
    }
    ASSERT_EQ(pclose(git), 0);
    for (std::string_view path :
         absl::StrSplit(listed, '\n', absl::SkipEmpty())) {
      tracked_.emplace(path);
    }
  }

  // The tracked files that satisfy `wanted`.
  template <typename Predicate>
  std::set<std::string> Tracked(Predicate wanted) const {
    std::set<std::string> chosen;
    for (const std::string &path : tracked_) {
      if (wanted(path)) chosen.insert(path);
    }
    return chosen;
  }

  std::set<std::string> tracked_;
};

using ::testing::ElementsAre;

TEST(DifferencesTest, EqualListsReportNothing) {
  EXPECT_THAT(Differences({"a", "b"}, {"b", "a"}), IsEmpty());
  EXPECT_THAT(Differences({}, {}), IsEmpty());
}

TEST(DifferencesTest, ATrackedFileThatIsNotDeclaredIsReported) {
  EXPECT_THAT(Differences({"a"}, {"a", "b"}),
              ElementsAre("b: tracked and not declared"));
}

TEST(DifferencesTest, ADeclaredFileThatIsNotTrackedIsReported) {
  EXPECT_THAT(Differences({"a", "b"}, {"a"}),
              ElementsAre("b: declared and not tracked"));
}

TEST(DifferencesTest, BothKindsAreReportedAndOrderAndRepeatsDoNotMatter) {
  const std::vector<std::string> declared_in_order = {"c", "x", "c", "a"};
  const std::vector<std::string> tracked_in_order = {"y", "a", "c", "y"};
  EXPECT_THAT(Differences({declared_in_order.begin(), declared_in_order.end()},
                          {tracked_in_order.begin(), tracked_in_order.end()}),
              ElementsAre("y: tracked and not declared",
                          "x: declared and not tracked"));
}

TEST_F(TreeFilesTest, EveryBuildFileIsDeclared) {
  // A new package: add it to TREE_PACKAGES (tools/tree_files.bzl) and call
  // tree_files() in its BUILD file.
  EXPECT_THAT(Differences(Declared("BUILD_FILES"), Tracked(IsBuildFile)),
              IsEmpty());
}

TEST_F(TreeFilesTest, EveryCppFileIsDeclared) {
  EXPECT_THAT(Differences(Declared("CPP_FILES"), Tracked(IsCppFile)),
              IsEmpty());
}

TEST_F(TreeFilesTest, EveryProtoFileIsDeclared) {
  EXPECT_THAT(Differences(Declared("PROTO_FILES"), Tracked(IsProtoFile)),
              IsEmpty());
}

TEST_F(TreeFilesTest, EveryStyleMatcherQueryIsDeclared) {
  EXPECT_THAT(Differences(Declared("QUERY_FILES"), Tracked(IsQueryFile)),
              IsEmpty());
}

// clang-format reads a .clang-format-ignore file of the directories above each
// file, and //tools:format_test is handed the C and C++ files and no such
// file: one would make `bazel run //tools:format` and the test disagree.
TEST_F(TreeFilesTest, NoTrackedFileTellsClangFormatToIgnoreFiles) {
  EXPECT_THAT(Tracked(IsFormatIgnoreFile), IsEmpty());
}

TEST_F(TreeFilesTest, EveryGuestFileIsDeclared) {
  EXPECT_THAT(
      Differences(Declared("GUEST_FILES"), Tracked([](const std::string &path) {
                    return absl::StartsWith(path, kGuestDirectory);
                  })),
      IsEmpty());
}

TEST_F(TreeFilesTest, EveryRuleFileIsDeclared) {
  EXPECT_THAT(
      Differences(Declared("RULE_FILES"), Tracked([](const std::string &path) {
                    return absl::StartsWith(path, kRulesDirectory);
                  })),
      IsEmpty());
}

TEST_F(TreeFilesTest, TheDocumentsAndSettingsAreTracked) {
  std::set<std::string> documents = Declared("DOC_FILES");
  EXPECT_THAT(Differences(documents, Tracked([&](const std::string &path) {
                            return documents.contains(path);
                          })),
              IsEmpty());
}

}  // namespace
}  // namespace dcfs::test_first
