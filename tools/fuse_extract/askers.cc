// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/askers.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "clang/AST/Stmt.h"
#include "llvm/Support/Casting.h"
#include "tools/fuse_extract/opcodes.h"
#include "tools/fuse_extract/program.h"
#include "tools/fuse_extract/table.h"

namespace dcfs {
namespace {

constexpr std::string_view kUnknown = "?";

// The function that `s` names; null when it names none.
const clang::FunctionDecl *absl_nullable Named(
    const clang::Stmt *absl_nonnull s) {
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s);
  return ref == nullptr ? nullptr
                        : llvm::dyn_cast<clang::FunctionDecl>(ref->getDecl());
}

// The notification `s` is the case of; empty for anything else.
std::string NotificationOf(const clang::CaseStmt &s) {
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(s.getLHS()->IgnoreParenImpCasts());
  std::string name = ref == nullptr ? "" : ref->getDecl()->getNameAsString();
  return absl::StartsWith(name, "FUSE_NOTIFY_") ? name : "";
}

}  // namespace

// `KERNEL FILE:FUNC#N derived | ... | op=N[TEXT] | ...`, or a refusal of that
// form: a request that FUNC makes. (Those that FUNC sends it by are found by
// who calls them: For.)
void Askers::AddRequest(std::string_view row,
                        const absl::btree_map<int64_t, std::string> &names) {
  std::vector<std::string_view> words = absl::StrSplit(row, ' ');
  std::vector<std::string_view> site = absl::StrSplit(words[1], '#');
  if (site.size() < 2) {
    return;  // it is of a function, not of a request it makes
  }
  absl::StatusOr<std::optional<OpField>> op = OpFieldOf(row);
  auto name =
      op.ok() && op->has_value() ? names.find((*op)->value) : names.end();
  requests_[std::string(site[0])].emplace(name == names.end() ? kUnknown
                                                              : name->second);
}

void Askers::AddCalls(const FuseFunction &f, const FuseProgram &program) {
  absl::flat_hash_set<const clang::Stmt *> notified;
  for (const clang::Stmt *s : f.stmts) {
    const auto *branch = llvm::dyn_cast<clang::CaseStmt>(s);
    std::string name = branch == nullptr ? "" : NotificationOf(*branch);
    if (name.empty()) {
      continue;
    }
    Statements parts;
    parts.TraverseStmt(branch->getSubStmt());
    for (const clang::Stmt *part : parts.all) {
      if (const FuseFunction *callee = program.Ours(Named(part))) {
        entries_[callee->where].insert(name);
        notified.insert(part);
      }
    }
  }
  for (const clang::Stmt *s : f.stmts) {
    const FuseFunction *callee = program.Ours(Named(s));
    if (callee != nullptr && !notified.contains(s)) {
      calls_[f.where].insert(callee->where);
      callers_[callee->where].insert(f.where);
    }
  }
}

// The functions that a struct at file scope holds, each by its field.
void Askers::AddTables(const FuseProgram &program) {
  for (const clang::VarDecl *var : program.variables()) {
    const auto *list = var->hasInit()
                           ? llvm::dyn_cast<clang::InitListExpr>(var->getInit())
                           : nullptr;
    if (list == nullptr || !var->getType()->isRecordType()) {
      continue;
    }
    for (const auto &[field, value] : FieldsOf(list)) {
      if (const FuseFunction *f =
              program.Ours(Named(value->IgnoreParenCasts()))) {
        entries_[f->where].insert(
            absl::StrCat(var->getNameAsString(), ".", field));
      }
    }
  }
}

Askers::Askers(const FuseProgram &program,
               std::span<const std::string> requests,
               std::span<const Opcode> opcodes) {
  absl::btree_map<int64_t, std::string> names;
  for (const Opcode &opcode : opcodes) {
    names.emplace(opcode.value, opcode.name);
  }
  for (const std::string &row : requests) {
    AddRequest(row, names);
  }
  for (const auto &f : program.functions()) {
    AddCalls(*f, program);
  }
  AddTables(program);
}

void Askers::AddOwn(const std::string &where,
                    absl::btree_set<std::string> &found) const {
  if (auto own = requests_.find(where); own != requests_.end()) {
    found.insert(own->second.begin(), own->second.end());
  }
}

void Askers::AddOfCallees(const std::string &where,
                          absl::btree_set<std::string> &found) const {
  if (auto called = calls_.find(where); called != calls_.end()) {
    for (const std::string &callee : called->second) AddOwn(callee, found);
  }
}

bool Askers::AddEntries(const std::string &where,
                        absl::btree_set<std::string> &found) const {
  auto entries = entries_.find(where);
  if (entries != entries_.end()) {
    found.insert(entries->second.begin(), entries->second.end());
  }
  return entries != entries_.end();
}

void Askers::AddCallers(const std::string &where,
                        absl::btree_set<std::string> &found) const {
  absl::btree_set<std::string> seen = {where};
  std::vector<std::string> work = {where};
  while (!work.empty()) {
    std::string at = work.back();
    work.pop_back();
    AddOfCallees(at, found);
    if (requests_.contains(at)) {
      AddOwn(at, found);
      continue;
    }
    bool is_entry = AddEntries(at, found);
    auto callers = callers_.find(at);
    if (callers == callers_.end()) {
      if (!is_entry) found.emplace(kUnknown);
      continue;
    }
    for (const std::string &caller : callers->second) {
      if (seen.insert(caller).second) work.push_back(caller);
    }
  }
}

absl::btree_set<std::string> Askers::For(const std::string &where) const {
  absl::btree_set<std::string> found;
  if (requests_.contains(where)) {
    AddOwn(where, found);
    return found;
  }
  AddCallers(where, found);
  return found;
}

}  // namespace dcfs
