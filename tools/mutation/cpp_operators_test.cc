// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The operators on trees that are made here. cpp_mutants_test.cc has those
// that clang makes.
#include "tools/mutation/cpp_operators.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/cpp_ast.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/test_ast.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Pair;

// A function whose body has one statement. Each member that is made gives JSON.
class Code {
 public:
  explicit Code(std::string_view source, std::string_view type = "void ()")
      : source_(source), type_(type) {}

  std::string Node(const TestNode &node) const {
    return NodeJson(source_, node);
  }
  std::string Name(std::string_view name) const {
    return ReferenceJson(source_, name);
  }
  std::string Binary(std::string_view text, std::string_view opcode,
                     const std::vector<std::string> &sides) const {
    return Node({.kind = "BinaryOperator",
                 .text = text,
                 .inner = sides,
                 .members = {absl::StrCat(R"("opcode": ")", opcode, R"(")")}});
  }
  std::string Number(std::string_view text) const {
    return Node({.kind = "IntegerLiteral", .text = text});
  }

  // "BEFORE => AFTER" of each mutant that the operator makes.
  std::vector<std::string> Mutants(CppOperator which,
                                   const std::string &statement) {
    std::string json =
        FunctionJson(source_, {.type = type_, .body = {statement}});
    auto dump = AstDump::Parse(json, "a.cc");
    if (!dump.ok() || dump->functions().size() != 1) {
      ADD_FAILURE() << dump.status() << json;
      return {};
    }
    std::array operators = {which};
    std::vector<std::string> shown;
    for (const Mutant &mutant :
         CppMutantsIn(dump->functions()[0], source_, operators, skipped_)) {
      shown.push_back(absl::StrCat(mutant.before, " => ", mutant.replacement));
    }
    return shown;
  }

  const SkippedCounts &skipped() const { return skipped_; }

 private:
  std::string_view source_;
  std::string_view type_;
  SkippedCounts skipped_;
};

TEST(CppOperatorsTest, AComparisonIsFoundBetweenItsSides) {
  auto mutants = [](std::string_view source) {
    Code code(source);
    return code.Mutants(
        CppOperator::kRelational,
        code.Binary(source, "<", {code.Name("aa"), code.Name("bb")}));
  };
  EXPECT_THAT(mutants("(aa) < (bb)"), ElementsAre("< => <="));
  // The first `<` is in a comment, a comment follows it, it is another
  // spelling, or the sides are not in this order.
  for (std::string_view source :
       {"aa /* < */ < bb", "aa < /* c */ bb", "aa lt bb", "bb < aa"}) {
    EXPECT_THAT(mutants(source), IsEmpty()) << source;
  }
}

TEST(CppOperatorsTest, AComparisonNeedsTheSpansOfItsTwoSides) {
  Code code("aa < bb");
  std::string unspelled = code.Node({.kind = "DeclRefExpr"});
  for (const std::vector<std::string> &sides :
       std::vector<std::vector<std::string>>{{code.Name("aa")},
                                             {unspelled, code.Name("bb")},
                                             {code.Name("aa"), unspelled}}) {
    EXPECT_THAT(code.Mutants(CppOperator::kRelational,
                             code.Binary("aa < bb", "<", sides)),
                IsEmpty());
  }
}

TEST(CppOperatorsTest, ANodeOfAHeaderHasNoMutant) {
  Code code("aa < bb");
  std::string side = code.Node({.kind = "DeclRefExpr",
                                .text = "aa",
                                .members = {R"("loc": {"file": "b.h"})"}});
  EXPECT_THAT(
      code.Mutants(CppOperator::kRelational,
                   code.Binary("aa < bb", "<", {side, code.Name("bb")})),
      IsEmpty());
  std::string binary =
      code.Node({.kind = "BinaryOperator",
                 .text = "aa < bb",
                 .inner = {code.Name("aa"), code.Name("bb")},
                 .members = {R"("opcode": "<")", R"("loc": {"file": "b.h"})"}});
  EXPECT_THAT(code.Mutants(CppOperator::kRelational, binary), IsEmpty());
}

// Clang takes the end of a macro of a header for a place of the main file.
TEST(CppOperatorsTest, ASpanThatBeginsWithAnotherTokenIsNotUsed) {
  constexpr std::string_view kSource = "ab cd";
  EXPECT_TRUE(IsSpanOf({.start = 0, .end = 2, .first_token = 2}, kSource));
  for (AstSpan bad : {AstSpan{.start = 9, .end = 10, .first_token = 1},
                      AstSpan{.start = 1, .end = 1, .first_token = 1},
                      AstSpan{.start = 0, .end = 9, .first_token = 2},
                      AstSpan{.start = 2, .end = 5, .first_token = 1},
                      AstSpan{.start = 0, .end = 2, .first_token = 1}}) {
    EXPECT_FALSE(IsSpanOf(bad, kSource)) << bad.start << "-" << bad.end;
  }
  Code code("if (a) {}");
  std::string condition =
      code.Node({.kind = "DeclRefExpr",
                 .members = {R"("range": {"begin": {"offset": 4, "tokLen": 9},
                                 "end": {"offset": 4, "tokLen": 1}})"}});
  EXPECT_THAT(code.Mutants(CppOperator::kNegate,
                           code.Node({.kind = "IfStmt", .inner = {condition}})),
              IsEmpty());
}

TEST(CppOperatorsTest, AStatementWithoutAConditionIsNotNegated) {
  Code code("for (;;) {}");
  std::string none = code.Node({.kind = ""});
  EXPECT_THAT(
      code.Mutants(CppOperator::kNegate,
                   code.Node({.kind = "ForStmt", .inner = {none, none, none}})),
      IsEmpty());
  for (std::string_view kind : {"IfStmt", "ConditionalOperator"}) {
    std::string empty = code.Node({.kind = kind});
    std::string null = code.Node({.kind = kind, .inner = {none}});
    for (CppOperator which : {CppOperator::kNegate, CppOperator::kDropBranch}) {
      EXPECT_THAT(code.Mutants(which, empty), IsEmpty());
      EXPECT_THAT(code.Mutants(which, null), IsEmpty());
    }
  }
}

TEST(CppOperatorsTest, OnlyAnEnumeratorSpelledHereWithAnOppositeIsSwapped) {
  auto mutants = [](std::string_view source, std::string_view name) {
    Code code(source);
    return code.Mutants(
        CppOperator::kEnumSwap,
        code.Node({.kind = "DeclRefExpr",
                   .text = source,
                   .members = {absl::StrCat(
                       R"("referencedDecl": {"kind": "EnumConstantDecl",)",
                       R"("name": ")", name, "\"}")}}));
  };
  EXPECT_THAT(mutants("K::kFound", "kFound"),
              ElementsAre("K::kFound => K::kNegative"));
  EXPECT_THAT(mutants("K::kOther", "kOther"), IsEmpty());
  EXPECT_THAT(mutants("", "kFound"), IsEmpty());
  EXPECT_THAT(mutants("FOUND", "kFound"), IsEmpty());
}

TEST(CppOperatorsTest, ANumberIsNudgedIfItIsPlain) {
  auto mutants = [](std::string_view number) {
    std::string source = absl::StrCat("aa + ", number);
    Code code(source);
    return code.Mutants(
        CppOperator::kConstant,
        code.Binary(source, "+", {code.Name("aa"), code.Number(number)}));
  };
  EXPECT_THAT(mutants("1'0u"),
              ElementsAre("1'0u => 11u", "1'0u => 9u", "1'0u => 0u"));
  EXPECT_THAT(mutants("0"), ElementsAre("0 => 1"));
  for (std::string_view number :
       {"", "0x10", "9999999999999999999999999999999999999999"}) {
    EXPECT_THAT(mutants(number), IsEmpty()) << number;
  }
}

TEST(CppOperatorsTest, TheNumberOfACompoundAssignmentIsNudged) {
  Code code("aa += 5");
  std::string statement = code.Node({.kind = "CompoundAssignOperator",
                                     .text = "aa += 5",
                                     .inner = {code.Number("5")}});
  EXPECT_THAT(code.Mutants(CppOperator::kConstant, statement),
              ElementsAre("5 => 6", "5 => 4", "5 => 0"));
  EXPECT_THAT(code.Mutants(CppOperator::kDeleteStatement, statement),
              ElementsAre("aa += 5 => (void)0"));
}

TEST(CppOperatorsTest, AStatementWithoutAnActStays) {
  Code code("!aa; --aa;");
  auto unary = [&](std::string_view text, std::string_view opcode) {
    return code.Node(
        {.kind = "UnaryOperator",
         .text = text,
         .members = {absl::StrCat(R"("opcode": ")", opcode, R"(")")}});
  };
  EXPECT_THAT(code.Mutants(CppOperator::kDeleteStatement, unary("!aa", "!")),
              IsEmpty());
  EXPECT_THAT(code.Mutants(CppOperator::kDeleteStatement, unary("--aa", "--")),
              ElementsAre("--aa => (void)0"));
}

TEST(CppOperatorsTest, AUsedPhaseCallIsDeletedIfItIsSpelledHere) {
  Code code("s = MarkIt()");
  auto mutants = [&](std::string_view text) {
    std::string call = code.Node({.kind = "CallExpr",
                                  .text = text,
                                  .inner = {code.Name("MarkIt")},
                                  .members = {TypeMember("absl::Status")}});
    return code.Mutants(CppOperator::kDeleteStatement,
                        code.Node({.kind = "DeclStmt", .inner = {call}}));
  };
  EXPECT_THAT(mutants("MarkIt()"), ElementsAre("MarkIt() => absl::OkStatus()"));
  EXPECT_THAT(mutants(""), IsEmpty());
}

TEST(CppOperatorsTest, AReturnWithoutAStatusStays) {
  Code code("return aa", "absl::Status ()");
  auto mutants = [&](const std::vector<std::string> &value) {
    return code.Mutants(CppOperator::kStatusReturn,
                        code.Node({.kind = "ReturnStmt", .inner = value}));
  };
  EXPECT_THAT(mutants({}), IsEmpty());
  EXPECT_THAT(mutants({code.Name("aa")}), IsEmpty());
}

TEST(CppOperatorsTest, ArgumentsAreSwappedIfBothAreSpelledInTheirOrder) {
  Code code("Go(aa, bb)");
  auto argument = [&](std::string_view text) {
    return code.Node(
        {.kind = "DeclRefExpr", .text = text, .members = {TypeMember("int")}});
  };
  auto mutants = [&](const std::string &one, const std::string &other) {
    return code.Mutants(CppOperator::kSwapArguments,
                        code.Node({.kind = "CallExpr",
                                   .text = "Go(aa, bb)",
                                   .inner = {code.Name("Go"), one, other}}));
  };
  EXPECT_THAT(mutants(argument("aa"), argument("bb")),
              ElementsAre("aa, bb => bb, aa"));
  EXPECT_THAT(mutants(argument("bb"), argument("aa")), IsEmpty());
  EXPECT_THAT(mutants(argument(""), argument("aa")), IsEmpty());
  EXPECT_THAT(mutants(argument("aa"), argument("")), IsEmpty());
  std::string by_default =
      code.Node({.kind = "CXXDefaultArgExpr", .members = {TypeMember("int")}});
  EXPECT_THAT(mutants(argument("aa"), by_default), IsEmpty());
  EXPECT_THAT(mutants(by_default, by_default), IsEmpty());
}

TEST(CppOperatorsTest, ABranchThatCannotBeDroppedIsCounted) {
  Code code("if (1) {}");
  auto branch = [&](const std::vector<std::string> &inner,
                    const std::vector<std::string> &members) {
    return code.Mutants(
        CppOperator::kDropBranch,
        code.Node({.kind = "IfStmt", .inner = inner, .members = members}));
  };
  EXPECT_THAT(branch({code.Number("1")}, {}), IsEmpty());
  // A declaration of two variables, of what is none, of one without a name,
  // and of one that a macro spells.
  std::string condition = code.Name("1");
  std::string variable =
      code.Node({.kind = "VarDecl", .members = {R"("name": "x")"}});
  for (const std::vector<std::string> &declared :
       std::vector<std::vector<std::string>>{
           {variable, variable},
           {code.Node({.kind = "BindingDecl"})},
           {code.Node({.kind = "VarDecl"})},
           {variable}}) {
    EXPECT_THAT(
        branch({code.Node({.kind = "DeclStmt", .inner = declared}), condition},
               {"\"hasVar\": true"}),
        IsEmpty());
  }
  EXPECT_THAT(
      code.skipped(),
      ElementsAre(
          Pair("drop-branch: a condition not spelled in this file", 1),
          Pair("drop-branch: a constant condition", 1),
          Pair("drop-branch: a declaration that is not one variable", 3)));
}

}  // namespace
}  // namespace dcfs
