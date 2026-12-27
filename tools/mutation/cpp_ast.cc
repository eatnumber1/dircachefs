// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/cpp_ast.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "simdjson.h"

namespace dcfs {
namespace {

using simdjson::dom::element;

AstKind KindOf(std::string_view name) {
  static const absl::NoDestructor<absl::btree_map<std::string_view, AstKind>>
      kKinds({{"", AstKind::kNone},
              {"BinaryOperator", AstKind::kBinaryOperator},
              {"CXXBindTemporaryExpr", AstKind::kBindTemporaryExpr},
              {"CXXBoolLiteralExpr", AstKind::kBoolLiteral},
              {"CallExpr", AstKind::kCallExpr},
              {"CompoundAssignOperator", AstKind::kCompoundAssignOperator},
              {"CompoundStmt", AstKind::kCompoundStmt},
              {"ConditionalOperator", AstKind::kConditionalOperator},
              {"ConstantExpr", AstKind::kConstantExpr},
              {"CXXConstructExpr", AstKind::kConstructExpr},
              {"CXXConstructorDecl", AstKind::kConstructorDecl},
              {"CStyleCastExpr", AstKind::kCStyleCastExpr},
              {"DeclRefExpr", AstKind::kDeclRefExpr},
              {"CXXDefaultArgExpr", AstKind::kDefaultArgExpr},
              {"CXXDestructorDecl", AstKind::kDestructorDecl},
              {"ExprWithCleanups", AstKind::kExprWithCleanups},
              {"ForStmt", AstKind::kForStmt},
              {"CXXFunctionalCastExpr", AstKind::kFunctionalCastExpr},
              {"FunctionDecl", AstKind::kFunctionDecl},
              {"IfStmt", AstKind::kIfStmt},
              {"ImplicitCastExpr", AstKind::kImplicitCastExpr},
              {"IntegerLiteral", AstKind::kIntegerLiteral},
              {"LambdaExpr", AstKind::kLambdaExpr},
              {"MaterializeTemporaryExpr", AstKind::kMaterializeTemporaryExpr},
              {"CXXMemberCallExpr", AstKind::kMemberCallExpr},
              {"MemberExpr", AstKind::kMemberExpr},
              {"CXXMethodDecl", AstKind::kMethodDecl},
              {"CXXOperatorCallExpr", AstKind::kOperatorCallExpr},
              {"ParenExpr", AstKind::kParenExpr},
              {"ReturnStmt", AstKind::kReturnStmt},
              {"UnaryOperator", AstKind::kUnaryOperator},
              {"VarDecl", AstKind::kVarDecl},
              {"WhileStmt", AstKind::kWhileStmt}});
  auto kind = kKinds->find(name);
  return kind == kKinds->end() ? AstKind::kOther : kind->second;
}

std::optional<element> Field(element of, std::string_view key) {
  element field;
  if (of[key].get(field) != simdjson::SUCCESS) return std::nullopt;
  return field;
}

std::string_view StringField(element of, std::string_view key) {
  std::string_view text;
  if (of[key].get(text) != simdjson::SUCCESS) return "";
  return text;
}

std::optional<size_t> SizeField(element of, std::string_view key) {
  uint64_t number = 0;
  if (of[key].get(number) != simdjson::SUCCESS) return std::nullopt;
  return number;
}

bool BoolField(element of, std::string_view key) {
  bool value = false;
  return of[key].get(value) == simdjson::SUCCESS && value;
}

bool IsFunction(AstKind kind) {
  return kind == AstKind::kFunctionDecl || kind == AstKind::kMethodDecl ||
         kind == AstKind::kConstructorDecl || kind == AstKind::kDestructorDecl;
}

// Reads one document after another. The dump has a `file` only where that is
// another one than at the location before, so each location is read in order.
class DumpReader {
 public:
  explicit DumpReader(std::string_view main_file) : main_file_(main_file) {}

  AstTree Read(element document) {
    // A node whose children are being read, with those that are left.
    struct Open {
      size_t node;
      simdjson::dom::array::iterator next;
      simdjson::dom::array::iterator end;
    };
    AstTree tree;
    std::vector<Open> open;
    element at = document;
    size_t parent = 0;
    for (;;) {
      size_t index = tree.size();
      tree.push_back(Node(at));
      tree.back().parent = parent;
      simdjson::dom::array children;
      if (at["inner"].get(children) == simdjson::SUCCESS) {
        open.push_back(
            {.node = index, .next = children.begin(), .end = children.end()});
      } else {
        tree.back().subtree_end = tree.size();
      }
      while (!open.empty() && !(open.back().next != open.back().end)) {
        tree[open.back().node].subtree_end = tree.size();
        open.pop_back();
      }
      if (open.empty()) return tree;
      parent = open.back().node;
      at = *open.back().next;
      ++open.back().next;
    }
  }

 private:
  bool InMain() const { return file_.ends_with(main_file_); }

  void ReadFile(element location) {
    std::string_view file = StringField(location, "file");
    if (!file.empty()) file_ = file;
  }

  // Reads a location. Whether its tokens are spelled in the main file: an
  // argument of a macro is, the body of a macro from a header is not.
  bool SpelledInMain(element location) {
    std::optional<element> spelling = Field(location, "spellingLoc");
    if (!spelling.has_value()) {
      ReadFile(location);
      return InMain();
    }
    ReadFile(*spelling);
    bool in_main = InMain();
    std::optional<element> expansion = Field(location, "expansionLoc");
    if (expansion.has_value()) ReadFile(*expansion);
    return in_main;
  }

  // The span between two locations. One in a macro counts only if both ends
  // come from one use of it and are spelled in the main file.
  static std::optional<AstSpan> SpanOf(element begin, element end,
                                       bool spelled_in_main) {
    std::optional<element> begin_spelling = Field(begin, "spellingLoc");
    std::optional<element> end_spelling = Field(end, "spellingLoc");
    if (begin_spelling.has_value() != end_spelling.has_value()) {
      return std::nullopt;
    }
    if (begin_spelling.has_value()) {
      std::optional<element> begin_use = Field(begin, "expansionLoc");
      std::optional<element> end_use = Field(end, "expansionLoc");
      if (!begin_use.has_value() || !end_use.has_value() ||
          SizeField(*begin_use, "offset") != SizeField(*end_use, "offset") ||
          !spelled_in_main) {
        return std::nullopt;
      }
      begin = *begin_spelling;
      end = *end_spelling;
    }
    std::optional<size_t> start = SizeField(begin, "offset");
    std::optional<size_t> last = SizeField(end, "offset");
    if (!start.has_value() || !last.has_value()) return std::nullopt;
    return AstSpan{.start = *start,
                   .end = *last + SizeField(end, "tokLen").value_or(0),
                   .first_token = SizeField(begin, "tokLen").value_or(0)};
  }

  void ReadLocations(element from, AstNode &node) {
    std::optional<element> location = Field(from, "loc");
    if (location.has_value()) SpelledInMain(*location);
    node.in_main_file = InMain();
    std::optional<element> range = Field(from, "range");
    if (!range.has_value()) return;
    std::optional<element> begin = Field(*range, "begin");
    std::optional<element> end = Field(*range, "end");
    if (!begin.has_value() || !end.has_value()) return;
    bool begin_in_main = SpelledInMain(*begin);
    bool end_in_main = SpelledInMain(*end);
    node.in_main_file = node.in_main_file && InMain();
    node.span = SpanOf(*begin, *end, begin_in_main && end_in_main);
  }

  AstNode Node(element from) {
    AstNode node;
    ReadLocations(from, node);
    node.kind = KindOf(StringField(from, "kind"));
    node.name = StringField(from, "name");
    node.opcode = StringField(from, "opcode");
    node.has_init = BoolField(from, "hasInit");
    node.has_var = BoolField(from, "hasVar");
    node.constant_if =
        BoolField(from, "isConstexpr") || BoolField(from, "isConsteval");
    std::optional<element> type = Field(from, "type");
    if (type.has_value()) node.type = StringField(*type, "qualType");
    std::optional<element> referenced = Field(from, "referencedDecl");
    if (referenced.has_value()) {
      node.name = StringField(*referenced, "name");
      node.enumerator = StringField(*referenced, "kind") == "EnumConstantDecl";
    }
    return node;
  }

  std::string_view main_file_;
  std::string file_;
};

bool HasBody(AstRef function) {
  return absl::c_any_of(function.Children(), [](AstRef child) {
    return child->kind == AstKind::kCompoundStmt;
  });
}

}  // namespace

std::vector<AstRef> AstRef::Children() const {
  std::vector<AstRef> children;
  size_t child = index_ + 1;
  while (child < (*tree_)[index_].subtree_end) {
    children.emplace_back(*tree_, child);
    child = (*tree_)[child].subtree_end;
  }
  return children;
}

std::optional<AstRef> AstRef::FirstChild() const {
  if (index_ + 1 >= (*tree_)[index_].subtree_end) return std::nullopt;
  return AstRef(*tree_, index_ + 1);
}

std::vector<AstRef> AstRef::Subtree() const {
  std::vector<AstRef> nodes;
  nodes.reserve((*tree_)[index_].subtree_end - index_);
  for (size_t i = index_; i < (*tree_)[index_].subtree_end; ++i) {
    nodes.emplace_back(*tree_, i);
  }
  return nodes;
}

absl::StatusOr<AstDump> AstDump::Parse(std::string_view dump,
                                       std::string_view main_file) {
  // clang indents all of a document but its first and its last line.
  constexpr std::string_view kLastLine = "\n}\n";
  // chosen: far above the depth of an expression that a person writes.
  constexpr size_t kMaxDepth = 16384;
  AstDump parsed;
  DumpReader reader(main_file);
  simdjson::dom::parser parser;
  while (!dump.empty()) {
    size_t end = dump.find(kLastLine);
    std::string_view document = dump.substr(
        0, end == std::string_view::npos ? end : end + kLastLine.size());
    dump.remove_prefix(document.size());
    // If this fails, parse() allocates again and has the error.
    static_cast<void>(parser.allocate(
        std::max(document.size(), parser.capacity()), kMaxDepth));
    element root;
    simdjson::error_code error =
        parser.parse(document.data(), document.size()).get(root);
    if (error != simdjson::SUCCESS) {
      return InvalidArgumentErrorBuilder()
             << "the AST dump of " << main_file << ": "
             << simdjson::error_message(error);
    }
    auto tree = std::make_unique<AstTree>(reader.Read(root));
    size_t functions = parsed.functions_.size();
    for (AstRef node : AstRef(*tree, 0).Subtree()) {
      if (IsFunction(node->kind) && node->in_main_file && HasBody(node)) {
        parsed.functions_.push_back(node);
      }
    }
    if (parsed.functions_.size() > functions) {
      parsed.trees_.push_back(std::move(tree));
    }
  }
  return parsed;
}

std::vector<std::string> AstDumpArguments(std::string_view source,
                                          std::string_view scope) {
  return {"-fsyntax-only",
          "-Xclang",
          "-ast-dump=json",
          "-Xclang",
          absl::StrCat("-ast-dump-filter=", scope),
          "-x",
          "c++",
          std::string(source)};
}

bool IsCall(AstKind kind) {
  return kind == AstKind::kCallExpr || kind == AstKind::kMemberCallExpr;
}

std::string_view CalleeName(AstRef call) {
  std::optional<AstRef> node = call.FirstChild();
  while (node.has_value()) {
    if ((*node)->kind == AstKind::kDeclRefExpr ||
        (*node)->kind == AstKind::kMemberExpr) {
      return (*node)->name;
    }
    node = node->FirstChild();
  }
  return "";
}

AstRef Unwrapped(AstRef node, std::initializer_list<AstKind> kinds) {
  while (absl::c_linear_search(kinds, node->kind)) {
    std::optional<AstRef> child = node.FirstChild();
    if (!child.has_value()) break;
    node = *child;
  }
  return node;
}

}  // namespace dcfs
