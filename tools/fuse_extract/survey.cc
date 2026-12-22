// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/survey.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DynamicRecursiveASTVisitor.h"
#include "clang/AST/Expr.h"
#include "clang/AST/OperationKinds.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/Stmt.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/Support/Casting.h"

namespace dcfs {
namespace {

using clang::ASTContext;
using clang::Expr;
using clang::FunctionDecl;
using clang::MemberExpr;
using clang::Stmt;

std::string Where(const clang::NamedDecl *d, std::string_view root) {
  const clang::SourceManager &sm = d->getASTContext().getSourceManager();
  std::string_view file = sm.getFilename(sm.getExpansionLoc(d->getLocation()));
  if (!root.empty() && absl::ConsumePrefix(&file, root)) {
    absl::ConsumePrefix(&file, "/");
  }
  return absl::StrCat(file, ":", d->getName().str());
}

// Whether `parent` of `at` still names the object `at` names: a subscript of
// it, a field of it, parentheses, or a conversion that keeps the object.
bool KeepsObject(const Stmt *parent, const Stmt *at) {
  if (const auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent)) {
    return cast->getCastKind() == clang::CK_ArrayToPointerDecay ||
           cast->getCastKind() == clang::CK_NoOp;
  }
  if (const auto *subscript =
          llvm::dyn_cast<clang::ArraySubscriptExpr>(parent)) {
    return subscript->getBase() == at;
  }
  return llvm::isa<clang::ParenExpr>(parent) || llvm::isa<MemberExpr>(parent);
}

// Whether the use of `member` is the target of a store: the member, under
// subscripts, field accesses and conversions that keep the object, is the
// left side of an assignment or the operand of an increment or decrement.
bool IsStoreTarget(const MemberExpr *member, ASTContext &context) {
  const Stmt *at = member;
  for (;;) {
    auto parents = context.getParents(*at);
    const Stmt *parent = parents.size() == 1 ? parents[0].get<Stmt>() : nullptr;
    if (parent == nullptr) {
      return false;
    }
    if (const auto *op = llvm::dyn_cast<clang::BinaryOperator>(parent)) {
      return op->isAssignmentOp() && op->getLHS() == at;
    }
    if (const auto *op = llvm::dyn_cast<clang::UnaryOperator>(parent)) {
      return op->isIncrementDecrementOp();
    }
    if (!KeepsObject(parent, at)) {
      return false;
    }
    at = parent;
  }
}

bool IsFuseArgsField(const MemberExpr *member) {
  std::string name = member->getMemberDecl()->getName().str();
  if (name != "in_args" && name != "in_numargs") {
    return false;
  }
  const auto *owner = llvm::dyn_cast<clang::RecordDecl>(
      member->getMemberDecl()->getDeclContext());
  return owner != nullptr && owner->getName() == "fuse_args";
}

// Whether a function reads in_args or in_numargs.
class ReadsInArgs final : public clang::ConstDynamicRecursiveASTVisitor {
 public:
  explicit ReadsInArgs(ASTContext &context) : context_(context) {}

  bool VisitMemberExpr(const MemberExpr *member) override {
    if (IsFuseArgsField(member) && !IsStoreTarget(member, context_)) {
      reads = true;
    }
    return true;
  }

  bool reads = false;

 private:
  ASTContext &context_;
};

// The integers the function compares a field `minor` with by `<`, and whether
// it uses the field in any other way.
class MinorTests final : public clang::ConstDynamicRecursiveASTVisitor {
 public:
  explicit MinorTests(ASTContext &context) : context_(context) {}

  bool VisitMemberExpr(const MemberExpr *member) override {
    if (member->getMemberDecl()->getName() != "minor") {
      return true;
    }
    ++uses_;
    return true;
  }

  bool VisitBinaryOperator(const clang::BinaryOperator *op) override {
    const auto *member =
        llvm::dyn_cast<MemberExpr>(op->getLHS()->IgnoreParenImpCasts());
    if (member == nullptr || member->getMemberDecl()->getName() != "minor") {
      return true;
    }
    clang::Expr::EvalResult value;
    if (op->getOpcode() == clang::BO_LT &&
        op->getRHS()->EvaluateAsInt(value, context_)) {
      thresholds.insert(value.Val.getInt().getSExtValue());
      ++tests_;
    }
    return true;
  }

  bool OnlyLessThan() const { return uses_ == tests_; }

  absl::btree_set<int64_t> thresholds;

 private:
  ASTContext &context_;
  int uses_ = 0;
  int tests_ = 0;
};

}  // namespace

std::vector<std::string> ConsumerRows(
    std::string_view kernel, std::span<ASTContext *const> units,
    std::string_view root,
    const absl::btree_map<std::string, std::string> &modelled) {
  absl::btree_set<std::string> rows;
  for (ASTContext *context : units) {
    for (const clang::Decl *decl : context->getTranslationUnitDecl()->decls()) {
      const auto *f = llvm::dyn_cast<FunctionDecl>(decl);
      if (f == nullptr || !f->doesThisDeclarationHaveABody()) {
        continue;
      }
      ReadsInArgs reads(*context);
      reads.TraverseDecl(const_cast<FunctionDecl *>(f));
      if (!reads.reads) {
        continue;
      }
      auto model = modelled.find(f->getName().str());
      rows.insert(absl::StrCat(
          kernel, " ", Where(f, root), " consumer ",
          model == modelled.end() ? "not modelled"
                                  : absl::StrCat("modelled: ", model->second)));
    }
  }
  return {rows.begin(), rows.end()};
}

std::vector<std::string> CompatRows(std::string_view kernel,
                                    std::span<ASTContext *const> units,
                                    std::string_view root,
                                    std::string_view stage) {
  for (ASTContext *context : units) {
    for (const clang::Decl *decl : context->getTranslationUnitDecl()->decls()) {
      const auto *f = llvm::dyn_cast<FunctionDecl>(decl);
      if (f == nullptr || !f->doesThisDeclarationHaveABody() ||
          f->getName().str() != stage) {
        continue;
      }
      MinorTests tests(*context);
      tests.TraverseDecl(const_cast<FunctionDecl *>(f));
      std::string where = absl::StrCat(kernel, " ", Where(f, root), " compat ");
      if (!tests.OnlyLessThan() || tests.thresholds.empty()) {
        return {absl::StrCat(where,
                             "not derived: minor is used other than as "
                             "`minor < N`")};
      }
      return {absl::StrCat(where, "minor < ",
                           absl::StrJoin(tests.thresholds, ";"))};
    }
  }
  return {absl::StrCat(kernel, " compat not derived: ", stage,
                       " has no body in the units")};
}

}  // namespace dcfs
