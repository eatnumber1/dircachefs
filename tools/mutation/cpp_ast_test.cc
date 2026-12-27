// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/cpp_ast.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/test_ast.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::SizeIs;

// The only node below the body of the only function, whose members these are.
std::optional<AstNode> NodeOf(const std::vector<std::string> &members) {
  auto dump = AstDump::Parse(
      FunctionJson("", {.body = {NodeJson(
                            "", {.kind = "CallExpr", .members = members})}}),
      "a.cc");
  if (!dump.ok() || dump->functions().size() != 1) {
    ADD_FAILURE() << dump.status();
    return std::nullopt;
  }
  std::vector<AstRef> nodes = dump->functions()[0].Subtree();
  return AstNode(*nodes.back().operator->());
}

// The span of a node of that range.
std::optional<AstSpan> SpanOf(std::string_view range) {
  std::optional<AstNode> node = NodeOf({absl::StrCat("\"range\": ", range)});
  return node.has_value() ? node->span : std::nullopt;
}

TEST(AstDumpTest, TakesTheFunctionsWithABodyInTheMainFile) {
  std::string dump =
      absl::StrCat(FunctionJson("", {.name = "F"}),
                   R"js({"kind": "FunctionDecl", "name": "Declared", "inner": [
             {"kind": "ParmVarDecl"}]
}
{"kind": "CXXConstructorDecl", "name": "C", "inner": [{"kind": "CompoundStmt"}]
}
{"kind": "CXXDestructorDecl", "name": "~C", "inner": [{"kind": "CompoundStmt"}]
}
{"kind": "FunctionDecl", "name": "Header", "loc": {"file": "b.h"}, "inner": [
  {"kind": "CompoundStmt"}]
})js");
  ASSERT_OK_AND_ASSIGN(AstDump parsed, AstDump::Parse(dump, "a.cc"));
  std::vector<std::string> names;
  for (AstRef function : parsed.functions()) names.push_back(function->name);
  EXPECT_THAT(names, ElementsAre("F", "C", "~C"));
}

TEST(AstDumpTest, RefusesWhatIsNotJson) {
  EXPECT_THAT(AstDump::Parse("{\n", "a.cc"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the AST dump of a.cc: ")));
}

TEST(AstDumpTest, ReadsTheFlagsOfAnIf) {
  EXPECT_THAT(NodeOf({"\"hasInit\": true", "\"hasVar\": false"}),
              Optional(AllOf(Field(&AstNode::has_init, true),
                             Field(&AstNode::has_var, false),
                             Field(&AstNode::constant_if, false))));
  for (std::string_view flag : {"isConstexpr", "isConsteval"}) {
    EXPECT_THAT(NodeOf({absl::StrCat("\"", flag, "\": true")}),
                Optional(Field(&AstNode::constant_if, true)))
        << flag;
  }
}

TEST(AstDumpTest, ASpanGoesToTheEndOfItsLastToken) {
  EXPECT_THAT(
      SpanOf(R"js({"begin": {"offset": 3, "tokLen": 2},
                           "end": {"offset": 9, "tokLen": 4}})js"),
      Optional(AllOf(Field(&AstSpan::start, 3), Field(&AstSpan::end, 13),
                     Field(&AstSpan::first_token, 2))));
}

TEST(AstDumpTest, ARangeWithoutAPlaceIsNoSpan) {
  for (std::string_view range :
       {R"js({})js", R"js({"begin": {"offset": 1}})js",
        R"js({"begin": {}, "end": {"offset": 1}})js",
        R"js({"begin": {"offset": 1}, "end": {}})js"}) {
    EXPECT_EQ(SpanOf(range), std::nullopt) << range;
  }
}

// One end of a range at the use and at the spelling, of `file`.
std::string InMacro(std::string_view use, int spelling,
                    std::string_view file = "a.cc") {
  return absl::StrCat(R"({"spellingLoc": {"file": ")", file, R"(", "offset": )",
                      spelling, R"(, "tokLen": 1})", use.empty() ? "" : ", ",
                      use, "}");
}

TEST(AstDumpTest, ARangeInAMacroIsThatOfItsArgument) {
  constexpr std::string_view kUse =
      R"("expansionLoc": {"file": "a.cc", "offset": 5})";
  constexpr std::string_view kOtherUse =
      R"("expansionLoc": {"file": "a.cc", "offset": 6})";
  auto range = [](std::string_view begin, std::string_view end) {
    return absl::StrCat("{\"begin\": ", begin, ", \"end\": ", end, "}");
  };
  EXPECT_THAT(
      SpanOf(range(InMacro(kUse, 10), InMacro(kUse, 12))),
      Optional(AllOf(Field(&AstSpan::start, 10), Field(&AstSpan::end, 13))));
  for (const std::string &bad :
       {range(InMacro(kUse, 10), R"({"offset": 12, "tokLen": 1})"),
        range(InMacro("", 10), InMacro(kUse, 12)),
        range(InMacro(kUse, 10), InMacro("", 12)),
        range(InMacro(kUse, 10), InMacro(kOtherUse, 12)),
        range(InMacro(kUse, 10, "b.h"), InMacro(kUse, 12)),
        range(InMacro(kUse, 10), InMacro(kUse, 12, "b.h"))}) {
    EXPECT_EQ(SpanOf(bad), std::nullopt) << bad;
  }
}

TEST(AstDumpTest, ANodeThatEndsInAnotherFileIsNotInTheMainOne) {
  EXPECT_THAT(NodeOf({R"js("range": {"begin": {"offset": 1},
                      "end": {"file": "b.h", "offset": 2}})js"}),
              Optional(Field(&AstNode::in_main_file, false)));
}

TEST(AstRefTest, ANodeWithoutChildrenHasNoCalleeAndIsNotUnwrapped) {
  AstTree tree(1);
  tree[0].kind = AstKind::kCallExpr;
  tree[0].subtree_end = 1;
  AstRef call(tree, 0);
  EXPECT_THAT(call.Children(), IsEmpty());
  EXPECT_THAT(call.Subtree(), SizeIs(1));
  EXPECT_FALSE(call.FirstChild().has_value());
  EXPECT_THAT(CalleeName(call), IsEmpty());
  EXPECT_EQ(Unwrapped(call, {AstKind::kCallExpr}).index(), 0);
}

}  // namespace
}  // namespace dcfs
