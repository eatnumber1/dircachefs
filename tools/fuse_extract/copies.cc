// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/copies.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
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
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "clang/AST/OperationKinds.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/Basic/SourceManager.h"
#include "dcfs/status.h"
#include "llvm/Support/Casting.h"
#include "tools/fuse_extract/kinds.h"
#include "tools/fuse_extract/read_functions.h"

namespace dcfs {
namespace {

using clang::ASTContext;
using clang::Expr;
using clang::FunctionDecl;
using clang::Stmt;
using clang::VarDecl;

constexpr std::string_view kState = "fuse_copy_state";
constexpr std::string_view kRequest = "fuse_req";
constexpr std::string_view kRingEntry = "fuse_ring_ent";

// Which way bytes go, as a set.
constexpr unsigned kIn = 1;
constexpr unsigned kOut = 2;
// Beside those: the state is all zero, which is in where nothing else is said.
constexpr unsigned kCleared = 4;

// The fields of a copy state by which its pages are reached.
constexpr auto kInsides = std::to_array<std::string_view>(
    {"iter", "pipebufs", "currbuf", "pipe", "pg", "len", "offset"});

std::string_view NameOf(const FunctionDecl *absl_nonnull f) {
  return f->getName();
}

// The record of `type`, or what it points to; null for neither.
const clang::RecordDecl *absl_nullable RecordOf(clang::QualType type) {
  clang::QualType to = type->isPointerType() ? type->getPointeeType() : type;
  return to.getCanonicalType()->getAsRecordDecl();
}
bool IsRecord(clang::QualType type, std::string_view name) {
  const clang::RecordDecl *record = RecordOf(type);
  return record != nullptr && std::string_view(record->getName()) == name;
}

// The record a field belongs to, past those with no name.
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

// Whether `type` is a pointer to what is marked `__user`.
bool IsUserPointer(clang::QualType type, const ASTContext &context) {
  clang::QualType at = type->isPointerType() ? type->getPointeeType() : type;
  while (type->isPointerType()) {
    const auto *tagged =
        llvm::dyn_cast<clang::BTFTagAttributedType>(at.getTypePtr());
    if (tagged != nullptr && tagged->getAttr()->getBTFTypeTag() == "user") {
      return true;
    }
    clang::QualType next = at.getSingleStepDesugaredType(context);
    if (next.getTypePtr() == at.getTypePtr()) {
      return false;
    }
    at = next;
  }
  return false;
}

// Whether a function whose parameter is a `type` may reach user memory by it: a
// user pointer, or a struct of the kernel's that leads to some.
bool LeadsOut(clang::QualType type, const ASTContext &context) {
  constexpr auto kLeading = std::to_array<std::string_view>(
      {"iov_iter", "iovec", "pipe_inode_info", "pipe_buffer", "io_uring_cmd"});
  return IsUserPointer(type, context) ||
         (type->isPointerType() &&
          absl::c_any_of(kLeading, [&](std::string_view name) {
            return IsRecord(type, name);
          }));
}

// Every statement of one declaration, once each, in source order.
class Statements final : public WholeTreeVisitor {
 public:
  bool VisitStmt(const Stmt *absl_nonnull s) override {
    if (seen_.insert(s).second) {
      all.push_back(s);
    }
    return true;
  }
  std::vector<const Stmt *> all;

 private:
  absl::flat_hash_set<const Stmt *> seen_;
};

// Where the bytes that an expression leads to come from.
struct Origin {
  enum class Kind {
    kParameter,  // the function's own caller: `index`
    kRequest,    // the field `text` of a request, which `of` leads to
    kOther       // `text`, for a row
  };
  Kind kind = Kind::kOther;
  unsigned index = 0;
  std::string text = {};
  const Expr *absl_nullable of = nullptr;
};

// A call that is given bytes to copy out, or a user pointer to put some in.
struct Site {
  std::vector<const Expr *> given = {};  // the call's arguments
  std::vector<Origin> origins = {};
  bool by_state = false;  // to the pages of a copy state
  std::string why = {};   // why it is refused, whatever the bytes are
};

// A function with a body in fs/fuse.
struct Function {
  const FunctionDecl *absl_nonnull decl;
  std::string where = {};
  std::vector<const Stmt *> stmts = {};
  // The parameters whose bytes it copies, and which of them go to the pages of
  // a copy state it is given, whose way they go.
  absl::btree_map<unsigned, bool> copies = {};
  std::vector<Site> sites = {};
};

// A call and the calls that lead to it, for the values of its parameters.
struct Frame {
  const clang::CallExpr *absl_nonnull call;
  const Function *absl_nonnull caller;
  const Frame *absl_nullable outer = nullptr;
};

// An expression, and the call its function was run by.
struct Place {
  const Expr *absl_nonnull e;
  const Function *absl_nonnull in;
  const Frame *absl_nullable frame = nullptr;
};

// The variable that is, or leads to, the state a function is given.
struct Setting {
  const Function *absl_nonnull in;
  const VarDecl *absl_nonnull state;
  const Frame *absl_nullable frame = nullptr;
};

// The values a local variable is given in its function; and whether they are
// all of what it may have.
struct Values {
  std::vector<const Expr *> of = {};
  bool whole = true;
};

// Whether `s` stores nothing and runs no code but what it is made of.
bool OnlyReads(const Stmt *absl_nonnull s) {
  if (const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(s)) {
    return !unary->isIncrementDecrementOp();
  }
  if (const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(s)) {
    return !binary->isAssignmentOp();
  }
  if (const auto *call = llvm::dyn_cast<clang::CallExpr>(s)) {
    return call->getDirectCallee() != nullptr;
  }
  return llvm::isa<clang::CompoundStmt, clang::ReturnStmt, clang::ParenExpr,
                   clang::CastExpr, clang::DeclRefExpr, clang::MemberExpr,
                   clang::ArraySubscriptExpr, clang::IntegerLiteral,
                   clang::ConditionalOperator>(s);
}

const FunctionDecl *absl_nullable CalleeOf(const Stmt *absl_nonnull s) {
  const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
  return call == nullptr ? nullptr : call->getDirectCallee();
}

// Whether `f` and every function it calls has a body here that only reads what
// it is given and gives a value: it copies nothing.
bool CopiesNothing(const FunctionDecl *absl_nonnull f) {
  absl::flat_hash_set<const FunctionDecl *> seen = {f};
  std::vector<const FunctionDecl *> work = {f};
  while (!work.empty()) {
    const FunctionDecl *body = work.back()->getDefinition();
    work.pop_back();
    if (body == nullptr) {
      return false;
    }
    Statements statements;
    statements.TraverseStmt(body->getBody());
    if (!absl::c_all_of(statements.all, OnlyReads)) {
      return false;
    }
    for (const Stmt *s : statements.all) {
      const FunctionDecl *callee = CalleeOf(s);
      if (callee != nullptr && seen.insert(callee).second) {
        work.push_back(callee);
      }
    }
  }
  return true;
}

const Expr *absl_nonnull Bare(const Expr *absl_nonnull e) {
  for (;;) {
    e = e->IgnoreParenCasts();
    const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(e);
    if (unary == nullptr || (unary->getOpcode() != clang::UO_AddrOf &&
                             unary->getOpcode() != clang::UO_Deref)) {
      return e;
    }
    e = unary->getSubExpr();
  }
}

// The variable `e` is, or is the address of; null when it is a part of one.
const VarDecl *absl_nullable VariableOf(const Expr *absl_nonnull e) {
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(Bare(e));
  return ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
}

// The expressions that one leads to, each once and bare.
class Walk {
 public:
  explicit Walk(const Expr *absl_nonnull from) : work_({from}) {}

  void Add(const Expr *absl_nonnull e) { work_.push_back(e); }
  const Expr *absl_nullable Next() {
    while (!work_.empty()) {
      const Expr *at = Bare(work_.back());
      work_.pop_back();
      if (seen_.insert(at).second) {
        return at;
      }
    }
    return nullptr;
  }

 private:
  std::vector<const Expr *> work_;
  absl::flat_hash_set<const Expr *> seen_;
};

// What has the pointer that `at` is: the left of a sum, or the last of a block
// (container_of). Null when it is neither.
const Expr *absl_nullable Within(const Expr *absl_nonnull at) {
  const auto *sum = llvm::dyn_cast<clang::BinaryOperator>(at);
  if (sum != nullptr && sum->isAdditiveOp()) {
    return sum->getLHS();
  }
  const auto *block = llvm::dyn_cast<clang::StmtExpr>(at);
  return block == nullptr
             ? nullptr
             : llvm::dyn_cast<Expr>(block->getSubStmt()->body_back());
}

const clang::FieldDecl *absl_nonnull FieldOf(
    const clang::MemberExpr *absl_nonnull member) {
  return llvm::cast<clang::FieldDecl>(member->getMemberDecl());  // it is C
}

constexpr std::string_view kNoPlace = "?";

// The field a member is, as RECORD.FIELD; that of the list, for a pointer of a
// list's head. `?` for one of a list that is no field.
std::string PlaceName(const clang::MemberExpr *absl_nonnull member) {
  if (OwnerOf(FieldOf(member)) == "list_head") {
    const auto *outer =
        llvm::dyn_cast<clang::MemberExpr>(Bare(member->getBase()));
    if (outer == nullptr) {
      return std::string(kNoPlace);
    }
    member = outer;
  }
  return absl::StrCat(OwnerOf(FieldOf(member)), ".",
                      std::string_view(FieldOf(member)->getName()));
}

// Whether `e`, a field with no pointer read on the way to it, is at `place` or
// in it.
bool IsAt(const Expr *absl_nonnull e, std::string_view place) {
  const auto *member = llvm::dyn_cast<clang::MemberExpr>(e->IgnoreParens());
  while (member != nullptr && PlaceName(member) != place) {
    member =
        llvm::dyn_cast<clang::MemberExpr>(member->getBase()->IgnoreParens());
  }
  return member != nullptr;
}

// Whether `s` stores at `place`, or gives its address to a call, but
// list_empty's and INIT_LIST_HEAD's.
bool PutsAt(const Stmt *absl_nonnull s, std::string_view place) {
  const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
  if (assign != nullptr) {
    return assign->isAssignmentOp() && IsAt(assign->getLHS(), place);
  }
  constexpr auto kPutNothing =
      std::to_array<std::string_view>({"list_empty", "INIT_LIST_HEAD"});
  const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
  const FunctionDecl *callee = CalleeOf(s);
  if (call == nullptr ||
      (callee != nullptr && absl::c_contains(kPutNothing, NameOf(callee)))) {
    return false;
  }
  return absl::c_any_of(call->arguments(), [&](const Expr *absl_nonnull e) {
    const auto *address =
        llvm::dyn_cast<clang::UnaryOperator>(e->IgnoreParenCasts());
    return address != nullptr && address->getOpcode() == clang::UO_AddrOf &&
           IsAt(address->getSubExpr(), place);
  });
}

// Adds to `values` what `assign` stores in `var`, or in a part of it.
void AddStore(const clang::BinaryOperator &assign,
              const VarDecl *absl_nonnull var, Values &values) {
  const Expr *left = assign.getLHS()->IgnoreParens();
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(left);
  if (ref != nullptr && ref->getDecl() == var) {
    values.of.push_back(assign.getRHS());
    return;
  }
  const auto *member = llvm::dyn_cast<clang::MemberExpr>(left);
  while (member != nullptr && !member->isArrow()) {
    left = member->getBase()->IgnoreParens();
    member = llvm::dyn_cast<clang::MemberExpr>(left);
  }
  ref = llvm::dyn_cast<clang::DeclRefExpr>(left);
  if (ref != nullptr && ref->getDecl() == var) {
    values.whole = false;
  }
}

// Whether `s` may change `var`, a scalar, by no assignment: assembly's output,
// a count, or one that has its address and is not of `known`.
bool ChangesOtherwise(const Stmt *absl_nonnull s,
                      const VarDecl *absl_nonnull var,
                      const absl::flat_hash_set<const Expr *> &known) {
  if (const auto *assembly = llvm::dyn_cast<clang::GCCAsmStmt>(s)) {
    return absl::c_any_of(assembly->outputs(), [&](const Expr *absl_nonnull e) {
      return VariableOf(e) == var;
    });
  }
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(s);
  if (unary == nullptr || VariableOf(unary->getSubExpr()) != var ||
      !var->getType()->isScalarType()) {
    return false;
  }
  // A pointer that is counted is in what it was in.
  return unary->getOpcode() == clang::UO_AddrOf
             ? !known.contains(unary)
             : unary->isIncrementDecrementOp() &&
                   !var->getType()->isPointerType();
}

// Whether `f` has an entry of the daemon's ring: the memory it has is the
// daemon's, and what it completes is a command of the ring's.
bool IsRing(const Function &f) {
  return absl::c_any_of(f.stmts, [](const Stmt *absl_nonnull s) {
    const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s);
    return ref != nullptr && ref->getType()->isPointerType() &&
           IsRecord(ref->getType(), kRingEntry);
  });
}

// Whether `e` is a pointer into the buffers that `f` gave a copy state to fill
// (`pipebufs`): what those have is what the copies put there.
bool FilledByCopies(const Expr *absl_nonnull e, const Function &f) {
  const Expr *at = Bare(e);
  while (const auto *element = llvm::dyn_cast<clang::ArraySubscriptExpr>(at)) {
    at = Bare(element->getBase());
  }
  const VarDecl *var = VariableOf(at);
  return var != nullptr &&
         absl::c_any_of(f.stmts, [&](const Stmt *absl_nonnull s) {
           const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
           return assign != nullptr && assign->isAssignmentOp() &&
                  IsAt(assign->getLHS(), "fuse_copy_state.pipebufs") &&
                  VariableOf(assign->getRHS()) == var;
         });
}

// ---- User memory that is written by no call that is read ----

// Assembly that is given user memory, but get_user's.
bool IsUserAssembly(const Stmt *absl_nonnull s, const ASTContext &context) {
  const auto *assembly = llvm::dyn_cast<clang::GCCAsmStmt>(s);
  if (assembly == nullptr ||
      absl::StrContains(assembly->getAsmString(), "__get_user_")) {
    return false;
  }
  Statements operands;
  operands.TraverseStmt(assembly);
  return absl::c_any_of(operands.all, [&](const Stmt *absl_nonnull o) {
    const auto *e = llvm::dyn_cast<Expr>(o);
    return e != nullptr && LeadsOut(e->getType(), context);
  });
}

bool IsUserCallByPointer(const Stmt *absl_nonnull s,
                         const ASTContext &context) {
  const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
  return call != nullptr && call->getDirectCallee() == nullptr &&
         absl::c_any_of(call->arguments(), [&](const Expr *absl_nonnull e) {
           return LeadsOut(e->getType(), context);
         });
}

// A user pointer that is made something else but a truth.
bool IsUserCast(const Stmt *absl_nonnull s, const ASTContext &context) {
  const auto *cast = llvm::dyn_cast<clang::CastExpr>(s);
  return cast != nullptr && cast->getCastKind() != clang::CK_LValueToRValue &&
         cast->getCastKind() != clang::CK_PointerToBoolean &&
         IsUserPointer(cast->getSubExpr()->getType(), context) &&
         !IsUserPointer(cast->getType(), context);
}

// A store by a user pointer itself.
bool IsUserStore(const Stmt *absl_nonnull s, const ASTContext &context) {
  const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
  if (assign == nullptr || !assign->isAssignmentOp()) {
    return false;
  }
  const Expr *left = assign->getLHS()->IgnoreParens();
  const Expr *at = left;
  while (const auto *member = llvm::dyn_cast<clang::MemberExpr>(at)) {
    at = member->getBase()->IgnoreParens();
  }
  if (const auto *element = llvm::dyn_cast<clang::ArraySubscriptExpr>(at)) {
    at = element->getBase();
  } else if (const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(at)) {
    at = unary->getSubExpr();
  }
  return at != left && IsUserPointer(at->getType(), context);
}

// Why `s` may store in user memory in a way that no call is read for; empty
// when it does not.
std::string_view Unread(const Stmt *absl_nonnull s, const ASTContext &context) {
  if (IsUserAssembly(s, context)) {
    return "assembly is given user memory";
  }
  if (IsUserCallByPointer(s, context)) {
    return "a call by a pointer is given user memory";
  }
  if (IsUserCast(s, context)) {
    return "a user pointer is made something else";
  }
  return IsUserStore(s, context) ? "a store is by a user pointer itself" : "";
}

class Copies {
 public:
  Copies(std::string_view kernel, std::span<ASTContext *const> units,
         std::string_view root, const absl::btree_set<std::string> &hand_built,
         const ReadFunctions &read)
      : kernel_(kernel),
        units_(units),
        root_(absl::StrCat(root, "/")),
        hand_built_(hand_built),
        known_(read) {}

  absl::StatusOr<std::vector<std::string>> Rows();

 private:
  std::string FileOf(const clang::Decl *absl_nonnull d) const;
  void Collect(ASTContext &context);
  void CollectCalls(const Function &f);
  void CollectTaken(const std::vector<const Stmt *> &stmts);
  const Function *absl_nullable Ours(const FunctionDecl *absl_nullable f) const;
  bool Does(const FunctionDecl *absl_nullable f, ReadFunction::Does does) const;
  unsigned BytesRead(const FunctionDecl *absl_nonnull f) const;

  Values ValuesOf(const VarDecl *absl_nonnull var, const Function &f) const;
  void AddOrigins(const Expr *absl_nonnull at, const Function &f, Walk &walk,
                  std::vector<Origin> &origins) const;
  std::vector<Origin> OriginsOf(const Expr *absl_nonnull e,
                                const Function &f) const;
  absl::btree_set<std::string> TakenFrom(const Expr *absl_nonnull request,
                                         const Function &f) const;
  absl::btree_set<std::string> PutBy(std::string_view place) const;

  Place GivenBy(Place at) const;
  std::optional<bool> IsSet(Place at) const;
  unsigned WayStored(const clang::BinaryOperator &assign,
                     const Setting &setting) const;
  unsigned WaysGiven(const clang::CallExpr &call, const Setting &setting,
                     std::deque<Frame> &frames,
                     std::vector<Setting> &work) const;
  unsigned WaysHere(const Setting &setting, std::deque<Frame> &frames,
                    std::vector<Setting> &work) const;
  unsigned WaysSet(const Function &f, const VarDecl *absl_nonnull state) const;
  unsigned WaysOf(const Expr *absl_nonnull state, const Function &f);
  bool SettleWay(const Function &f, const clang::ParmVarDecl *absl_nonnull p);
  void SettleWays();

  bool CalledPlainly(const Function &f) const;
  absl::btree_map<unsigned, bool> BytesGiven(
      const FunctionDecl *absl_nullable f) const;
  bool GoesIn(const clang::CallExpr &call, const Function &f);
  bool AddSite(Function &f, const clang::CallExpr &call, unsigned index,
               bool by_state) const;
  bool AddSites(Function &f);
  void AddOtherSites(Function &f) const;
  void SettleCopies();

  absl::btree_set<std::string> GivenTo(const Function &f) const;
  absl::Status CheckOutside() const;
  bool MayBeTheDaemons(const Function &f) const;

  std::vector<const FunctionDecl *> RunBy(const clang::CallExpr &call) const;
  std::vector<const FunctionDecl *> RunsOf(const Stmt *absl_nonnull s) const;
  absl::flat_hash_set<const Function *> ReachedFrom(
      std::vector<const FunctionDecl *> work) const;
  absl::Status FindDevice();

  std::string QueuedClass(const Function &f, const Site &site) const;
  std::string ClassOf(const Function &f, const Site &site) const;
  void AddOthersRow(const Function &f,
                    absl::btree_set<std::string> &rows) const;
  void AddRows(const Function &f, absl::btree_set<std::string> &rows) const;

  std::string kernel_;
  std::span<ASTContext *const> units_;
  std::string root_;
  const absl::btree_set<std::string> &hand_built_;
  const ReadFunctions &known_;

  bool tagged_ = false;  // whether any function takes a user pointer
  std::vector<std::unique_ptr<Function>> functions_;
  absl::flat_hash_map<const FunctionDecl *, Function *> by_decl_;
  // The one with external linkage of each name; the variables at file scope.
  absl::flat_hash_map<std::string, Function *> extern_;
  std::vector<const VarDecl *> variables_;
  // Each call of each function, with the function that makes it; and those
  // whose address is taken somewhere.
  absl::flat_hash_map<
      const Function *,
      std::vector<std::pair<const clang::CallExpr *, const Function *>>>
      calls_;
  absl::btree_set<std::string> taken_;
  // The ways of the state a parameter leads to.
  absl::flat_hash_map<const VarDecl *, unsigned> ways_;
  // What /dev/fuse's operations reach, and those by which it is read.
  absl::flat_hash_set<const Function *> reached_;
  absl::flat_hash_set<const Function *> read_;
};

std::string Copies::FileOf(const clang::Decl *absl_nonnull d) const {
  const clang::SourceManager &sm = d->getASTContext().getSourceManager();
  std::string_view file = sm.getPresumedLoc(d->getLocation()).getFilename();
  absl::ConsumePrefix(&file, root_);
  return std::string(file);
}

// What `f` calls in fs/fuse; null for a function that has no body there.
const Function *absl_nullable Copies::Ours(
    const FunctionDecl *absl_nullable f) const {
  if (f == nullptr) {
    return nullptr;
  }
  if (auto it = by_decl_.find(f->getDefinition()); it != by_decl_.end()) {
    return it->second;
  }
  auto it = extern_.find(f->getName().str());
  return it == extern_.end() ? nullptr : it->second;
}

void Copies::Collect(ASTContext &context) {
  for (const clang::Decl *decl : context.getTranslationUnitDecl()->decls()) {
    if (const auto *var = llvm::dyn_cast<VarDecl>(decl)) {
      variables_.push_back(var);
    }
    const auto *f = llvm::dyn_cast<FunctionDecl>(decl);
    tagged_ = tagged_ ||
              (f != nullptr &&
               absl::c_any_of(f->parameters(),
                              [&](const clang::ParmVarDecl *absl_nonnull p) {
                                return IsUserPointer(p->getType(), context);
                              }));
    if (f == nullptr || !f->doesThisDeclarationHaveABody() ||
        !absl::StartsWith(FileOf(f), "fs/fuse/")) {
      continue;
    }
    Statements statements;
    statements.TraverseDecl(f);
    functions_.push_back(std::make_unique<Function>(
        Function{.decl = f,
                 .where = absl::StrCat(FileOf(f), ":", NameOf(f)),
                 .stmts = std::move(statements.all)}));
    by_decl_[f] = functions_.back().get();
    if (f->isExternallyVisible()) {
      extern_[f->getName().str()] = functions_.back().get();
    }
  }
}

void Copies::CollectCalls(const Function &f) {
  for (const Stmt *s : f.stmts) {
    if (const Function *callee = Ours(CalleeOf(s))) {
      calls_[callee].emplace_back(llvm::cast<clang::CallExpr>(s), &f);
    }
  }
}

// The functions whose address `stmts` take: named, and not by a call.
void Copies::CollectTaken(const std::vector<const Stmt *> &stmts) {
  absl::flat_hash_set<const Expr *> called;
  for (const Stmt *s : stmts) {
    if (const auto *call = llvm::dyn_cast<clang::CallExpr>(s)) {
      called.insert(call->getCallee()->IgnoreParenImpCasts());
    }
  }
  for (const Stmt *s : stmts) {
    const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s);
    if (ref != nullptr && llvm::isa<FunctionDecl>(ref->getDecl()) &&
        !called.contains(ref)) {
      taken_.insert(ref->getDecl()->getNameAsString());
    }
  }
}

// Whether a person read that `f` does `does`.
bool Copies::Does(const FunctionDecl *absl_nullable f,
                  ReadFunction::Does does) const {
  if (f == nullptr) {
    return false;
  }
  auto it = known_.find(f->getName().str());
  return it != known_.end() && it->second.does == does;
}

// The argument by which `f`, one that is read to copy, is given the bytes.
unsigned Copies::BytesRead(const FunctionDecl *absl_nonnull f) const {
  return known_.at(std::string(NameOf(f))).bytes.value_or(0);
}

// The address of a variable that one of dev.c's copiers has does not spoil it:
// a copier puts there, for a state that is read into, a page the daemon gave.
Values Copies::ValuesOf(const VarDecl *absl_nonnull var,
                        const Function &f) const {
  Values values = {.whole = var->hasLocalStorage()};
  if (var->hasInit()) {
    values.of.push_back(var->getInit());
  }
  absl::flat_hash_set<const Expr *> to_copiers;
  for (const Stmt *s : f.stmts) {
    if (Does(CalleeOf(s), ReadFunction::Does::kCopier)) {
      for (const Expr *argument : llvm::cast<clang::CallExpr>(s)->arguments()) {
        to_copiers.insert(argument->IgnoreParenImpCasts());
      }
    }
  }
  for (const Stmt *s : f.stmts) {
    const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
    if (assign != nullptr && assign->isAssignmentOp()) {
      AddStore(*assign, var, values);
    }
    if (ChangesOtherwise(s, var, to_copiers)) {
      values.whole = false;
    }
  }
  return values;
}

// Adds what `at`, no part of anything, is: each value of a local variable, to
// `walk`, and the caller's, for a parameter; or itself, for a row.
void Copies::AddOrigins(const Expr *absl_nonnull at, const Function &f,
                        Walk &walk, std::vector<Origin> &origins) const {
  const VarDecl *var = VariableOf(at);
  Values values = var == nullptr ? Values{.whole = false} : ValuesOf(var, f);
  const auto *param = llvm::dyn_cast_or_null<clang::ParmVarDecl>(var);
  if (param != nullptr) {
    origins.push_back({.kind = Origin::Kind::kParameter,
                       .index = param->getFunctionScopeIndex()});
  }
  if (!values.whole || (values.of.empty() && param == nullptr)) {
    origins.push_back(
        {.text =
             absl::StrCat("`", SourceText(*at, f.decl->getASTContext()), "`")});
  }
  for (const Expr *value : values.of) {
    walk.Add(value);
  }
}

// Where the bytes that `e` in `f` leads to come from: what it is a part of, or
// points into, back to a parameter, to a request, or to anything else.
std::vector<Origin> Copies::OriginsOf(const Expr *absl_nonnull e,
                                      const Function &f) const {
  std::vector<Origin> origins;
  Walk walk(e);
  while (const Expr *at = walk.Next()) {
    if (const Expr *in = Within(at)) {
      walk.Add(in);
      continue;
    }
    if (const auto *element = llvm::dyn_cast<clang::ArraySubscriptExpr>(at)) {
      walk.Add(element->getBase());
      continue;
    }
    const auto *member = llvm::dyn_cast<clang::MemberExpr>(at);
    if (member == nullptr) {
      AddOrigins(at, f, walk, origins);
    } else if (IsRecord(member->getBase()->getType(), kRequest)) {
      origins.push_back({.kind = Origin::Kind::kRequest,
                         .text = FieldOf(member)->getName().str(),
                         .of = member->getBase()});
    } else {
      walk.Add(member->getBase());
    }
  }
  return origins;
}

// The fields that `request`, a pointer to a request in `f`, is read from, as
// RECORD.FIELD: the list container_of is given an entry of, or a struct's. `?`
// for anything else.
absl::btree_set<std::string> Copies::TakenFrom(const Expr *absl_nonnull request,
                                               const Function &f) const {
  absl::btree_set<std::string> places;
  Walk walk(request);
  while (const Expr *at = walk.Next()) {
    if (const Expr *in = Within(at)) {
      walk.Add(in);
      continue;
    }
    if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(at)) {
      places.insert(PlaceName(member));
      continue;
    }
    const VarDecl *var = VariableOf(at);
    Values values = var == nullptr ? Values{} : ValuesOf(var, f);
    if (values.of.empty() || !values.whole ||
        llvm::isa<clang::ParmVarDecl>(var)) {
      places.emplace(kNoPlace);
    }
    for (const Expr *value : values.of) {
      walk.Add(value);
    }
  }
  return places;
}

// The functions that may put a request at `place`. One that only takes requests
// off is named too.
absl::btree_set<std::string> Copies::PutBy(std::string_view place) const {
  absl::btree_set<std::string> functions;
  for (const auto &f : functions_) {
    if (absl::c_any_of(f->stmts, [&](const Stmt *absl_nonnull s) {
          return PutsAt(s, place);
        })) {
      functions.insert(f->where);
    }
  }
  return functions;
}

// ---- Which way a copy state goes ----

std::optional<int64_t> Int(const Place &at) {
  Expr::EvalResult result;
  return at.e->EvaluateAsInt(result, at.in->decl->getASTContext())
             ? result.Val.getInt().tryExtValue()
             : std::nullopt;
}

// What the callers gave for `at`, where it is a parameter that is only read.
Place Copies::GivenBy(Place at) const {
  for (;;) {
    const auto *ref =
        llvm::dyn_cast<clang::DeclRefExpr>(at.e->IgnoreParenImpCasts());
    const auto *param =
        ref == nullptr ? nullptr
                       : llvm::dyn_cast<clang::ParmVarDecl>(ref->getDecl());
    const Frame *frame = at.frame;
    if (param == nullptr || frame == nullptr) {
      return at;
    }
    Values values = ValuesOf(param, *at.in);
    if (!values.of.empty() || !values.whole) {
      return at;
    }
    at = {.e = frame->call->getArg(param->getFunctionScopeIndex()),
          .in = frame->caller,
          .frame = frame->outer};
  }
}

// Whether `at` is not zero, where the calls it is run by say so: by a constant,
// or two that are compared.
std::optional<bool> Copies::IsSet(Place at) const {
  at = GivenBy(at);
  if (std::optional<int64_t> n = Int(at)) {
    return *n != 0;
  }
  const auto *compare =
      llvm::dyn_cast<clang::BinaryOperator>(at.e->IgnoreParenImpCasts());
  if (compare == nullptr || !compare->isEqualityOp()) {
    return std::nullopt;
  }
  auto side = [&](const Expr *absl_nonnull e) {
    return Int(GivenBy({.e = e, .in = at.in, .frame = at.frame}));
  };
  std::optional<int64_t> left = side(compare->getLHS());
  std::optional<int64_t> right = side(compare->getRHS());
  if (!left.has_value() || !right.has_value()) {
    return std::nullopt;
  }
  return (*left == *right) == (compare->getOpcode() == clang::BO_EQ);
}

// The ways `assign` makes the state go: by its `write`, or as another one. None
// when it stores in no state of that name.
unsigned Copies::WayStored(const clang::BinaryOperator &assign,
                           const Setting &setting) const {
  if (VariableOf(assign.getLHS()) == setting.state) {
    return kIn | kOut;
  }
  const auto *member =
      llvm::dyn_cast<clang::MemberExpr>(assign.getLHS()->IgnoreParens());
  if (member == nullptr || VariableOf(member->getBase()) != setting.state ||
      FieldOf(member)->getName() != "write") {
    return 0;
  }
  std::optional<bool> set = assign.getOpcode() == clang::BO_Assign
                                ? IsSet({.e = assign.getRHS(),
                                         .in = setting.in,
                                         .frame = setting.frame})
                                : std::nullopt;
  if (!set.has_value()) {
    return kIn | kOut;
  }
  return *set ? kOut : kIn;
}

// Whether `call`, of `f`, is memset(STATE, 0, sizeof(struct fuse_copy_state)).
bool Clears(const clang::CallExpr &call, const Function &f) {
  const FunctionDecl *callee = call.getDirectCallee();
  if (callee == nullptr || NameOf(callee) != "memset") {
    return false;
  }
  const ASTContext &context = f.decl->getASTContext();
  int64_t size = context
                     .getTypeSizeInChars(call.getArg(0)
                                             ->IgnoreParenImpCasts()
                                             ->getType()
                                             ->getPointeeType())
                     .getQuantity();
  return Int({.e = call.getArg(1), .in = &f}) == 0 &&
         Int({.e = call.getArg(2), .in = &f}) == size;
}

// Where `f` names the variable `state` but to use a field of what it is or
// leads to, to give it to a call, which `calls` has, or to ask its size.
bool IsUsedOtherwise(const Function &f, const VarDecl *absl_nonnull state) {
  absl::flat_hash_set<const Stmt *> known;
  for (const Stmt *s : f.stmts) {
    if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(s)) {
      known.insert(Bare(member->getBase()));
    } else if (const auto *call = llvm::dyn_cast<clang::CallExpr>(s)) {
      for (const Expr *argument : call->arguments()) {
        known.insert(Bare(argument));
      }
    } else if (const auto *size =
                   llvm::dyn_cast<clang::UnaryExprOrTypeTraitExpr>(s);
               size != nullptr && !size->isArgumentType()) {
      known.insert(Bare(size->getArgumentExpr()));
    }
  }
  return absl::c_any_of(f.stmts, [&](const Stmt *absl_nonnull s) {
    const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s);
    return ref != nullptr && ref->getDecl() == state && !known.contains(ref);
  });
}

// The ways that `call`, of the setting's function, makes the state go that it
// is given: what is in fs/fuse is added to `work`, and what anything else but
// Clears does with it is not known.
unsigned Copies::WaysGiven(const clang::CallExpr &call, const Setting &setting,
                           std::deque<Frame> &frames,
                           std::vector<Setting> &work) const {
  unsigned ways = 0;
  const Function *callee = Ours(call.getDirectCallee());
  for (unsigned i = 0; i < call.getNumArgs(); ++i) {
    if (VariableOf(call.getArg(i)) != setting.state) {
      continue;
    }
    if (callee == nullptr || i >= callee->decl->getNumParams()) {
      ways |= Clears(call, *setting.in) ? kCleared : kIn | kOut;
      continue;
    }
    const Frame *outer = setting.frame;
    frames.push_back({.call = &call, .caller = setting.in, .outer = outer});
    work.push_back({.in = callee,
                    .state = callee->decl->getParamDecl(i),
                    .frame = &frames.back()});
  }
  return ways;
}

// The ways that one function makes a state go by its own stores, and WaysGiven.
// Where it clears the state and stores no way, that is in.
unsigned Copies::WaysHere(const Setting &setting, std::deque<Frame> &frames,
                          std::vector<Setting> &work) const {
  unsigned ways = IsUsedOtherwise(*setting.in, setting.state) ? kIn | kOut : 0;
  for (const Stmt *s : setting.in->stmts) {
    const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
    if (assign != nullptr && assign->isAssignmentOp()) {
      ways |= WayStored(*assign, setting);
    }
    if (const auto *call = llvm::dyn_cast<clang::CallExpr>(s)) {
      ways |= WaysGiven(*call, setting, frames, work);
    }
  }
  return ways == kCleared ? kIn : ways & (kIn | kOut);
}

// The ways that `f`, and those it gives it to, make the state go that the
// variable `state` is or leads to.
unsigned Copies::WaysSet(const Function &f,
                         const VarDecl *absl_nonnull state) const {
  // The calls of no kernel come near; those of a recursion have no end.
  constexpr size_t kMostCalls = 10000;
  std::deque<Frame> frames;  // a frame's address holds as more are added
  std::vector<Setting> work = {{.in = &f, .state = state}};
  unsigned ways = 0;
  while (!work.empty()) {
    if (frames.size() > kMostCalls) {
      return kIn | kOut;
    }
    Setting setting = work.back();
    work.pop_back();
    ways |= WaysHere(setting, frames, work);
  }
  return ways;
}

// The ways of the state that `state`, an argument of a call in `f`, leads to:
// what its function's callers give, for a parameter, and what the function and
// those it calls make of it. Either, for one that is read from memory, has an
// initialiser, or is not made anywhere.
unsigned Copies::WaysOf(const Expr *absl_nonnull state, const Function &f) {
  const VarDecl *var = VariableOf(state);
  if (var == nullptr || !IsRecord(var->getType(), kState)) {
    return kIn | kOut;
  }
  if (llvm::isa<clang::ParmVarDecl>(var)) {
    return ways_[var];
  }
  unsigned ways = WaysSet(f, var);
  return ways == 0 || var->hasInit() || !var->hasLocalStorage() ||
                 var->getType()->isPointerType()
             ? kIn | kOut
             : ways;
}

bool Copies::CalledPlainly(const Function &f) const {
  return !taken_.contains(f.decl->getName().str()) && calls_.contains(&f);
}

// Adds to the ways of `p`, a state that `f` is given, those that each caller
// gives; whether there was one that was not known.
bool Copies::SettleWay(const Function &f,
                       const clang::ParmVarDecl *absl_nonnull p) {
  unsigned ways = CalledPlainly(f) ? 0 : kIn | kOut;
  for (const auto &[call, caller] : calls_[&f]) {
    ways |= WaysOf(call->getArg(p->getFunctionScopeIndex()), *caller);
  }
  unsigned &known = ways_[p];
  bool more = (known | ways) != known;
  known |= ways;
  return more;
}

void Copies::SettleWays() {
  bool changed = true;
  while (changed) {
    changed = false;
    for (const auto &f : functions_) {
      for (const clang::ParmVarDecl *param : f->decl->parameters()) {
        if (IsRecord(param->getType(), kState) && SettleWay(*f, param)) {
          changed = true;
        }
      }
    }
  }
}

// ---- What is copied out ----

// The arguments of a call to `f` that have bytes it copies, each with whether
// they go to the pages of a state.
absl::btree_map<unsigned, bool> Copies::BytesGiven(
    const FunctionDecl *absl_nullable f) const {
  if (const Function *ours = Ours(f)) {
    return ours->copies;
  }
  if (Does(f, ReadFunction::Does::kOut)) {
    const FunctionDecl *read = f;
    return {{BytesRead(read), false}};
  }
  return {};
}

// Whether `call` is given a state, and one that only goes in.
bool Copies::GoesIn(const clang::CallExpr &call, const Function &f) {
  auto arguments = call.arguments();
  auto state = absl::c_find_if(arguments, [](const Expr *absl_nonnull e) {
    return IsRecord(e->getType(), kState);
  });
  return state != arguments.end() && WaysOf(*state, f) == kIn;
}

// Adds `call`, which copies the bytes of its argument `index`, to the sites of
// `f`, or puts it on the callers of `f` when they are a parameter's; whether
// one was put there that was not yet.
bool Copies::AddSite(Function &f, const clang::CallExpr &call, unsigned index,
                     bool by_state) const {
  auto arguments = call.arguments();
  Site site = {.given = {arguments.begin(), arguments.end()},
               .by_state = by_state};
  if (index >= call.getNumArgs()) {
    site.why = "user_memory_read.txt names an argument it does not have";
    f.sites.push_back(std::move(site));
    return false;
  }
  bool grew = false;
  for (Origin &origin : OriginsOf(call.getArg(index), f)) {
    if (origin.kind != Origin::Kind::kParameter || !CalledPlainly(f)) {
      site.origins.push_back(std::move(origin));
    } else {
      // One that is copied by itself too goes where the state does not say.
      auto [known, added] = f.copies.try_emplace(origin.index, by_state);
      if (added || (known->second && !by_state)) {
        grew = true;
      }
      known->second = known->second && by_state;
    }
  }
  if (!site.origins.empty()) {
    f.sites.push_back(std::move(site));
  }
  return grew;
}

// Adds each call in `f` that is given bytes to copy (AddSite).
bool Copies::AddSites(Function &f) {
  bool grew = false;
  f.sites.clear();
  for (const Stmt *s : f.stmts) {
    for (const auto &[index, by_state] : BytesGiven(CalleeOf(s))) {
      const auto &call = *llvm::cast<clang::CallExpr>(s);
      if ((!by_state || !GoesIn(call, f)) &&
          AddSite(f, call, index, by_state)) {
        grew = true;
      }
    }
  }
  return grew;
}

// Whether user memory that `f` has may be the daemon's: its operations reach
// it, or it has the ring's.
bool Copies::MayBeTheDaemons(const Function &f) const {
  return reached_.contains(&f) || IsRing(f);
}

// Adds the copies out of `f` that are no such call (Unread), and a use of a
// state's pages by a function nobody has read.
void Copies::AddOtherSites(Function &f) const {
  for (const Stmt *s : f.stmts) {
    if (std::string_view why = Unread(s, f.decl->getASTContext());
        !why.empty()) {
      f.sites.push_back({.why = std::string(why)});
    }
    if (!Does(f.decl, ReadFunction::Does::kInside) &&
        Does(CalleeOf(s), ReadFunction::Does::kPages)) {
      f.sites.push_back({.why = "it takes the pages of user memory, and is not "
                                "one that was read"});
    }
  }
  if (!Does(f.decl, ReadFunction::Does::kInside) &&
      absl::c_any_of(f.stmts, [](const Stmt *absl_nonnull s) {
        const auto *member = llvm::dyn_cast<clang::MemberExpr>(s);
        return member != nullptr && OwnerOf(FieldOf(member)) == kState &&
               absl::c_contains(kInsides,
                                std::string_view(FieldOf(member)->getName()));
      })) {
    f.sites.push_back({.by_state = true,
                       .why = "it uses the copy state's pages, and is not one "
                              "that was read"});
  }
}

void Copies::SettleCopies() {
  std::vector<Function *> others;  // but the copiers, which a person read
  for (const auto &f : functions_) {
    if (Does(f->decl, ReadFunction::Does::kCopier)) {
      f->copies[BytesRead(f->decl)] = true;
    } else {
      others.push_back(f.get());
    }
  }
  bool grew = true;
  while (grew) {
    grew = false;
    for (Function *f : others) {
      if (AddSites(*f)) {
        grew = true;
      }
    }
  }
  for (Function *f : others) {
    AddOtherSites(*f);
  }
}

// The functions outside fs/fuse that `f` gives what leads to user memory, but
// those that only read (CopiesNothing).
absl::btree_set<std::string> Copies::GivenTo(const Function &f) const {
  const ASTContext &context = f.decl->getASTContext();
  // By its parameters' types, and by a user pointer that one of another type,
  // `void *`, takes: what else it is given it does not know for what it is.
  auto takes = [&](const clang::ParmVarDecl *absl_nonnull param) {
    return LeadsOut(param->getType(), context);
  };
  auto is_user = [&](const Expr *absl_nonnull e) {
    return IsUserPointer(e->IgnoreParenImpCasts()->getType(), context);
  };
  absl::btree_set<std::string> names;
  for (const Stmt *s : f.stmts) {
    const FunctionDecl *callee = CalleeOf(s);
    if (callee == nullptr || Ours(callee) != nullptr) {
      continue;
    }
    if ((absl::c_any_of(callee->parameters(), takes) ||
         absl::c_any_of(llvm::cast<clang::CallExpr>(s)->arguments(),
                        is_user)) &&
        !CopiesNothing(callee)) {
      names.insert(std::string(NameOf(callee)));
    }
  }
  return names;
}

// Fails for such a function when the memory may be the daemon's and no person
// has read it.
absl::Status Copies::CheckOutside() const {
  absl::btree_set<std::string> unread;
  for (const auto &f : functions_) {
    if (!MayBeTheDaemons(*f)) {
      continue;
    }
    for (const std::string &name : GivenTo(*f)) {
      if (!known_.contains(name)) {
        unread.insert(absl::StrCat(name, " (", f->where, ")"));
      }
    }
  }
  if (!unread.empty()) {
    return FailedPreconditionErrorBuilder()
           << kernel_ << ": fs/fuse gives what may be the daemon's memory to "
           << "functions that nobody has read (user_memory_read.txt): "
           << absl::StrJoin(unread, ", ");
  }
  return absl::OkStatus();
}

// ---- Who has /dev/fuse ----

// The type of what is called, or of a function, that every unit writes alike.
std::string TypeName(clang::QualType type) {
  return type.getCanonicalType().getAsString();
}

// The functions of fs/fuse that `call`, by a pointer, may run: each whose
// address is taken anywhere and whose type is that one's.
std::vector<const FunctionDecl *> Copies::RunBy(
    const clang::CallExpr &call) const {
  std::string type = TypeName(call.getCallee()->getType()->getPointeeType());
  std::vector<const FunctionDecl *> run;
  for (const auto &f : functions_) {
    if (taken_.contains(f->decl->getName().str()) &&
        TypeName(f->decl->getType()) == type) {
      run.push_back(f->decl);
    }
  }
  return run;
}

// What `s` may run: what it names, to call it, or to have it called later; and
// what a call by a pointer does.
std::vector<const FunctionDecl *> Copies::RunsOf(
    const Stmt *absl_nonnull s) const {
  if (const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s)) {
    const auto *f = llvm::dyn_cast<FunctionDecl>(ref->getDecl());
    return f == nullptr ? std::vector<const FunctionDecl *>{}
                        : std::vector<const FunctionDecl *>{f};
  }
  const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
  return call == nullptr || call->getDirectCallee() != nullptr
             ? std::vector<const FunctionDecl *>{}
             : RunBy(*call);
}

// The functions of fs/fuse that run when those of `work` do.
absl::flat_hash_set<const Function *> Copies::ReachedFrom(
    std::vector<const FunctionDecl *> work) const {
  absl::flat_hash_set<const Function *> reached;
  while (!work.empty()) {
    const Function *f = Ours(work.back());
    work.pop_back();
    if (f == nullptr || !reached.insert(f).second) {
      continue;
    }
    for (const Stmt *s : f->stmts) {
      absl::c_copy(RunsOf(s), std::back_inserter(work));
    }
  }
  return reached;
}

// The operations that `e` is the address of, in any unit.
const clang::InitListExpr *absl_nullable OperationsOf(
    const Expr *absl_nonnull e, const std::vector<const VarDecl *> &variables) {
  const VarDecl *var = VariableOf(e);
  auto it = absl::c_find_if(variables, [&](const VarDecl *absl_nonnull each) {
    return var != nullptr && each->getName() == var->getName() &&
           each->hasInit() && IsRecord(each->getType(), "file_operations");
  });
  return it == variables.end()
             ? nullptr
             : llvm::dyn_cast<clang::InitListExpr>((*it)->getInit());
}

// The value of each field of an initialised struct, by its name.
absl::btree_map<std::string, const Expr *> FieldsOf(
    const clang::InitListExpr *absl_nonnull list) {
  absl::btree_map<std::string, const Expr *> fields;
  unsigned index = 0;
  for (const clang::FieldDecl *field :
       list->getType()->getAsRecordDecl()->getDefinition()->fields()) {
    if (!field->isUnnamedBitField()) {
      fields[field->getName().str()] = list->getInit(index++);
    }
  }
  return fields;
}

// The operations of `device` when it is the misc device "fuse"; else null.
const clang::InitListExpr *absl_nullable FuseOperations(
    const VarDecl *absl_nonnull device,
    const std::vector<const VarDecl *> &variables) {
  if (!device->hasInit() || !IsRecord(device->getType(), "miscdevice")) {
    return nullptr;
  }
  absl::btree_map<std::string, const Expr *> fields =
      FieldsOf(llvm::cast<clang::InitListExpr>(device->getInit()));
  const auto *name = llvm::dyn_cast<clang::StringLiteral>(
      fields.at("name")->IgnoreParenImpCasts());
  return name == nullptr || name->getString() != "fuse"
             ? nullptr
             : OperationsOf(fields.at("fops"), variables);
}

// Finds /dev/fuse: the operations of the misc device named "fuse", and what
// they reach; what reads it is what gives the daemon its requests.
absl::Status Copies::FindDevice() {
  constexpr auto kReads =
      std::to_array<std::string_view>({"read", "read_iter", "splice_read"});
  std::vector<const FunctionDecl *> all;
  std::vector<const FunctionDecl *> readers;
  for (const VarDecl *device : variables_) {
    const clang::InitListExpr *operations = FuseOperations(device, variables_);
    if (operations == nullptr) {
      continue;
    }
    for (const auto &[field, value] : FieldsOf(operations)) {
      const auto *ref =
          llvm::dyn_cast<clang::DeclRefExpr>(value->IgnoreParenCasts());
      const auto *f = ref == nullptr
                          ? nullptr
                          : llvm::dyn_cast<FunctionDecl>(ref->getDecl());
      if (f == nullptr) {
        continue;
      }
      all.push_back(f);
      if (absl::c_contains(kReads, field)) {
        readers.push_back(f);
      }
    }
  }
  if (readers.empty()) {
    return NotFoundErrorBuilder()
           << kernel_ << ": no misc device \"fuse\" that is read";
  }
  reached_ = ReachedFrom(std::move(all));
  read_ = ReachedFrom(std::move(readers));
  return absl::OkStatus();
}

// ---- The rows ----

// The class of a copy of bytes of requests, by where each is taken from.
std::string Copies::QueuedClass(const Function &f, const Site &site) const {
  absl::btree_set<std::string> fields;
  absl::btree_set<std::string> places;
  for (const Origin &origin : site.origins) {
    fields.insert(origin.text);
    const Expr *request = origin.of;  // of a request's
    places.merge(TakenFrom(request, f));
  }
  absl::btree_map<std::string, std::string_view> kinds = {
      {"in", "header"}, {"args", "arguments"}};
  std::string field = absl::StrJoin(fields, ",");
  auto kind = kinds.find(field);
  if (kind == kinds.end() || !read_.contains(&f)) {
    return absl::StrCat(" not derived: it copies out the field `", field,
                        "` of a request");
  }
  std::string text = absl::StrCat(" out: a queued request's ", kind->second,
                                  " | from=", kRequest, ".", field);
  for (const std::string &place : places) {
    absl::btree_set<std::string> functions = PutBy(place);
    if (functions.empty() || place == kNoPlace) {
      return absl::StrCat(" not derived: it copies out the field `", field,
                          "` of a request from ", place,
                          ", where nobody is seen to put one");
    }
    absl::StrAppend(&text, " | request=", place,
                    " | put there by=", absl::StrJoin(functions, ", "));
  }
  return text;
}

// The class of the copy `site` of `f`, as its row says it; or `not derived`,
// with why.
std::string Copies::ClassOf(const Function &f, const Site &site) const {
  if (IsRing(f)) {
    return " out: to the ring, not modelled";
  }
  if (!site.why.empty()) {
    return absl::StrCat(" not derived: ", site.why);
  }
  if (hand_built_.contains(f.where)) {
    return " out: a request built by hand";
  }
  if (absl::c_any_of(site.given, [&](const Expr *absl_nonnull e) {
        return FilledByCopies(e, f);
      })) {
    return " out: what was copied before, by its pages";
  }
  auto other = absl::c_find_if(site.origins, [](const Origin &origin) {
    return origin.kind != Origin::Kind::kRequest;
  });
  if (other == site.origins.end()) {
    return QueuedClass(f, site);
  }
  return absl::StrCat(
      " not derived: it copies out ",
      other->kind == Origin::Kind::kParameter ? "what any caller gives"
                                              : other->text,
      ", which is no queued request's and is built by hand in no way that was "
      "read");
}

// Adds the row of a function whose user memory is not the daemon's: what its
// caller gave it, or a segment of that. A user pointer from anywhere else may
// be one the daemon left there.
void Copies::AddOthersRow(const Function &f,
                          absl::btree_set<std::string> &rows) const {
  absl::btree_set<std::string> names = GivenTo(f);
  bool left = absl::c_any_of(f.stmts, [&](const Stmt *absl_nonnull s) {
    const auto *member = llvm::dyn_cast<clang::MemberExpr>(s);
    return member != nullptr && OwnerOf(FieldOf(member)) != "iovec" &&
           IsUserPointer(member->getType(), f.decl->getASTContext());
  });
  if (left) {
    rows.insert(absl::StrCat(kernel_, " ", f.where,
                             " copy not derived: it has a user pointer from "
                             "memory, which may be the daemon's"));
  } else if (!names.empty()) {
    rows.insert(absl::StrCat(kernel_, " ", f.where,
                             " copy: not the daemon's memory, given to ",
                             absl::StrJoin(names, ", ")));
  }
}

void Copies::AddRows(const Function &f,
                     absl::btree_set<std::string> &rows) const {
  bool daemons = MayBeTheDaemons(f);
  if (!daemons) {
    AddOthersRow(f, rows);
  }
  size_t n = 0;
  for (const Site &site : f.sites) {
    if (daemons || site.by_state) {
      rows.insert(
          absl::StrCat(kernel_, " ", f.where, " copy#", ++n, ClassOf(f, site)));
    }
  }
}

absl::StatusOr<std::vector<std::string>> Copies::Rows() {
  for (ASTContext *context : units_) {
    Collect(*context);
  }
  for (const auto &f : functions_) {
    CollectCalls(*f);
    CollectTaken(f->stmts);
  }
  for (const VarDecl *var : variables_) {
    Statements statements;
    statements.TraverseDecl(var);
    CollectTaken(statements.all);
  }
  if (!tagged_) {
    return NotFoundErrorBuilder()
           << kernel_
           << ": no function takes a user pointer: `__user` does not "
           << "show in the types (kUserTags)";
  }
  RETURN_IF_ERROR(FindDevice());
  RETURN_IF_ERROR(CheckOutside());
  SettleWays();
  SettleCopies();
  absl::btree_set<std::string> rows;
  for (const auto &f : functions_) {
    AddRows(*f, rows);
  }
  return std::vector<std::string>(rows.begin(), rows.end());
}

}  // namespace

absl::StatusOr<std::vector<std::string>> CopyRows(
    std::string_view kernel, std::span<ASTContext *const> units,
    std::string_view root, const absl::btree_set<std::string> &hand_built,
    const ReadFunctions &read) {
  return Copies(kernel, units, root, hand_built, read).Rows();
}

}  // namespace dcfs
