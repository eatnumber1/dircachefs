// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// A closed grammar: every statement of the function, in order, is one of the
// forms below and every expression in it is one of theirs. What is left over,
// whatever it is, refuses the function, as analysis.cc's kinds do.
#include "tools/fuse_extract/hand_built.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/Expr.h"
#include "clang/AST/OperationKinds.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/Basic/Builtins.h"
#include "llvm/Support/Casting.h"
#include "tools/fuse_extract/kinds.h"

namespace dcfs {
namespace {

using clang::ASTContext;
using clang::Expr;
using clang::FunctionDecl;
using clang::Stmt;
using clang::VarDecl;

constexpr std::string_view kHeader = "fuse_in_header";
constexpr std::string_view kState = "fuse_copy_state";
// The arguments of kCopyOne.
constexpr unsigned kCopyArguments = 3;
// What gives a list of links, and by its last argument how many (dev.c).
constexpr std::string_view kDequeue = "fuse_dequeue_forget";
constexpr unsigned kDequeueArguments = 3;
constexpr std::string_view kFree = "kfree";
// Lets go of the page the last copy was to, and copies nothing (dev.c).
constexpr std::string_view kFinish = "fuse_copy_finish";

// The functions whose value may be used, and those called for what they do to
// something else. Neither can reach the request: no argument may be the state,
// a list the function copies, or the address of a variable of its own.
constexpr auto kValues = std::to_array<std::string_view>({
    "fuse_get_unique_locked",  // the next number for a request
    kDequeue,                  // the link of a FORGET
});
constexpr auto kElsewhere = std::to_array<std::string_view>({
    "list_del_init",  // the interrupted request's place on a list
    "spin_unlock",    // the queue's lock
    kFree,            // the link of a FORGET, once it was read
});

// A number of bytes: `fixed`, and `each` for every link of the list.
struct Bytes {
  int64_t fixed = 0;
  int64_t each = 0;

  friend bool operator==(const Bytes &a, const Bytes &b) {
    return std::tie(a.fixed, a.each) == std::tie(b.fixed, b.each);
  }
};

// The variable `e` names, null when it names none.
const VarDecl *absl_nullable Named(const Expr *absl_nonnull e) {
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(e->IgnoreParenImpCasts());
  return ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
}

// What `e` is the operator `op` of, null for any other expression.
const Expr *absl_nullable OperandOf(const Expr *absl_nonnull e,
                                    clang::UnaryOperatorKind op) {
  const auto *unary =
      llvm::dyn_cast<clang::UnaryOperator>(e->IgnoreParenImpCasts());
  return unary != nullptr && unary->getOpcode() == op ? unary->getSubExpr()
                                                      : nullptr;
}

// The variable whose address `e` is; null when it is no such.
const VarDecl *absl_nullable AddressOf(const Expr *absl_nonnull e) {
  const Expr *operand = OperandOf(e, clang::UO_AddrOf);
  return operand == nullptr ? nullptr : Named(operand);
}

// Whether the lvalue `e` is a variable, or in one.
bool IsInVariable(const Expr *absl_nonnull e) {
  e = e->IgnoreParens();
  while (const auto *member = llvm::dyn_cast<clang::MemberExpr>(e)) {
    if (member->isArrow()) {
      return false;
    }
    e = member->getBase()->IgnoreParens();
  }
  return llvm::isa<clang::DeclRefExpr>(e);
}

// The field of `var` that `e` is, or, by `arrow`, of what `var` points to; null
// when it is no such.
const clang::FieldDecl *absl_nullable FieldOf(const Expr *absl_nonnull e,
                                              const VarDecl *absl_nullable var,
                                              bool arrow) {
  const auto *member =
      llvm::dyn_cast<clang::MemberExpr>(e->IgnoreParenImpCasts());
  return var != nullptr && member != nullptr && member->isArrow() == arrow &&
                 Named(member->getBase()) == var
             ? llvm::cast<clang::FieldDecl>(member->getMemberDecl())
             : nullptr;
}

// `e` when it is a call of the function `name`, or null.
const clang::CallExpr *absl_nullable CallOf(const Expr *absl_nonnull e,
                                            std::string_view name) {
  const auto *call = llvm::dyn_cast<clang::CallExpr>(e->IgnoreParenImpCasts());
  const FunctionDecl *callee =
      call == nullptr ? nullptr : call->getDirectCallee();
  return callee != nullptr && std::string_view(callee->getName()) == name
             ? call
             : nullptr;
}

// `s` when it is a plain assignment, or null.
const clang::BinaryOperator *absl_nullable Assignment(
    const Stmt *absl_nonnull s) {
  const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(s);
  return binary != nullptr && binary->getOpcode() == clang::BO_Assign ? binary
                                                                      : nullptr;
}

// The statements that `s`, a block or one statement by itself, runs.
std::vector<const Stmt *> StepsOf(const Stmt *absl_nonnull s) {
  const auto *block = llvm::dyn_cast<clang::CompoundStmt>(s);
  return block == nullptr ? std::vector<const Stmt *>{s}
                          : std::vector<const Stmt *>(block->body_begin(),
                                                      block->body_end());
}

// Every statement under a node that is evaluated: what a sizeof measures and a
// static_assert tests is not.
class Evaluated final : public WholeTreeVisitor {
 public:
  bool VisitStmt(const Stmt *absl_nonnull s) override {
    all.push_back(s);
    return true;
  }
  bool TraverseUnaryExprOrTypeTraitExpr(
      const clang::UnaryExprOrTypeTraitExpr *absl_nonnull trait) override {
    all.push_back(trait);
    return true;
  }
  bool TraverseStaticAssertDecl(
      const clang::StaticAssertDecl *absl_nonnull /*check*/) override {
    return true;
  }
  std::vector<const Stmt *> all;
};

// The one variable that `s` declares, null for any other statement.
const VarDecl *absl_nullable Declared(const Stmt *absl_nonnull s) {
  const auto *declared = llvm::dyn_cast<clang::DeclStmt>(s);
  return declared == nullptr || !declared->isSingleDecl()
             ? nullptr
             : llvm::dyn_cast<VarDecl>(declared->getSingleDecl());
}

// The reading of one function. In order, it
//  1. declares its variables, and gives each a value once: a number, the header
//     and the struct after it, a list and its length (Declare, Build);
//  2. gives up, before anything is copied, or runs a function that does nothing
//     to these (Build);
//  3. copies the header, the struct if no copy failed, and each link of the
//     list if none did (Send);
//  4. returns the first error, or all that was copied (Send).
class Wire {
 public:
  explicit Wire(const FunctionDecl *absl_nonnull f)
      : f_(f), context_(f->getASTContext()) {
    for (const clang::ParmVarDecl *param : f->parameters()) {
      state_ = IsState(param) ? param : state_;
    }
  }

  absl::StatusOr<std::string> Read() {
    Evaluated under;
    under.TraverseStmt(f_->getBody());
    if (absl::c_none_of(under.all, [](const Stmt *absl_nonnull s) {
          const auto *e = llvm::dyn_cast<Expr>(s);
          return e != nullptr && CallOf(e, kCopyOne) != nullptr;
        })) {
      return NotFoundErrorBuilder() << "the function copies nothing";
    }
    for (const Stmt *s : StepsOf(f_->getBody())) {
      if (returned_ || !(result_ == nullptr ? Build(s) : Send(s))) {
        return UnimplementedErrorBuilder()
               << "`" << SourceText(*s, context_)
               << "` is no form of what copies a request";
      }
    }
    if (!returned_) {
      return UnimplementedErrorBuilder()
             << "the function does not return at its end";
    }
    return absl::StrCat(
        "in=", items_.empty() ? "-" : absl::StrJoin(items_, ";"),
        " | header=", absl::StrJoin(header_fields_, ","));
  }

 private:
  static bool IsStruct(clang::QualType type, std::string_view name) {
    const clang::RecordDecl *record =
        type.getCanonicalType()->getAsRecordDecl();
    return record != nullptr && std::string_view(record->getName()) == name;
  }
  static bool IsState(const VarDecl *absl_nonnull var) {
    return var->getType()->isPointerType() &&
           IsStruct(var->getType()->getPointeeType(), kState);
  }

  std::optional<int64_t> Int(const Expr *absl_nonnull e) const {
    Expr::EvalResult result;
    if (!e->EvaluateAsInt(result, context_)) {
      return std::nullopt;
    }
    return result.Val.getInt().getExtValue();
  }

  bool IsSizeOf(const Expr *absl_nonnull e, clang::QualType type) const {
    return Int(e) == context_.getTypeSizeInChars(type).getQuantity();
  }

  // ---- What only gives a value ----

  // Whether the node `s` of an expression stores nothing, and has nothing that
  // the copies go by: neither the state nor the list.
  bool OnlyReads(const Stmt *absl_nonnull s) const {
    if (const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s)) {
      const auto *var = llvm::dyn_cast<VarDecl>(ref->getDecl());
      return var == nullptr || (var != list_ && !IsState(var));
    }
    if (const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(s)) {
      return !unary->isIncrementDecrementOp() &&
             (unary->getOpcode() != clang::UO_AddrOf ||
              !IsInVariable(unary->getSubExpr()));
    }
    if (const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(s)) {
      return !binary->isAssignmentOp();
    }
    if (const auto *trait =
            llvm::dyn_cast<clang::UnaryExprOrTypeTraitExpr>(s)) {
      return Int(trait).has_value();
    }
    if (const auto *call = llvm::dyn_cast<clang::CallExpr>(s)) {
      return absl::c_any_of(kValues, [&](std::string_view name) {
        return CallOf(call, name) != nullptr;
      });
    }
    if (const auto *declared = llvm::dyn_cast<clang::DeclStmt>(s)) {
      return absl::c_all_of(
          declared->decls(), [](const clang::Decl *absl_nonnull decl) {
            return llvm::isa<clang::StaticAssertDecl, VarDecl>(decl);
          });
    }
    // The rest of list_first_entry too, a statement expression (container_of).
    return llvm::isa<clang::IntegerLiteral, clang::ParenExpr, clang::CastExpr,
                     clang::MemberExpr, clang::OffsetOfExpr, clang::StmtExpr,
                     clang::CompoundStmt>(s);
  }

  bool IsValue(const Expr *absl_nonnull e) const {
    Evaluated under;
    under.TraverseStmt(e);
    return absl::c_all_of(under.all,
                          [&wire = *this](const Stmt *absl_nonnull s) {
                            return wire.OnlyReads(s);
                          });
  }

  // The bytes `e` says: a constant, a variable that has one, the header's
  // `len`, or the length of the list times a constant.
  std::optional<Bytes> Size(const Expr *absl_nonnull e) const {
    if (std::optional<int64_t> n = Int(e)) {
      return Bytes{.fixed = *n};
    }
    const Expr *bare = e->IgnoreParenImpCasts();
    if (auto it = numbers_.find(Named(bare)); it != numbers_.end()) {
      return Bytes{.fixed = it->second};
    }
    const clang::FieldDecl *field = FieldOf(bare, header_, /*arrow=*/false);
    if (field != nullptr) {
      return field->getName() == "len" ? len_ : std::nullopt;
    }
    const auto *product = llvm::dyn_cast<clang::BinaryOperator>(bare);
    if (product == nullptr || product->getOpcode() != clang::BO_Mul ||
        list_count_ == nullptr || Named(product->getLHS()) != list_count_) {
      return std::nullopt;
    }
    std::optional<int64_t> each = Int(product->getRHS());
    return each ? std::optional(Bytes{.each = *each}) : std::nullopt;
  }

  // ---- What comes before the header is copied ----

  // Whether `var`, whose value is given now, had none.
  bool First(const VarDecl *absl_nullable var) { return unset_.erase(var) > 0; }

  // `VAR;`, or `VAR = VALUE;`, of a number or a pointer, or a struct.
  bool Declare(const VarDecl *absl_nonnull var) {
    if (!var->hasLocalStorage()) {
      return false;
    }
    if (var->getType()->isStructureType()) {
      return DeclareStruct(var);
    }
    if (!var->getType()->isScalarType()) {
      return false;
    }
    if (!var->hasInit()) {
      unset_.insert(var);
      return true;
    }
    if (std::optional<int64_t> n = Int(var->getInit())) {
      numbers_[var] = *n;
    }
    return IsValue(var->getInit());
  }

  // `struct fuse_in_header ih;`, or the struct after it, and `= { ... }`: a
  // field that is not named is zero.
  bool DeclareStruct(const VarDecl *absl_nonnull var) {
    const VarDecl *&place =
        IsStruct(var->getType(), kHeader) ? header_ : first_;
    if (place != nullptr) {
      return false;
    }
    place = var;
    if (!var->hasInit()) {
      return true;
    }
    zeroed_.insert(var);
    const auto *list = llvm::dyn_cast<clang::InitListExpr>(var->getInit());
    if (list == nullptr) {
      return false;
    }
    // The semantic list has an element for each field with a name, in order.
    unsigned index = 0;
    for (const clang::FieldDecl *field :
         var->getType()->getAsRecordDecl()->getDefinitionOrSelf()->fields()) {
      if (field->isUnnamedBitField()) {
        return false;
      }
      const Expr *value = list->getInit(index++);
      if (!llvm::isa<clang::ImplicitValueInitExpr>(value) &&
          !Give(field, value)) {
        return false;
      }
    }
    return true;
  }

  // The field `field` of the header or the struct after it is given `value`: of
  // the header's, its len is known; of the other's, the length of the list in a
  // field that holds it whole, and nothing after it.
  bool Give(const clang::FieldDecl *absl_nonnull field,
            const Expr *absl_nonnull value) {
    if (!IsValue(value) || counted_field_ != nullptr) {
      return false;
    }
    if (std::string_view(field->getParent()->getName()) != kHeader) {
      const VarDecl *count = Named(value);
      bool counts = count != nullptr && count == list_count_ &&
                    !field->isBitField() &&
                    ASTContext::hasSameUnqualifiedType(field->getType(),
                                                       count->getType());
      counted_field_ = counts ? field : nullptr;
      return true;
    }
    header_fields_.insert(field->getName().str());
    if (field->getName() != "len") {
      return true;
    }
    len_ = Size(value);
    return len_.has_value();
  }

  // `list = fuse_dequeue_forget(VALUE, VALUE, &COUNT)`, once.
  bool Dequeue(const VarDecl *absl_nonnull list,
               const clang::CallExpr *absl_nonnull call) {
    if (list_ != nullptr) {
      return false;
    }
    if (call->getNumArgs() != kDequeueArguments || !IsValue(call->getArg(0)) ||
        !IsValue(call->getArg(1))) {
      return false;
    }
    list_ = list;
    list_count_ = AddressOf(call->getArg(2));
    return First(list_count_);
  }

  // `VAR.FIELD = VALUE`, once the struct is zero but for what it was given;
  // `VAR = fuse_dequeue_forget(.., .., &COUNT)`; the first copy; or `VAR =
  // VALUE`.
  bool Assign(const clang::BinaryOperator *absl_nonnull assign) {
    const Expr *value = assign->getRHS();
    for (const VarDecl *var : zeroed_) {
      if (const clang::FieldDecl *field =
              FieldOf(assign->getLHS(), var, /*arrow=*/false)) {
        return Give(field, value);
      }
    }
    const VarDecl *var = Named(assign->getLHS());
    if (var == nullptr || !First(var)) {
      return false;
    }
    if (const clang::CallExpr *call = CallOf(value, kDequeue)) {
      return Dequeue(var, call);
    }
    if (const clang::CallExpr *copy = CopyIn(value)) {
      result_ = var;
      left_ = len_.value_or(Bytes{});
      return Take(copy, header_);
    }
    return IsValue(value);
  }

  // `ih.len += SIZE`: the bytes of the list, once.
  bool Lengthen(const clang::CompoundAssignOperator *absl_nonnull add) {
    const clang::FieldDecl *field =
        FieldOf(add->getLHS(), header_, /*arrow=*/false);
    std::optional<Bytes> more = Size(add->getRHS());
    if (add->getOpcode() != clang::BO_AddAssign || field == nullptr ||
        field->getName() != "len" || !more || !len_ || len_->each != 0) {
      return false;
    }
    len_ = Bytes{.fixed = len_->fixed + more->fixed, .each = more->each};
    return true;
  }

  // `memset(&VAR, 0, sizeof(VAR))` of the header or the other struct, before it
  // is given anything.
  bool Clear(const clang::CallExpr *absl_nonnull call) {
    const VarDecl *var = AddressOf(call->getArg(0));
    return var != nullptr && (var == header_ || var == first_) &&
           Int(call->getArg(1)) == 0 &&
           IsSizeOf(call->getArg(2), var->getType()) &&
           zeroed_.insert(var).second;
  }

  // `F(...)`, a function that does something elsewhere (kElsewhere).
  bool RunsElsewhere(const Stmt *absl_nonnull s) const {
    const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
    return call != nullptr &&
           absl::c_any_of(kElsewhere,
                          [&](std::string_view name) {
                            return CallOf(call, name) != nullptr;
                          }) &&
           absl::c_all_of(call->arguments(),
                          [&wire = *this](const Expr *absl_nonnull argument) {
                            return wire.IsValue(argument);
                          });
  }

  // `if (VALUE) { F(...); return -ERROR; }`.
  bool GivesUp(const clang::IfStmt *absl_nonnull s) const {
    std::vector<const Stmt *> steps = StepsOf(s->getThen());
    const auto *back = steps.empty()
                           ? nullptr
                           : llvm::dyn_cast<clang::ReturnStmt>(steps.back());
    if (s->getElse() != nullptr || !IsValue(s->getCond()) || back == nullptr ||
        back->getRetValue() == nullptr ||
        Int(back->getRetValue()).value_or(0) >= 0) {
      return false;
    }
    steps.pop_back();
    return absl::c_all_of(steps,
                          [&wire = *this](const Stmt *absl_nonnull step) {
                            return wire.RunsElsewhere(step);
                          });
  }

  // Any statement before the header is copied, or that which copies it.
  bool Build(const Stmt *absl_nonnull s) {
    if (const auto *declared = llvm::dyn_cast<clang::DeclStmt>(s)) {
      const VarDecl *var = Declared(declared);
      return var != nullptr && Declare(var);
    }
    if (const auto *chosen = llvm::dyn_cast<clang::IfStmt>(s)) {
      return GivesUp(chosen);
    }
    if (const clang::BinaryOperator *assign = Assignment(s)) {
      return Assign(assign);
    }
    if (const auto *add = llvm::dyn_cast<clang::CompoundAssignOperator>(s)) {
      return Lengthen(add);
    }
    const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
    return call != nullptr &&
           (call->getBuiltinCallee() == clang::Builtin::BImemset
                ? Clear(call)
                : RunsElsewhere(call));
  }

  // ---- The copies ----

  // `fuse_copy_one(cs, &VAR, sizeof(VAR))`, or null for another call.
  const clang::CallExpr *absl_nullable CopyIn(
      const Expr *absl_nonnull e) const {
    const clang::CallExpr *call = CallOf(e, kCopyOne);
    return call != nullptr && call->getNumArgs() == kCopyArguments &&
                   state_ != nullptr && Named(call->getArg(0)) == state_
               ? call
               : nullptr;
  }

  // Whether `copy` is of the whole of `var`, which is zero but for what it was
  // given; it is then off what is left of `len`.
  bool Take(const clang::CallExpr *absl_nonnull copy,
            const VarDecl *absl_nullable var) {
    if (!zeroed_.contains(var) || AddressOf(copy->getArg(1)) != var ||
        !IsSizeOf(copy->getArg(2), var->getType())) {
      return false;
    }
    left_.fixed -= context_.getTypeSizeInChars(var->getType()).getQuantity();
    return true;
  }

  // The copy of `if (!err) err = COPY;`, or null.
  const clang::CallExpr *absl_nullable NextCopy(
      const Stmt *absl_nonnull s) const {
    const auto *chosen = llvm::dyn_cast<clang::IfStmt>(s);
    if (chosen == nullptr || chosen->getElse() != nullptr) {
      return nullptr;
    }
    const Expr *failed = OperandOf(chosen->getCond(), clang::UO_LNot);
    std::vector<const Stmt *> steps = StepsOf(chosen->getThen());
    const clang::BinaryOperator *assign =
        steps.size() == 1 ? Assignment(steps[0]) : nullptr;
    return failed != nullptr && Named(failed) == result_ && assign != nullptr &&
                   Named(assign->getLHS()) == result_
               ? CopyIn(assign->getRHS())
               : nullptr;
  }

  // Whether `s` is `if (err) return err;`.
  bool ReturnsError(const Stmt *absl_nonnull s) const {
    const auto *chosen = llvm::dyn_cast<clang::IfStmt>(s);
    if (chosen == nullptr || chosen->getElse() != nullptr) {
      return false;
    }
    std::vector<const Stmt *> steps = StepsOf(chosen->getThen());
    const auto *back = steps.size() == 1
                           ? llvm::dyn_cast<clang::ReturnStmt>(steps[0])
                           : nullptr;
    return Named(chosen->getCond()) == result_ && back != nullptr &&
           back->getRetValue() != nullptr &&
           Named(back->getRetValue()) == result_;
  }

  // `while (head) { p = head; if (!err) err = fuse_copy_one(cs, &p->FIELD,
  // ...); head = p->next; kfree(p); }`, those four in that order: a copy for
  // each link of the list, as many as the header's len and the struct say.
  bool Loop(const clang::WhileStmt *absl_nonnull s) {
    constexpr size_t kSteps = 4;
    std::vector<const Stmt *> steps = StepsOf(s->getBody());
    if (counted_field_ == nullptr || items_.empty() ||
        Named(s->getCond()) != list_ || steps.size() != kSteps) {
      return false;
    }
    const VarDecl *link = Declared(steps[0]);
    const clang::CallExpr *copy = NextCopy(steps[1]);
    const clang::BinaryOperator *next = Assignment(steps[2]);
    const auto *last = llvm::dyn_cast<clang::CallExpr>(steps.back());
    const clang::CallExpr *freed =
        last == nullptr ? nullptr : CallOf(last, kFree);
    if (link == nullptr || !link->hasInit() || copy == nullptr ||
        next == nullptr || freed == nullptr) {
      return false;
    }
    const Expr *copied = OperandOf(copy->getArg(1), clang::UO_AddrOf);
    const clang::FieldDecl *field =
        copied == nullptr ? nullptr : FieldOf(copied, link, /*arrow=*/true);
    const clang::FieldDecl *after =
        FieldOf(next->getRHS(), link, /*arrow=*/true);
    if (Named(link->getInit()) != list_ || field == nullptr ||
        !IsSizeOf(copy->getArg(2), field->getType()) ||
        left_.each != Int(copy->getArg(2)) || Named(next->getLHS()) != list_ ||
        after == nullptr || after->getName() != "next" ||
        Named(freed->getArg(0)) != link) {
      return false;
    }
    items_.push_back(absl::StrCat(
        "bytes[len == arg0.",
        std::string_view(counted_field_->getParent()->getName()), ".",
        std::string_view(counted_field_->getName()), "*", left_.each, "]"));
    left_.each = 0;
    return true;
  }

  // `return LEN;` after `if (err) return err;`, or `return err ? err : LEN;`:
  // all that `len` says was copied.
  bool Return(const clang::ReturnStmt *absl_nonnull back) {
    const Expr *value = back->getRetValue();
    if (value == nullptr) {
      return false;
    }
    const auto *chosen = llvm::dyn_cast<clang::ConditionalOperator>(
        value->IgnoreParenImpCasts());
    if (chosen != nullptr && Named(chosen->getCond()) == result_ &&
        Named(chosen->getTrueExpr()) == result_) {
      checked_ = true;
      value = chosen->getFalseExpr();
    }
    returned_ = true;
    return checked_ && left_ == Bytes{} && Size(value) == len_;
  }

  // Any statement after the header is copied.
  bool Send(const Stmt *absl_nonnull s) {
    if (const auto *back = llvm::dyn_cast<clang::ReturnStmt>(s)) {
      return Return(back);
    }
    if (checked_) {
      return false;
    }
    if (ReturnsError(s)) {
      checked_ = true;
      return true;
    }
    if (const clang::CallExpr *copy = NextCopy(s)) {
      items_.push_back(absl::StrCat(Int(copy->getArg(2)).value_or(0), "[",
                                    SourceText(*copy->getArg(2), context_),
                                    "]"));
      return items_.size() == 1 && Take(copy, first_);
    }
    if (const auto *loop = llvm::dyn_cast<clang::WhileStmt>(s)) {
      return Loop(loop);
    }
    const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
    return call != nullptr && CallOf(call, kFinish) != nullptr &&
           Named(call->getArg(0)) == state_;
  }

  const FunctionDecl *absl_nonnull f_;
  const ASTContext &context_;
  const VarDecl *absl_nullable state_ = nullptr;  // what a copy goes by
  // The header and the struct after it, and which are zero but for what they
  // were given.
  const VarDecl *absl_nullable header_ = nullptr;
  const VarDecl *absl_nullable first_ = nullptr;
  absl::flat_hash_set<const VarDecl *> zeroed_;
  absl::btree_set<std::string> header_fields_;
  std::optional<Bytes> len_;
  // The other variables: those with no value yet, and what the constant ones
  // are, whose value no form changes.
  absl::flat_hash_set<const VarDecl *> unset_;
  absl::flat_hash_map<const VarDecl *, int64_t> numbers_;
  // The list a call gave, the variable it put the length in, and the field of
  // the struct that was given that.
  const VarDecl *absl_nullable list_ = nullptr;
  const VarDecl *absl_nullable list_count_ = nullptr;
  const clang::FieldDecl *absl_nullable counted_field_ = nullptr;
  // The variable with the result of each copy, once the header was copied; what
  // `len` says is still to be; and what was, after the header.
  const VarDecl *absl_nullable result_ = nullptr;
  Bytes left_;
  std::vector<std::string> items_;
  bool checked_ = false;   // that no copy failed
  bool returned_ = false;  // the last statement was read
};

}  // namespace

absl::StatusOr<std::string> HandBuiltWire(const FunctionDecl *absl_nonnull f) {
  return Wire(f).Read();
}

}  // namespace dcfs
