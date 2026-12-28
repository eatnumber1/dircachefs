// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/cited_files.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

std::vector<std::string> InPage(std::string_view text) {
  return CitedFiles({.path = "docs/a.md", .text = std::string(text)});
}

std::vector<std::string> InSource(std::string_view text) {
  return CitedFiles({.path = "dcfs/a.cc", .text = std::string(text)});
}

TEST(CitedFilesTest, APageIsReadWhole) {
  EXPECT_THAT(
      InPage("See `dcfs/main.cc`, [x](/docs/design.md#top) and\n"
             "tools/agents/README.md."),
      ElementsAre("dcfs/main.cc", "docs/design.md", "tools/agents/README.md"));
}

TEST(CitedFilesTest, OfASourceTheCommentsAreRead) {
  EXPECT_THAT(InSource("#include \"dcfs/in_code.h\"\n"
                       "// dcfs/above.h says so.\n"
                       "int x = 1;  // from dcfs/behind.h\n"
                       "Open(\"http://dcfs/in_string.h\");\n"),
              ElementsAre("dcfs/above.h", "dcfs/behind.h"));
  EXPECT_THAT(CitedFiles({.path = "tools/BUILD.bazel",
                          .text = "    # tools/a.txt lists them.\n"
                                  "    srcs = [\"tools/b.txt\"],\n"}),
              ElementsAre("tools/a.txt"));
}

TEST(CitedFilesTest, TheEndOfASentenceIsNotOfThePath) {
  EXPECT_THAT(InSource("// In dcfs/main.cc. Or dcfs/main.cc:Run, or\n"
                       "// (dcfs/main.cc), or dcfs/testonly/."),
              ElementsAre("dcfs/main.cc", "dcfs/main.cc", "dcfs/main.cc"));
}

TEST(CitedFilesTest, WhatIsBeforeAPatternIsRead) {
  EXPECT_THAT(InPage("`dcfs/testonly/fault_*.cc`, `tools/a_list.{h,cc}`"),
              ElementsAre("dcfs/testonly/fault_"));
}

TEST(CitedFilesTest, AnExtensionOrTwoDirectoriesMakeAPath) {
  EXPECT_THAT(InPage("dcfs/SQLite, formal/findings/lost_name, test/a.sh"),
              ElementsAre("formal/findings/lost_name", "test/a.sh"));
}

TEST(CitedFilesTest, OtherPathsAreNotOurs) {
  EXPECT_THAT(InSource("// /test/data/a.txt, //tools/x:a.cc, ~/tools/a.cc,\n"
                       "// linux/tools/a.c, $D/docs/a.md, @x//docs/a.md,\n"
                       "// https://host/docs/a.md, src/main.cc, x-docs/a.md"),
              IsEmpty());
}

TEST(CitedFilesTest, TheLinkOfASharedRuleNamesItsFile) {
  EXPECT_THAT(InPage("[a](https://github.com/eatnumber1/bedrock/blob/main/"
                     "docs/rules/style/a.md#x)"),
              ElementsAre("docs/rules/style/a.md"));
}

TEST(CitedFilesTest, WhichFilesAreJudged) {
  for (std::string_view path :
       {"README.md", "dcfs/main.cc", "dcfs/main_test.cc", "tools/a.bzl",
        "tools/BUILD.bazel", "test/qemu/guest/init", "test/qemu/a.sh",
        "docs/rules/style/a.md", ".github/workflows/ci.yml"}) {
    EXPECT_TRUE(CitesAreJudged(path)) << path;
  }
  for (std::string_view path :
       {"docs/plan/log.md", "third_party/a/README.md", "tools/a_test.cc",
        "tools/b/a_test.py", "tools/b/testdata/a.md", "tools/list.txt",
        "a/captures/b.md", "MODULE.bazel.lock"}) {
    EXPECT_FALSE(CitesAreJudged(path)) << path;
  }
}

class CitedFilesProblemsTest : public ::testing::Test {
 protected:
  static std::vector<std::string> Problems(std::string_view page,
                                           std::string_view allowlist) {
    return TextsOfRealRules(
        CitedFilesProblems({{.path = "docs/a.md", .text = std::string(page)}},
                           {"dcfs/backing.cc", "dcfs/backing.h",
                            "formal/known_bugs/lost_name.tla"},
                           allowlist));
  }
};

TEST_F(CitedFilesProblemsTest, AFileThatIsGoneIsRefused) {
  EXPECT_THAT(
      Problems("dcfs/backing.cc and dcfs/gone.cc, and dcfs/gone.cc", ""),
      ElementsAre(
          "a mention in docs/a.md names dcfs/gone.cc, which is no file of this "
          "repository; fix: name the file that took its place, or take "
          "the mention out; see tools/cited_files_allow.txt"));
}

TEST_F(CitedFilesProblemsTest, AFileThatWouldBeTheLastOfTheTreeIsRefused) {
  EXPECT_THAT(Problems("tools/gone.cc", ""),
              ElementsAre(HasSubstr("names tools/gone.cc,")));
}

struct GoodPage {
  std::string_view name;
  std::string_view page;
  std::string_view allowed;
};

class CitedFilesGoodPageTest : public CitedFilesProblemsTest,
                               public testing::WithParamInterface<GoodPage> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CitedFilesGoodPageTest, HasNoProblem) {
  EXPECT_THAT(Problems(GetParam().page, GetParam().allowed), IsEmpty());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, CitedFilesGoodPageTest,
    testing::Values(GoodPage{"ThePartOfAPathThatIsThereIsGood",
                             "dcfs/backing.{h,cc} formal/known_bugs/lost_name "
                             "formal/known_bugs/ formal/known_bugs/lost_*",
                             ""},
                    GoodPage{"AnAllowedMentionIsGood", "dcfs/gone.cc",
                             "# why\n\ndcfs/gone.cc | an example\n"}),
    bedrock::CaseName());

TEST_F(CitedFilesProblemsTest, AnIdleLineOfTheListIsRefused) {
  EXPECT_THAT(Problems("dcfs/backing.cc", "dcfs/backing.cc | an example\n"),
              ElementsAre(HasSubstr("allows dcfs/backing.cc, which is there")));
  EXPECT_THAT(Problems("", "dcfs/gone.cc | an example\n"),
              ElementsAre(HasSubstr("allows dcfs/gone.cc, which nothing")));
}

TEST_F(CitedFilesProblemsTest, ALineWithNoReasonIsRefused) {
  for (std::string_view line :
       {"dcfs/gone.cc", "dcfs/gone.cc | ", "dcfs/gone.cc |x"}) {
    EXPECT_THAT(Problems("dcfs/gone.cc", line),
                AllOf(SizeIs(2), Contains(HasSubstr("not `PATH | REASON`"))))
        << line;
  }
}

std::string Contents(const std::string &path) {
  absl::StatusOr<std::string> contents = ReadFileToString(path);
  if (!contents.ok()) {
    ADD_FAILURE() << path << ": " << contents.status();
    return "";
  }
  return *contents;
}

TEST(CitedFilesTreeTest, EveryFileThatIsNamedIsThere) {
  absl::btree_set<std::string> tracked = absl::StrSplit(
      Contents(RequiredVariable("ALL_FILES")), '\n', absl::SkipEmpty());
  ASSERT_THAT(tracked, Contains("dcfs/main.cc"));
  std::vector<TextFile> files;
  for (const std::string &path : tracked) {
    if (CitesAreJudged(path)) {
      files.push_back({.path = path, .text = Contents(path)});
    }
  }
  // A comment may name a file of bedrock's, of fusewire's or a shared rule,
  // too.
  for (std::string_view list : {"MODULE_FILES", "SHARED_RULES"}) {
    std::string others = Contents(RequiredVariable(list));
    for (std::string_view path :
         absl::StrSplit(others, '\n', absl::SkipEmpty())) {
      tracked.emplace(path);
    }
  }
  ASSERT_THAT(tracked, Contains("bedrock/syscalls.h"));
  ASSERT_THAT(tracked, Contains("docs/rules/style/test-first.md"));
  std::vector<Refusal> refusals =
      CitedFilesProblems(files, tracked, Contents(RequiredVariable("ALLOW")));
  EXPECT_THAT(refusals, IsEmpty()) << Report(refusals);
}

}  // namespace
}  // namespace dcfs
