// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The functions of fs/fuse in every unit of a kernel, each with its statements,
// for the checks that look at a whole function and at no path through it
// (copies.h, replies.h).
#ifndef TOOLS_FUSE_EXTRACT_PROGRAM_H_
#define TOOLS_FUSE_EXTRACT_PROGRAM_H_

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclBase.h"
#include "clang/AST/Expr.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "tools/fuse_extract/kinds.h"

namespace dcfs {

// Every statement of one declaration, once each, in source order.
class Statements final : public WholeTreeVisitor {
 public:
  bool VisitStmt(const clang::Stmt *absl_nonnull s) override;
  std::vector<const clang::Stmt *> all;

 private:
  absl::flat_hash_set<const clang::Stmt *> seen_;
};

// The record of `type`, or what it points to; null for neither.
const clang::RecordDecl *absl_nullable RecordOf(clang::QualType type);
bool IsRecord(clang::QualType type, std::string_view name);

// The field a member of a struct is: in C it is nothing else.
const clang::FieldDecl *absl_nonnull FieldOf(
    const clang::MemberExpr *absl_nonnull member);
// The name of the record a field belongs to, past those with no name.
std::string_view OwnerOf(const clang::FieldDecl *absl_nonnull field);

// What `s` calls by its name; null when it does not.
const clang::FunctionDecl *absl_nullable CalleeOf(
    const clang::Stmt *absl_nonnull s);
std::string_view NameOf(const clang::FunctionDecl *absl_nonnull f);

// The value of each field of an initialised struct, by its name.
absl::btree_map<std::string, const clang::Expr *> FieldsOf(
    const clang::InitListExpr *absl_nonnull list);

// A function with a body in fs/fuse.
struct FuseFunction {
  const clang::FunctionDecl *absl_nonnull decl;
  std::string where = {};  // FILE:FUNC
  std::vector<const clang::Stmt *> stmts = {};
};

class FuseProgram {
 public:
  // `root` is the kernel's tree, which the units' files are named in.
  FuseProgram(std::span<clang::ASTContext *const> units, std::string_view root);

  // The file of `d`, in the kernel's tree.
  std::string FileOf(const clang::Decl *absl_nonnull d) const;
  const std::vector<std::unique_ptr<FuseFunction>> &functions() const {
    return functions_;
  }
  // The variables at file scope, of every unit and file.
  const std::vector<const clang::VarDecl *> &variables() const {
    return variables_;
  }
  // The function of fs/fuse that `f` is, in whatever unit; null when it is
  // none, or null.
  const FuseFunction *absl_nullable Ours(
      const clang::FunctionDecl *absl_nullable f) const;

 private:
  std::string root_;
  std::vector<std::unique_ptr<FuseFunction>> functions_;
  std::vector<const clang::VarDecl *> variables_;
  absl::flat_hash_map<const clang::FunctionDecl *, const FuseFunction *>
      by_decl_;
  // The one with external linkage of each name.
  absl::flat_hash_map<std::string, const FuseFunction *> extern_;
};

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_PROGRAM_H_
