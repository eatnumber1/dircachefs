// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/man_source.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kHeader =
    "inline constexpr char kVersion[] = \"1.2.3\";\n";

absl::StatusOr<std::string> Source(std::string_view readme,
                                   const std::vector<std::string> &titles) {
  return ManSource(readme, kHeader, titles);
}

TEST(ManSourceTest, WholePage) {
  EXPECT_THAT(Source("# dcfs\n"
                     "intro\n"
                     "## Usage\n"
                     "Run it:\n"
                     "```\n"
                     "dcfs SOURCE\n"
                     "  MOUNTPOINT\n"
                     "```\n"
                     "```\n"
                     "not this one\n"
                     "```\n"
                     "## Limits \n"
                     "\n"
                     "None.\n"
                     "\n"
                     "## Other\n"
                     "left out\n",
                     {"Limits", "Usage"}),
              IsOkAndHolds("% dcfs(8) dcfs 1.2.3 | System Administration\n"
                           "\n"
                           "# NAME\n"
                           "\n"
                           "dcfs - write-through FUSE metadata cache in "
                           "SQLite\n"
                           "\n"
                           "# LIMITS\n"
                           "\n"
                           "None.\n"
                           "\n"
                           "# SYNOPSIS\n"
                           "\n"
                           "```\n"
                           "dcfs SOURCE\n"
                           "  MOUNTPOINT\n"
                           "```\n"
                           "\n"
                           "# SEE ALSO\n"
                           "\n"
                           "`mount(8)`, `fuse(4)`\n"));
}

TEST(ManSourceTest, NestedHeadingsArePromotedWithTheirSection) {
  EXPECT_THAT(Source("### Deep\n#### Four\n###### Six\n####### seven\n####no\n",
                     {"Deep"}),
              IsOkAndHolds(HasSubstr(
                  "# DEEP\n\n## Four\n#### Six\n####### seven\n####no\n\n")));
  EXPECT_THAT(Source("## Shallow\n#### Four\n", {"Shallow"}),
              IsOkAndHolds(HasSubstr("# SHALLOW\n\n### Four\n\n")));
}

TEST(ManSourceTest, ASectionEndsAtTheNextHeadingOfLevelThreeOrLess) {
  EXPECT_THAT(Source("## A\none\n### B\ntwo\n", {"A"}),
              IsOkAndHolds(HasSubstr("# A\n\none\n\n# SEE ALSO")));
}

// So a new group of docs/limitations.md is on the page without being named.
TEST(ManSourceTest, ASectionOfLevelOneHasEverySectionBelowIt) {
  EXPECT_THAT(Source("# A\n## A1\none\n# B\nintro\n## C\ntwo\n### D\nthree\n"
                     "# E\nfour\n",
                     {"B", "C"}),
              IsOkAndHolds(HasSubstr("# B\n\nintro\n## C\ntwo\n### D\nthree\n\n"
                                     "# C\n\ntwo\n\n# SEE ALSO")));
}

TEST(ManSourceTest, TextBeforeTheFirstHeadingIsLeftOut) {
  EXPECT_THAT(
      Source("first\n## A\ntext\n", {"A"}),
      IsOkAndHolds(AllOf(HasSubstr("# A\n\ntext\n"), Not(HasSubstr("first")))));
}

TEST(ManSourceTest, AnEmptySectionKeepsItsHeading) {
  EXPECT_THAT(Source("## A\n\n## B\ntext\n", {"A", "B"}),
              IsOkAndHolds(HasSubstr("# A\n\n\n\n# B\n\ntext\n")));
}

TEST(ManSourceTest, CodeBlocksAreLeftAlone) {
  EXPECT_THAT(
      Source("## A\n```sh\n## comment\n#### four\n| a | b |\n```\nend\n",
             {"A"}),
      IsOkAndHolds(HasSubstr(
          "# A\n\n```sh\n## comment\n#### four\n| a | b |\n```\nend\n\n")));
}

TEST(ManSourceTest, TheLastSectionOfATitleCounts) {
  EXPECT_THAT(Source("## A\nfirst\n## A\nsecond\n", {"A"}),
              IsOkAndHolds(HasSubstr("# A\n\nsecond\n\n# SEE ALSO")));
}

TEST(ManSourceTest, ATableBecomesADefinitionList) {
  EXPECT_THAT(Source("## A\n"
                     "before\n"
                     "| Option | Default | Meaning |\n"
                     "|---|---|---|\n"
                     "| `ro` | off | read only |\n"
                     "| `cache_db` | (required) | the cache |\n"
                     "between\n"
                     "| Flag | Default | Meaning |\n"
                     "|---|---|---|\n"
                     "| `--db` | off | a flag |\n"
                     "| `v` |  | verbose |\n"
                     "after\n",
                     {"A"}),
              IsOkAndHolds(HasSubstr("before\n"
                                     "**ro** (default: off)\n"
                                     ":   read only\n"
                                     "\n"
                                     "**cache_db** (required)\n"
                                     ":   the cache\n"
                                     "\n"
                                     "between\n"
                                     "**--db** (default: off)\n"
                                     ":   a flag\n"
                                     "\n"
                                     "**`v`**\n"
                                     ":   verbose\n"
                                     "\n"
                                     "after\n")));
}

TEST(ManSourceTest, ATableOfTwoColumnsEndsWithItsSection) {
  EXPECT_THAT(
      Source("## A\n| Message | Meaning |\n|---|---|\n| full | no space |\n",
             {"A"}),
      IsOkAndHolds(HasSubstr("# A\n\n**full**\n:   no space\n\n\n# SEE")));
}

TEST(ManSourceTest, ATableOfFourColumnsIsAnError) {
  EXPECT_THAT(
      Source("## A\n| a | b | c | d |\n|---|---|---|---|\n", {"A"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("a | b | c | d")));
}

TEST(ManSourceTest, EveryMissingSectionIsNamed) {
  EXPECT_THAT(Source("## A\n#### B\n", {"B", "A", "C"}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("B, C")));
}

TEST(ManSourceTest, TheSynopsisMayNameItsLanguage) {
  EXPECT_THAT(Source("## Usage\n```text\ndcfs SOURCE\n```\n", {"Usage"}),
              IsOkAndHolds(HasSubstr("# SYNOPSIS\n\n```\ndcfs SOURCE\n```\n")));
}

TEST(ManSourceTest, UsageWithoutACodeBlockIsAnError) {
  EXPECT_THAT(
      Source("## Usage\nnone\n", {"Usage"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("code block")));
  EXPECT_THAT(
      Source("## Usage\n```\nopen\n", {"Usage"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("code block")));
  EXPECT_THAT(
      Source("## Usage\n```\n```\n", {"Usage"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("code block")));
}

TEST(ManSourceTest, AHeaderWithoutAVersionIsAnError) {
  EXPECT_THAT(
      ManSource("## A\n", "int x;\n", std::vector<std::string>{"A"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("kVersion")));
  EXPECT_THAT(
      ManSource("## A\n", "kVersion[] = \"1", std::vector<std::string>{"A"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("kVersion")));
}

// The program itself: `redirect` is where its standard output goes.
absl::StatusOr<int> ExitCode(std::string_view redirect,
                             std::vector<std::string> args) {
  std::vector<std::string> shell_args = {
      "-c", absl::StrCat(R"(exec "$0" "$@" >)", redirect),
      ScriptPathFromEnv("MAN_SOURCE")};
  shell_args.insert(shell_args.end(), args.begin(), args.end());
  ASSIGN_OR_RETURN(ScriptOutcome outcome, RunScript("/bin/sh", shell_args));
  return outcome.exit_code;
}

TEST(ManSourceProgramTest, TheExitCodeSaysWhetherThePageWasWritten) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("program"));
  std::string readme = absl::StrCat(directory, "/README.md");
  std::string header = absl::StrCat(directory, "/version.h");
  std::string page = absl::StrCat(directory, "/page.md");
  ASSERT_THAT(ScriptWriteFile(readme, "## A\ntext\n"), IsOk());
  ASSERT_THAT(ScriptWriteFile(header, kHeader), IsOk());

  EXPECT_THAT(ExitCode(page, {readme, header, "A"}), IsOkAndHolds(0));
  EXPECT_THAT(ScriptReadFile(page), IsOkAndHolds(HasSubstr("# A\n\ntext\n")));
  EXPECT_THAT(ExitCode("/dev/full", {readme, header, "A"}), IsOkAndHolds(1));
  EXPECT_THAT(ExitCode(page, {readme, header, "B"}), IsOkAndHolds(1));
  EXPECT_THAT(ExitCode(page, {page + ".none", header, "A"}), IsOkAndHolds(1));
  EXPECT_THAT(ExitCode(page, {readme, page + ".none", "A"}), IsOkAndHolds(1));
  EXPECT_THAT(ExitCode(page, {readme, header}), IsOkAndHolds(2));
}

}  // namespace
}  // namespace dcfs
