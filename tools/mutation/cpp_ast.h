// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The parts of clang's AST (-ast-dump=json) that the mutation operators read.
#ifndef DCFS_TOOLS_MUTATION_CPP_AST_H_
#define DCFS_TOOLS_MUTATION_CPP_AST_H_

#include <cstddef>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The kinds of nodes that an operator tells apart.
enum class AstKind {
  kNone,  // of the null node that stands for an absent part of a statement
  kOther,
  kBinaryOperator,
  kBindTemporaryExpr,
  kBoolLiteral,
  kCallExpr,
  kCompoundAssignOperator,
  kCompoundStmt,
  kConditionalOperator,
  kConstantExpr,
  kConstructExpr,
  kConstructorDecl,
  kCStyleCastExpr,
  kDeclRefExpr,
  kDefaultArgExpr,
  kDestructorDecl,
  kExprWithCleanups,
  kForStmt,
  kFunctionalCastExpr,
  kFunctionDecl,
  kIfStmt,
  kImplicitCastExpr,
  kIntegerLiteral,
  kLambdaExpr,
  kMaterializeTemporaryExpr,
  kMemberCallExpr,
  kMemberExpr,
  kMethodDecl,
  kOperatorCallExpr,
  kParenExpr,
  kReturnStmt,
  kUnaryOperator,
  kVarDecl,
  kWhileStmt,
};

// The bytes [start, end) of the main file.
struct AstSpan {
  size_t start = 0;
  size_t end = 0;
  size_t first_token = 0;  // its length
};

struct AstNode {
  AstKind kind = AstKind::kOther;
  // Its own name, or that of what a reference refers to.
  std::string name;
  std::string type;
  std::string opcode;
  bool enumerator = false;   // a reference to one
  bool has_init = false;     // an if with an initializer
  bool has_var = false;      // an if or a while that declares its condition
  bool constant_if = false;  // constexpr or consteval
  bool in_main_file = false;
  // None if it is not spelled in one place. A span may be wrong: clang does not
  // say of each node that it is in another file.
  std::optional<AstSpan> span;
  size_t parent = 0;       // of the tree's nodes; the root is its own
  size_t subtree_end = 0;  // the node after the last below it
};

// The nodes of one declaration, each before those below it.
using AstTree = std::vector<AstNode>;

// A node with its tree, which must outlive it.
class AstRef {
 public:
  AstRef(const AstTree &tree, size_t index) : tree_(&tree), index_(index) {}

  const AstNode *absl_nonnull operator->() const { return &(*tree_)[index_]; }
  size_t index() const { return index_; }

  std::vector<AstRef> Children() const;
  std::optional<AstRef> FirstChild() const;
  AstRef Parent() const { return {*tree_, (*tree_)[index_].parent}; }
  // The node and all below it, each before those below it.
  std::vector<AstRef> Subtree() const;

 private:
  const AstTree *absl_nonnull tree_;
  size_t index_;
};

// The functions of one file.
class AstDump {
 public:
  // `dump` is what clang printed: one JSON document for each declaration that
  // its filter took. `main_file` is the end of the path of the file.
  static absl::StatusOr<AstDump> Parse(std::string_view dump,
                                       std::string_view main_file);

  // Those with a body, in the order of the dump.
  const std::vector<AstRef> &functions() const { return functions_; }

 private:
  std::vector<absl_nonnull std::unique_ptr<AstTree>> trees_;
  std::vector<AstRef> functions_;
};

// What follows a compile command's own arguments to print the AST of the
// functions of `source` whose qualified name begins with `scope`.
std::vector<std::string> AstDumpArguments(std::string_view source,
                                          std::string_view scope);

bool IsCall(AstKind kind);

// The unqualified name that a call calls, or nothing.
std::string_view CalleeName(AstRef call);

// The node under the wrappers of `kinds`.
AstRef Unwrapped(AstRef node, std::initializer_list<AstKind> kinds);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_CPP_AST_H_
