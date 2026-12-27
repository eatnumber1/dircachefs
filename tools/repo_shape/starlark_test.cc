// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/starlark.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsNull;
using ::testing::Pointee;
using ::testing::ResultOf;

std::string_view KindName(StarlarkKind kind) {
  switch (kind) {
    case StarlarkKind::kBlock:
      return "block";
    case StarlarkKind::kDef:
      return "def";
    case StarlarkKind::kLambda:
      return "lambda";
    case StarlarkKind::kParameter:
      return "parameter";
    case StarlarkKind::kIf:
      return "if";
    case StarlarkKind::kFor:
      return "for";
    case StarlarkKind::kReturn:
      return "return";
    case StarlarkKind::kFlow:
      return "flow";
    case StarlarkKind::kAssign:
      return "assign";
    case StarlarkKind::kCall:
      return "call";
    case StarlarkKind::kKeyword:
      return "keyword";
    case StarlarkKind::kAttribute:
      return "attribute";
    case StarlarkKind::kIndex:
      return "index";
    case StarlarkKind::kOperator:
      return "operator";
    case StarlarkKind::kList:
      return "list";
    case StarlarkKind::kDict:
      return "dict";
    case StarlarkKind::kTuple:
      return "tuple";
    case StarlarkKind::kName:
      return "name";
    case StarlarkKind::kString:
      return "string";
    case StarlarkKind::kConstant:
      return "constant";
  }
}

// `call(name:f string:x)` for `f("x")`.
// NOLINTBEGIN(misc-no-recursion): the texts below nest a few levels deep.
std::string Written(const StarlarkNode &node) {
  std::string written(KindName(node.kind));
  if (!node.text.empty()) absl::StrAppend(&written, ":", node.text);
  if (node.children.empty()) return written;
  return absl::StrCat(written, "(",
                      absl::StrJoin(node.children, " ",
                                    [](std::string *absl_nonnull out,
                                       const StarlarkNode &child) {
                                      absl::StrAppend(out, Written(child));
                                    }),
                      ")");
}
// NOLINTEND(misc-no-recursion)

// What `text` is read as, without the block of the file, or the error.
std::string Read(std::string_view text) {
  absl::StatusOr<StarlarkNode> file = ParseStarlark(text);
  if (!file.ok()) {
    return file.status().ToString(absl::StatusToStringMode::kWithNoExtraData);
  }
  return absl::StrJoin(
      file->children, " ",
      [](std::string *absl_nonnull out, const StarlarkNode &child) {
        absl::StrAppend(out, Written(child));
      });
}

TEST(ParseStarlark, ReadsCalls) {
  EXPECT_EQ(Read("f()"), "call(name:f)");
  EXPECT_EQ(Read("f(1, a = 2, *b, **c)\n"),
            "call(name:f constant:1 keyword:a(constant:2) keyword:*(name:b) "
            "keyword:**(name:c))");
  EXPECT_EQ(Read("native.f(\n    a == b,\n)\n"),
            "call(attribute:f(name:native) operator(name:a name:b))");
}

TEST(ParseStarlark, ReadsStrings) {
  EXPECT_EQ(Read(R"(["a", 'b"', "\"\\\n\t\r\'"])"),
            "list(string:a string:b\" string:\"\\\n\t\r')");
  EXPECT_EQ(Read(R"(r"\d\"" + b"x\d")"), R"(operator(string:\d\" string:x\d))");
  EXPECT_EQ(Read("\"\"\"a\n\"b\" \\\nc\"\"\"\n"), "string:a\n\"b\" c");
  EXPECT_EQ(Read("'''a'b'''\n"), "string:a'b");
  EXPECT_EQ(Read("\"# no comment\"  # a comment\n"), "string:# no comment");
}

TEST(ParseStarlark, ReadsCollections) {
  EXPECT_EQ(Read("[]"), "list");
  EXPECT_EQ(Read("[None, True, 0x1F, 1.5]"),
            "list(constant:None constant:True constant:0x1F constant:1.5)");
  EXPECT_EQ(Read("{'a': 1, 'b': [],}"),
            "dict(string:a constant:1 string:b list)");
  EXPECT_EQ(Read("[()]"), "list(tuple)");
  EXPECT_EQ(Read("(a)"), "name:a");
  EXPECT_EQ(Read("(not a)"), "operator(name:a)");
  EXPECT_EQ(Read("(a,)"), "tuple(name:a)");
  EXPECT_EQ(Read("(a, b)"), "tuple(name:a name:b)");
  EXPECT_EQ(Read("(a, 'b')"), "tuple(name:a string:b)");
  EXPECT_EQ(Read("[x for x in y if x]"),
            "list(name:x for(name:x name:y) name:x)");
  EXPECT_EQ(Read("{k: v for k, v in d.items()}"),
            "dict(name:k name:v for(tuple(name:k name:v) "
            "call(attribute:items(name:d))))");
}

TEST(ParseStarlark, ReadsOperators) {
  EXPECT_EQ(Read("a + b % c"), "operator(name:a name:b name:c)");
  EXPECT_EQ(Read("a not in b and not c"),
            "operator(name:a name:b operator(name:c))");
  EXPECT_EQ(Read("-1"), "operator(constant:1)");
  EXPECT_EQ(Read("a if b else c"), "operator(name:a name:b name:c)");
  EXPECT_EQ(Read("a[1]"), "index(name:a constant:1)");
  EXPECT_EQ(Read("a[:-1]"), "index(name:a operator(constant:1))");
  EXPECT_EQ(Read("a[1:2:3]"), "index(name:a constant:1 constant:2 constant:3)");
  EXPECT_EQ(Read("lambda x, y = 1: x"),
            "lambda(parameter:x parameter:y(constant:1) name:x)");
}

TEST(ParseStarlark, ReadsStatements) {
  EXPECT_EQ(Read("a = b"), "assign:=(name:a name:b)");
  EXPECT_EQ(Read("a, b = c, d\n"),
            "assign:=(tuple(name:a name:b) tuple(name:c name:d))");
  EXPECT_EQ(Read("a += 1; b\n"), "assign:+=(name:a constant:1) name:b");
  EXPECT_EQ(Read("a;\n"), "name:a");
  EXPECT_EQ(Read("a = \\\n    b\n"), "assign:=(name:a name:b)");
}

TEST(ParseStarlark, ReadsDefs) {
  EXPECT_EQ(Read("def f(a, *, b = 1, **c):\n    return a\n"),
            "def:f(parameter:a parameter:* parameter:b(constant:1) "
            "parameter:**c block(return(name:a)))");
  EXPECT_EQ(Read("def f(*a): return\n"), "def:f(parameter:*a block(return))");
  EXPECT_EQ(Read("def f():\n    pass\n\n  # A comment.\n    return;\ng()\n"),
            "def:f(block(flow:pass return)) call(name:g)");
}

TEST(ParseStarlark, ReadsBranchesAndLoops) {
  EXPECT_EQ(Read("if a:\n  b\nelif c:\n  d\nelse:\n  e\n"),
            "if(name:a block(name:b) name:c block(name:d) block(name:e))");
  EXPECT_EQ(Read("for a, b in c:\n  if a:\n    continue\n  break"),
            "for(tuple(name:a name:b) name:c block(if(name:a "
            "block(flow:continue)) flow:break))");
  EXPECT_EQ(Read("for a in b if c else d, e:\n  f"),
            "for(name:a tuple(operator(name:b name:c name:d) name:e) "
            "block(name:f))");
}

TEST(ParseStarlark, ReadsAFileWithoutStatements) {
  EXPECT_EQ(Read(""), "");
  EXPECT_EQ(Read("\n# A comment.\n   \n   # The last"), "");
}

TEST(ParseStarlark, GivesTheLineThatANodeStartsAt) {
  ASSERT_OK_AND_ASSIGN(StarlarkNode file,
                       ParseStarlark("# one\n'''\n\n'''\nf(\n  a,\n\n  b)\n"));
  auto starts_at = [](int line) { return Field(&StarlarkNode::line, line); };
  EXPECT_THAT(file.children, ElementsAre(starts_at(2), starts_at(5)));
  EXPECT_THAT(file.children.back().children,
              ElementsAre(starts_at(5), starts_at(6), starts_at(8)));
}

TEST(ParseStarlark, RefusesWhatIsNoStarlark) {
  struct Case {
    std::string_view text;
    std::string_view error;
  };
  std::vector<Case> cases = {
      {.text = "f(", .error = "line 1: a bracket is not closed"},
      {.text = "a\n\"b\n", .error = "line 2: a string has no end"},
      {.text = "'''b", .error = "line 1: a string has no end"},
      {.text = "f('b", .error = "line 1: a string has no end"},
      {.text = "a ? b", .error = "line 1: `?` starts no token"},
      {.text = "\tf()", .error = "line 1: `\t` starts no token"},
      {.text = "if a:\n    b\n  c\n",
       .error = "line 3: the indentation fits no line above"},
      {.text = "f(a b)", .error = "line 1: `b` is where `)` should be"},
      {.text = "f(a '=')", .error = "line 1: `=` is where `)` should be"},
      {.text = "f(a '+')", .error = "line 1: `+` is where `)` should be"},
      {.text = "(if)", .error = "line 1: `if` is where `)` should be"},
      {.text = "def f(a b): pass", .error = "`b` is where `)` should be"},
      {.text = "[a b]", .error = "`b` is where `]` should be"},
      {.text = "{a}", .error = "`}` is where `:` should be"},
      {.text = "a[1", .error = "a bracket is not closed"},
      {.text = "f)", .error = "`)` is where the end of a statement"},
      {.text = "a b", .error = "`b` is where the end of a statement"},
      {.text = "import os", .error = "`import` is where a name should be"},
      {.text = "while a: b", .error = "`while` is where a name should be"},
      {.text = "def 1(): pass", .error = "`1` is where a name should be"},
      {.text = "if a:\nb\n", .error = "`b` is where an indented line"},
      {.text = "a not b", .error = "`b` is where `in` should be"},
      {.text = "a if b", .error = "is where `else` should be"},
  };
  for (const Case &test : cases) {
    EXPECT_THAT(
        ParseStarlark(test.text),
        StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(test.error)))
        << test.text;
  }
}

TEST(CalledName, IsTheLastPartOfTheFunction) {
  ASSERT_OK_AND_ASSIGN(StarlarkNode file,
                       ParseStarlark("f()\nnative.g()\nh[0]()\n"));
  EXPECT_THAT(file.children,
              ElementsAre(ResultOf(CalledName, "f"), ResultOf(CalledName, "g"),
                          ResultOf(CalledName, "")));
}

TEST(NodesOfKind, GivesThemInTheirOrder) {
  ASSERT_OK_AND_ASSIGN(StarlarkNode file, ParseStarlark("a(b(c), [d])\ne\n"));
  auto reads = [](std::string_view name) {
    return Pointee(Field(&StarlarkNode::text, name));
  };
  EXPECT_THAT(
      NodesOfKind(file, StarlarkKind::kName),
      ElementsAre(reads("a"), reads("b"), reads("c"), reads("d"), reads("e")));
}

TEST(CallsOf, WantsThePlainName) {
  ASSERT_OK_AND_ASSIGN(StarlarkNode file,
                       ParseStarlark("f()\nnative.f()\ng(f(1))\nf\n"));
  EXPECT_THAT(CallsOf(file, "f"),
              ElementsAre(Pointee(Field(&StarlarkNode::line, 1)),
                          Pointee(Field(&StarlarkNode::line, 3))));
}

TEST(KeywordArgument, IsTheValue) {
  ASSERT_OK_AND_ASSIGN(StarlarkNode file, ParseStarlark("f(a, b = 'c')\n"));
  const StarlarkNode &call = file.children.front();
  EXPECT_THAT(KeywordArgument(call, "b"),
              Pointee(Field(&StarlarkNode::text, "c")));
  EXPECT_THAT(KeywordArgument(call, "a"), IsNull());
}

}  // namespace
}  // namespace dcfs
