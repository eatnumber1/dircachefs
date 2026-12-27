// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/refusal.h"

#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"
#include "tools/refusal_testonly.h"

namespace dcfs {
namespace {

// What a part must be is a constexpr function, so it is tested here; a
// consteval constructor that finds a part bad does not compile, and the
// repository has no compile-fail harness, so those were checked by hand:
// Phrase(""), Phrase(" x"), Rule(""), Rule("no-slash"), Rule("/a/b.md"),
// Rule("a b/c.md"), and a Phrase or Rule from a char array that is not
// const ("call to consteval function ... is not a constant expression").
static_assert(IsUsableHead("a"));
static_assert(!IsUsableHead(""));
static_assert(!IsUsableHead(" "));
static_assert(!IsUsableHead(" x"));
static_assert(IsPathOfTheTree("tools/BUILD.bazel"));
static_assert(!IsPathOfTheTree(""));
static_assert(!IsPathOfTheTree("no-slash"));
static_assert(!IsPathOfTheTree("/absolute/path.md"));
static_assert(!IsPathOfTheTree("has a space/x.md"));

// A refusal is not built from raw strings, nor a Phrase from a string that
// is not a literal at its head.
static_assert(!std::is_constructible_v<Refusal, const char *, const char *,
                                       const char *>);
static_assert(
    !std::is_constructible_v<Refusal, std::string, std::string, std::string>);
static_assert(!std::is_constructible_v<Phrase, std::string>);
static_assert(!std::is_constructible_v<Rule, std::string>);
static_assert(!std::is_convertible_v<const char *, Rule>);

// The same cases at run time, for the coverage of the two functions.
TEST(RefusalTest, WhatAPartMustBeIsDecidedAtRunTime) {
  for (std::string_view head : {"a", "", " ", " x"}) {
    EXPECT_EQ(IsUsableHead(head), head == "a") << head;
  }
  for (std::string_view path : {"tools/BUILD.bazel", "", "no-slash",
                                "/absolute/path.md", "has a space/x.md"}) {
    EXPECT_EQ(IsPathOfTheTree(path), path == "tools/BUILD.bazel") << path;
  }
}

TEST(RefusalTest, TheTextIsWhatThenTheFixThenTheRule) {
  Refusal refusal(Phrase("the file is missing"),
                  Phrase("create it, then run the check again"),
                  Rule("docs/style.md"));
  EXPECT_EQ(refusal.text(),
            "the file is missing; fix: create it, then run the check again; "
            "see docs/style.md");
}

TEST(RefusalTest, APhraseJoinsItsLiteralHeadAndItsRuntimeParts) {
  std::string label = "//a:b_test";
  constexpr int kCount = 3;
  Refusal refusal(Phrase("test ", label, " has ", kCount, " files"),
                  Phrase("remove ", label), Rule("tools/BUILD.bazel"));
  EXPECT_EQ(refusal.text(),
            "test //a:b_test has 3 files; fix: remove //a:b_test; see "
            "tools/BUILD.bazel");
  EXPECT_EQ(refusal.rule(), "tools/BUILD.bazel");
}

TEST(RefusalTest, APhraseMayOpenWithTheFileItIsAbout) {
  std::string path = "docs/a.md";
  constexpr int kLine = 3;
  EXPECT_EQ(Phrase::About(path, "line ", kLine, " is long").text(),
            "docs/a.md: line 3 is long");
}

TEST(RefusalTest, ARuleNamesAFileOfTheTree) {
  Refusal refusal(Phrase("a"), Phrase("b"),
                  Rule("docs/rules/process/coauthor-trailer.md"));
  EXPECT_EQ(refusal.rule(), "docs/rules/process/coauthor-trailer.md");
}

TEST(RefusalTest, ReportIsOneLinePerRefusalInOrder) {
  std::vector<Refusal> refusals;
  refusals.emplace_back(Phrase("a"), Phrase("b"), Rule("x/c.md"));
  refusals.emplace_back(Phrase("d"), Phrase("e"), Rule("x/f.md"));
  EXPECT_EQ(Report(refusals), "a; fix: b; see x/c.md\nd; fix: e; see x/f.md\n");
  EXPECT_EQ(Report({}), "");
}

TEST(RefusalTestonlyTest, ARuleThatIsAFileOfTheTreePasses) {
  std::vector<Refusal> refusals;
  refusals.emplace_back(Phrase("a"), Phrase("b"), Rule("tools/refusal.h"));
  EXPECT_THAT(TextsOfRealRules(refusals),
              testing::ElementsAre("a; fix: b; see tools/refusal.h"));
}

TEST(RefusalTestonlyTest, ARuleThatIsNoFileFailsTheTest) {
  std::vector<Refusal> refusals;
  refusals.emplace_back(Phrase("a"), Phrase("b"), Rule("tools/gone.md"));
  EXPECT_NONFATAL_FAILURE(
      EXPECT_THAT(TextsOfRealRules(refusals),
                  testing::ElementsAre("a; fix: b; see tools/gone.md")),
      "the refusal cites tools/gone.md, which is no file of the tree in "
      "this test's data: a; fix: b; see tools/gone.md");
}

}  // namespace
}  // namespace dcfs
