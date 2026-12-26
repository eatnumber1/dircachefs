// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which posts are tips, and what the index of them says.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/abseil_tips/tips_index.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::StartsWith;

TipPost Post(std::string_view name, std::string_view title,
             std::string_view published = "true") {
  return {.name = std::string(name),
          .text = absl::StrCat("---\ntitle: \"", title,
                               "\"\nlayout: tips\npublished: ", published,
                               "\n---\n\nBody of ", name, ".\n")};
}

TEST(IndexTipsTest, TipsAreInTheOrderOfTheirNumbers) {
  EXPECT_THAT(
      IndexTips({Post("2017-10-20-totw-122.md",
                      "Tip of the Week #122: Test Fixtures"),
                 Post("2017-09-26-totw-1.md", "Tip of the Week #1: A: B")}),
      IsOkAndHolds(FieldsAre("1\tA: B\t_posts/2017-09-26-totw-1.md\n"
                             "122\tTest Fixtures\t_posts/2017-10-20-totw-122.md"
                             "\n",
                             "# TotW #1: A: B\n\n"
                             "Body of 2017-09-26-totw-1.md.\n\n"
                             "# TotW #122: Test Fixtures\n\n"
                             "Body of 2017-10-20-totw-122.md.\n")));
}

TEST(IndexTipsTest, ATitleIsPlainText) {
  ASSERT_OK_AND_ASSIGN(
      TipsIndex tips,
      IndexTips({Post("2017-09-26-totw-1.md",
                      "Tip of the Week #1: <code>T&lt;U&gt;</code> &amp;&amp;"
                      "lt;")}));
  EXPECT_THAT(tips.index, StartsWith("1\tT<U> &&lt;\t"));
  EXPECT_THAT(IndexTips({Post("2017-09-26-totw-1.md",
                              "Tip of the Week #1: A &mdash; B")}),
              StatusIs(absl::StatusCode::kUnimplemented, HasSubstr("&mdash;")));
}

TEST(IndexTipsTest, AnUnpublishedTipIsLeftOut) {
  EXPECT_THAT(IndexTips({Post("2019-11-25-totw-122.md",
                              "Tip of the Week #122: Maps", "false")}),
              IsOkAndHolds(FieldsAre("", "")));
}

TEST(IndexTipsTest, OfATipPublishedTwiceTheLaterFileCounts) {
  TipPost old = Post("2018-01-25-totw-3.md", "Tip of the Week #3: Old");
  TipPost recent = Post("2022-11-16-totw-3.md", "Tip of the Week #3: New");
  for (const std::vector<TipPost> &posts :
       {std::vector<TipPost>{old, recent}, std::vector<TipPost>{recent, old}}) {
    ASSERT_OK_AND_ASSIGN(TipsIndex tips, IndexTips(posts));
    EXPECT_EQ(tips.index, "3\tNew\t_posts/2022-11-16-totw-3.md\n");
  }
}

TEST(IndexTipsTest, WhatIsNoTipIsAnError) {
  EXPECT_THAT(IndexTips({Post("2018-01-25-fast-3.md", "Performance #3: A")}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("fast-3.md is not a tip")));
  EXPECT_THAT(IndexTips({{.name = "2018-01-25-totw-3.md", .text = "text\n"}}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("totw-3.md is not a tip")));
  EXPECT_THAT(IndexTips({Post("2018-01-25-totw-3.md", "no number")}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("totw-3.md has no title")));
}

TEST(MakeIndexTest, WritesTheTwoFiles) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("index"));
  std::string post = absl::StrCat(directory, "/2017-09-26-totw-1.md");
  std::string index = absl::StrCat(directory, "/index.tsv");
  std::string tips = absl::StrCat(directory, "/tips.md");
  std::string program = ScriptPathFromEnv("MAKE_INDEX");
  ASSERT_THAT(
      ScriptWriteFile(
          post, Post("2017-09-26-totw-1.md", "Tip of the Week #1: A").text),
      IsOk());
  EXPECT_THAT(RunScript(program, {index, tips, post}),
              IsOkAndHolds(FieldsAre(0, "")));
  EXPECT_THAT(ScriptReadFile(index),
              IsOkAndHolds("1\tA\t_posts/2017-09-26-totw-1.md\n"));
  EXPECT_THAT(ScriptReadFile(tips),
              IsOkAndHolds("# TotW #1: A\n\nBody of 2017-09-26-totw-1.md.\n"));

  EXPECT_THAT(RunScript(program, {index, tips}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("usage: "))));
  EXPECT_THAT(RunScript(program, {index, tips, "/no/such/post"}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("/no/such/post"))));
  EXPECT_THAT(RunScript(program, {index, tips, index}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("is not a tip"))));
  EXPECT_THAT(RunScript(program, {"/no/such/index", tips, post}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("/no/such/index"))));
}

}  // namespace
}  // namespace dcfs
