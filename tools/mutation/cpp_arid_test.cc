// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/cpp_arid.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/cpp_ast.h"
#include "tools/mutation/test_ast.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// The texts of the arid parts of `source`, as a function without a span.
std::vector<std::string> AridTexts(const CppAridRules &rules,
                                   std::string_view source) {
  AstTree tree(1);
  tree[0].subtree_end = 1;
  std::vector<std::string> texts;
  for (const AridSpan &span : rules.SpansIn(AstRef(tree, 0), MaskCpp(source))) {
    texts.emplace_back(source.substr(span.start, span.end - span.start));
  }
  return texts;
}

TEST(CppAridTest, CommentsAndLiteralsAreMasked) {
  EXPECT_EQ(MaskCpp("a // b\n\"c\\\"d\" 'e' /* f\n */ g"),
            "a     \n               \n    g");
  EXPECT_EQ(MaskCpp("a \"b"), "a   ");
  EXPECT_EQ(MaskCpp("\"a\"\"b\"c"), "      c");
  EXPECT_EQ(MaskCpp("a /* b"), "a     ");
}

TEST(CppAridTest, AMacroIsAridToTheEndOfItsStatement) {
  ASSERT_OK_AND_ASSIGN(CppAridRules rules,
                       CppAridRules::Parse("# c\n\nmacro LOG LOG_IF | text\n"
                                           "macro-stream CHECK | message\n"));
  EXPECT_THAT(
      AridTexts(rules,
                "void f() {\n  // LOG(INFO) << x;\n  s = \"LOG(INFO) << y\";\n"
                "  LOG(INFO) << [] { return 1; }();\n  VLOG(1) << a;\n"
                "  LOG_IF (a, b) << c;\n}\n#define X LOG(INFO)\n"),
      ElementsAre("LOG(INFO) << [] { return 1; }()", "LOG_IF (a, b) << c"));
  EXPECT_THAT(AridTexts(rules, "CHECK(a == b) << c;"), ElementsAre(" << c"));
  // The block ends before the statement does.
  EXPECT_THAT(AridTexts(rules, "{ LOG(INFO) }"), ElementsAre("LOG(INFO) "));
  EXPECT_THAT(AridTexts(rules, "LOG(INFO"), IsEmpty());
}

TEST(CppAridTest, AMacroIsFoundByItsWholeName) {
  ASSERT_OK_AND_ASSIGN(CppAridRules rules,
                       CppAridRules::Parse("macro LOG | text\n"));
  EXPECT_THAT(
      AridTexts(rules, "MY_LOG(1); a.LOG(2); B::LOG(3); LOG(f(4)) << 5"),
      ElementsAre("LOG(f(4)) << 5"));
}

// The arid parts of `a.cc`, whose function has the statement.
std::vector<std::string> StreamedTexts(std::string_view source,
                                       const std::string &statement) {
  auto dump =
      AstDump::Parse(FunctionJson(source, {.body = {statement}}), "a.cc");
  auto rules = CppAridRules::Parse(
      "stream-head ^Other$ | other\nstream-head ^Make$ | message\n");
  if (!dump.ok() || !rules.ok()) {
    ADD_FAILURE() << dump.status() << rules.status();
    return {};
  }
  std::vector<std::string> texts;
  for (const AridSpan &span :
       rules->SpansIn(dump->functions().at(0), MaskCpp(source))) {
    texts.emplace_back(source.substr(span.start, span.end - span.start));
  }
  return texts;
}

constexpr std::string_view kSource = "Make() << aa";

TEST(CppAridTest, WhatIsStreamedIntoACallIsAridAfterIt) {
  auto call = [&](std::string_view text) {
    return NodeJson(kSource, {.kind = "CallExpr",
                              .text = text,
                              .inner = {ReferenceJson(kSource, "Make")}});
  };
  auto shift = [&](const std::vector<std::string> &operands,
                   std::string_view name = "operator<<",
                   std::string_view text = kSource,
                   const std::vector<std::string> &members = {}) {
    std::vector<std::string> inner = {ReferenceJson("", name)};
    inner.insert(inner.end(), operands.begin(), operands.end());
    return NodeJson(kSource, {.kind = "CXXOperatorCallExpr",
                              .text = text,
                              .inner = inner,
                              .members = members});
  };
  std::string aa = ReferenceJson(kSource, "aa");
  EXPECT_THAT(StreamedTexts(kSource, shift({call("Make()"), aa})),
              ElementsAre(" << aa"));
  // A call without a place, another operator, one with one operand, a
  // statement without a place, one of a header and one whose first token is
  // not what clang says.
  for (const std::string &statement :
       {shift({call(""), aa}), shift({call("Make()"), aa}, "operator=="),
        shift({call("Make()")}), shift({call("Make()"), aa}, "operator<<", ""),
        shift({call("Make()"), aa}, "operator<<", kSource,
              {R"("loc": {"file": "b.h"})"}),
        shift({call("Make()"), aa}, "operator<<", "",
              {R"("range": {"begin": {"offset": 0, "tokLen": 9},
                            "end": {"offset": 11, "tokLen": 1}})"})}) {
    EXPECT_THAT(StreamedTexts(kSource, statement), IsEmpty()) << statement;
  }
}

TEST(CppAridTest, AFunctionIsAridByItsNameOrARegex) {
  ASSERT_OK_AND_ASSIGN(CppAridRules rules,
                       CppAridRules::Parse("function ToString | text\n"
                                           "function-regex ^A$|^B | why\n"));
  EXPECT_EQ(rules.FunctionReason("ToString"), "text");
  EXPECT_EQ(rules.FunctionReason("Bee"), "why");
  EXPECT_EQ(rules.FunctionReason("AB"), "");
}

TEST(CppAridTest, ABadRuleIsAnError) {
  for (std::string_view bad :
       {"macro LOG\n", "macro LOG | \n", "macro | why\n",
        "nonsense LOG | because\n", "function-regex ( | why\n"}) {
    EXPECT_THAT(
        CppAridRules::Parse(bad),
        StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("arid.txt:1: ")))
        << bad;
  }
}

TEST(CppAridTest, TheRulesOfTheTreeAreRead) {
  ASSERT_OK_AND_ASSIGN(std::string rules,
                       ScriptReadFile(ScriptPathFromEnv("ARID")));
  EXPECT_THAT(CppAridRules::Parse(rules), IsOk());
}

}  // namespace
}  // namespace dcfs
