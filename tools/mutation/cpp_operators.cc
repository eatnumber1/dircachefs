// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/cpp_operators.h"

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/numeric/int128.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "re2/re2.h"
#include "tools/mutation/cpp_ast.h"
#include "tools/mutation/mutant.h"

namespace dcfs {
namespace {

constexpr std::string_view kOkStatus = "absl::OkStatus()";
constexpr std::string_view kErrorStatus = "absl::InternalError(\"mutant\")";

// A text and what it becomes.
using Replacement = std::pair<std::string_view, std::string_view>;

std::string_view Replaced(std::initializer_list<Replacement> replacements,
                          std::string_view text) {
  for (const auto &[from, to] : replacements) {
    if (from == text) return to;
  }
  return "";
}

const RE2 &TokenRegex() {
  static const absl::NoDestructor<RE2> kToken(
      R"re((?s)([A-Za-z_]\w*|\d[\w.']*|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|)re"
      R"re(::|->|&&|\|\||\+\+|--|<<=?|>>=?|[-+*/%&|^!<>=]=?|.))re",
      RE2::Latin1);
  return *kToken;
}

bool IsSpace(char c) {
  return absl::ascii_isspace(static_cast<unsigned char>(c));
}

AstRef StatementUnder(AstRef node) {
  return Unwrapped(node,
                   {AstKind::kExprWithCleanups, AstKind::kBindTemporaryExpr,
                    AstKind::kImplicitCastExpr, AstKind::kCStyleCastExpr});
}

// Whether a node that is a statement does something: a call, an assignment, an
// increment.
bool HasAct(AstRef statement) {
  AstRef inner = StatementUnder(statement);
  if (inner->kind == AstKind::kBinaryOperator) return inner->opcode == "=";
  if (inner->kind == AstKind::kUnaryOperator) {
    return inner->opcode == "++" || inner->opcode == "--";
  }
  return IsCall(inner->kind) || inner->kind == AstKind::kOperatorCallExpr ||
         inner->kind == AstKind::kCompoundAssignOperator;
}

// The word of an operator's name for the statement whose condition it changes.
std::string_view ConditionWord(AstKind kind) {
  if (kind == AstKind::kIfStmt) return "if";
  if (kind == AstKind::kWhileStmt) return "while";
  if (kind == AstKind::kForStmt) return "for";
  if (kind == AstKind::kConditionalOperator) return "?:";
  return "";
}

class FunctionMutants {
 public:
  FunctionMutants(AstRef function, std::string_view source,
                  SkippedCounts &skipped)
      : function_(function), source_(source), skipped_(skipped) {}

  std::vector<Mutant> Find(std::span<const CppOperator> operators) && {
    for (AstRef child : function_.Children()) {
      if (child->kind != AstKind::kCompoundStmt) continue;
      body_ = child.index();
      for (AstRef node : child.Subtree()) {
        if (!node->in_main_file) continue;
        for (CppOperator which : operators) Visit(which, node);
      }
    }
    return std::move(mutants_);
  }

 private:
  struct Text {
    size_t start = 0;
    size_t end = 0;
    std::string_view text;
  };

  void Visit(CppOperator which, AstRef node) {
    operator_ = which;
    switch (which) {
      case CppOperator::kRelational:
        ReplaceOperator(node, {{"<", "<="},
                               {"<=", "<"},
                               {">", ">="},
                               {">=", ">"},
                               {"==", "!="},
                               {"!=", "=="}});
        break;
      case CppOperator::kLogical:
        ReplaceOperator(node, {{"&&", "||"}, {"||", "&&"}});
        break;
      case CppOperator::kNegate:
        Negate(node);
        break;
      case CppOperator::kEnumSwap:
        SwapEnumerator(node);
        break;
      case CppOperator::kConstant:
        NudgeConstant(node);
        break;
      case CppOperator::kDeleteStatement:
        DeleteStatement(node);
        break;
      case CppOperator::kStatusReturn:
        ReplaceReturn(node);
        break;
      case CppOperator::kSwapArguments:
        SwapArguments(node);
        break;
      case CppOperator::kDropBranch:
        DropBranch(node);
        break;
    }
  }

  // The text of the node, if its span can be used.
  std::optional<Text> TextOf(AstRef node) const {
    if (!node->in_main_file || !node->span.has_value() ||
        !IsSpanOf(*node->span, source_)) {
      return std::nullopt;
    }
    size_t start = node->span->start;
    size_t end = node->span->end;
    return Text{
        .start = start, .end = end, .text = source_.substr(start, end - start)};
  }

  void Add(std::string op, const Text &at, std::string replacement) {
    mutants_.push_back(
        {.operator_name = std::string(CppOperatorName(operator_)),
         .op = std::move(op),
         .start = at.start,
         .end = at.end,
         .replacement = std::move(replacement),
         .before = std::string(at.text)});
  }

  void Skip(std::string_view reason) {
    ++skipped_[absl::StrCat(CppOperatorName(operator_), ": ", reason)];
  }

  // The nearest node above that is none of `kinds`. The body, a compound
  // statement, is above each node that is asked for.
  static AstRef Above(AstRef node, std::initializer_list<AstKind> kinds) {
    do {
      node = node.Parent();
    } while (absl::c_linear_search(kinds, node->kind));
    return node;
  }

  bool InLambda(AstRef node) const {
    while (node.index() != body_) {
      node = node.Parent();
      if (node->kind == AstKind::kLambdaExpr) return true;
    }
    return false;
  }

  void ReplaceOperator(AstRef node,
                       std::initializer_list<Replacement> replacements) {
    if (node->kind != AstKind::kBinaryOperator) return;
    std::string_view replacement = Replaced(replacements, node->opcode);
    std::vector<AstRef> sides = node.Children();
    if (replacement.empty() || sides.size() != 2) return;
    std::optional<Text> left = TextOf(sides[0]);
    std::optional<Text> right = TextOf(sides[1]);
    if (!left.has_value() || !right.has_value() || left->end > right->start) {
      return;
    }
    // Between the two are parentheses, the operator and maybe a comment, which
    // could have the operator in it.
    std::string_view gap = source_.substr(left->end, right->start - left->end);
    size_t at = gap.find(node->opcode);
    if (at == std::string_view::npos) return;
    auto is_gap = [](char c) { return IsSpace(c) || c == '(' || c == ')'; };
    if (!absl::c_all_of(gap.substr(0, at), is_gap) ||
        !absl::c_all_of(gap.substr(at + node->opcode.size()), is_gap)) {
      return;
    }
    size_t start = left->end + at;
    Add(absl::StrCat(CppOperatorName(operator_), " ", node->opcode),
        {.start = start,
         .end = start + node->opcode.size(),
         .text = node->opcode},
        std::string(replacement));
  }

  void Negate(AstRef node) {
    std::string_view word = ConditionWord(node->kind);
    if (word.empty() || node->has_var) return;
    // A for has its initializer, a declared condition, its condition, its
    // increment and its body; a part that is absent is a null node.
    constexpr size_t kForCondition = 2;
    size_t at = node->has_init ? 1 : 0;
    if (node->kind == AstKind::kForStmt) at = kForCondition;
    std::vector<AstRef> parts = node.Children();
    if (at >= parts.size() || parts[at]->kind == AstKind::kNone) return;
    std::optional<Text> condition = TextOf(parts[at]);
    if (!condition.has_value()) return;
    Add(absl::StrCat("negate-", word), *condition,
        absl::StrCat("!(", condition->text, ")"));
  }

  // The enumerators of the cache's records that say present or absent.
  void SwapEnumerator(AstRef node) {
    if (node->kind != AstKind::kDeclRefExpr || !node->enumerator) return;
    std::string_view other = Replaced({{"kFound", "kNegative"},
                                       {"kNegative", "kFound"},
                                       {"kPresent", "kAbsent"},
                                       {"kAbsent", "kPresent"}},
                                      node->name);
    std::optional<Text> text = TextOf(node);
    if (other.empty() || !text.has_value() ||
        !text->text.ends_with(node->name)) {
      return;
    }
    std::string_view scope =
        text->text.substr(0, text->text.size() - node->name.size());
    Add(absl::StrCat("swap ", node->name, "/", other), *text,
        absl::StrCat(scope, other));
  }

  // Whether a literal under the node is part of a comparison or a sum.
  static bool HasArithmetic(AstRef node) {
    if (node->kind == AstKind::kCompoundAssignOperator) return true;
    if (node->kind != AstKind::kBinaryOperator) return false;
    return absl::c_linear_search(
        std::initializer_list<std::string_view>{"+", "-", "*", "/", "%", "<",
                                                "<=", ">", ">=", "==", "!="},
        node->opcode);
  }

  void NudgeConstant(AstRef node) {
    static const absl::NoDestructor<RE2> kNumber(R"((\d[\d']*)([uUlLzZ]*))");
    if (node->kind != AstKind::kIntegerLiteral) return;
    if (!HasArithmetic(
            Above(node, {AstKind::kImplicitCastExpr, AstKind::kParenExpr}))) {
      return;
    }
    std::optional<Text> text = TextOf(node);
    std::string_view digits;
    std::string_view suffix;
    absl::uint128 number = 0;
    if (!text.has_value() ||
        !RE2::FullMatch(text->text, *kNumber, &digits, &suffix) ||
        !absl::SimpleAtoi(absl::StrReplaceAll(digits, {{"'", ""}}), &number)) {
      return;
    }
    auto nudge = [&](absl::uint128 to) {
      Add(absl::StrCat("nudge ", to), *text, absl::StrCat(to, suffix));
    };
    nudge(number + 1);
    if (number > 0) nudge(number - 1);
    if (number > 1) nudge(0);
  }

  void DeleteStatement(AstRef node) {
    bool in_block = node.index() != body_ &&
                    node.Parent()->kind == AstKind::kCompoundStmt &&
                    HasAct(node);
    // A void call is a statement wherever it is: `if (c) m->End();`.
    bool void_call = IsCall(node->kind) && node->type == "void";
    if (in_block || void_call) {
      std::optional<Text> text = TextOf(node);
      if (!text.has_value()) return;
      AstRef inner = StatementUnder(node);
      std::string_view name = IsCall(inner->kind) ? CalleeName(inner) : "";
      Add(name.empty() ? "delete-statement"
                       : absl::StrCat("delete-call ", name),
          *text, "(void)0");
      return;
    }
    DeletePhaseCall(node);
  }

  // A call of a phase of a write-through mutation whose status is used.
  void DeletePhaseCall(AstRef node) {
    static const absl::NoDestructor<RE2> kPhase("(?:Begin|End|Mark)[A-Za-z]*");
    if (!IsCall(node->kind) || node->type != "absl::Status") return;
    AstRef above =
        Above(node, {AstKind::kExprWithCleanups, AstKind::kBindTemporaryExpr,
                     AstKind::kImplicitCastExpr, AstKind::kCStyleCastExpr});
    if (above->kind == AstKind::kCompoundStmt) return;
    std::string_view name = CalleeName(node);
    std::optional<Text> text = TextOf(node);
    if (!text.has_value() || !RE2::FullMatch(name, *kPhase)) return;
    Add(absl::StrCat("delete-call ", name), *text, std::string(kOkStatus));
  }

  void ReplaceReturn(AstRef node) {
    static const absl::NoDestructor<RE2> kReturns(
        R"(^(?:const\s+)?(absl::Status(?:Or<.*>)?)\s*\()");
    std::string_view returns;
    if (node->kind != AstKind::kReturnStmt || InLambda(node) ||
        !RE2::PartialMatch(function_->type, *kReturns, &returns)) {
      return;
    }
    std::optional<AstRef> value = node.FirstChild();
    if (!value.has_value()) return;
    std::optional<Text> text = TextOf(*value);
    if (!text.has_value()) return;
    AstRef inner = Unwrapped(
        *value,
        {AstKind::kImplicitCastExpr, AstKind::kExprWithCleanups,
         AstKind::kBindTemporaryExpr, AstKind::kConstructExpr,
         AstKind::kMaterializeTemporaryExpr, AstKind::kFunctionalCastExpr});
    bool is_status = absl::StrContains(inner->type, "Status");
    if (returns != "absl::Status") {
      // There is no value to make up for a StatusOr that is an error.
      if (!is_status) Add("value->error", *text, std::string(kErrorStatus));
      return;
    }
    if (!is_status) return;
    if (IsCall(inner->kind) && CalleeName(inner) == "OkStatus") {
      Add("ok->error", *text, std::string(kErrorStatus));
    } else {
      Add("error->ok", *text, std::string(kOkStatus));
    }
  }

  void SwapArguments(AstRef node) {
    if (!IsCall(node->kind)) return;
    std::vector<AstRef> parts = node.Children();  // the callee first
    for (size_t i = 1; i + 1 < parts.size(); ++i) {
      SwapTwoArguments(parts[i], parts[i + 1]);
    }
  }

  void SwapTwoArguments(AstRef one, AstRef other) {
    auto type = [](AstRef argument) -> std::string_view {
      if (argument->kind == AstKind::kDefaultArgExpr) return "";
      return Unwrapped(argument,
                       {AstKind::kImplicitCastExpr, AstKind::kExprWithCleanups,
                        AstKind::kBindTemporaryExpr,
                        AstKind::kMaterializeTemporaryExpr})
          ->type;
    };
    if (type(one).empty() || type(one) != type(other)) return;
    std::optional<Text> first = TextOf(one);
    std::optional<Text> second = TextOf(other);
    if (!first.has_value() || !second.has_value() ||
        first->text == second->text || first->end > second->start) {
      return;
    }
    std::string_view between =
        source_.substr(first->end, second->start - first->end);
    Add("swap-args",
        {.start = first->start,
         .end = second->end,
         .text = source_.substr(first->start, second->end - first->start)},
        absl::StrCat(second->text, between, first->text));
  }

  // The condition never holds, or always does. It is still evaluated, for its
  // effects, and so that a variable that only it reads stays used.
  void DropBranch(AstRef node) {
    if (node->kind == AstKind::kIfStmt) {
      if (node->constant_if) {
        Skip("if constexpr or consteval");
        return;
      }
      if (node->has_var && node->has_init) {
        Skip("a declaration and an initializer");
        return;
      }
    } else if (node->kind != AstKind::kConditionalOperator) {
      return;
    }
    size_t at = node->has_init || node->has_var ? 1 : 0;
    std::vector<AstRef> parts = node.Children();
    if (at >= parts.size() || parts[at]->kind == AstKind::kNone) return;
    std::string_view word = ConditionWord(node->kind);
    if (node->has_var) {
      DropDeclared(parts[0], word);
      return;
    }
    AstKind condition =
        Unwrapped(parts[at], {AstKind::kImplicitCastExpr, AstKind::kParenExpr,
                              AstKind::kConstantExpr})
            ->kind;
    if (condition == AstKind::kBoolLiteral ||
        condition == AstKind::kIntegerLiteral) {
      Skip("a constant condition");
      return;
    }
    std::optional<Text> text = TextOf(parts[at]);
    if (!text.has_value()) {
      Skip("a condition not spelled in this file");
      return;
    }
    AddDropped(word, *text, "", text->text);
  }

  // `if (T x = E)` becomes `if (T x = E; (x) && false)`.
  void DropDeclared(AstRef declaration, std::string_view word) {
    std::vector<AstRef> variables = declaration.Children();
    if (variables.size() != 1 || variables[0]->kind != AstKind::kVarDecl ||
        variables[0]->name.empty()) {
      Skip("a declaration that is not one variable");
      return;
    }
    std::optional<Text> text = TextOf(declaration);
    if (!text.has_value()) {
      Skip("a condition not spelled in this file");
      return;
    }
    AddDropped(word, *text, absl::StrCat(text->text, "; "), variables[0]->name);
  }

  void AddDropped(std::string_view word, const Text &text,
                  std::string_view kept, std::string_view condition) {
    Add(absl::StrCat("drop-branch never ", word), text,
        absl::StrCat(kept, "(", condition, ") && false"));
    Add(absl::StrCat("drop-branch always ", word), text,
        absl::StrCat(kept, "(", condition, ") || true"));
  }

  AstRef function_;
  std::string_view source_;
  SkippedCounts &skipped_;
  size_t body_ = 0;
  CppOperator operator_ = CppOperator::kRelational;
  std::vector<Mutant> mutants_;
};

}  // namespace

std::string_view CppOperatorName(CppOperator which) {
  switch (which) {
    case CppOperator::kRelational:
      return "relational";
    case CppOperator::kLogical:
      return "logical";
    case CppOperator::kNegate:
      return "negate";
    case CppOperator::kEnumSwap:
      return "enum-swap";
    case CppOperator::kConstant:
      return "constant";
    case CppOperator::kDeleteStatement:
      return "delete-statement";
    case CppOperator::kStatusReturn:
      return "status-return";
    case CppOperator::kSwapArguments:
      return "swap-args";
    case CppOperator::kDropBranch:
      return kDropBranchName;
  }
}

std::optional<CppOperator> CppOperatorNamed(std::string_view name) {
  if (name == CppOperatorName(CppOperator::kDropBranch)) {
    return CppOperator::kDropBranch;
  }
  for (CppOperator which : kDefaultCppOperators) {
    if (CppOperatorName(which) == name) return which;
  }
  return std::nullopt;
}

std::vector<Mutant> CppMutantsIn(AstRef function, std::string_view source,
                                 std::span<const CppOperator> operators,
                                 SkippedCounts &skipped) {
  return FunctionMutants(function, source, skipped).Find(operators);
}

bool IsSpanOf(const AstSpan &span, std::string_view source) {
  if (span.start >= source.size() || span.end <= span.start ||
      span.end > source.size() || IsSpace(source[span.start])) {
    return false;
  }
  std::string_view rest = source.substr(span.start);
  std::string_view token;
  RE2::Consume(&rest, TokenRegex(), &token);  // each byte begins a token
  return token.size() == span.first_token;
}

std::vector<std::string_view> CppTokens(std::string_view text) {
  std::vector<std::string_view> tokens;
  std::string_view token;
  while (RE2::Consume(&text, TokenRegex(), &token)) {
    if (!IsSpace(token.front())) tokens.push_back(token);
  }
  return tokens;
}

}  // namespace dcfs
