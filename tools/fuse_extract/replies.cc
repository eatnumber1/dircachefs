// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/replies.h"

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "clang/AST/OperationKinds.h"
#include "clang/AST/PrettyPrinter.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/Analysis/CFG.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/raw_ostream.h"
#include "tools/fuse_extract/askers.h"
#include "tools/fuse_extract/kinds.h"
#include "tools/fuse_extract/opcodes.h"
#include "tools/fuse_extract/program.h"
#include "tools/fuse_extract/read_functions.h"

namespace dcfs {
namespace {

using clang::ASTContext;
using clang::Expr;
using clang::Stmt;
using clang::VarDecl;

// ---- What the daemon writes ----

constexpr std::string_view kHeader = "include/uapi/linux/fuse.h";
// The structs of that header whose names end in neither `_in`, which the kernel
// writes, nor `_out`; and whether the daemon writes one.
struct Record {
  std::string_view name;
  bool is_said;
};
constexpr auto kRecords = std::to_array<Record>({
    {.name = "fuse_attr", .is_said = true},
    {.name = "fuse_backing_map", .is_said = true},  // an ioctl's
    {.name = "fuse_dirent", .is_said = true},
    {.name = "fuse_direntplus", .is_said = true},
    {.name = "fuse_ext_header", .is_said = false},
    {.name = "fuse_file_lock", .is_said = true},
    {.name = "fuse_forget_one", .is_said = false},
    {.name = "fuse_in_header", .is_said = false},
    {.name = "fuse_ioctl_iovec", .is_said = true},
    {.name = "fuse_kstatfs", .is_said = true},
    {.name = "fuse_out_header", .is_said = true},
    {.name = "fuse_removemapping_one", .is_said = false},
    {.name = "fuse_secctx", .is_said = false},
    {.name = "fuse_secctx_header", .is_said = false},
    {.name = "fuse_statx", .is_said = true},
    {.name = "fuse_supp_groups", .is_said = false},
    {.name = "fuse_sx_time", .is_said = true},
    {.name = "fuse_uring_cmd_req", .is_said = true},
    {.name = "fuse_uring_req_header", .is_said = true},
});

// ---- What a path of a function comes to ----

// What is known where a path of a function is: the values of its variables, and
// whether it made the inode bad.
struct State {
  absl::flat_hash_map<const VarDecl *, int64_t> values = {};
  bool bad = false;

  bool operator==(const State &other) const = default;
};

// What holds on both.
State Join(const State &a, const State &b) {
  State both = {.bad = a.bad && b.bad};
  for (const auto &[var, value] : a.values) {
    auto it = b.values.find(var);
    if (it != b.values.end() && it->second == value) {
      both.values.emplace(var, value);
    }
  }
  return both;
}

// The variable that `e` names, and nothing else; null for anything else.
const VarDecl *absl_nullable NamedBy(const Expr *absl_nonnull e) {
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(e->IgnoreParenCasts());
  return ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
}

// `e` past what keeps its value (parentheses, a cast, __builtin_expect, and
// ERR_PTR, whose pointer is an error's number), with the signs on it.
struct Signed {
  const Expr *absl_nonnull e;
  std::vector<clang::UnaryOperatorKind> signs = {};  // the outermost first
};

Signed PastSigns(const Expr *absl_nonnull e) {
  constexpr auto kGiveTheirFirst =
      std::to_array<std::string_view>({"__builtin_expect", "ERR_PTR"});
  Signed at = {.e = e};
  for (;;) {
    at.e = at.e->IgnoreParens();
    const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(at.e);
    const auto *cast = llvm::dyn_cast<clang::CastExpr>(at.e);
    const clang::FunctionDecl *callee = CalleeOf(at.e);
    if (unary != nullptr && (unary->getOpcode() == clang::UO_LNot ||
                             unary->getOpcode() == clang::UO_Minus)) {
      at.signs.push_back(unary->getOpcode());
      at.e = unary->getSubExpr();
    } else if (cast != nullptr) {
      if (cast->getCastKind() == clang::CK_IntegralToBoolean) {
        at.signs.insert(at.signs.end(), 2, clang::UO_LNot);
      }
      at.e = cast->getSubExpr();
    } else if (callee != nullptr &&
               absl::c_contains(kGiveTheirFirst, NameOf(callee))) {
      at.e = llvm::cast<clang::CallExpr>(at.e)->getArg(0);
    } else {
      return at;
    }
  }
}

// The value of a constant or of a variable, with signs, where it is known.
std::optional<int64_t> SimpleValue(const Expr *absl_nonnull e,
                                   const State &state,
                                   const ASTContext &context) {
  Signed at = PastSigns(e);
  Expr::EvalResult result;
  std::optional<int64_t> value;
  if (auto it = state.values.find(NamedBy(at.e)); it != state.values.end()) {
    value = it->second;
  } else if (at.e->EvaluateAsInt(result, context)) {
    value = result.Val.getInt().tryExtValue();
  }
  if (!value.has_value()) {
    return std::nullopt;
  }
  while (!at.signs.empty()) {
    bool negates = at.signs.back() == clang::UO_LNot;
    value = negates ? int64_t{*value == 0} : -*value;
    at.signs.pop_back();
  }
  return value;
}

// The value of `e`: SimpleValue's, or that of the one of two that a `?:` whose
// condition is known chooses.
std::optional<int64_t> ValueOf(const Expr *absl_nonnull e, const State &state,
                               const ASTContext &context) {
  const Expr *bare = e->IgnoreParenImpCasts();
  if (const auto *either =
          llvm::dyn_cast<clang::BinaryConditionalOperator>(bare)) {
    std::optional<int64_t> common =
        SimpleValue(either->getCommon(), state, context);
    if (!common.has_value() || *common != 0) {
      return common;
    }
    return SimpleValue(either->getFalseExpr(), state, context);
  }
  if (const auto *chosen = llvm::dyn_cast<clang::ConditionalOperator>(bare)) {
    std::optional<int64_t> which =
        SimpleValue(chosen->getCond(), state, context);
    if (!which.has_value()) {
      return std::nullopt;
    }
    return SimpleValue(
        *which != 0 ? chosen->getTrueExpr() : chosen->getFalseExpr(), state,
        context);
  }
  return SimpleValue(e, state, context);
}

// What the paths from somewhere come to: the constants they return, or none
// when one may do anything else; and whether each makes the inode bad.
struct Outcome {
  absl::btree_set<int64_t> returns = {};
  bool bad = false;

  bool operator==(const Outcome &other) const = default;
};

// The paths of one function, and what each comes to.
class Paths {
 public:
  explicit Paths(const FuseFunction &f);

  // What every path comes to that goes from the condition of `branch` as it is
  // `holds`.
  Outcome After(const clang::IfStmt &branch, bool holds) const;

 private:
  struct End {
    std::optional<int64_t> value;  // none, but for a constant
    bool bad = false;
  };
  bool IsTracked(const VarDecl *absl_nullable var) const {
    return var != nullptr && var->hasLocalStorage() && !changed_.contains(var);
  }
  void Store(const VarDecl *absl_nullable var, const Expr *absl_nonnull value,
             State &state) const;
  void Assign(const clang::BinaryOperator &assign, State &state) const;
  void Declare(const clang::DeclStmt &declared, State &state) const;
  void Step(const Stmt *absl_nonnull s, State &state,
            std::vector<End> &ends) const;
  bool MayGo(const clang::CFGBlock &from, unsigned edge,
             const State &state) const;
  // What is known at the start of each block a run reaches, and its ends.
  struct Run {
    absl::flat_hash_map<const clang::CFGBlock *, State> in = {};
    std::vector<End> ends = {};
  };
  State Through(const clang::CFGBlock &block, State state,
                std::vector<End> &ends) const;
  void Follow(const clang::CFGBlock &block, const State &at, Run &run,
              std::vector<const clang::CFGBlock *> &work) const;
  Run RunFrom(const clang::CFGBlock &start, State state) const;
  std::optional<State> StateAt(const clang::CFGBlock &target,
                               const clang::IfStmt &branch) const;

  const ASTContext &context_;
  // Clang builds one for every function of C it can read (CFG.cpp, badCFG).
  absl_nonnull std::unique_ptr<clang::CFG> cfg_;
  // The variables that something but an assignment may change.
  absl::flat_hash_set<const VarDecl *> changed_;
  Run whole_;
};

Paths::Paths(const FuseFunction &f) : context_(f.decl->getASTContext()) {
  clang::CFG::BuildOptions build;
  build.setAllAlwaysAdd();
  cfg_ = clang::CFG::buildCFG(f.decl, f.decl->getBody(),
                              &f.decl->getASTContext(), build);
  for (const Stmt *s : f.stmts) {
    if (const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(s);
        unary != nullptr && (unary->getOpcode() == clang::UO_AddrOf ||
                             unary->isIncrementDecrementOp())) {
      changed_.insert(NamedBy(unary->getSubExpr()));
    }
    if (const auto *assembly = llvm::dyn_cast<clang::GCCAsmStmt>(s)) {
      for (const Expr *output : assembly->outputs()) {
        changed_.insert(NamedBy(output));
      }
    }
  }
  whole_ = RunFrom(cfg_->getEntry(), {});
}

void Paths::Store(const VarDecl *absl_nullable var,
                  const Expr *absl_nonnull value, State &state) const {
  if (!IsTracked(var)) {
    return;
  }
  std::optional<int64_t> n = ValueOf(value, state, context_);
  if (n.has_value()) {
    state.values[var] = *n;
  } else {
    state.values.erase(var);
  }
}

void Paths::Assign(const clang::BinaryOperator &assign, State &state) const {
  const VarDecl *var = NamedBy(assign.getLHS());
  if (assign.getOpcode() == clang::BO_Assign) {
    Store(var, assign.getRHS(), state);
  } else {
    state.values.erase(var);
  }
}

void Paths::Declare(const clang::DeclStmt &declared, State &state) const {
  for (const clang::Decl *decl : declared.decls()) {
    // The CFG has the declarations of variables, and no others.
    const auto *var = llvm::cast<VarDecl>(decl);
    if (var->hasInit()) {
      Store(var, var->getInit(), state);
    }
  }
}

// Runs `s`, one step of a block: its parts have run.
void Paths::Step(const Stmt *absl_nonnull s, State &state,
                 std::vector<End> &ends) const {
  const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(s);
  if (binary != nullptr && binary->isAssignmentOp()) {
    Assign(*binary, state);
  }
  if (const auto *declared = llvm::dyn_cast<clang::DeclStmt>(s)) {
    Declare(*declared, state);
  }
  const clang::FunctionDecl *callee = CalleeOf(s);
  if (callee != nullptr && NameOf(callee) == "fuse_make_bad") {
    state.bad = true;
  }
  if (const auto *end = llvm::dyn_cast<clang::ReturnStmt>(s)) {
    const Expr *value = end->getRetValue();
    ends.push_back({.value = value == nullptr ? std::nullopt
                                              : ValueOf(value, state, context_),
                    .bad = state.bad});
  }
}

// Whether a path may leave `from` by its `edge`: not by one its condition,
// which is known, does not choose.
bool Paths::MayGo(const clang::CFGBlock &from, unsigned edge,
                  const State &state) const {
  const auto *condition =
      llvm::dyn_cast_or_null<Expr>(from.getTerminatorCondition());
  constexpr unsigned kTwo = 2;  // the first is taken when it holds
  if (condition == nullptr || from.succ_size() != kTwo) {
    return true;
  }
  std::optional<int64_t> value = ValueOf(condition, state, context_);
  return !value.has_value() || (*value != 0) == (edge == 0);
}

// The state after `block`, with the returns in it added to `ends`.
State Paths::Through(const clang::CFGBlock &block, State state,
                     std::vector<End> &ends) const {
  for (const clang::CFGElement &element : block) {
    Step(element.castAs<clang::CFGStmt>().getStmt(), state, ends);
  }
  return state;
}

// Takes `at`, the state after `block`, to each block that may be next, which is
// added to `work` when less is known there now.
void Paths::Follow(const clang::CFGBlock &block, const State &at, Run &run,
                   std::vector<const clang::CFGBlock *> &work) const {
  unsigned edge = 0;
  for (const clang::CFGBlock *next : block.succs()) {
    bool goes = MayGo(block, edge++, at);
    if (next == nullptr || !goes) {
      continue;
    }
    auto [it, added] = run.in.try_emplace(next, at);
    State joined = Join(it->second, at);
    if (added || joined != it->second) {
      it->second = std::move(joined);
      work.push_back(next);
    }
  }
}

// Every path that starts at `start` in `state`. One that comes to the end of
// the function with no `return` may do anything.
Paths::Run Paths::RunFrom(const clang::CFGBlock &start, State state) const {
  Run run = {.in = {{&start, std::move(state)}}};
  std::vector<const clang::CFGBlock *> work = {&start};
  while (!work.empty()) {
    const clang::CFGBlock &block = *work.back();
    work.pop_back();
    std::vector<End> ends;  // those of a block are counted once, below
    Follow(block, Through(block, run.in.at(&block), ends), run, work);
  }
  for (const clang::CFGBlock *block : *cfg_) {
    auto in = run.in.find(block);
    if (in == run.in.end()) {
      continue;
    }
    size_t before = run.ends.size();
    State at = Through(*block, in->second, run.ends);
    if (run.ends.size() == before &&
        absl::c_linear_search(block->succs(), &cfg_->getExit())) {
      run.ends.push_back({.value = std::nullopt, .bad = at.bad});
    }
  }
  return run;
}

// What is known where the paths come to `target` from the condition of
// `branch`, by any of its parts; none where there is no such path.
std::optional<State> Paths::StateAt(const clang::CFGBlock &target,
                                    const clang::IfStmt &branch) const {
  Statements parts;
  parts.TraverseStmt(branch.getCond());
  std::optional<State> state;
  for (const clang::CFGBlock *block : *cfg_) {
    const Stmt *decides = block->getTerminatorStmt();
    auto in = whole_.in.find(block);
    // A part of a condition ends a block too, as `&&` does.
    if (in == whole_.in.end() ||
        (decides != &branch && !absl::c_linear_search(parts.all, decides))) {
      continue;
    }
    std::vector<End> ends;
    State at = Through(*block, in->second, ends);
    unsigned edge = 0;
    for (const clang::CFGBlock *next : block->succs()) {
      if (MayGo(*block, edge++, at) && next == &target) {
        state = state.has_value() ? Join(*state, at) : at;
      }
    }
  }
  return state;
}

Outcome Paths::After(const clang::IfStmt &branch, bool holds) const {
  const clang::CFGBlock *target = nullptr;
  for (const clang::CFGBlock *block : *cfg_) {
    if (block->getTerminatorStmt() == &branch) {
      target = holds ? *block->succ_begin() : *block->succ_rbegin();
    }
  }
  std::optional<State> state =
      target == nullptr ? std::nullopt : StateAt(*target, branch);
  if (!state.has_value()) {
    return {};
  }
  std::vector<End> ends = RunFrom(*target, *std::move(state)).ends;
  Outcome outcome;
  outcome.bad = !ends.empty() &&
                absl::c_all_of(ends, [](const End &end) { return end.bad; });
  for (const End &end : ends) {
    if (!end.value.has_value()) {
      return {.bad = outcome.bad};
    }
    outcome.returns.insert(*end.value);
  }
  return outcome;
}

// ---- What is said ----

// Whether the daemon writes the struct `name` of the header; none when neither
// its name nor the list says.
std::optional<bool> IsWritten(std::string_view name) {
  const auto *listed = absl::c_find_if(
      kRecords, [&](const Record &each) { return each.name == name; });
  if (listed != kRecords.end()) {
    return listed->is_said;
  }
  if (absl::EndsWith(name, "_out")) {
    return true;
  }
  return absl::EndsWith(name, "_in") ? std::optional(false) : std::nullopt;
}

// The records of the header that the daemon writes.
absl::StatusOr<absl::flat_hash_set<std::string>> SaidRecords(
    std::string_view kernel, std::span<ASTContext *const> units,
    const FuseProgram &program) {
  absl::flat_hash_set<std::string> said;
  for (const ASTContext *unit : units) {
    for (const clang::Decl *decl : unit->getTranslationUnitDecl()->decls()) {
      const auto *record = llvm::dyn_cast<clang::RecordDecl>(decl);
      if (record == nullptr || program.FileOf(record) != kHeader) {
        continue;
      }
      std::string name = record->getName().str();
      std::optional<bool> written = IsWritten(name);
      if (!written.has_value()) {
        return FailedPreconditionErrorBuilder()
               << kernel << ": who writes a struct " << name
               << "? Say it in kRecords (replies.cc)";
      }
      if (*written) {
        said.insert(std::move(name));
      }
    }
  }
  return said;
}

// Which values of fs/fuse are made of what the daemon wrote: a field of a
// record it writes, wherever that is; and the locals, the parameters and the
// results that are given such a value, or a pointer to one.
class Said {
 public:
  Said(const FuseProgram &program, absl::flat_hash_set<std::string> records)
      : program_(program), records_(std::move(records)) {
    while (Grow()) {
    }
  }

  // Whether `e`, of `f`, is made of what the daemon wrote.
  bool Has(const Expr *absl_nonnull e, const FuseFunction &f) const {
    return Look(e, f, /*for_flow=*/false);
  }

 private:
  bool IsSaidRecord(clang::QualType type) const {
    const clang::RecordDecl *record = RecordOf(type);
    return record != nullptr && records_.contains(record->getName().str());
  }
  std::optional<bool> IsSaid(const Stmt *absl_nonnull s, const FuseFunction &f,
                             bool for_flow) const;
  bool Look(const Expr *absl_nonnull e, const FuseFunction &f,
            bool for_flow) const;
  void AddParts(const Stmt *absl_nonnull s,
                std::vector<const Stmt *> &work) const;
  bool MayCarry(clang::QualType type) const;
  bool Give(const VarDecl *absl_nullable to, const Expr *absl_nullable value,
            const FuseFunction &f);
  bool GiveBy(const Stmt *absl_nonnull s, const FuseFunction &f);
  bool Grow();

  const FuseProgram &program_;
  absl::flat_hash_set<std::string> records_;
  absl::flat_hash_set<const VarDecl *> variables_;
  absl::flat_hash_set<const FuseFunction *> results_;
};

// Adds to `work` the parts of `s` that its value is made of. A call's are its
// arguments; but a pointer it returns is made only of pointers to bytes, as
// memchr's: an inode that is found by a node id is the kernel's own.
void Said::AddParts(const Stmt *absl_nonnull s,
                    std::vector<const Stmt *> &work) const {
  if (llvm::isa<clang::UnaryExprOrTypeTraitExpr>(s)) {
    return;  // it is not evaluated
  }
  const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
  if (call == nullptr) {
    absl::c_copy_if(
        s->children(), std::back_inserter(work),
        [](const Stmt *absl_nullable part) { return part != nullptr; });
    return;
  }
  for (const Expr *argument : call->arguments()) {
    clang::QualType type = argument->IgnoreParenImpCasts()->getType();
    bool bytes = type->isPointerType() &&
                 (type->getPointeeType()->isAnyCharacterType() ||
                  type->getPointeeType()->isVoidType() || IsSaidRecord(type));
    if (!call->getType()->isPointerType() || bytes || type->isArrayType()) {
      work.push_back(argument);
    }
  }
}

// Whether `s` by itself is said, or is not whatever its parts are; none where
// they say it. `for_flow`: whether it is asked for a value that is handed on.
// An error the daemon answered is not followed: what a function does with one
// is its own caller's business, and near every `if (err)` would be a row.
std::optional<bool> Said::IsSaid(const Stmt *absl_nonnull s,
                                 const FuseFunction &f, bool for_flow) const {
  if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(s)) {
    const clang::FieldDecl *field = FieldOf(member);
    if (!records_.contains(std::string(OwnerOf(field)))) {
      return std::nullopt;
    }
    return !for_flow || OwnerOf(field) != "fuse_out_header" ||
           field->getName() != "error";
  }
  if (const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s)) {
    const auto *var = llvm::dyn_cast<VarDecl>(ref->getDecl());
    return var != nullptr &&
           (variables_.contains(var) || IsSaidRecord(var->getType()));
  }
  const clang::FunctionDecl *callee = CalleeOf(s);
  if (callee == nullptr) {
    return std::nullopt;
  }
  if (const FuseFunction *ours = program_.Ours(callee)) {
    return results_.contains(ours);
  }
  // How long what the daemon writes to /dev/fuse is.
  return NameOf(callee) == "iov_iter_count" &&
                 absl::StartsWith(f.where, "fs/fuse/dev.c:")
             ? std::optional(true)
             : std::nullopt;
}

bool Said::Look(const Expr *absl_nonnull e, const FuseFunction &f,
                bool for_flow) const {
  std::vector<const Stmt *> work = {e};
  while (!work.empty()) {
    const Stmt *s = work.back();
    work.pop_back();
    std::optional<bool> said = IsSaid(s, f, for_flow);
    if (!said.has_value()) {
      AddParts(s, work);
    } else if (*said) {
      return true;
    }
  }
  return false;
}

// Whether a value of `type` may be the daemon's: not a pointer to a struct of
// the kernel's own, by whatever it was found.
bool Said::MayCarry(clang::QualType type) const {
  return !type->isPointerType() || RecordOf(type) == nullptr ||
         IsSaidRecord(type);
}

// Notes that `to` is given `value`; whether it was not known to be said.
bool Said::Give(const VarDecl *absl_nullable to,
                const Expr *absl_nullable value, const FuseFunction &f) {
  if (to == nullptr || value == nullptr || variables_.contains(to) ||
      !MayCarry(to->getType())) {
    return false;
  }
  const Expr *given = value;
  if (!Look(given, f, /*for_flow=*/true)) {
    return false;
  }
  variables_.insert(to);
  return true;
}

// The same of what `s` stores in variables, gives parameters, or returns.
bool Said::GiveBy(const Stmt *absl_nonnull s, const FuseFunction &f) {
  bool grew = false;
  if (const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s)) {
    return assign->isAssignmentOp() &&
           Give(NamedBy(assign->getLHS()), assign->getRHS(), f);
  }
  if (const auto *declared = llvm::dyn_cast<clang::DeclStmt>(s)) {
    for (const clang::Decl *decl : declared->decls()) {
      const auto *var = llvm::dyn_cast<VarDecl>(decl);
      grew |= var != nullptr && Give(var, var->getInit(), f);
    }
    return grew;
  }
  if (const auto *end = llvm::dyn_cast<clang::ReturnStmt>(s)) {
    const Expr *value = end->getRetValue();
    if (value == nullptr || results_.contains(&f) ||
        !MayCarry(f.decl->getReturnType()) ||
        !Look(value, f, /*for_flow=*/true)) {
      return false;
    }
    results_.insert(&f);
    return true;
  }
  const FuseFunction *callee = program_.Ours(CalleeOf(s));
  if (callee == nullptr) {
    return false;
  }
  const auto *call = llvm::cast<clang::CallExpr>(s);
  for (const clang::ParmVarDecl *param : callee->decl->parameters()) {
    grew |= Give(param, call->getArg(param->getFunctionScopeIndex()), f);
  }
  return grew;
}

bool Said::Grow() {
  bool grew = false;
  for (const auto &f : program_.functions()) {
    for (const Stmt *s : f->stmts) {
      grew |= GiveBy(s, *f);
    }
  }
  return grew;
}

// ---- The rows ----

// `e` as it is written, and, where that has a macro, with each as what it
// stands for, so that a constant that changes changes the row. Not for one with
// a statement in it, as WARN_ON's.
std::string Text(const Expr *absl_nonnull e, const ASTContext &context) {
  std::string written = SourceText(*e, context);
  Statements parts;
  parts.TraverseStmt(e);
  bool has_macro = false;
  for (const Stmt *s : parts.all) {
    if (llvm::isa<clang::StmtExpr>(s)) {
      return absl::StrCat("`", written, "`");
    }
    has_macro = has_macro || s->getBeginLoc().isMacroID();
  }
  if (!has_macro) {
    return absl::StrCat("`", written, "`");
  }
  std::string expanded;
  llvm::raw_string_ostream out(expanded);
  e->printPretty(out, nullptr, clang::PrintingPolicy(context.getLangOpts()));
  // The names min() and the like make are numbered over the unit.
  if (absl::StrContains(expanded, "__UNIQUE_ID")) {
    return absl::StrCat("`", written, "`");
  }
  return absl::StrCat(
      "`", written, "`, which is `",
      absl::StrJoin(
          absl::StrSplit(expanded, absl::ByAnyChar(" \n"), absl::SkipEmpty()),
          " "),
      "`");
}

// The errors fs/fuse returns for what the daemon wrote, by name; any other is
// said by its number, as is -1, which is no error in readdir.c.
struct Errno {
  int64_t number;
  std::string_view name;
};
constexpr auto kErrnos = std::to_array<Errno>({
    {.number = E2BIG, .name = "E2BIG"},
    {.number = EFAULT, .name = "EFAULT"},
    {.number = EINVAL, .name = "EINVAL"},
    {.number = EIO, .name = "EIO"},
    {.number = ENAMETOOLONG, .name = "ENAMETOOLONG"},
    {.number = ENOENT, .name = "ENOENT"},
    {.number = ENOMEM, .name = "ENOMEM"},
    {.number = EOPNOTSUPP, .name = "EOPNOTSUPP"},
});

std::string NumberText(int64_t n) {
  const auto *error = absl::c_find_if(
      kErrnos, [&](const Errno &each) { return each.number == -n; });
  return error == kErrnos.end() ? absl::StrCat(n)
                                : absl::StrCat("-", error->name);
}

// `returns -EIO`, `returns 0 or 1`, `goes on`; and the inode.
std::string TextOf(const Outcome &outcome) {
  auto add_number = [](std::string *absl_nonnull out, int64_t n) {
    absl::StrAppend(out, NumberText(n));
  };
  return absl::StrCat(outcome.returns.empty() ? "goes on" : "returns ",
                      absl::StrJoin(outcome.returns, " or ", add_number),
                      outcome.bad ? ", and the inode is bad" : "");
}

// The conditions `s` has, but a function's `return`.
const Expr *absl_nullable ConditionOf(const Stmt *absl_nonnull s) {
  if (const auto *branch = llvm::dyn_cast<clang::IfStmt>(s)) {
    return branch->getCond();
  }
  if (const auto *loop = llvm::dyn_cast<clang::WhileStmt>(s)) {
    return loop->getCond();
  }
  if (const auto *loop = llvm::dyn_cast<clang::DoStmt>(s)) {
    return loop->getCond();
  }
  if (const auto *loop = llvm::dyn_cast<clang::ForStmt>(s)) {
    return loop->getCond();
  }
  if (const auto *choice = llvm::dyn_cast<clang::SwitchStmt>(s)) {
    return choice->getCond();
  }
  if (const auto *either =
          llvm::dyn_cast<clang::BinaryConditionalOperator>(s)) {
    return either->getCommon();
  }
  const auto *either = llvm::dyn_cast<clang::ConditionalOperator>(s);
  return either == nullptr ? nullptr : either->getCond();
}

// Whether `e` says that something holds, rather than how much there is.
bool IsTruth(const Expr *absl_nonnull e) {
  const Expr *bare = e->IgnoreParenImpCasts();
  const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(bare);
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(bare);
  return e->getType()->isBooleanType() ||
         (binary != nullptr &&
          (binary->isLogicalOp() || binary->isComparisonOp())) ||
         (unary != nullptr && unary->getOpcode() == clang::UO_LNot);
}

// What `f` returns by `s` when that says whether something holds of what the
// daemon wrote; null for anything else.
const Expr *absl_nullable PredicateOf(const Stmt *absl_nonnull s,
                                      const FuseFunction &f, const Said &said) {
  const auto *end = llvm::dyn_cast<clang::ReturnStmt>(s);
  const Expr *value = end == nullptr ? nullptr : end->getRetValue();
  return value != nullptr && IsTruth(value) && said.Has(value, f) ? value
                                                                  : nullptr;
}

// A condition of a function on what the daemon wrote, and whether its sides
// come to the same.
struct Condition {
  std::string text = {};
  std::string ends = {};  // ` | then END | else END`; empty for the same
};

// What `s` of `f` asks of what the daemon wrote; none where it asks nothing.
std::optional<Condition> ConditionAt(const Stmt *absl_nonnull s,
                                     const FuseFunction &f, const Said &said,
                                     std::optional<Paths> &paths) {
  const Expr *condition = ConditionOf(s);
  if (condition == nullptr || !said.Has(condition, f)) {
    return std::nullopt;
  }
  Condition found = {.text = Text(condition, f.decl->getASTContext())};
  const auto *branch = llvm::dyn_cast<clang::IfStmt>(s);
  if (branch == nullptr) {
    return found;
  }
  if (!paths.has_value()) {
    paths.emplace(f);
  }
  Outcome then = paths->After(*branch, true);
  Outcome otherwise = paths->After(*branch, false);
  if (then != otherwise) {
    found.ends =
        absl::StrCat(" | then ", TextOf(then), " | else ", TextOf(otherwise));
  }
  return found;
}

// Adds the rows of `f`.
void AddRows(std::string_view kernel, const FuseFunction &f, const Said &said,
             const Askers &askers, absl::btree_set<std::string> &rows) {
  std::string head = absl::StrCat(kernel, " ", f.where);
  std::string tail =
      absl::StrCat(" | for=", absl::StrJoin(askers.For(f.where), ", "));
  std::optional<Paths> paths;
  size_t rules = 0;
  absl::btree_map<std::string, int> asked;  // how often each other one is
  for (const Stmt *s : f.stmts) {
    if (const Expr *value = PredicateOf(s, f, said)) {
      rows.insert(absl::StrCat(head, " reply#", ++rules, " holds if ",
                               Text(value, f.decl->getASTContext()), tail));
    }
    std::optional<Condition> condition = ConditionAt(s, f, said, paths);
    if (!condition.has_value()) {
      continue;
    }
    if (condition->ends.empty()) {
      ++asked[condition->text];
    } else {
      rows.insert(absl::StrCat(head, " reply#", ++rules, " if ",
                               condition->text, condition->ends, tail));
    }
  }
  for (const auto &[text, times] : asked) {
    std::string often = times == 1 ? "" : absl::StrCat(", ", times, " times");
    rows.insert(absl::StrCat(head, " asks ", text, often));
  }
}

}  // namespace

absl::StatusOr<std::vector<std::string>> ReplyRows(
    std::string_view kernel, std::span<ASTContext *const> units,
    std::string_view root, const ReadFunctions &read,
    std::span<const std::string> requests, std::span<const Opcode> opcodes) {
  FuseProgram program(units, root);
  Askers askers(program, requests, opcodes);
  ASSIGN_OR_RETURN(absl::flat_hash_set<std::string> records,
                   SaidRecords(kernel, units, program));
  Said said(program, std::move(records));
  absl::btree_set<std::string> rows;
  for (const auto &f : program.functions()) {
    AddRows(kernel, *f, said, askers, rows);
  }
  for (const auto &[name, rule] : read) {
    rows.insert(absl::StrCat(kernel, " rule ", name, " | ",
                             absl::StrJoin(rule.sources, " "), " | ",
                             rule.words));
  }
  return std::vector<std::string>(rows.begin(), rows.end());
}

}  // namespace dcfs
