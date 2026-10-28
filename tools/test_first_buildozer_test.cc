// SPDX-License-Identifier: MIT
// Tests of how the test-first check reads a BUILD file (tools/test_first.h,
// ReadBuildFile) against the pinned buildozer itself, run in the guest on BUILD
// files written there: what its print commands say is the model the check
// relies on, so it is not scripted here.
#include <fcntl.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/process_runner.h"
#include "tools/test_first.h"

namespace dcfs::test_first {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr char kBuildozer[] = "/test/data/buildozer";

// The mode of the programs and directories the tests make. chosen: the usual
// one, rwxr-xr-x.
constexpr mode_t kExecutableMode = 0755;
// The quoted text the replacements below swap out of kBuildFile. Their sizes
// are those strings' own, so each swaps exactly the text it finds.
constexpr std::string_view kTestSource = "\"b_test.cc\",";
constexpr std::string_view kBPackage = "\"//b:__pkg__\"";

// A package Bazel could not load (its load names a file that is not there),
// with a rule, a macro call, a library, and two filegroups.
constexpr char kBuildFile[] = R"(load("//missing:nowhere.bzl", "gen")

# A comment on the test.
cc_test(
    name = "foo_test",
    srcs = ["foo_test.cc"],
    visibility = [
        "//a:__pkg__",
        "//b:__pkg__",
    ],
)

gen(
    name = "made",
    srcs = ["x"],
)

cc_library(
    name = "status",
    testonly = True,
    srcs = ["status.cc"],
)

filegroup(
    name = "sources",
    srcs = glob(["*.cc"]) + ["b.h"],
)

filegroup(
    name = "listed",
    srcs = [
        "a.cc",
        "b_test.cc",
    ],
    visibility = ["//v:__pkg__"],
)
EXTRA = 1
)";

class BuildozerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(workspace_, syscalls::mkdtemp("/tmp/ws.XXXXXX"));
    ASSERT_THAT(syscalls::chdir(workspace_), IsOk());
  }

  void TearDown() override {
    EXPECT_THAT(syscalls::chdir("/"), IsOk());
    testonly::RemoveAll(workspace_);
  }

  // Writes `text` as the BUILD file of `package` ("" for the root's).
  void Write(std::string_view package, std::string_view text) {
    const std::string directory =
        package.empty() ? workspace_ : absl::StrCat(workspace_, "/", package);
    backing::Mkdirat(DirFd::Cwd(), directory, kExecutableMode).IgnoreError();
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        backing::Openat(DirFd::Cwd(), absl::StrCat(directory, "/BUILD.bazel"),
                        O_CREAT | O_TRUNC | O_WRONLY, 0644));
    ASSERT_THAT(backing::Write(fd, text.data(), text.size()).status(), IsOk());
  }

  static absl::StatusOr<std::vector<BuildRule>> Read(std::string_view package) {
    ProcessRunner runner("/bin");
    return ReadBuildFile(runner, kBuildozer, package);
  }

  std::string workspace_;
};

const BuildRule *Find(const std::vector<BuildRule> &rules,
                      std::string_view name) {
  const auto found = absl::c_find_if(
      rules, [&](const BuildRule &rule) { return rule.name == name; });
  return found == rules.end() ? nullptr : &*found;
}

TEST_F(BuildozerTest, ABuildFileBazelCannotLoadIsReadStatementByStatement) {
  Write("dcfs", kBuildFile);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> rules, Read("dcfs"));
  std::vector<std::string> names;
  std::vector<std::string> kinds;
  for (const BuildRule &rule : rules) {
    names.push_back(rule.name);
    kinds.push_back(rule.kind);
  }
  EXPECT_THAT(names,
              ElementsAre("foo_test", "made", "status", "sources", "listed"));
  EXPECT_THAT(kinds, ElementsAre("cc_test", "gen", "cc_library", "filegroup",
                                 "filegroup"));
}

TEST_F(BuildozerTest, AStatementHasItsLinesItsCommentAndItsAttributes) {
  Write("dcfs", kBuildFile);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> rules, Read("dcfs"));
  const BuildRule *test = Find(rules, "foo_test");
  ASSERT_NE(test, nullptr);
  EXPECT_EQ(test->startline, 4);
  EXPECT_EQ(test->endline, 11);
  EXPECT_THAT(test->text, HasSubstr("# A comment on the test.\ncc_test("));
  EXPECT_EQ(test->visibility, "[//a:__pkg__ //b:__pkg__]");
  EXPECT_FALSE(test->testonly);
  const BuildRule *library = Find(rules, "status");
  ASSERT_NE(library, nullptr);
  EXPECT_TRUE(library->testonly);
  EXPECT_THAT(library->visibility, IsEmpty());
  const BuildRule *made = Find(rules, "made");
  ASSERT_NE(made, nullptr);
  EXPECT_EQ(made->startline, 13);
  EXPECT_EQ(made->endline, 16);
}

TEST_F(BuildozerTest, OnlyAFilegroupHasItsSrcsAndOtherAttributesRead) {
  Write("dcfs", kBuildFile);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> rules, Read("dcfs"));
  const BuildRule *listed = Find(rules, "listed");
  ASSERT_NE(listed, nullptr);
  EXPECT_THAT(listed->srcs,
              testing::Optional(ElementsAre("a.cc", "b_test.cc")));
  EXPECT_THAT(listed->other_attributes,
              HasSubstr("visibility = [//v:__pkg__]"));
  EXPECT_FALSE(Find(rules, "sources")->srcs.has_value());  // a glob
  EXPECT_FALSE(Find(rules, "foo_test")->srcs.has_value());
}

TEST_F(BuildozerTest, TheRootPackageIsRead) {
  Write("", "cc_test(name = \"t\")\n");
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> rules, Read(""));
  ASSERT_EQ(rules.size(), 1);
  EXPECT_EQ(rules[0].name, "t");
}

TEST_F(BuildozerTest, AFileWithNoRuleHasNoRules) {
  Write("dcfs", "# Nothing here.\nEXTRA = 1\n");
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> rules, Read("dcfs"));
  EXPECT_THAT(rules, IsEmpty());
}

TEST_F(BuildozerTest, EmptyStringsAndUnevaluatedAttributesKeepTheirSyntax) {
  Write("dcfs",
        "foo_test(name = \"t\", config = \"\", "
        "data = glob([\"a\"]) + [], tags = TAGS)\n");
  ProcessRunner runner("/bin");
  for (const auto &[attribute, expected] :
       std::vector<std::pair<std::string, std::string>>{
           {"config", ""}, {"data", "glob([\"a\"]) + []"}, {"tags", "TAGS"}}) {
    SCOPED_TRACE(attribute);
    ASSERT_OK_AND_ASSIGN(CommandResult printed,
                         runner.Run(std::vector<std::string>{
                             kBuildozer, "print " + attribute, "//dcfs:t"}));
    EXPECT_EQ(printed.exit_code, 0);
    EXPECT_EQ(absl::StripAsciiWhitespace(printed.output), expected);
  }
}

// A statement ends at its own `)`, so a line after it in a block (the layout
// that once made the check take it for part of the rule) is outside it. The
// statements of a `for` block are not listed at all, and those of an `if` block
// are listed but cannot be printed: no verdict, never a wrong extent.
TEST_F(BuildozerTest, AStatementInsideAForBlockIsNotListed) {
  Write("dcfs",
        "for name in [\"x\"]:\n"
        "    foo_test(\n"
        "        name = name,\n"
        "    )\n"
        "    extra = \"b\"\n"
        "\n"
        "bar_test(\n"
        "    name = \"bar\",\n"
        ")\n");
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> rules, Read("dcfs"));
  ASSERT_THAT(rules, SizeIs(1));
  EXPECT_EQ(rules[0].name, "bar");
  EXPECT_EQ(rules[0].startline, 7);
  EXPECT_EQ(rules[0].endline, 9);
}

TEST_F(BuildozerTest, AStatementInsideAnIfBlockCannotBePrinted) {
  Write("dcfs",
        "if True:\n"
        "    foo_test(\n"
        "        name = \"x\",\n"
        "    )\n"
        "    extra = \"b\"\n");
  EXPECT_THAT(Read("dcfs"),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
}

TEST_F(BuildozerTest, AFileThatDoesNotParseIsAnError) {
  Write("dcfs", "cc_test(name = \"t\"\n");
  EXPECT_THAT(Read("dcfs"),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
}

TEST_F(BuildozerTest, APackageWithNoBuildFileIsAnError) {
  EXPECT_THAT(Read("nowhere"),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
}

TEST_F(BuildozerTest, TheSameFileComparedWithItselfChangesNothing) {
  Write("dcfs", kBuildFile);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> rules, Read("dcfs"));
  EXPECT_THAT(BuildRuleViolations(rules, rules, "dcfs"), IsEmpty());
}

TEST_F(BuildozerTest, RulesThatOnlyMovedAreNotChanged) {
  Write("dcfs", kBuildFile);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> before, Read("dcfs"));
  Write("dcfs", absl::StrCat("# Added above.\n\n\nEXTRA = 2\n\n", kBuildFile));
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> after, Read("dcfs"));
  EXPECT_THAT(BuildRuleViolations(before, after, "dcfs"), IsEmpty());
  EXPECT_NE(Find(before, "made")->startline, Find(after, "made")->startline);
}

TEST_F(BuildozerTest, AProductionLibraryAndATestAreJudgedInAnUnloadedPackage) {
  Write("dcfs", kBuildFile);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> before, Read("dcfs"));
  Write("dcfs", absl::StrCat(kBuildFile, R"(
cc_library(
    name = "helper",
)

cc_test(
    name = "bar_test",
)
)"));
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> after, Read("dcfs"));
  EXPECT_THAT(BuildRuleViolations(before, after, "dcfs"),
              ElementsAre(HasSubstr("//dcfs:helper (cc_library) is new")));
}

TEST_F(BuildozerTest, ATestFileAddedToAFilegroupsSrcsIsAllowedAndACodeFileNot) {
  Write("dcfs", kBuildFile);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> before, Read("dcfs"));
  std::string with_test = kBuildFile;
  with_test.replace(with_test.find(kTestSource), kTestSource.size(),
                    "\"b_test.cc\",\n        \"c_test.cc\",");
  Write("dcfs", with_test);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> tests, Read("dcfs"));
  EXPECT_THAT(BuildRuleViolations(before, tests, "dcfs"), IsEmpty());
  std::string with_code = kBuildFile;
  with_code.replace(with_code.find(kTestSource), kTestSource.size(),
                    "\"b_test.cc\",\n        \"c.cc\",");
  Write("dcfs", with_code);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> code, Read("dcfs"));
  EXPECT_THAT(BuildRuleViolations(before, code, "dcfs"),
              ElementsAre(HasSubstr("//dcfs:listed (filegroup) is changed")));
}

TEST_F(BuildozerTest, AVisibilityChangedOnATestIsRefused) {
  Write("dcfs", kBuildFile);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> before, Read("dcfs"));
  std::string widened = kBuildFile;
  widened.replace(widened.find(kBPackage), kBPackage.size(), "\"//c:__pkg__\"");
  Write("dcfs", widened);
  ASSERT_OK_AND_ASSIGN(std::vector<BuildRule> after, Read("dcfs"));
  EXPECT_THAT(BuildRuleViolations(before, after, "dcfs"),
              ElementsAre(HasSubstr("//dcfs:foo_test changes visibility")));
}

}  // namespace
}  // namespace dcfs::test_first
