// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/markdown_text.h"

#include <optional>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::FieldsAre;

TEST(MarkdownLines, SaysWhichAreInAFence) {
  EXPECT_THAT(MarkdownLines("a\n```\nb\n```\nc\n"),
              ElementsAre(FieldsAre("a", false), FieldsAre("```", true),
                          FieldsAre("b", true), FieldsAre("```", true),
                          FieldsAre("c", false)));
}

TEST(MarkdownLines, KnowsAFenceOfTildes) {
  EXPECT_THAT(MarkdownLines("~~~\nb\n~~~\nc\n"),
              ElementsAre(FieldsAre("~~~", true), FieldsAre("b", true),
                          FieldsAre("~~~", true), FieldsAre("c", false)));
}

TEST(CodeSpans, PairsRunsOfOneLength) {
  EXPECT_THAT(CodeSpans("a `b` ``c`d`` e"),
              ElementsAre(FieldsAre(2, 5), FieldsAre(6, 13)));
}

TEST(CodeSpans, PassesOverARunThatNothingCloses) {
  EXPECT_THAT(CodeSpans("``a `b`"), ElementsAre(FieldsAre(4, 7)));
}

TEST(CountSplitCodeSpans, CountsASpanOverALineBreak) {
  EXPECT_EQ(CountSplitCodeSpans("run `bazel\ntest` now\n"), 1);
}

TEST(CountSplitCodeSpans, PassesOverWholeSpansAndFences) {
  EXPECT_EQ(CountSplitCodeSpans("a `b` c\n`d`\n\n```sh\n`x\ny`\n```\n"), 0);
}

TEST(CountSplitCodeSpans, EndsASpanWithItsParagraph) {
  EXPECT_EQ(CountSplitCodeSpans("a `b\n\nc` d\n| `e\n| f`\n"), 0);
}

TEST(CountMarkdownFormProblems, CountsABulletThatIsNotADash) {
  EXPECT_EQ(CountMarkdownFormProblems("- a\n* b\n+ c\n"), 2);
  EXPECT_EQ(CountMarkdownFormProblems("- a\n  * nested\n"), 1);
  EXPECT_EQ(CountMarkdownFormProblems("> * quoted\n"), 1);
  EXPECT_EQ(CountMarkdownFormProblems("*\tafter a tab\n"), 1);
  EXPECT_EQ(CountMarkdownFormProblems("- a\n*\n"), 1);
  // `+` makes no horizontal rule.
  EXPECT_EQ(CountMarkdownFormProblems("+ + +\n"), 1);
}

TEST(CountMarkdownFormProblems, PassesOverWhatIsNoBullet) {
  EXPECT_EQ(CountMarkdownFormProblems(
                "- a\n\n*emphasis* opens a line\n\n**bold** too\n\n"
                "* * *\n\n***\n\n> * * *\n\n1. one\n2. two\n"),
            0);
}

TEST(CountMarkdownFormProblems, CountsAFenceWithNoLanguage) {
  EXPECT_EQ(CountMarkdownFormProblems("```\ncode\n```\n"), 1);
  EXPECT_EQ(CountMarkdownFormProblems("~~~\ncode\n~~~\n"), 1);
  EXPECT_EQ(CountMarkdownFormProblems("```sh\nx\n```\n\n```text\ny\n```\n"), 0);
  EXPECT_EQ(CountMarkdownFormProblems("  ```c++\ny\n  ```\n"), 0);
}

TEST(CountMarkdownFormProblems, PassesOverWhatAFenceHolds) {
  EXPECT_EQ(CountMarkdownFormProblems("```text\n* x\n+ y\n```\n"), 0);
  // A shorter fence does not close a longer one.
  EXPECT_EQ(CountMarkdownFormProblems("````text\n```\n* x\n```\n````\n- a\n"),
            0);
}

TEST(CountMarkdownFormProblems, ClosesAFenceWithARunAloneOfItsLength) {
  EXPECT_EQ(CountMarkdownFormProblems("````text\n```\n* a\n````\n* b\n"), 1);
  EXPECT_EQ(CountMarkdownFormProblems("```text\n``` c\n* a\n```\n* b\n"), 1);
}

TEST(CountMarkdownFormProblems, TakesASpanOfThreeBackticksForNoFence) {
  EXPECT_EQ(CountMarkdownFormProblems("```a``` b\n* c\n"), 1);
}

TEST(CountFirstPersonLines, CountsEachLineThatHasOne) {
  EXPECT_EQ(CountFirstPersonLines("We do.\nIt is ours, and our own.\n"
                                  "- I am\n\n| us |\n"),
            4);
}

TEST(CountFirstPersonLines, PassesOverQuotesCodeAndOtherWords) {
  EXPECT_EQ(
      CountFirstPersonLines("Russ: \"we\nmust\" stop.\n`our\nus` is code\n"
                            "I/O, us-ascii, use, weed\n\n```text\nwe\n```\n"),
      0);
}

TEST(MarkdownHeadings, PassesOverFences) {
  EXPECT_THAT(MarkdownHeadings("# A  b\n\n```sh\n# c\n```\n### D ##\n"
                               "## C#\n#e\n####### f\n"),
              ElementsAre("A  b", "D", "C#"));
}

TEST(MarkdownAnchors, AreWhatGitHubMakesOfHeadings) {
  EXPECT_THAT(MarkdownAnchors("# Guest timeout (step 1)\n## C#\n## A-b_c\n"),
              ElementsAre("a-b_c", "c", "guest-timeout-step-1"));
  // The third takes the number after the one that the second has.
  EXPECT_THAT(MarkdownAnchors("# Dup\n# Dup 1\n# Dup\n# Dup\n"),
              ElementsAre("dup", "dup-1", "dup-2", "dup-3"));
}

TEST(MarkdownAnchors, HaveTheOnesThatThePageSets) {
  EXPECT_THAT(MarkdownAnchors("<a id=\"x\"></a> <a id=\"y\"></a>\n"
                              "```html\n<a id=\"z\"></a>\n```\n"),
              ElementsAre("x", "y"));
}

TEST(MarkdownLinks, SaysTheLineOfEachTarget) {
  EXPECT_THAT(MarkdownLinks("[a](b.md) [c\nd](/e#f)\n[g] (h)\n"),
              ElementsAre(FieldsAre("b.md", 1), FieldsAre("/e#f", 2)));
}

TEST(LinkedPath, OfASharedRuleIsItsPathInGroundrules) {
  constexpr std::string_view kBlob =
      "https://github.com/eatnumber1/groundrules/blob/";
  for (std::string_view commit : {"main", "1933e4a"}) {
    EXPECT_EQ(LinkedPath("a/b.md", absl::StrCat(kBlob, commit,
                                                "/docs/rules/style/a.md#x")),
              "docs/rules/style/a.md");
  }
  EXPECT_EQ(LinkedPath("a.md", absl::StrCat(kBlob, "main/README.md")),
            std::nullopt);
}

TEST(LinkedPath, StartsAtTheFileOrAtTheRoot) {
  EXPECT_EQ(LinkedPath("docs/a.md", "b.md"), "docs/b.md");
  EXPECT_EQ(LinkedPath("docs/rules/a.md", ".././c/b.md#x"), "docs/c/b.md");
  EXPECT_EQ(LinkedPath("docs/a.md", "/tools/x.cc#L1"), "tools/x.cc");
  EXPECT_EQ(LinkedPath("a.md", "docs/"), "docs");
  EXPECT_EQ(LinkedPath("a.md", "../b.md"), "../b.md");
  EXPECT_EQ(LinkedPath("a.md", "../../b.md"), "../../b.md");
}

TEST(LinkedPath, IsNoneForAUrlAndAnAnchor) {
  EXPECT_EQ(LinkedPath("a.md", "https://example.com/x"), std::nullopt);
  EXPECT_EQ(LinkedPath("a.md", "mailto:x"), std::nullopt);
  EXPECT_EQ(LinkedPath("a.md", "#here"), std::nullopt);
}

}  // namespace
}  // namespace dcfs
