// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The kinds of C the analysis has been written for (analysis.h, survey.h):
// explicit tables, one line per kind with the place that handles it or why it
// does nothing to a request (kinds.cc). Everything else refuses: a function
// with a kind in no table, one Clang gains later included, is not analysed,
// and a row says so. Every function and every file-scope variable of every
// unit is checked, so none need be found to touch a request first (design:
// docs/plan/notes/kernel-as-fuse-specification-2026-12-21.md, "Every kind is
// listed").
#ifndef TOOLS_FUSE_EXTRACT_KINDS_H_
#define TOOLS_FUSE_EXTRACT_KINDS_H_

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_set.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclBase.h"
#include "clang/AST/DynamicRecursiveASTVisitor.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/Analysis/CFG.h"

namespace dcfs {

// What is looked up, each with a table of its own.
enum class KindTable : size_t {
  kDeclaration,      // clang::Decl::Kind
  kStatement,        // clang::Stmt::StmtClass, expressions included
  kCast,             // clang::CastKind
  kUnary,            // clang::UnaryOperatorKind
  kBinary,           // clang::BinaryOperatorKind
  kOperandTrait,     // clang::UnaryExprOrTypeTrait (sizeof and the like)
  kTypeTrait,        // clang::TypeTrait
  kType,             // clang::Type::TypeClass
  kBuiltinType,      // clang::BuiltinType::Kind
  kAttribute,        // clang::attr::Kind
  kBuiltinFunction,  // clang::Builtin::ID
  kCfgElement,       // clang::CFGElement::Kind
  kCfgTerminator,    // clang::Stmt::StmtClass
};
inline constexpr size_t kKindTables = 13;

// The kinds listed, as each table's enumerators, and the language options, as
// the flags of Clang's frontend without their values (`-fwrapv`).
struct ListedKinds {
  std::array<absl::flat_hash_set<unsigned>, kKindTables> kinds;
  absl::flat_hash_set<std::string> options;
};

// A visitor of every node Clang makes of a declaration: every walk of this
// package is one. Clang's own leaves out what it calls implicit code, the
// semantic form of an initialiser list, which alone holds the conversion of a
// record copied into an element (SemaInit.cpp, CheckSubElementType) and the
// lists of elements written with no braces. A node both forms hold is visited
// twice (RecursiveASTVisitor.h, TraverseInitListExpr).
class WholeTreeVisitor : public clang::ConstDynamicRecursiveASTVisitor {
 public:
  WholeTreeVisitor() { ShouldVisitImplicitCode = true; }
  ~WholeTreeVisitor() override;
  WholeTreeVisitor(const WholeTreeVisitor &) = delete;
  WholeTreeVisitor &operator=(const WholeTreeVisitor &) = delete;
  WholeTreeVisitor(WholeTreeVisitor &&) = delete;
  WholeTreeVisitor &operator=(WholeTreeVisitor &&) = delete;
};

// The source text of `s`, on one line: a row is one.
std::string SourceText(const clang::Stmt &s, const clang::ASTContext &context);

// The tables of kinds.cc.
const ListedKinds &EngineKinds();

// The first kind in `decl`, a declaration at file scope, that `listed`
// lacks, with its source text; nothing when each is listed. In all of a
// function with a body and of a variable: its types looked through
// (typedefs, typeof, pointers, arrays, parameters), its attributes and those
// of what it names, and its operands that are not evaluated. Of any other
// declaration, which runs no code, its own kind.
std::optional<std::string> UnlistedKind(const clang::Decl *decl,
                                        const ListedKinds &listed);

// The same for the elements and the terminators of a function's CFG, and for
// a function Clang builds none of (null).
std::optional<std::string> UnlistedInCfg(const clang::CFG *cfg,
                                         const clang::ASTContext &context,
                                         const ListedKinds &listed);

// The language options of a unit that differ from GNU C11's and are not
// listed, all of them, as flags of Clang's frontend; nothing when each is.
std::optional<std::string> UnlistedOption(const clang::ASTContext &context,
                                          const ListedKinds &listed);

// Whether `type` is, or holds by value, a record named `name`, in an array, a
// record, a union or an _Atomic; true too for a type with one in it that is
// not listed and no scalar, which is not looked into.
bool MayHold(clang::QualType type, std::string_view name);

// Whether `type` is, or holds by value, a pointer (to a pointer or to an
// array of them, at any depth) to a type that MayHold a record named `name`.
// A record's fields past the pointer are not followed to more pointers.
bool MayPointTo(clang::QualType type, std::string_view name);

// Whether `s` is assembly with an operand that MayHold a record named `name`,
// or a pointer to one: it may store any field of it.
bool IsAssemblyGiven(const clang::Stmt *s, std::string_view name);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_KINDS_H_
