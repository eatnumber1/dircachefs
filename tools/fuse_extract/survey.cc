// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/survey.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "clang/AST/OperationKinds.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Lex/Lexer.h"
#include "llvm/Support/Casting.h"
#include "tools/fuse_extract/hand_built.h"
#include "tools/fuse_extract/kinds.h"

namespace dcfs {
namespace {

using clang::ASTContext;
using clang::Expr;
using clang::FunctionDecl;
using clang::MemberExpr;
using clang::Stmt;

std::string Where(const clang::NamedDecl *absl_nonnull d,
                  std::string_view root) {
  const clang::SourceManager &sm = d->getASTContext().getSourceManager();
  std::string_view file = sm.getFilename(sm.getExpansionLoc(d->getLocation()));
  if (!root.empty() && absl::ConsumePrefix(&file, root)) {
    absl::ConsumePrefix(&file, "/");
  }
  return absl::StrCat(file, ":", d->getName().str());
}

// The parent of `s` when it is one statement; null for none, for two (a
// designated initialiser's value: the designator and the semantic list), and
// for a declaration or a type (an initialiser, a typeof's operand).
const Stmt *absl_nullable StmtParent(const Stmt *absl_nonnull s,
                                     ASTContext &context) {
  auto parents = context.getParents(*s);
  return parents.size() == 1 ? parents[0].get<Stmt>() : nullptr;
}

// Whether `parent` of `at` still names the object `at` names: a subscript of
// it, a field of it, parentheses, or a conversion that keeps the object.
bool KeepsObject(const Stmt *absl_nonnull parent, const Stmt *absl_nonnull at) {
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
bool IsStoreTarget(const MemberExpr *absl_nonnull member, ASTContext &context) {
  const Stmt *at = member;
  for (;;) {
    const Stmt *parent = StmtParent(at, context);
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

bool IsFuseArgsField(const MemberExpr *absl_nonnull member) {
  std::string name = member->getMemberDecl()->getName().str();
  if (name != "in_args" && name != "in_numargs") {
    return false;
  }
  // In C a member expression names a field, whose parent is its record.
  return llvm::cast<clang::FieldDecl>(member->getMemberDecl())
             ->getParent()
             ->getName() == "fuse_args";
}

// Whether a function reads in_args or in_numargs.
class ReadsInArgs final : public WholeTreeVisitor {
 public:
  explicit ReadsInArgs(ASTContext &context) : context_(context) {}

  bool VisitMemberExpr(const MemberExpr *absl_nonnull member) override {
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
// it uses the field in any other way. A test visited twice is two uses and two
// tests.
class MinorTests final : public WholeTreeVisitor {
 public:
  explicit MinorTests(ASTContext &context) : context_(context) {}

  bool VisitMemberExpr(const MemberExpr *absl_nonnull member) override {
    if (member->getMemberDecl()->getName() != "minor") {
      return true;
    }
    ++uses_;
    return true;
  }

  bool VisitBinaryOperator(
      const clang::BinaryOperator *absl_nonnull op) override {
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

// Whether `s` lies under `ancestor`, past the declarations between (a
// declaration's initialiser is under its declaration's statement). The
// climb ends at the translation unit, which has no parent. A node with two
// parents (a designated initialiser's value: the designator and the
// semantic list) climbs by the first; both lie under the same declaration.
bool Under(const Stmt *absl_nonnull s, const Stmt *absl_nonnull ancestor,
           ASTContext &context) {
  clang::DynTypedNode at = clang::DynTypedNode::create(*s);
  for (;;) {
    if (at.get<Stmt>() == ancestor) {
      return true;
    }
    auto parents = context.getParents(at);
    if (parents.empty()) {
      return false;
    }
    at = parents[0];
  }
}

// Whether `cond` holds only where a field `minor` is below a constant:
// `minor < N`, or a conjunction one side of which is such a test. It runs
// only when every use of a field `minor` is a `<` with a constant on the
// right (CompatRows, MinorTests), so such a comparison's N is a constant.
bool ImpliesMinorBelow(const Expr *absl_nonnull cond) {
  std::vector<const Expr *> work = {cond};
  while (!work.empty()) {
    const auto *op = llvm::dyn_cast<clang::BinaryOperator>(
        work.back()->IgnoreParenImpCasts());
    work.pop_back();
    if (op != nullptr && op->getOpcode() == clang::BO_LAnd) {
      work.push_back(op->getLHS());
      work.push_back(op->getRHS());
      continue;
    }
    const auto *member =
        op == nullptr
            ? nullptr
            : llvm::dyn_cast<MemberExpr>(op->getLHS()->IgnoreParenImpCasts());
    if (member != nullptr && op->getOpcode() == clang::BO_LT &&
        member->getMemberDecl()->getName() == "minor") {
      return true;
    }
  }
  return false;
}

bool IsArgsRecord(clang::QualType type) {
  const clang::RecordDecl *record = type.getCanonicalType()->getAsRecordDecl();
  return record != nullptr && record->getName() == "fuse_args";
}

// Whether `s` names a struct fuse_args or a field of one (an lvalue: a
// struct value, such as an assignment's, is a copy no store reaches the
// object through), or is a pointer to one: where a walk of StageStores
// starts.
bool NamesArgs(const Stmt *absl_nonnull s) {
  const auto *e = llvm::dyn_cast<Expr>(s);
  if (e == nullptr) {
    return false;
  }
  clang::QualType type = e->getType();
  const auto *member = llvm::dyn_cast<MemberExpr>(e);
  // In C a member expression names a field.
  return (type->isPointerType() && IsArgsRecord(type->getPointeeType())) ||
         (e->isGLValue() &&
          (IsArgsRecord(type) ||
           (member != nullptr &&
            llvm::cast<clang::FieldDecl>(member->getMemberDecl())
                    ->getParent()
                    ->getName() == "fuse_args")));
}

// Whether `parent`, of an expression that names a struct fuse_args, only
// names it in its turn: a member, a subscript or a dereference of it,
// parentheses, or a pointer moved by an addition. A call that is given a
// pointer and returns one, or an assignment that keeps one, names it too,
// but may store.
bool Renames(const Stmt *absl_nonnull parent) {
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(parent);
  const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(parent);
  return NamesArgs(parent) &&
         (llvm::isa<MemberExpr, clang::ArraySubscriptExpr, clang::ParenExpr>(
              parent) ||
          (unary != nullptr && unary->getOpcode() == clang::UO_Deref) ||
          (binary != nullptr && binary->isAdditiveOp()));
}

// The statements of a stage that may change a request. From each
// expression that names a struct fuse_args, a pointer to one or a field of
// one (NamesArgs), the walk goes up while its parent keeps naming the same
// bytes (KeepsObject), and ends in a read: a load, an operand of sizeof or
// alignof (not evaluated), or a parent that only names the object in its
// turn, whose own walk judges it (Renames). Any other end is a store (the
// fourth reader's finding 1): an assignment, an increment, an address
// taken, a conversion, a call's argument, whatever the call returns, an
// initialiser or a decay kept anywhere, the whole object assigned. The
// default is the store.
class StageStores final : public WholeTreeVisitor {
 public:
  explicit StageStores(ASTContext &context) : context_(context) {}

  bool VisitExpr(const Expr *absl_nonnull e) override {
    if (!NamesArgs(e)) {
      return true;
    }
    if (const Stmt *store = StoreFrom(e)) {
      stores.push_back(store);
    }
    return true;
  }

  bool VisitLabelStmt(const clang::LabelStmt *absl_nonnull label) override {
    labels.push_back(label);
    return true;
  }

  bool VisitSwitchStmt(const clang::SwitchStmt *absl_nonnull s) override {
    switches.push_back(s);
    return true;
  }

  bool VisitIfStmt(const clang::IfStmt *absl_nonnull s) override {
    ifs.push_back(s);
    return true;
  }

  std::vector<const Stmt *> stores;
  std::vector<const clang::LabelStmt *> labels;
  std::vector<const clang::SwitchStmt *> switches;
  std::vector<const clang::IfStmt *> ifs;

 private:
  // The statement that stores, from the end of the walk from `e`; null when
  // the walk ends in a read. A walk with no statement parent ends with a
  // store at its last node (Under climbs from there through declarations).
  const Stmt *absl_nullable StoreFrom(const Expr *absl_nonnull e) {
    const Stmt *at = e;
    for (;;) {
      const Stmt *parent = StmtParent(at, context_);
      if (parent == nullptr) {
        return at;
      }
      const auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(parent);
      bool load =
          cast != nullptr && cast->getCastKind() == clang::CK_LValueToRValue;
      if (load || llvm::isa<clang::UnaryExprOrTypeTraitExpr>(parent) ||
          Renames(parent)) {
        return nullptr;
      }
      if (!KeepsObject(parent, at)) {
        return Reported(parent);
      }
      at = parent;
    }
  }

  // `s` past the implicit conversions above it, which are reported as what
  // they convert for (memset's call, not its converted argument).
  const Stmt *absl_nonnull Reported(const Stmt *absl_nonnull s) {
    while (llvm::isa<clang::ImplicitCastExpr>(s)) {
      const Stmt *above = StmtParent(s, context_);
      if (above == nullptr) {
        return s;
      }
      s = above;
    }
    return s;
  }

  ASTContext &context_;
};

// Whether a jump may enter `then` past the test above it: a label in it, or
// a case label in it of a switch outside it.
bool Entered(const StageStores &stage, const Stmt *absl_nonnull then,
             ASTContext &context) {
  if (absl::c_any_of(stage.labels,
                     [&](const clang::LabelStmt *absl_nonnull label) {
                       return Under(label, then, context);
                     })) {
    return true;
  }
  return absl::c_any_of(
      stage.switches, [&](const clang::SwitchStmt *absl_nonnull sw) {
        bool outside = !Under(sw, then, context);
        for (const clang::SwitchCase *c = sw->getSwitchCaseList();
             outside && c != nullptr; c = c->getNextSwitchCase()) {
          if (Under(c, then, context)) {
            return true;
          }
        }
        return false;
      });
}

// Why a store of the stage is not inside a `minor < N` branch, or "" when
// every one is. An if guards a store under its then-branch only when no
// jump enters that branch past its test (Entered).
std::string Unguarded(const StageStores &stage, ASTContext &context) {
  auto guards = [&](const clang::IfStmt *absl_nonnull s,
                    const Stmt *absl_nonnull store) {
    return Under(store, s->getThen(), context) &&
           ImpliesMinorBelow(s->getCond()) &&
           !Entered(stage, s->getThen(), context);
  };
  for (const Stmt *store : stage.stores) {
    if (absl::c_none_of(stage.ifs, [&](const clang::IfStmt *absl_nonnull s) {
          return guards(s, store);
        })) {
      const clang::SourceManager &sm = context.getSourceManager();
      return absl::StrCat("`",
                          clang::Lexer::getSourceText(
                              sm.getExpansionRange(store->getSourceRange()), sm,
                              context.getLangOpts())
                              .str(),
                          "` is not inside a `minor < N` branch");
    }
  }
  return "";
}

// What the row of the stage `f` says of it (CompatRows).
std::string CompatOf(const FunctionDecl *absl_nonnull f, ASTContext &context) {
  if (std::optional<std::string> why = UnlistedKind(f, EngineKinds())) {
    return absl::StrCat("not derived: ", *why);
  }
  MinorTests tests(context);
  tests.TraverseDecl(f);
  if (!tests.OnlyLessThan() || tests.thresholds.empty()) {
    return "not derived: minor is used other than as `minor < N`";
  }
  // The minors say when the stage rewrites only if it rewrites nothing
  // outside their tests.
  StageStores stores(context);
  stores.TraverseDecl(f);
  if (std::string why = Unguarded(stores, context); !why.empty()) {
    return absl::StrCat("unconditional: ", why);
  }
  return absl::StrCat("minor < ", absl::StrJoin(tests.thresholds, ";"));
}

bool IsHeaderOpcode(const clang::FieldDecl *absl_nonnull field) {
  return field->getName() == "opcode" &&
         field->getParent()->getName() == "fuse_in_header";
}

// The field `member` names: in C a member expression names a field.
const clang::FieldDecl *absl_nonnull FieldOf(
    const MemberExpr *absl_nonnull member) {
  return llvm::cast<clang::FieldDecl>(member->getMemberDecl());
}

// Whether `e` is a struct fuse_args's opcode: the funnel's own header.
bool IsArgsOpcode(const Expr *absl_nonnull e) {
  const auto *member = llvm::dyn_cast<MemberExpr>(e->IgnoreParenImpCasts());
  const auto *field =
      member == nullptr
          ? nullptr
          : llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
  return field != nullptr && field->getName() == "opcode" &&
         field->getParent()->getName() == "fuse_args";
}

// The opcodes one declaration stores into a request header (HandBuiltRows),
// each as the text of its row after `| `.
class HeaderOpcodes final : public WholeTreeVisitor {
 public:
  explicit HeaderOpcodes(ASTContext &context) : context_(context) {}

  // A use of the opcode is a store unless it is a plain read: a load, or an
  // operand of sizeof (not evaluated). An assignment gives the value it
  // stores; any other use (a compound store, its address taken, a store
  // through which is not followed, an asm's output, a typeof) one not
  // derived.
  bool VisitMemberExpr(const MemberExpr *absl_nonnull member) override {
    if (!IsHeaderOpcode(FieldOf(member))) {
      return true;
    }
    // Past what names the member in its turn: parentheses, __extension__,
    // the arm a _Generic or a __builtin_choose_expr selects.
    const Stmt *parent = StmtParent(member, context_);
    for (const auto *e = llvm::dyn_cast_or_null<Expr>(parent);
         e != nullptr && e->IgnoreParens() == member;
         e = llvm::dyn_cast_or_null<Expr>(parent)) {
      parent = StmtParent(e, context_);
    }
    const auto *cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);
    bool load =
        cast != nullptr && cast->getCastKind() == clang::CK_LValueToRValue;
    if (load ||
        llvm::isa_and_nonnull<clang::UnaryExprOrTypeTraitExpr>(parent)) {
      return true;
    }
    const auto *op = llvm::dyn_cast_or_null<clang::BinaryOperator>(parent);
    if (op != nullptr && op->getOpcode() == clang::BO_Assign) {
      Add(op->getRHS());  // an lvalue is an assignment's left
    } else {
      AddNotDerived(parent != nullptr ? parent : member);
    }
    return true;
  }

  // Assembly given a whole header, or its address, may store the opcode.
  bool VisitGCCAsmStmt(
      const clang::GCCAsmStmt *absl_nonnull assembly) override {
    if (IsAssemblyGiven(assembly, "fuse_in_header")) {
      AddNotDerived(assembly);
    }
    return true;
  }

  // The semantic form of a list says which field each value initialises.
  bool VisitInitListExpr(
      const clang::InitListExpr *absl_nonnull list) override {
    if (list->isSemanticForm()) {
      AddInitialised(list);
    }
    return true;
  }

  absl::btree_set<std::string> opcodes;

 private:
  // The opcode `init`, a semantic list, gives a struct fuse_in_header, if it
  // is one's and sets the field. A struct's semantic list holds one element
  // per named field, in order, each set (an unset one is an
  // ImplicitValueInitExpr): SemaInit.cpp, FillInEmptyInitializations
  // resizes it to numStructUnionElements and fills every field but an
  // unnamed bit-field. A union's holds the one member it sets: no kernel's
  // header is one, and its opcode is not derived here.
  void AddInitialised(const clang::InitListExpr *absl_nonnull init) {
    const clang::RecordDecl *record = init->getType()->getAsRecordDecl();
    if (record == nullptr || record->getName() != "fuse_in_header") {
      return;
    }
    if (record->isUnion()) {
      Add(init);
      return;
    }
    unsigned index = 0;
    // An initialiser list's type is complete (C11 6.7.9p3): the definition.
    for (const clang::FieldDecl *field :
         record->getDefinitionOrSelf()->fields()) {
      if (field->isUnnamedBitField()) {
        continue;
      }
      const Expr *e = init->getInit(index++);
      if (IsHeaderOpcode(field) &&
          !llvm::isa<clang::ImplicitValueInitExpr>(e)) {
        Add(e);
      }
    }
  }

  void Add(const Expr *absl_nonnull value) {
    if (IsArgsOpcode(value)) {
      return;
    }
    clang::Expr::EvalResult result;
    if (!value->EvaluateAsInt(result, context_)) {
      AddNotDerived(value);
      return;
    }
    std::string text = Text(value);
    std::string number = absl::StrCat(result.Val.getInt().getExtValue());
    opcodes.insert(absl::StrCat(
        "op=", number, number == text ? "" : absl::StrCat("[", text, "]")));
  }

  void AddNotDerived(const Stmt *absl_nonnull s) {
    opcodes.insert(absl::StrCat("opcode not derived: `", Text(s), "`"));
  }

  std::string Text(const Stmt *absl_nonnull s) {
    const clang::SourceManager &sm = context_.getSourceManager();
    return clang::Lexer::getSourceText(
               sm.getExpansionRange(s->getSourceRange()), sm,
               context_.getLangOpts())
        .str();
  }

  ASTContext &context_;
};

// The row of a request built by hand whose wire is derived: as one of a struct
// fuse_args whose reply is not waited for, as no struct fuse_req is made to
// wait for one by, and with the fields its header is given.
std::string DerivedByHand(std::string_view where, std::string_view op,
                          std::string_view wire) {
  std::vector<std::string_view> parts = absl::StrSplit(wire, " | ");
  return absl::StrCat(
      where, "#1 derived | via=", kCopyOne, " | ", op, " | ", parts[0],
      " | out=- | flags=in_pages:0,out_pages:0,out_argvar:0,is_ext:0,ext_idx:0,"
      "noreply:1,page_zeroing:0,page_replace:0 | compat=none | guard=- | ",
      parts[1]);
}

// What `status` says, for a row: without the lines of this tool it came by.
std::string_view StatusToString(const absl::Status &status) {
  return status.message();
}

// Adds the rows of the requests `decl`, which `where` names, builds by hand.
void AddHandBuilt(const clang::NamedDecl *absl_nonnull decl,
                  std::string_view where, ASTContext &context,
                  absl::btree_set<std::string> &rows) {
  HeaderOpcodes stored(context);
  stored.TraverseDecl(decl);
  const auto *f = llvm::dyn_cast<FunctionDecl>(decl);
  bool one = stored.opcodes.size() == 1 && f != nullptr &&
             f->doesThisDeclarationHaveABody() &&
             absl::StartsWith(*stored.opcodes.begin(), "op=");
  absl::StatusOr<std::string> wire =
      one ? HandBuiltWire(f) : absl::NotFoundError("");
  if (wire.ok()) {
    rows.insert(DerivedByHand(where, *stored.opcodes.begin(), *wire));
    return;
  }
  std::string why =
      absl::IsNotFound(wire.status())
          ? ""
          : absl::StrCat(" | not derived: ", StatusToString(wire.status()));
  for (const std::string &opcode : stored.opcodes) {
    rows.insert(absl::StrCat(where, " not modelled: hand-built request | ",
                             opcode, why));
  }
}

}  // namespace

std::vector<std::string> HandBuiltRows(std::string_view kernel,
                                       std::span<ASTContext *const> units,
                                       std::string_view root) {
  absl::btree_set<std::string> rows;
  for (ASTContext *context : units) {
    for (const clang::Decl *decl : context->getTranslationUnitDecl()->decls()) {
      if (const auto *named = llvm::dyn_cast<clang::NamedDecl>(decl)) {
        AddHandBuilt(named, absl::StrCat(kernel, " ", Where(named, root)),
                     *context, rows);
      }
    }
  }
  return {rows.begin(), rows.end()};
}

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
      return {absl::StrCat(kernel, " ", Where(f, root), " compat ",
                           CompatOf(f, *context))};
    }
  }
  return {absl::StrCat(kernel, " compat not derived: ", stage,
                       " has no body in the units")};
}

}  // namespace dcfs
