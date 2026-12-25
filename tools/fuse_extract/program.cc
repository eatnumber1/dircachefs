// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/program.h"

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclBase.h"
#include "clang/AST/Expr.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/Support/Casting.h"

namespace dcfs {

bool Statements::VisitStmt(const clang::Stmt *absl_nonnull s) {
  if (seen_.insert(s).second) {
    all.push_back(s);
  }
  return true;
}

const clang::RecordDecl *absl_nullable RecordOf(clang::QualType type) {
  clang::QualType to = type->isPointerType() ? type->getPointeeType() : type;
  return to.getCanonicalType()->getAsRecordDecl();
}

bool IsRecord(clang::QualType type, std::string_view name) {
  const clang::RecordDecl *record = RecordOf(type);
  return record != nullptr && std::string_view(record->getName()) == name;
}

const clang::FieldDecl *absl_nonnull FieldOf(
    const clang::MemberExpr *absl_nonnull member) {
  return llvm::cast<clang::FieldDecl>(member->getMemberDecl());
}

std::string_view OwnerOf(const clang::FieldDecl *absl_nonnull field) {
  const clang::RecordDecl *record = field->getParent();
  while (record->getName().empty()) {
    const auto *outer =
        llvm::dyn_cast<clang::RecordDecl>(record->getDeclContext());
    if (outer == nullptr) {
      return "";
    }
    record = outer;
  }
  return record->getName();
}

const clang::FunctionDecl *absl_nullable CalleeOf(
    const clang::Stmt *absl_nonnull s) {
  const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
  return call == nullptr ? nullptr : call->getDirectCallee();
}

std::string_view NameOf(const clang::FunctionDecl *absl_nonnull f) {
  return f->getName();
}

absl::btree_map<std::string, const clang::Expr *> FieldsOf(
    const clang::InitListExpr *absl_nonnull list) {
  absl::btree_map<std::string, const clang::Expr *> fields;
  if (const clang::FieldDecl *one = list->getInitializedFieldInUnion()) {
    fields[one->getName().str()] = list->getInit(0);
    return fields;
  }
  unsigned index = 0;
  for (const clang::FieldDecl *field :
       list->getType()->getAsRecordDecl()->getDefinition()->fields()) {
    if (!field->isUnnamedBitField()) {
      fields[field->getName().str()] = list->getInit(index++);
    }
  }
  return fields;
}

FuseProgram::FuseProgram(std::span<clang::ASTContext *const> units,
                         std::string_view root)
    : root_(absl::StrCat(root, "/")) {
  for (const clang::ASTContext *unit : units) {
    for (const clang::Decl *decl : unit->getTranslationUnitDecl()->decls()) {
      if (const auto *var = llvm::dyn_cast<clang::VarDecl>(decl)) {
        variables_.push_back(var);
      }
      const auto *f = llvm::dyn_cast<clang::FunctionDecl>(decl);
      if (f == nullptr || !f->doesThisDeclarationHaveABody() ||
          !absl::StartsWith(FileOf(f), "fs/fuse/")) {
        continue;
      }
      Statements statements;
      statements.TraverseDecl(f);
      functions_.push_back(std::make_unique<FuseFunction>(
          FuseFunction{.decl = f,
                       .where = absl::StrCat(FileOf(f), ":", NameOf(f)),
                       .stmts = std::move(statements.all)}));
      by_decl_[f] = functions_.back().get();
      if (f->isExternallyVisible()) {
        extern_[f->getName().str()] = functions_.back().get();
      }
    }
  }
}

std::string FuseProgram::FileOf(const clang::Decl *absl_nonnull d) const {
  const clang::SourceManager &sm = d->getASTContext().getSourceManager();
  clang::PresumedLoc at = sm.getPresumedLoc(d->getLocation());
  if (at.isInvalid()) {
    return "";  // one that Clang makes itself, as __va_list_tag
  }
  std::string_view file = at.getFilename();
  absl::ConsumePrefix(&file, root_);
  return std::string(file);
}

const FuseFunction *absl_nullable FuseProgram::Ours(
    const clang::FunctionDecl *absl_nullable f) const {
  if (f == nullptr) {
    return nullptr;
  }
  if (auto it = by_decl_.find(f->getDefinition()); it != by_decl_.end()) {
    return it->second;
  }
  auto it = extern_.find(f->getName().str());
  return it == extern_.end() ? nullptr : it->second;
}

}  // namespace dcfs
