// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rule_tree.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/rules_gen.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr std::string_view kRule =
    "---\nid: rule-alpha\nkind: local\nmechanized: none\n"
    "audience: [author]\nstrength: rule\nsection: 1\norder: 1\n"
    "layout: block\ntitle: Alpha\n---\n\nThe rule.\n";
constexpr std::string_view kTemplate = "# Design\n\n<!-- rules: 1 -->\n";

void Write(std::string_view root, std::string_view path,
           std::string_view text) {
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(root, "/", path), text), IsOk());
}

TEST(RuleTreeTest, ReadsTheRulesTheTemplatesAndTheGuidePages) {
  ASSERT_OK_AND_ASSIGN(std::string root, ScriptNewDirectory("read"));
  Write(root, "docs/rules/words.txt", "no page");
  Write(root, "docs/rules/when.md", "when");
  Write(root, "docs/rules/design/alpha.md", kRule);
  Write(root, "docs/rules/design/table.tsv", "no page");
  Write(root, "docs/design.md", "design");
  Write(root, "docs/other.md", "no page of the rules");
  EXPECT_THAT(
      ReadRuleTree(root),
      IsOkAndHolds(FileTexts{{"docs/design.md", "design"},
                             {"docs/rules/design/alpha.md", std::string(kRule)},
                             {"docs/rules/when.md", "when"}}));
}

TEST(RuleTreeTest, ASharedRuleIsAddedByTheNameThatPagesLink) {
  ASSERT_OK_AND_ASSIGN(std::string root, ScriptNewDirectory("shared"));
  Write(root, "docs/rules/design/alpha.md", kRule);
  std::string path = absl::StrCat(root, "/docs/rules/design/alpha.md");
  FileTexts files;
  ASSERT_THAT(AddSharedRules({path}, files), IsOk());
  EXPECT_EQ(files, (FileTexts{{SharedRulePath(path), std::string(kRule)}}));
  EXPECT_THAT(AddSharedRules({absl::StrCat(root, "/gone.md")}, files),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(RuleTreeTest, WritesWhatIsStaleAndDeletesWhatNothingMakes) {
  ASSERT_OK_AND_ASSIGN(std::string root, ScriptNewDirectory("write"));
  Write(root, "docs/rules/design/_sections.md", kTemplate);
  Write(root, "docs/rules/design/alpha.md", kRule);
  Write(root, "docs/rules/authors-guide.md",
        "a stale page that is longer than the one it should be, by far: "
        "none of the text of a page may stay when it is written again, so "
        "the file has to be cut before the new text is written to it. "
        "The new page has a comment, a title and one line for the rule, and "
        "it is about five hundred characters long, so this one goes on for "
        "a while longer than that, with nothing more to say about it at "
        "all, except that it must be longer than the page that replaces "
        "it, which it now is by a good margin, as anyone who counts the "
        "characters of both can see for themselves without much trouble.");
  Write(root, "docs/rules/reviewer-gone.md", "");
  ASSERT_OK_AND_ASSIGN(FileTexts files, ReadRuleTree(root));
  ASSERT_THAT(WriteStaleRulePages(root, files), IsOk());

  ASSERT_OK_AND_ASSIGN(FileTexts written, ReadRuleTree(root));
  EXPECT_THAT(StaleRulePages(written), IsEmpty());
  EXPECT_THAT(ReadTextFile(absl::StrCat(root, "/docs/rules/reviewer-gone.md")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(RuleTreeTest, AnUnreadableTreeIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string root, ScriptNewDirectory("unreadable"));
  std::string link = absl::StrCat(root, "/docs/rules/design/gone.md");
  Write(root, "docs/rules/design/alpha.md", kRule);
  ASSERT_THAT(syscalls::symlink("/no/such/file", link), IsOk());
  EXPECT_THAT(ReadRuleTree(root), StatusIs(absl::StatusCode::kNotFound));

  ASSERT_THAT(syscalls::unlink(link), IsOk());
  // A file that opens and does not read.
  ASSERT_THAT(syscalls::symlink("/proc/self/mem", link), IsOk());
  EXPECT_THAT(ReadRuleTree(root), Not(IsOk()));

  ASSERT_OK_AND_ASSIGN(root, ScriptNewDirectory("no_directory"));
  Write(root, "docs/rules", "a file");
  EXPECT_THAT(ReadRuleTree(root), Not(IsOk()));
}

TEST(RuleTreeTest, AFileThatCannotBeWrittenIsAnError) {
  EXPECT_THAT(WriteTextFile("/no/such/directory/file", "text"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(WriteTextFile("/dev/full", "text"),
              StatusIs(absl::StatusCode::kResourceExhausted));
}

}  // namespace
}  // namespace dcfs
