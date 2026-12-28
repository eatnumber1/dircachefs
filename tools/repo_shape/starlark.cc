// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/starlark.h"

#include <array>
#include <cstddef>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "absl/types/span.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

enum class TokenKind {
  kWord,
  kNumber,
  kString,  // `text` is its value
  kSymbol,
  kNewline,
  kIndent,
  kDedent,
  kEnd,
};

struct Token {
  TokenKind kind = TokenKind::kEnd;
  std::string text;
  int line = 1;
};

absl::Status ErrorAt(int line, std::string_view what) {
  return InvalidArgumentErrorBuilder() << "line " << line << ": " << what;
}

// What `piece`, characters of a string or a backslash and a character, stands
// for.
std::string_view Unescaped(std::string_view piece) {
  struct Escape {
    std::string_view written;
    std::string_view meant;
  };
  static constexpr std::array<Escape, 7> kEscapes = {{
      {.written = "\\n", .meant = "\n"},
      {.written = "\\t", .meant = "\t"},
      {.written = "\\r", .meant = "\r"},
      {.written = "\\\\", .meant = "\\"},
      {.written = "\\'", .meant = "'"},
      {.written = "\\\"", .meant = "\""},
      {.written = "\\\n", .meant = ""},
  }};
  for (const Escape &escape : kEscapes) {
    if (escape.written == piece) return escape.meant;
  }
  return piece;
}

class Lexer {
 public:
  explicit Lexer(std::string_view text) : rest_(text) {}

  // The tokens, of which the last is a kEnd.
  absl::StatusOr<std::vector<Token>> Run() && {
    while (!rest_.empty()) {
      if (at_line_start_) {
        ReadIndentation();
      } else {
        ReadToken();
      }
    }
    if (brackets_ > 0) Fail("a bracket is not closed");
    RETURN_IF_ERROR(error_);
    if (!at_line_start_) Add(TokenKind::kNewline);
    SetIndentation(0);
    Add(TokenKind::kEnd);
    return std::move(tokens_);
  }

 private:
  void Fail(std::string_view what) {
    if (error_.ok()) error_ = ErrorAt(line_, what);
    rest_ = "";
  }

  void Add(TokenKind kind, std::string_view text = "") {
    tokens_.push_back({.kind = kind, .text = std::string(text), .line = line_});
  }

  void SetIndentation(size_t width) {
    if (width > indents_.back()) {
      indents_.push_back(width);
      Add(TokenKind::kIndent);
    }
    while (width < indents_.back()) {
      indents_.pop_back();
      Add(TokenKind::kDedent);
    }
    if (width != indents_.back()) Fail("the indentation fits no line above");
  }

  // Reads the blanks at the start of a line, or a line that has no code.
  void ReadIndentation() {
    static const absl::NoDestructor<RE2> kNoCode(R"( *(?:#[^\n]*)?(?:\n|$))");
    if (RE2::Consume(&rest_, *kNoCode)) {
      ++line_;
      return;
    }
    size_t width = rest_.find_first_not_of(' ');
    rest_.remove_prefix(width);
    at_line_start_ = false;
    SetIndentation(width);
  }

  void ReadToken() {
    static const absl::NoDestructor<RE2> kBlank(R"( +|#[^\n]*)");
    static const absl::NoDestructor<RE2> kString(R"re(([rb]*)("""|'''|"|'))re");
    static const absl::NoDestructor<RE2> kWord(R"(([A-Za-z_]\w*))");
    static const absl::NoDestructor<RE2> kNumber(R"((\.?\d[\w.]*))");
    static const absl::NoDestructor<RE2> kSymbol(
        R"((\*\*|//=|<<=|>>=|//|<<|>>|[-+*/%&|^<>=!]=|)"
        R"([-+*/%&|^~<>=.,:;()\[\]{}]))");
    std::string_view text;
    std::string_view quote;
    if (absl::ConsumePrefix(&rest_, "\n")) {
      EndLine();
    } else if (absl::ConsumePrefix(&rest_, "\\\n")) {
      ++line_;
    } else if (RE2::Consume(&rest_, *kBlank)) {
      // Between two tokens.
    } else if (RE2::Consume(&rest_, *kString, &text, &quote)) {
      ReadString(quote, /*raw=*/absl::StrContains(text, 'r'));
    } else if (RE2::Consume(&rest_, *kWord, &text)) {
      Add(TokenKind::kWord, text);
    } else if (RE2::Consume(&rest_, *kNumber, &text)) {
      Add(TokenKind::kNumber, text);
    } else if (RE2::Consume(&rest_, *kSymbol, &text)) {
      if (text == "(" || text == "[" || text == "{") ++brackets_;
      if (text == ")" || text == "]" || text == "}") --brackets_;
      Add(TokenKind::kSymbol, text);
    } else {
      Fail(absl::StrCat("`", rest_.substr(0, 1), "` starts no token"));
    }
  }

  void EndLine() {
    if (brackets_ <= 0) {
      Add(TokenKind::kNewline);
      at_line_start_ = true;
    }
    ++line_;
  }

  // Reads a string whose opening `quote` is read.
  void ReadString(std::string_view quote, bool raw) {
    static const absl::NoDestructor<RE2> kPiece(
        R"re((?s)([^\\'"\n]+|\\.|['"\n]))re");
    Token token = {.kind = TokenKind::kString, .line = line_};
    std::string_view piece;
    while (!absl::ConsumePrefix(&rest_, quote)) {
      if (!RE2::Consume(&rest_, *kPiece, &piece) ||
          (piece == "\n" && quote.size() == 1)) {
        Fail("a string has no end");
        return;
      }
      line_ += static_cast<int>(absl::c_count(piece, '\n'));
      absl::StrAppend(&token.text, raw ? piece : Unescaped(piece));
    }
    tokens_.push_back(std::move(token));
  }

  std::string_view rest_;
  int line_ = 1;
  bool at_line_start_ = true;
  int brackets_ = 0;                   // the open ones, in which no line ends
  std::vector<size_t> indents_ = {0};  // of the suites that the line is in
  std::vector<Token> tokens_;
  absl::Status error_;
};

// The words that are no name.
bool IsReserved(std::string_view word) {
  static constexpr auto kReserved = std::to_array<std::string_view>(
      {"and",   "as",     "assert",   "break", "class",  "continue",
       "def",   "del",    "elif",     "else",  "except", "finally",
       "for",   "from",   "global",   "if",    "import", "in",
       "is",    "lambda", "nonlocal", "not",   "or",     "pass",
       "raise", "return", "try",      "while", "with",   "yield"});
  return absl::c_linear_search(kReserved, word);
}

// A failure takes the parser to the kEnd, which ends every loop below.
//
// NOLINTBEGIN(misc-no-recursion): it goes as deep as our own files nest.
class Parser {
 public:
  explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}

  absl::StatusOr<StarlarkNode> Run() && {
    StarlarkNode file = {.kind = StarlarkKind::kBlock, .line = 1};
    while (!AtKind(TokenKind::kEnd)) AddStatements(file.children);
    RETURN_IF_ERROR(error_);
    return file;
  }

 private:
  const Token &Next() const { return tokens_[at_]; }

  bool AtKind(TokenKind kind) const { return Next().kind == kind; }

  // Whether the next token is the word or the symbol `text`.
  bool At(std::string_view text) const {
    return Next().text == text &&
           (AtKind(TokenKind::kWord) || AtKind(TokenKind::kSymbol));
  }

  bool AtOneOf(absl::Span<const std::string_view> texts) const {
    return absl::c_any_of(texts,
                          [this](std::string_view text) { return At(text); });
  }

  // Reads the next token, which is not the kEnd.
  Token Take() {
    Token token = Next();
    ++at_;
    return token;
  }

  bool TakeIf(std::string_view text) {
    if (!At(text)) return false;
    Take();
    return true;
  }

  bool TakeIfKind(TokenKind kind) {
    if (!AtKind(kind)) return false;
    Take();
    return true;
  }

  void Fail(std::string_view wanted) {
    if (error_.ok()) {
      error_ = ErrorAt(
          Next().line,
          absl::StrCat("`", Next().text, "` is where ", wanted, " should be"));
    }
    at_ = tokens_.size() - 1;
  }

  void Expect(std::string_view text) {
    if (!TakeIf(text)) Fail(absl::StrCat("`", text, "`"));
  }

  StarlarkNode Start(StarlarkKind kind) const {
    return {.kind = kind, .line = Next().line};
  }

  std::string TakeName() {
    if (!AtKind(TokenKind::kWord) || IsReserved(Next().text)) {
      Fail("a name");
      return "";
    }
    return Take().text;
  }

  void AddStatements(std::vector<StarlarkNode> &statements) {
    if (At("def")) {
      statements.push_back(ReadDef());
    } else if (At("if")) {
      statements.push_back(ReadIf());
    } else if (At("for")) {
      StarlarkNode loop = ReadForTarget();
      loop.children.push_back(ReadExpressions());
      loop.children.push_back(ReadSuite());
      statements.push_back(std::move(loop));
    } else {
      AddSimpleStatements(statements);
    }
  }

  // The statements of one line, with `;` between them.
  void AddSimpleStatements(std::vector<StarlarkNode> &statements) {
    do {
      if (AtKind(TokenKind::kNewline)) break;
      statements.push_back(ReadSimpleStatement());
    } while (TakeIf(";"));
    if (!TakeIfKind(TokenKind::kNewline)) Fail("the end of a statement");
  }

  StarlarkNode ReadSimpleStatement() {
    if (AtOneOf({"pass", "break", "continue"})) {
      StarlarkNode flow = Start(StarlarkKind::kFlow);
      flow.text = Take().text;
      return flow;
    }
    if (At("return")) {
      StarlarkNode result = Start(StarlarkKind::kReturn);
      Take();
      if (!AtKind(TokenKind::kNewline) && !At(";")) {
        result.children.push_back(ReadExpressions());
      }
      return result;
    }
    StarlarkNode assign = Start(StarlarkKind::kAssign);
    StarlarkNode expression = ReadExpressions();
    if (!AtOneOf({"=", "+=", "-=", "*=", "/=", "//=", "%=", "&=", "|=", "^=",
                  "<<=", ">>="})) {
      return expression;
    }
    assign.text = Take().text;
    assign.children.push_back(std::move(expression));
    assign.children.push_back(ReadExpressions());
    return assign;
  }

  // `:` and the statements that it opens.
  StarlarkNode ReadSuite() {
    Expect(":");
    StarlarkNode suite = Start(StarlarkKind::kBlock);
    if (!TakeIfKind(TokenKind::kNewline)) {
      AddSimpleStatements(suite.children);
      return suite;
    }
    if (!TakeIfKind(TokenKind::kIndent)) Fail("an indented line");
    while (!TakeIfKind(TokenKind::kDedent) && !AtKind(TokenKind::kEnd)) {
      AddStatements(suite.children);
    }
    return suite;
  }

  StarlarkNode ReadDef() {
    StarlarkNode def = Start(StarlarkKind::kDef);
    Take();
    def.text = TakeName();
    Expect("(");
    def.children = ReadParameters(")");
    def.children.push_back(ReadSuite());
    return def;
  }

  // The parameters up to `close`, which it reads.
  std::vector<StarlarkNode> ReadParameters(std::string_view close) {
    std::vector<StarlarkNode> parameters;
    while (!TakeIf(close)) {
      StarlarkNode parameter = Start(StarlarkKind::kParameter);
      if (AtOneOf({"*", "**"})) parameter.text = Take().text;
      // A `*` alone ends the parameters that need no name.
      if (parameter.text != "*" || !At(",")) {
        absl::StrAppend(&parameter.text, TakeName());
      }
      if (TakeIf("=")) parameter.children.push_back(ReadExpression());
      parameters.push_back(std::move(parameter));
      if (!TakeIf(",")) {
        Expect(close);
        break;
      }
    }
    return parameters;
  }

  StarlarkNode ReadIf() {
    StarlarkNode branches = Start(StarlarkKind::kIf);
    do {
      Take();
      branches.children.push_back(ReadExpression());
      branches.children.push_back(ReadSuite());
    } while (At("elif"));
    if (TakeIf("else")) branches.children.push_back(ReadSuite());
    return branches;
  }

  // The start of a statement or of a part of a comprehension: `for TARGET in`.
  StarlarkNode ReadForTarget() {
    StarlarkNode loop = Start(StarlarkKind::kFor);
    Take();
    StarlarkNode target = ReadPrimary();
    if (At(",")) {
      target = ReadTuple(std::move(target), [this] { return ReadPrimary(); });
    }
    loop.children.push_back(std::move(target));
    Expect("in");
    return loop;
  }

  // The rest of a tuple without brackets whose first item is `first`.
  StarlarkNode ReadTuple(StarlarkNode first,
                         absl::FunctionRef<StarlarkNode()> read_item) {
    StarlarkNode tuple = {.kind = StarlarkKind::kTuple, .line = first.line};
    tuple.children.push_back(std::move(first));
    while (TakeIf(",")) {
      if (!StartsExpression()) break;
      tuple.children.push_back(read_item());
    }
    return tuple;
  }

  bool StartsExpression() const {
    if (AtKind(TokenKind::kWord)) {
      return !IsReserved(Next().text) || AtOneOf({"lambda", "not"});
    }
    return AtKind(TokenKind::kString) || AtKind(TokenKind::kNumber) ||
           AtOneOf({"(", "[", "{", "-", "+", "~"});
  }

  // An expression, or a tuple of them without brackets.
  StarlarkNode ReadExpressions() {
    StarlarkNode first = ReadExpression();
    if (!At(",")) return first;
    return ReadTuple(std::move(first), [this] { return ReadExpression(); });
  }

  StarlarkNode ReadExpression() {
    if (At("lambda")) {
      StarlarkNode lambda = Start(StarlarkKind::kLambda);
      Take();
      lambda.children = ReadParameters(":");
      lambda.children.push_back(ReadExpression());
      return lambda;
    }
    StarlarkNode choice = Start(StarlarkKind::kOperator);
    StarlarkNode value = ReadChain();
    if (!TakeIf("if")) return value;
    choice.children.push_back(std::move(value));
    choice.children.push_back(ReadChain());
    Expect("else");
    choice.children.push_back(ReadExpression());
    return choice;
  }

  bool TakeOperator() {
    if (AtOneOf({"or", "and", "in", "==", "!=", "<", ">", "<=", ">=", "|",
                 "^",  "&",   "<<", ">>", "+",  "-", "*", "/",  "//", "%"})) {
      Take();
      return true;
    }
    if (!TakeIf("not")) return false;
    Expect("in");
    return true;
  }

  // Operands with an operator between each two.
  StarlarkNode ReadChain() {
    StarlarkNode chain = Start(StarlarkKind::kOperator);
    do {
      chain.children.push_back(ReadOperand());
    } while (TakeOperator());
    if (chain.children.size() > 1) return chain;
    StarlarkNode only = std::move(chain.children.front());
    return only;
  }

  StarlarkNode ReadOperand() {
    if (!AtOneOf({"not", "-", "+", "~"})) return ReadPrimary();
    StarlarkNode operation = Start(StarlarkKind::kOperator);
    Take();
    operation.children.push_back(ReadOperand());
    return operation;
  }

  // An atom with the calls, indexes and attributes behind it.
  StarlarkNode ReadPrimary() {
    StarlarkNode primary = ReadAtom();
    while (AtOneOf({"(", "[", "."})) {
      StarlarkNode outer = {.line = primary.line};
      outer.children.push_back(std::move(primary));
      if (TakeIf(".")) {
        outer.kind = StarlarkKind::kAttribute;
        outer.text = TakeName();
      } else if (TakeIf("(")) {
        outer.kind = StarlarkKind::kCall;
        AddArguments(outer.children);
      } else {
        Take();
        outer.kind = StarlarkKind::kIndex;
        AddIndex(outer.children);
      }
      primary = std::move(outer);
    }
    return primary;
  }

  void AddArguments(std::vector<StarlarkNode> &arguments) {
    while (!TakeIf(")")) {
      StarlarkNode keyword = Start(StarlarkKind::kKeyword);
      bool is_named = AtKind(TokenKind::kWord) &&
                      tokens_[at_ + 1].text == "=" &&
                      tokens_[at_ + 1].kind == TokenKind::kSymbol;
      if (is_named) {
        keyword.text = TakeName();
        Take();
        keyword.children.push_back(ReadExpression());
        arguments.push_back(std::move(keyword));
      } else if (AtOneOf({"*", "**"})) {
        keyword.text = Take().text;
        keyword.children.push_back(ReadExpression());
        arguments.push_back(std::move(keyword));
      } else {
        arguments.push_back(ReadExpression());
      }
      if (!TakeIf(",")) {
        Expect(")");
        break;
      }
    }
  }

  // The parts of an index or a slice, `[a]` or `[a:b:c]`.
  void AddIndex(std::vector<StarlarkNode> &parts) {
    do {
      if (StartsExpression()) parts.push_back(ReadExpressions());
    } while (TakeIf(":"));
    Expect("]");
  }

  StarlarkNode ReadAtom() {
    if (AtKind(TokenKind::kString)) return ReadLeaf(StarlarkKind::kString);
    if (AtKind(TokenKind::kNumber) || AtOneOf({"None", "True", "False"})) {
      return ReadLeaf(StarlarkKind::kConstant);
    }
    if (At("(")) return ReadParentheses();
    if (At("[")) return ReadItems(StarlarkKind::kList, "]");
    if (At("{")) return ReadItems(StarlarkKind::kDict, "}");
    StarlarkNode name = Start(StarlarkKind::kName);
    name.text = TakeName();
    return name;
  }

  StarlarkNode ReadLeaf(StarlarkKind kind) {
    StarlarkNode leaf = Start(kind);
    leaf.text = Take().text;
    return leaf;
  }

  // A tuple, or an expression in brackets.
  StarlarkNode ReadParentheses() {
    StarlarkNode tuple = Start(StarlarkKind::kTuple);
    Take();
    if (StartsExpression()) tuple = ReadExpressions();
    Expect(")");
    return tuple;
  }

  // The items of a list or a dict, or its comprehension, up to `close`.
  StarlarkNode ReadItems(StarlarkKind kind, std::string_view close) {
    StarlarkNode items = Start(kind);
    Take();
    while (!TakeIf(close)) {
      items.children.push_back(ReadExpression());
      if (kind == StarlarkKind::kDict) {
        Expect(":");
        items.children.push_back(ReadExpression());
      }
      while (AtOneOf({"for", "if"})) {
        if (At("for")) {
          StarlarkNode loop = ReadForTarget();
          loop.children.push_back(ReadChain());
          items.children.push_back(std::move(loop));
        } else {
          Take();
          items.children.push_back(ReadChain());
        }
      }
      if (!TakeIf(",")) {
        Expect(close);
        break;
      }
    }
    return items;
  }

  std::vector<Token> tokens_;
  size_t at_ = 0;
  absl::Status error_;
};
// NOLINTEND(misc-no-recursion)

}  // namespace

absl::StatusOr<StarlarkNode> ParseStarlark(std::string_view text) {
  ASSIGN_OR_RETURN(std::vector<Token> tokens, Lexer(text).Run());
  return Parser(std::move(tokens)).Run();
}

std::vector<const StarlarkNode *absl_nonnull> NodesOfKind(
    const StarlarkNode &root, StarlarkKind kind) {
  std::vector<const StarlarkNode *absl_nonnull> nodes;
  std::vector<const StarlarkNode *absl_nonnull> left = {&root};
  while (!left.empty()) {
    const StarlarkNode &next = *left.back();
    left.pop_back();
    if (next.kind == kind) nodes.push_back(&next);
    for (const StarlarkNode &child : std::views::reverse(next.children)) {
      left.push_back(&child);
    }
  }
  return nodes;
}

std::vector<const StarlarkNode *absl_nonnull> CallsOf(
    const StarlarkNode &root, std::string_view function) {
  std::vector<const StarlarkNode *absl_nonnull> calls =
      NodesOfKind(root, StarlarkKind::kCall);
  std::erase_if(calls, [function](const StarlarkNode *absl_nonnull call) {
    const StarlarkNode &called = call->children.front();
    return called.kind != StarlarkKind::kName || called.text != function;
  });
  return calls;
}

std::string_view CalledName(const StarlarkNode &call) {
  const StarlarkNode &function = call.children.front();
  bool is_named = function.kind == StarlarkKind::kName ||
                  function.kind == StarlarkKind::kAttribute;
  return is_named ? std::string_view(function.text) : "";
}

const StarlarkNode *absl_nullable KeywordArgument(const StarlarkNode &call,
                                                  std::string_view name) {
  auto argument =
      absl::c_find_if(call.children, [name](const StarlarkNode &child) {
        return child.kind == StarlarkKind::kKeyword && child.text == name;
      });
  return argument == call.children.end() ? nullptr
                                         : &argument->children.front();
}

}  // namespace dcfs
