// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/cxx_text.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::IsEmpty;
using ::testing::Optional;

std::vector<std::string> CommentsOf(std::string_view text) {
  std::vector<std::string> found;
  for (const CxxComment &comment : CxxComments(text)) {
    found.push_back(absl::StrCat(comment.line, " ", comment.text));
  }
  return found;
}

TEST(CodeTextTest, BlanksCommentsAndLiteralsAndKeepsNewlines) {
  EXPECT_THAT(CodeText("a; // }\nb"), Eq("a;     \nb"));
  EXPECT_THAT(CodeText("a /* {\n} */ b"), Eq("a     \n     b"));
  EXPECT_THAT(CodeText(R"(f("}\"{") + '{' + '\'')"),
              Eq("f(      ) +     +     "));
  EXPECT_THAT(CodeText("'a'"), Eq("   "));
}

TEST(CodeTextTest, KnowsARawString) {
  EXPECT_THAT(CodeText("R\"x(\"})\"\n)x\"; }"), Eq("R       \n   ; }"));
}

TEST(CodeTextTest, KnowsADigitSeparator) {
  EXPECT_THAT(CodeText("1'000 + '{'"), Eq("1'000 +    "));
}

TEST(CodeTextTest, AnUnclosedLiteralEndsWithItsLine) {
  EXPECT_THAT(CodeText("\"ab\ncd"), Eq("   \ncd"));
  EXPECT_THAT(CodeText("/* ab"), Eq("     "));
  EXPECT_THAT(CodeText("a + \"b"), Eq("a +   "));
}

TEST(CodeTextTest, AnRBeforeAnOrdinaryStringIsAName) {
  EXPECT_THAT(CodeText("R\"ab\" c"), Eq("R     c"));
}

TEST(WithoutCommentsTest, KeepsTheLiterals) {
  EXPECT_THAT(WithoutComments("a; // }\n\"// b\" /* c\n */ 'd'"),
              Eq("a;     \n\"// b\"     \n    'd'"));
}

TEST(CxxCommentsTest, HaveTheirFirstLine) {
  EXPECT_THAT(CommentsOf("int a;  // one\n\n/* two\n   more */ int b; // c\n"),
              ElementsAre("1 // one", "3 /* two\n   more */", "4 // c"));
}

TEST(CxxCommentsTest, ABackslashContinuesOne) {
  EXPECT_THAT(CommentsOf("// one \\\nmore\nint a;"),
              ElementsAre("1 // one \\\nmore"));
}

TEST(CxxCommentsTest, OneInALiteralIsNone) {
  EXPECT_THAT(CommentsOf("const char *a = \"// x\";\nconst char *b = R\"(\n"
                         "// x\n)\";\nchar c = '\"'; int n = 1'000;\n"),
              IsEmpty());
}

TEST(ClosingOffsetTest, CountsTheNestedOnes) {
  EXPECT_THAT(ClosingOffset("a{b{c}d}e}", 1, '{', '}'), Optional(7));
  EXPECT_THAT(ClosingOffset("a{b{c}d", 1, '{', '}'), Eq(std::nullopt));
}

}  // namespace
}  // namespace dcfs
