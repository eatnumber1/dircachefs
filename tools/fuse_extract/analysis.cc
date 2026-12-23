// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/analysis.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/ASTTypeTraits.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "clang/AST/OperationKinds.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/AST/TypeLoc.h"
#include "clang/Analysis/CFG.h"
#include "clang/Basic/Builtins.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Lex/Lexer.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Support/Casting.h"
#include "tools/fuse_extract/kinds.h"

namespace dcfs {
namespace {

using clang::ASTContext;
using clang::Expr;
using clang::FunctionDecl;
using clang::Stmt;
using clang::VarDecl;

// The tracked slots: the fields of struct fuse_args a request's shape is made
// of (fs/fuse/args.h), the sizes of in_args[0..3] and out_args[0..1], the
// values of in_args[0..3] (what a strlen+1 size must be the string of, D8),
// and two that are not fields: kStage, whether a post-funnel stage ran
// (O8), and kSync, at a send, whether a funnel member that waits for the
// reply made it (O7): 1 there, any other value elsewhere.
enum Slot : int {
  kOpcode,
  kInNumargs,
  kOutNumargs,
  kInPages,
  kOutPages,
  kOutArgvar,
  kIsExt,
  kExtIdx,
  kNoreply,
  kPageZeroing,
  kPageReplace,
  kInSize0,
  kInSize1,
  kInSize2,
  kInSize3,
  kOutSize0,
  kOutSize1,
  kInValue0,
  kInValue1,
  kInValue2,
  kInValue3,
  kStage,
  kSync,
  kSlots
};
constexpr int kTracked = kStage;
constexpr int kInSizes = 4;
constexpr int kOutSizes = 2;
constexpr std::array<std::string_view, kSlots> kSlotNames = {
    "opcode",           "in_numargs",
    "out_numargs",      "in_pages",
    "out_pages",        "out_argvar",
    "is_ext",           "ext_idx",
    "noreply",          "page_zeroing",
    "page_replace",     "in_args[0].size",
    "in_args[1].size",  "in_args[2].size",
    "in_args[3].size",  "out_args[0].size",
    "out_args[1].size", "in_args[0].value",
    "in_args[1].value", "in_args[2].value",
    "in_args[3].value", "stage",
    "synchronous"};
constexpr std::array<int, 8> kFlagSlots = {
    kInPages, kOutPages, kOutArgvar,   kIsExt,
    kExtIdx,  kNoreply,  kPageZeroing, kPageReplace};
// The fields of struct fuse_args no shape depends on (args.h): any other
// field the analysis does not know is an escape, so a new field fails closed.
constexpr std::array<std::string_view, 15> kUntracked = {
    "nodeid",        "uid",        "gid",       "pid",       "force",
    "nocreds",       "user_pages", "may_block", "is_pinned", "invalidate_vmap",
    "abort_on_kill", "zero_copy",  "end",       "vmap_base", "value"};
// More shapes than this at one point saturate it (design: "The lattice").
constexpr size_t kMaxShapes = 32;

// The slot groups: 0 the sizes of in_args, 1 those of out_args, 2 the
// values of in_args.
constexpr std::array<int, 3> kGroupBases = {kInSize0, kOutSize0, kInValue0};
constexpr std::array<int, 3> kGroupSizes = {kInSizes, kOutSizes, kInSizes};
constexpr int kInValues = 2;
int GroupBase(int group) { return kGroupBases[static_cast<size_t>(group)]; }
int GroupSize(int group) { return kGroupSizes[static_cast<size_t>(group)]; }
int CountSlot(int group) { return group == 0 ? kInNumargs : kOutNumargs; }

// Whether `value` is an enumerator of its enumeration, one with a fixed
// underlying type: Clang writes one that is not as a cast, `(Kind)5`, in the
// name of a function it is a template argument of (AST's PrintingPolicy). A
// count of enumerators is checked by it, so that an enumerator after the last
// one counted does not compile.
template <auto value>
consteval bool IsEnumerator() {
  std::string_view name = __PRETTY_FUNCTION__;
  return name.rfind(')') < name.rfind(':');
}

struct Value {
  enum Kind : int {
    kConst,
    kStrlen1,
    kChars,    // the length of a string, without its terminator
    kNul,      // a string literal that starts with a NUL; the size of its one
               // byte, in a row
    kEq,       // the value of an unchanged variable
    kWraps,    // the same, in a size that does not hold each of its values
    kAddress,  // the address of a local struct, `var`
    kCounted,  // what a field of the first argument holds (Engine::Counted)
    kCopied,   // the size of an element copied whole, from `path` (O13)
    kTop
  };
  static constexpr size_t kKinds = kTop + 1;
  Kind kind = kTop;
  int64_t number = 0;
  std::string text;  // the source text, or why it is Top or Copied
  int param = -1;    // the parameter an Eq or a string names
  // A string's, or the Eq's in an in_args value slot: the variable and the
  // path of fields from it (Engine::PathOf) the value must be, and those
  // fields, with a qstr's `len` when that is the length.
  const VarDecl *var = nullptr;
  std::string path;
  std::vector<const clang::FieldDecl *> fields;
  // The width and the sign of the field an Eq or a Wraps is stored in, to which
  // C converts the variable (Fit); or the width of the narrowest variable a
  // string's size was kept in, 0 when it was in none.
  unsigned bits = 0;
  bool is_signed = false;
  // Written out, not defaulted: the coverage build counts no execution of a
  // defaulted comparison's line, though the shapes' map calls it.
  friend auto operator<=>(const Value &a, const Value &b) {
    return std::tie(a.kind, a.number, a.text, a.param, a.var, a.path, a.fields,
                    a.bits, a.is_signed) <=>
           std::tie(b.kind, b.number, b.text, b.param, b.var, b.path, b.fields,
                    b.bits, b.is_signed);
  }
};
static_assert(
    IsEnumerator<Value::kTop>() &&
    !IsEnumerator<static_cast<Value::Kind>(static_cast<int>(Value::kKinds))>());

// Where a value is from, for the rules that differ by it: Returned (a
// callee's value in its caller) and Fit (a value in a field).
enum class Origin {
  kNumber,    // a constant, the same everywhere
  kString,    // the length of a string of the function's own
  kVariable,  // a variable of the function's own
  kNone,      // not derived, with why
};

// What the rules make of a value of one kind: its Origin, and how a row
// prints it: the first slot where such a value is derived (SlotRefusal),
// kSlots where none is, and what its item starts with, where that is not its
// number.
struct ValueForm {
  Origin origin = Origin::kNone;
  int first_slot = kSlots;
  std::string_view head = "?";
};
// A switch with no default, so a new kind does not compile (-Wswitch) until
// it has a form here. A copied size is derived only where the shape calls its
// element the extension (Refusal), in no slot by itself.
consteval ValueForm FormOf(Value::Kind kind) {
  switch (kind) {
    case Value::kConst:
      return {.origin = Origin::kNumber, .first_slot = 0, .head = ""};
    case Value::kStrlen1:
      return {
          .origin = Origin::kString, .first_slot = kInSize0, .head = "cstr"};
    case Value::kChars:
      return {
          .origin = Origin::kString, .first_slot = kInSize0, .head = "chars"};
    case Value::kNul:
      return {.origin = Origin::kNone, .first_slot = kInSize0, .head = "nul"};
    case Value::kEq:
      return {
          .origin = Origin::kVariable, .first_slot = kInSize0, .head = "eq"};
    case Value::kWraps:
    case Value::kAddress:
      return {.origin = Origin::kVariable};
    case Value::kCounted:
      return {
          .origin = Origin::kVariable, .first_slot = kInSize0, .head = "bytes"};
    case Value::kCopied:
      return {.origin = Origin::kNone, .head = "ext"};
    case Value::kTop:
      return {.origin = Origin::kNone};
  }
}
// The forms by kind, made at compile time: the coverage build maps no
// consteval function, where it would count a run switch's way past its
// cases as a branch no value takes.
consteval std::array<ValueForm, Value::kKinds> Forms() {
  std::array<ValueForm, Value::kKinds> forms;
  for (size_t kind = 0; kind < forms.size(); ++kind) {
    forms[kind] = FormOf(static_cast<Value::Kind>(kind));
  }
  return forms;
}
constexpr std::array<ValueForm, Value::kKinds> kValueForms = Forms();

Value Top(std::string why) {
  return {.kind = Value::kTop, .text = std::move(why)};
}
Value Const(int64_t n, std::string text) {
  return {.kind = Value::kConst, .number = n, .text = std::move(text)};
}
bool IsConst(const Value &v, int64_t n) {
  return v.kind == Value::kConst && v.number == n;
}

using Fields = std::array<Value, kSlots>;
using Guards = absl::btree_set<std::string>;
using Shapes = absl::btree_map<Fields, Guards>;
using Outcome = std::pair<Fields, Guards>;

Fields Filled(const Value &v) {
  Fields f;
  f.fill(v);
  return f;
}
const Fields &Saturated() {
  static const absl::NoDestructor<Fields> kSaturated(
      Filled(Top("more than 32 shapes reach this point")));
  return *kSaturated;
}
// Every tracked slot Top, the stage marker kept.
Fields AllTop(const Fields &from, const std::string &why) {
  Fields f = Filled(Top(why));
  f[kStage] = from[kStage];
  return f;
}

// Adds `from` to `into`; true when `into` changed. One shape reached on two
// paths keeps the guard literals both paths have. Past kMaxShapes the point
// is saturated, and a saturated point absorbs everything after: the join is
// monotone over a finite lattice, so the fixpoint terminates (O4).
bool Merge(Shapes &into, const Shapes &from) {
  if (into.contains(Saturated())) {
    return false;
  }
  bool changed = false;
  for (const auto &[fields, guards] : from) {
    auto [it, fresh] = into.try_emplace(fields, guards);
    Guards common;
    absl::c_set_intersection(it->second, guards,
                             std::inserter(common, common.begin()));
    if (fresh || common != it->second) {
      it->second = std::move(common);
      changed = true;
    }
  }
  if (into.size() > kMaxShapes || into.contains(Saturated())) {
    into = {{Saturated(), {}}};
    changed = true;
  }
  return changed;
}

// Each shape of `state` through `step`, the outcomes' guards added to the
// shape's own.
Shapes MapShapes(const Shapes &state,
                 absl::FunctionRef<std::vector<Outcome>(const Fields &)> step) {
  Shapes out;
  for (const auto &[fields, guards] : state) {
    for (auto &[next, extra] : step(fields)) {
      extra.insert(guards.begin(), guards.end());
      Merge(out, {{std::move(next), std::move(extra)}});
    }
  }
  return out;
}
Shapes EachShape(const Shapes &state,
                 absl::FunctionRef<Fields(const Fields &)> change) {
  return MapShapes(state, [&](const Fields &fields) {
    return std::vector<Outcome>{{change(fields), {}}};
  });
}

bool IsRecord(clang::QualType type, std::string_view name) {
  const clang::RecordDecl *record = type.getCanonicalType()->getAsRecordDecl();
  return record != nullptr && std::string_view(record->getName()) == name;
}
bool IsArgsPointer(clang::QualType type) {
  return type->isPointerType() && IsRecord(type->getPointeeType(), "fuse_args");
}

// `text` with one space for each run of white space, for a row.
std::string OneLine(std::string_view text) {
  return absl::StrJoin(
      absl::StrSplit(text, absl::ByAnyChar(" \t\n"), absl::SkipEmpty()), " ");
}

std::string Text(const Stmt *s, const ASTContext &context) {
  const clang::SourceManager &sm = context.getSourceManager();
  clang::CharSourceRange range = sm.getExpansionRange(s->getSourceRange());
  return OneLine(clang::Lexer::getSourceText(range, sm, context.getLangOpts()));
}

// The file and the name of `d`, or `-` when it has none.
std::string Where(const clang::Decl *d, std::string_view root) {
  const clang::SourceManager &sm = d->getASTContext().getSourceManager();
  std::string_view file = sm.getFilename(sm.getExpansionLoc(d->getLocation()));
  if (!root.empty() && absl::ConsumePrefix(&file, root)) {
    absl::ConsumePrefix(&file, "/");
  }
  const auto *named = llvm::dyn_cast<clang::NamedDecl>(d);
  return absl::StrCat(file, ":",
                      named == nullptr ? "-" : named->getNameAsString());
}

// The parent of `s`, past parentheses; none when it has not exactly one.
clang::DynTypedNode Parent(const Stmt *s, ASTContext &context) {
  for (;;) {
    auto parents = context.getParents(*s);
    if (parents.size() != 1) {
      return {};
    }
    const auto *paren = parents[0].get<clang::ParenExpr>();
    if (paren == nullptr) {
      return parents[0];
    }
    s = paren;
  }
}
// The parent of `s` when it is a statement; none for an expression in a type
// (typeof) or a declaration, and for none.
const Stmt *ParentStmt(const Stmt *s, ASTContext &context) {
  return s == nullptr ? nullptr : Parent(s, context).get<Stmt>();
}

std::optional<int64_t> Int(const Expr *e, const ASTContext &context) {
  Expr::EvalResult result;
  if (!e->EvaluateAsInt(result, context)) {
    return std::nullopt;
  }
  return result.Val.getInt().tryExtValue();
}

bool IsLoad(const Stmt *s) {
  const auto *cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(s);
  return cast != nullptr && cast->getCastKind() == clang::CK_LValueToRValue;
}

// `parent`, the parent of an lvalue, when it is a binary operator: then an
// assignment (plain or compound) to that lvalue. C converts every operand
// of a binary operator to its value except an assignment's left (C11
// 6.3.2.1p2; a comma's left too: SemaExprCXX.cpp, IgnoredValueConversions,
// and AnalysisTest's `comma`), so an lvalue whose parent is a binary
// operator is the left operand of an assignment. C++ does not (KernelRows).
const clang::BinaryOperator *Assignment(const Stmt *parent) {
  return llvm::dyn_cast_or_null<clang::BinaryOperator>(parent);
}

// Every node of one declaration, once each, in source order: its statements,
// its variables (parameters included) and the cleanup functions they name, by
// a visitor over the whole declaration, type locations, parameters,
// attributes and both forms of each initialiser included (design: "The writer
// closure", step 1).
struct Nodes {
  std::vector<const Stmt *> stmts;
  std::vector<const VarDecl *> vars;
  std::vector<const FunctionDecl *> cleanups;
  // Every statement in an operand that Clang's CFG holds but C does not
  // evaluate (step 3), marked from the operand down.
  absl::flat_hash_set<const Stmt *> unevaluated;
  // Every statement in an operand of sizeof, alignof or typeof, which neither
  // evaluates (O12): a reference there is no use.
  absl::flat_hash_set<const Stmt *> inert;
};

// Every statement under one node, declarations' initialisers and types
// included: the same visitor as the census, so the same nodes.
class Below final : public WholeTreeVisitor {
 public:
  explicit Below(absl::flat_hash_set<const Stmt *> &into) : into_(into) {}
  bool VisitStmt(const Stmt *s) override {
    into_.insert(s);
    return true;
  }

 private:
  absl::flat_hash_set<const Stmt *> &into_;
};

// The first argument of `call` that, with every one after it, Clang's CFG
// holds and the compiled code does not evaluate; the number of arguments when
// it evaluates each. Two of the builtins listed (kinds.cc, which says it of
// each) have one: __builtin_constant_p, and __builtin_va_start, whose second
// only names the last parameter. CFGBuilder::VisitCallExpr leaves out
// __builtin_object_size's.
unsigned FirstUnevaluated(const clang::CallExpr *call) {
  switch (call->getBuiltinCallee()) {
    case clang::Builtin::BI__builtin_constant_p:
      return 0;
    case clang::Builtin::BI__builtin_va_start:
      return 1;
    default:
      return call->getNumArgs();
  }
}

class Census final : public WholeTreeVisitor {
 public:
  explicit Census(Nodes &nodes) : nodes_(nodes) {}

  bool VisitStmt(const Stmt *s) override {
    if (!seen_.insert(s).second) {
      return true;
    }
    nodes_.stmts.push_back(s);
    if (const auto *call = llvm::dyn_cast<clang::CallExpr>(s)) {
      Below below(nodes_.unevaluated);
      for (unsigned i = FirstUnevaluated(call); i < call->getNumArgs(); ++i) {
        below.TraverseStmt(call->getArg(i));
      }
    }
    const auto *trait = llvm::dyn_cast<clang::UnaryExprOrTypeTraitExpr>(s);
    if (trait != nullptr && !trait->isArgumentType()) {
      Below(nodes_.inert).TraverseStmt(trait->getArgumentExpr());
    }
    return true;
  }

  // An operand of a variably modified type is evaluated (C11 6.5.3.4p2, and
  // typeof's likewise), but a function with one is refused: its kind is not
  // listed.
  bool VisitTypeOfExprTypeLoc(clang::TypeOfExprTypeLoc loc) override {
    Below(nodes_.inert).TraverseStmt(loc.getUnderlyingExpr());
    return true;
  }

  bool VisitVarDecl(const VarDecl *var) override {
    if (!seen_.insert(var).second) {
      return true;
    }
    nodes_.vars.push_back(var);
    if (const auto *cleanup = var->getAttr<clang::CleanupAttr>()) {
      nodes_.cleanups.push_back(cleanup->getFunctionDecl());
    }
    return true;
  }

 private:
  Nodes &nodes_;
  // The statements and the variables visited.
  absl::flat_hash_set<const void *> seen_;
};

Nodes NodesOf(const clang::Decl *decl) {
  Nodes nodes;
  Census census(nodes);
  census.TraverseDecl(decl);
  return nodes;
}

// What the analysis of one function rests on, computed once: its nodes, its
// CFG, the statements the CFG holds, and those it runs at most once: held,
// and in a block on no cycle of it. `unlisted` is the first kind in it that
// the analysis does not list (kinds.h). `refused` says why no object of the
// function is followed, that or another, or is empty; the CFG and what is
// read from it are complete only when it is.
struct Facts {
  Nodes nodes;
  std::optional<std::string> unlisted;
  std::unique_ptr<clang::CFG> cfg;
  absl::flat_hash_set<const Stmt *> elements;
  absl::flat_hash_set<const Stmt *> once;
  std::string refused;
};

// The blocks an edge out of `block` leads to. Every edge is taken, the ones
// Clang calls unreachable too (CFGBlock::AdjacentBlock): with
// PruneTriviallyFalseEdges off, the edge past a switch whose cases cover
// every enumerator, which a C enum's other values take (O4).
std::vector<const clang::CFGBlock *> Targets(
    const clang::CFGBlock::AdjacentBlock &succ) {
  std::vector<const clang::CFGBlock *> targets;
  for (const clang::CFGBlock *target :
       {succ.getReachableBlock(), succ.getPossiblyUnreachableBlock()}) {
    if (target != nullptr) {
      targets.push_back(target);
    }
  }
  return targets;
}

// The blocks every edge out of `block` leads to.
std::vector<const clang::CFGBlock *> Successors(const clang::CFGBlock &block) {
  std::vector<const clang::CFGBlock *> targets;
  for (const clang::CFGBlock::AdjacentBlock &succ : block.succs()) {
    absl::c_move(Targets(succ), std::back_inserter(targets));
  }
  return targets;
}

// Whether `block` is on a cycle of its CFG: it reaches itself.
bool OnCycle(const clang::CFGBlock &block) {
  std::vector<const clang::CFGBlock *> work;
  absl::flat_hash_set<const clang::CFGBlock *> seen;
  auto push = [&](const clang::CFGBlock &from) {
    for (const clang::CFGBlock *target : Successors(from)) {
      if (seen.insert(target).second) {
        work.push_back(target);
      }
    }
  };
  push(block);
  while (!work.empty()) {
    const clang::CFGBlock *next = work.back();
    work.pop_back();
    if (next == &block) {
      return true;
    }
    push(*next);
  }
  return false;
}

// One element of the CFG, a statement (the one kind of element listed), into
// `facts`, on a cycle or not; the first reason the function is refused, if
// any, stays.
void AddElement(const clang::CFGElement &element, bool cycle,
                const ASTContext &context, Facts &facts) {
  const Stmt *s = element.castAs<clang::CFGStmt>().getStmt();
  if (!facts.elements.insert(s).second && facts.refused.empty()) {
    // A plan's action is keyed by its statement, so a statement that is two
    // elements would be applied twice; C evaluates it once (a GNU range
    // designator's expression, repeated in the semantic form).
    facts.refused = absl::StrCat("Clang's CFG holds `", Text(s, context),
                                 "` more than once");
  }
  if (!cycle) {
    facts.once.insert(s);
  }
}

Facts FactsOfFunction(const FunctionDecl *f) {
  Facts facts = {.nodes = NodesOf(f),
                 .unlisted = UnlistedKind(f, EngineKinds())};
  if (facts.unlisted) {
    facts.refused = *facts.unlisted;
    return facts;
  }
  clang::CFG::BuildOptions build;
  build.PruneTriviallyFalseEdges = false;
  // With implicit destructors on, a cleanup function is an element of its
  // own at each exit from its variable's scope (CFG.cpp,
  // addAutomaticObjDestruction), a kind that is not listed; in C it adds
  // nothing else (needsAutomaticDestruction).
  build.AddImplicitDtors = true;
  build.setAllAlwaysAdd();
  facts.cfg = clang::CFG::buildCFG(f, f->getBody(), &f->getASTContext(), build);
  if (std::optional<std::string> why =
          UnlistedInCfg(facts.cfg.get(), f->getASTContext(), EngineKinds())) {
    facts.refused = *why;
    return facts;
  }
  for (const clang::CFGBlock *block : *facts.cfg) {
    bool cycle = OnCycle(*block);
    for (const clang::CFGElement &element : *block) {
      AddElement(element, cycle, f->getASTContext(), facts);
    }
  }
  return facts;
}

// A root: a struct fuse_args of automatic storage, a local or a parameter by
// value (design: "Subjects").
bool IsRoot(const VarDecl *var) {
  return var->hasLocalStorage() && IsRecord(var->getType(), "fuse_args");
}

// Whether `arg` names a subject of `f`: a root's address, or a parameter of
// `f` that points to a struct fuse_args (a body may name another function's:
// a prototype's declared in it). `f` is null for a file-scope initialiser.
// The funnel closure (O3) and the roots (Engine::Roots) are this one
// predicate.
bool IsSubject(const Expr *arg, const FunctionDecl *f) {
  const Expr *e = arg->IgnoreParenImpCasts();
  const auto *address = llvm::dyn_cast<clang::UnaryOperator>(e);
  if (address != nullptr && address->getOpcode() == clang::UO_AddrOf) {
    e = address->getSubExpr()->IgnoreParens();
  }
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(e);
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  if (var == nullptr) {
    return false;
  }
  return address != nullptr
             ? IsRoot(var)
             : llvm::isa<clang::ParmVarDecl>(var) &&
                   var->getDeclContext() == f && IsArgsPointer(var->getType());
}

// Whether `lhs` is a request's `args` member: the funnel's store (O3).
bool IsRequestArgs(const Expr *lhs) {
  const auto *member =
      llvm::dyn_cast<clang::MemberExpr>(lhs->IgnoreParenImpCasts());
  const auto *field =
      member == nullptr
          ? nullptr
          : llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
  return field != nullptr && field->getName() == "args" &&
         field->getParent()->getName() == "fuse_req";
}

// `s` when it stores into a request's `args` member.
const clang::BinaryOperator *RequestArgsStore(const Stmt *s) {
  const auto *assign = llvm::dyn_cast_or_null<clang::BinaryOperator>(s);
  return assign != nullptr && assign->getOpcode() == clang::BO_Assign &&
                 IsRequestArgs(assign->getLHS())
             ? assign
             : nullptr;
}

// Whether the value of `s` is discarded: its parent is a compound statement
// of which it is not the value, the last statement of a statement
// expression. Anywhere else the value may be kept (S1).
bool ValueUnused(const Stmt *s, ASTContext &context) {
  auto parents = context.getParents(*s);
  const auto *block =
      parents.size() == 1 ? parents[0].get<clang::CompoundStmt>() : nullptr;
  if (block == nullptr) {
    return false;
  }
  bool is_value =
      block->body_back() == s &&
      absl::c_any_of(context.getParents(*block),
                     [](const clang::DynTypedNode &above) {
                       return above.get<clang::StmtExpr>() != nullptr;
                     });
  return !is_value;
}

// `parent`, the parent of the object's address (a value), when it is a
// store into a request's `args` member whose value is discarded: the send.
// A value is no lvalue, so it is the store's right operand, not its left.
const clang::BinaryOperator *SendStore(const Stmt *parent,
                                       ASTContext &context) {
  const clang::BinaryOperator *assign = RequestArgsStore(parent);
  if (assign == nullptr || !ValueUnused(assign, context)) {
    return nullptr;
  }
  return assign;
}

// What a statement does to the object (design: "The transfer function").
struct Action {
  enum Kind { kRead, kStore, kClobber, kCall, kSend, kStage, kEscape };
  enum Op : int { kAssign, kAdd, kSub, kInc, kDec, kOtherOp };
  static constexpr size_t kOps = kOtherOp + 1;
  Kind kind = kEscape;
  // The slot stored; -1 with a group: a size of in_args (0) or out_args (1)
  // at an index the analysis cannot evaluate; -1 without: every slot.
  int slot = -1;
  int group = -1;
  // Where the index of `group` is what another slot holds, that slot, and how
  // many elements the array has (O13).
  int index_slot = -1;
  int64_t elements = 0;
  Op op = kAssign;
  unsigned bits = 0;  // the width of the stored field
  bool field_signed = false;
  const Expr *rhs = nullptr;
  const clang::CallExpr *call = nullptr;
  const FunctionDecl *callee = nullptr;
  int param = -1;
  std::string why;
};
static_assert(
    IsEnumerator<Action::kOtherOp>() &&
    !IsEnumerator<static_cast<Action::Op>(static_cast<int>(Action::kOps))>());
Action Escape(std::string why) { return {.why = std::move(why)}; }
// A load, which changes nothing: of the slot group `group`, kInValues when it
// is of a value of in_args or of what holds one.
Action Read(int group = -1) { return {.kind = Action::kRead, .group = group}; }

// The actions of one function on one object, keyed by the CFG element that
// performs them, in source order.
struct Plan {
  std::vector<std::pair<const Stmt *, Action>> actions;
  std::string refused;  // why the whole function is not analysed
  // Whether the function loads a value of in_args, alone or in its element or
  // the object: an address another object may be stored through (O11).
  bool loads_values = false;
  const Action *Find(const Stmt *s) const {
    for (const auto &[key, action] : actions) {
      if (key == s) {
        return &action;
      }
    }
    return nullptr;
  }
  // Why the object escapes, in source order: the function's refusal alone,
  // or each escape. An escape anywhere in the function refuses every send
  // of the object: the alias it makes outlives the point where it is made
  // (S1).
  std::vector<std::string> Escapes() const {
    if (!refused.empty()) {
      return {absl::StrCat("the function is not analysed: ", refused)};
    }
    std::vector<std::string> out;
    for (const auto &[key, action] : actions) {
      if (action.kind == Action::kEscape) {
        out.push_back(action.why);
      }
    }
    return out;
  }
};

using Key = std::pair<const FunctionDecl *, int>;

// What is known of a function's effect on one parameter wherever it is called:
// whether it is derived, else why not; the plan its body is run by then;
// whether it, or a function it hands the object to, sends the object or loads
// a value of in_args; and the definitions that run with the object, by any
// parameter, while it does: its own and those of every call down the chain.
struct Summary {
  bool ok = false;
  std::string why;
  Plan plan;
  bool sends = false;
  bool loads_values = false;
  absl::flat_hash_set<const FunctionDecl *> reaches;
};

struct SendSite {
  const Stmt *site = nullptr;
  std::string via;
  Shapes shapes;
};

struct FlowResult {
  std::vector<SendSite> sends;
  Shapes exit;
  void AddSend(const Stmt *site, const std::string &via, const Shapes &shapes) {
    for (SendSite &send : sends) {
      if (send.site == site) {
        Merge(send.shapes, shapes);
        return;
      }
    }
    sends.push_back({.site = site, .via = via, .shapes = shapes});
  }
};

// A run of a function's body for one parameter, from one shape at its entry.
using CalleeRun = std::pair<Key, Fields>;

// What a statement stores in a local struct (O11): the field, null for a part
// of one or more than one, and the unchanged variable whose value it holds
// then, null for any other value.
struct FieldStore {
  const clang::FieldDecl *field = nullptr;
  const VarDecl *var = nullptr;
};
using FieldStores = absl::flat_hash_map<const Stmt *, FieldStore>;
// The fields of a local struct that hold an unchanged variable's value.
using Held = absl::flat_hash_map<const clang::FieldDecl *, const VarDecl *>;

// What one reference to a local struct does: a load, a store by the statement
// `key`, or neither, which may make an alias of it.
struct LocalUse {
  enum Kind { kLoad, kStore, kEscape };
  Kind kind = kEscape;
  const Stmt *key = nullptr;
  FieldStore store;
};

Action FieldUse(const clang::MemberExpr *me, const FunctionDecl *f,
                const Stmt *&key);
Action ElementUse(const clang::ArraySubscriptExpr *element, int slot, int group,
                  const FunctionDecl *f, const Stmt *&key);
Action SlotUse(const Expr *leaf, int slot, int group,
               const clang::FieldDecl *field, const FunctionDecl *f,
               const Stmt *&key);
unsigned FieldBits(const clang::FieldDecl *field, const ASTContext &context);

// A chain of fields from a variable the function never changes, as
// `entry->d_name.name`: the variable and the fields' names, anonymous ones
// left out, joined by dots (Engine::PathOf).
struct Path {
  const VarDecl *var = nullptr;
  std::string text;
  std::vector<const clang::FieldDecl *> fields;  // the anonymous ones too
};

// Every call of a function by a symbol, with the function that makes it and
// the declaration it is called by, and the declarations of that symbol whose
// address is taken (O15).
struct Call {
  const clang::CallExpr *call = nullptr;
  const FunctionDecl *caller = nullptr;
};
struct Uses {
  std::vector<Call> calls;
  std::vector<const FunctionDecl *> taken;
  bool aliased = false;  // another symbol is an alias of it (attribute alias)
};

class Engine {
 public:
  Engine(std::span<ASTContext *const> units, const SliceOptions &options);

  std::vector<std::string> Rows(std::string_view kernel, std::string_view root);

 private:
  const FunctionDecl *Definition(const FunctionDecl *f) const;
  const Facts &FactsOf(const FunctionDecl *f);
  std::vector<const clang::DeclRefExpr *> RefsTo(const VarDecl *var,
                                                 const FunctionDecl *f);
  std::vector<const VarDecl *> Roots(const FunctionDecl *f);
  bool Invariant(const VarDecl *var, const FunctionDecl *f);
  const Summary &SummaryFor(Key key);
  std::vector<const Stmt *> SendSites(const FunctionDecl *f);
  void ClosureRows(const std::string &where, const FunctionDecl *f,
                   const std::vector<const Stmt *> &sites,
                   absl::btree_set<std::string> &rows);
  void AddressTakenRows(std::string_view kernel, std::string_view root,
                        absl::btree_set<std::string> &rows);
  bool MaySend(const FunctionDecl *fn);
  void CallClosureRows(const std::string &where, const FunctionDecl *f,
                       const std::vector<const Stmt *> &sites,
                       const clang::CallExpr *call,
                       absl::btree_set<std::string> &rows);

  Plan BuildPlan(const FunctionDecl *f, const VarDecl *subject);
  void Resolve(Plan &plan, const FunctionDecl *f) const;
  bool Sends(const Action &action) const;
  Action UseOf(const clang::DeclRefExpr *ref, const FunctionDecl *f,
               const Stmt *&key);
  Action PointerUse(const clang::DeclRefExpr *ref, const FunctionDecl *f,
                    const Stmt *&key);
  Action ObjectUse(const clang::DeclRefExpr *ref, const FunctionDecl *f,
                   const Stmt *&key);
  Action AddressUse(const Expr *e, const FunctionDecl *f, const Stmt *&key);
  Action CallUse(const clang::CallExpr *call, const Expr *e,
                 const FunctionDecl *f);

  bool FieldUnchanged(const clang::FieldDecl *field, const FunctionDecl *f);
  // The path `e` names, with `last` after it when given (a qstr's name).
  std::optional<Path> PathOf(const Expr *e, const FunctionDecl *f,
                             const clang::FieldDecl *last = nullptr);
  std::string Literal(const Expr *cond, const FunctionDecl *f);
  std::vector<std::pair<const clang::CFGBlock *, std::string>> Edges(
      const clang::CFGBlock &block, const FunctionDecl *f);
  std::optional<Value> StringSize(const Expr *e, const FunctionDecl *f);
  Value StringOf(const Expr *e, const FunctionDecl *f);
  Value Classify(const Expr *e, const FunctionDecl *f);
  std::vector<std::pair<Value, Guards>> Arms(const Expr *e,
                                             const FunctionDecl *f);
  std::vector<std::pair<Value, Guards>> Alternatives(const Expr *e,
                                                     const FunctionDecl *f);
  Shapes ApplyStore(const Action &action, const Stmt *s, const FunctionDecl *f,
                    const Plan &plan, const Shapes &state);

  const VarDecl *UnchangedInteger(const Expr *e, const FunctionDecl *f);
  LocalUse UseOfLocal(const clang::DeclRefExpr *ref, const Plan &plan,
                      const FunctionDecl *f);
  std::optional<FieldStores> StoresOf(const VarDecl *local, const Plan &plan,
                                      const FunctionDecl *f);
  Held HeldAt(const Stmt *site, const VarDecl *local, const FieldStores &stores,
              const FunctionDecl *f);
  bool LoadsValues(const Plan &plan) const;
  Fields Counted(Fields fields, const Stmt *site, const Plan &plan,
                 const FunctionDecl *f);

  std::vector<Outcome> WithNumbers(const Fields &fields,
                                   const FunctionDecl *callee,
                                   const clang::CallExpr *call,
                                   const FunctionDecl *f);
  Value StringGiven(const Value &v, const FunctionDecl *callee,
                    const clang::CallExpr *call, const FunctionDecl *f);
  Shapes Returned(const Shapes &shapes, const Guards &guards,
                  const FunctionDecl *callee, const clang::CallExpr *call,
                  const FunctionDecl *f);
  const Uses &UsesOf(const FunctionDecl *f);
  FlowResult Evaluate(const FunctionDecl *f, const VarDecl *subject,
                      const Plan &plan, const Shapes &initial);
  void AddUses(const clang::Decl *decl, ASTContext &context);
  void SendRows(const std::string &head, const SendSite &send, const Plan &plan,
                const FunctionDecl *f, absl::btree_set<std::string> &rows);
  void ExpandedRows(const std::string &head, const SendSite &send,
                    const Fields &fields, const Guards &guards,
                    const FunctionDecl *f, absl::btree_set<std::string> &rows);

  void Summarise(std::vector<Key> stack);
  Summary Compute(const FunctionDecl *body, int param);
  FlowResult Run(const FunctionDecl *f, const VarDecl *subject,
                 const Plan &plan, const Shapes &initial);
  void Transfer(const clang::CFGBlock &block, const FunctionDecl *f,
                const VarDecl *subject, const Plan &plan, Shapes &state,
                FlowResult &result);
  void Apply(const Action &action, const Stmt *s, const FunctionDecl *f,
             const Plan &plan, Shapes &state, FlowResult &result);
  void ApplyCall(const Action &action, const Stmt *s, const FunctionDecl *f,
                 Shapes &state, FlowResult &result);

  void RowsOfRoot(const std::string &where, const FunctionDecl *f,
                  const VarDecl *var, const std::vector<const Stmt *> &sites,
                  absl::btree_set<std::string> &rows);
  void RowsOfFunction(const std::string &where, const FunctionDecl *f,
                      absl::btree_set<std::string> &rows);

  std::span<ASTContext *const> units_;
  const SliceOptions &options_;
  absl::btree_map<Key, Summary> summaries_;
  // The definitions with external linkage of every unit, by symbol (O6);
  // null for a symbol that is a static function's in some unit, where a
  // reference by a label means that one and in another unit does not.
  absl::btree_map<std::string, const FunctionDecl *> definitions_;
  // Node-based: FactsOf hands out references that later inserts keep.
  absl::node_hash_map<const FunctionDecl *, Facts> facts_;
  // What each callee gave from each shape it was run from (O13), and the runs
  // the last one asked for and did not find.
  absl::btree_map<CalleeRun, FlowResult> runs_;
  std::vector<CalleeRun> missing_;
  // The uses of every function by symbol, read when one is first asked for:
  // empty until then, as every unit that has a send has a call.
  absl::flat_hash_map<std::string, Uses> uses_;
  std::string root_;  // stripped from file names (Rows)
};

// The symbol the assembler knows `f` by: the label an asm or a `#pragma
// redefine_extname` gives any of its declarations, else its name (Mangle.cpp,
// mangleName; a \1 before a label is LLVM's mark for a name taken as it is).
std::string Symbol(const FunctionDecl *f) {
  for (const FunctionDecl *declared : f->redecls()) {
    if (const auto *label = declared->getAttr<clang::AsmLabelAttr>()) {
      return std::string(
          absl::StripPrefix(std::string_view(label->getLabel()), "\1"));
    }
  }
  return f->getName().str();
}

Engine::Engine(std::span<ASTContext *const> units, const SliceOptions &options)
    : units_(units), options_(options) {
  for (ASTContext *context : units_) {
    for (const clang::Decl *decl : context->getTranslationUnitDecl()->decls()) {
      const auto *f = llvm::dyn_cast<FunctionDecl>(decl);
      if (f == nullptr || !f->doesThisDeclarationHaveABody()) {
        continue;
      }
      if (f->isExternallyVisible()) {
        definitions_.try_emplace(Symbol(f), f);
      } else {
        definitions_.insert_or_assign(Symbol(f), nullptr);
      }
    }
  }
}

// The body of `f` in its own unit or, for a function with external
// linkage, the body any unit given has of its symbol (O6); `f` itself when
// there is none.
const FunctionDecl *Engine::Definition(const FunctionDecl *f) const {
  if (f->getDefinition() != nullptr) {
    return f->getDefinition();
  }
  auto it = definitions_.find(Symbol(f));
  return f->isExternallyVisible() && it != definitions_.end() &&
                 it->second != nullptr
             ? it->second
             : f;
}

const Facts &Engine::FactsOf(const FunctionDecl *f) {
  auto it = facts_.find(f);
  if (it == facts_.end()) {
    it = facts_.emplace(f, FactsOfFunction(f)).first;
  }
  return it->second;
}

const Summary &Engine::SummaryFor(Key key) {
  Summarise({key});
  return summaries_.find(key)->second;
}

// Every reference to `var` in all of `f`, by the census (step 1), but one in an
// operand that is not evaluated, which is no use of it (O12).
std::vector<const clang::DeclRefExpr *> Engine::RefsTo(const VarDecl *var,
                                                       const FunctionDecl *f) {
  std::vector<const clang::DeclRefExpr *> refs;
  const Nodes &nodes = FactsOf(f).nodes;
  for (const Stmt *s : nodes.stmts) {
    const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s);
    if (ref != nullptr && ref->getDecl() == var && !nodes.inert.contains(ref)) {
      refs.push_back(ref);
    }
  }
  return refs;
}

std::vector<const VarDecl *> Engine::Roots(const FunctionDecl *f) {
  std::vector<const VarDecl *> roots;
  absl::c_copy_if(FactsOf(f).nodes.vars, std::back_inserter(roots), IsRoot);
  return roots;
}

// Whether `var`, an integer or a pointer, holds one value in all of `f`: a
// parameter, or a local whose initialiser the CFG runs at most once, that is
// only ever read, never written or address-taken. Its references are the
// census's, so one in a type counts (step 4). An initialiser the CFG does
// not hold is not known to run once, and a variable in a register by name (an
// asm label) may be changed by assembly that does not name it.
bool Engine::Invariant(const VarDecl *var, const FunctionDecl *f) {
  const Facts &facts = FactsOf(f);
  const Expr *init = var->hasInit() ? var->getInit()->IgnoreParens() : nullptr;
  bool once = llvm::isa<clang::ParmVarDecl>(var) ||
              (init != nullptr && facts.once.contains(init));
  bool scalar =
      var->getType()->isIntegerType() || var->getType()->isPointerType();
  if (!scalar || !var->hasLocalStorage() || !once ||
      var->hasAttr<clang::AsmLabelAttr>()) {
    return false;
  }
  return absl::c_all_of(RefsTo(var, f), [&](const clang::DeclRefExpr *ref) {
    return IsLoad(ParentStmt(ref, f->getASTContext()));
  });
}

// The record `field` belongs to, past anonymous structs and unions
// (dcache.h's qstr keeps `len` in one).
const clang::RecordDecl *OuterRecordDecl(const clang::FieldDecl *field) {
  const clang::RecordDecl *record = field->getParent();
  while (record->isAnonymousStructOrUnion()) {
    record = llvm::cast<clang::RecordDecl>(record->getParent());
  }
  return record;
}
std::string_view OuterRecord(const clang::FieldDecl *field) {
  return OuterRecordDecl(field)->getName();
}

// The literal that holds where `literal` does not; `opaque` stays opaque.
std::string Negated(const std::string &literal) {
  return literal == "opaque" ? literal : absl::StrCat("!(", literal, ")");
}

// Whether `at`, an operand of `parent`, is an operand whose value `parent`
// consumes without storing through it or keeping it where this function
// could store through it later unseen by the walk below: a copy (an alias
// is not followed: design, the inherent list, 9), a direct call's argument
// (what a callee does is not checked, 9), a comparison or a logical
// operator, a condition, or an operand of sizeof (not evaluated). A
// statement's value is ValueOnlyRead's to judge, as it may be a statement
// expression's. `at` is a value, never an lvalue: an assignment it is an
// operand of has it on the right, and a call with a direct callee has a
// function's name for its callee, so `at` is one of its arguments.
bool ConsumesHarmlessly(const Stmt *parent, const Stmt *at) {
  // `child` is `at`: the walk's nodes are past parentheses (Parent).
  auto is = [&](const Expr *child) {
    return child != nullptr && child->IgnoreParens() == at;
  };
  if (const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(parent)) {
    return binary->isComparisonOp() || binary->isLogicalOp() ||
           binary->isAssignmentOp() ||
           (binary->getOpcode() == clang::BO_Comma && is(binary->getLHS()));
  }
  if (const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(parent)) {
    return unary->getOpcode() == clang::UO_LNot;
  }
  if (const auto *call = llvm::dyn_cast<clang::CallExpr>(parent)) {
    return call->getDirectCallee() != nullptr;
  }
  if (const auto *cond = llvm::dyn_cast<clang::ConditionalOperator>(parent)) {
    return is(cond->getCond());
  }
  if (const auto *s = llvm::dyn_cast<clang::IfStmt>(parent)) {
    return is(s->getCond());
  }
  if (const auto *s = llvm::dyn_cast<clang::WhileStmt>(parent)) {
    return is(s->getCond());
  }
  if (const auto *s = llvm::dyn_cast<clang::DoStmt>(parent)) {
    return is(s->getCond());
  }
  if (const auto *s = llvm::dyn_cast<clang::ForStmt>(parent)) {
    return is(s->getCond());
  }
  return llvm::isa<clang::ReturnStmt, clang::InitListExpr,
                   clang::UnaryExprOrTypeTraitExpr>(parent);
}

// Whether `parent`, of which the value is an operand that ConsumesHarmlessly
// did not take, carries the value on, so that what it yields may still
// point into the same bytes: a cast, a unary +, - or ~, a binary operator
// (what ConsumesHarmlessly leaves of C's are arithmetic, bitwise, shift and
// a comma's right), or a conditional (its condition taken there, an arm).
bool CarriesValue(const Stmt *parent) {
  if (const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(parent)) {
    return unary->getOpcode() == clang::UO_Plus ||
           unary->getOpcode() == clang::UO_Minus ||
           unary->getOpcode() == clang::UO_Not;
  }
  return llvm::isa<clang::BinaryOperator, clang::ConditionalOperator,
                   clang::CastExpr>(parent);
}

// Whether `parent` reaches the bytes the value `at` points to: `*at`,
// `at[i]` or `i[at]`, or `at->f` when a cast or arithmetic made `at`
// (`->` on the value as loaded names a field, which FieldUnchanged checks
// by name, from any object). A member of a value is `->`: Clang takes `.` of
// a struct value through a MaterializeTemporaryExpr (SemaExprMember.cpp,
// ConvertBaseExprToGLValue), a kind that is not listed.
bool Dereferences(const Stmt *parent, bool carried) {
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(parent);
  return (unary != nullptr && unary->getOpcode() == clang::UO_Deref) ||
         llvm::isa<clang::ArraySubscriptExpr>(parent) ||
         (carried && llvm::isa<clang::MemberExpr>(parent));
}

// Whether the walk of ValueOnlyRead ends at `parent`, the parent of the
// value `at`, and its verdict there: a dereference (read when loaded), a
// member (read when by `->`, which a carried value Dereferences instead),
// or a harmless consumer; nothing when the walk goes on.
std::optional<bool> Ends(const Stmt *parent, const Stmt *at, bool carried,
                         ASTContext &context) {
  if (Dereferences(parent, carried)) {
    return IsLoad(ParentStmt(parent, context));
  }
  if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(parent)) {
    return member->isArrow();
  }
  if (ConsumesHarmlessly(parent, at)) {
    return true;
  }
  const auto *block = llvm::dyn_cast<clang::CompoundStmt>(parent);
  if (block != nullptr && ValueUnused(at, context)) {
    return true;  // a statement whose value is discarded
  }
  return std::nullopt;
}

// The node the value is carried on to by `parent` (CarriesValue), or the
// statement expression whose value it is as its last statement; null when
// it is carried nowhere the walk knows. Ends takes a value its block
// discards, but not one in parentheses (ValueUnused looks at the parent, the
// walk past parentheses), so any block may reach here: `if (c) { (p + 1); }`.
const Stmt *Carried(const Stmt *parent, ASTContext &context) {
  if (llvm::isa<clang::CompoundStmt>(parent)) {
    const Stmt *above = ParentStmt(parent, context);
    return llvm::isa_and_nonnull<clang::StmtExpr>(above) ? above : nullptr;
  }
  return CarriesValue(parent) ? parent : nullptr;
}

// Whether the value `value`, loaded or decayed from a path's lvalue, never
// reaches a store, an increment or an address-of of the bytes it points to
// in this function (O9). It is followed up through what carries it
// (CarriesValue) and must end in a harmless consumer (ConsumesHarmlessly,
// a `->` on the value as loaded, or a dereference that is only loaded);
// any other parent is not a read: the default is the escape.
bool ValueOnlyRead(const Expr *value, ASTContext &context) {
  bool carried = false;
  const Stmt *at = value;
  for (;;) {
    clang::DynTypedNode node = Parent(at, context);
    if (node.get<VarDecl>() != nullptr) {
      return true;  // an initialiser: a copy
    }
    const Stmt *parent = node.get<Stmt>();
    if (parent == nullptr) {
      return false;
    }
    if (std::optional<bool> verdict = Ends(parent, at, carried, context)) {
      return *verdict;
    }
    at = Carried(parent, context);
    if (at == nullptr) {
      return false;
    }
    carried = true;
  }
}

// Whether `parent` takes an lvalue's address to give it to a call whose
// parameter points to const (fuse_lookup_init's `const struct qstr *`): a
// promise not to store through it, and what a callee does with what a string
// is reached by is not checked (design, the inherent list, 9).
bool GivenAsConst(const Stmt *parent, ASTContext &context) {
  const auto *address = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  if (address == nullptr || address->getOpcode() != clang::UO_AddrOf) {
    return false;
  }
  const Stmt *user = ParentStmt(address, context);
  clang::QualType given = address->getType();
  if (const auto *cast =
          llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(user)) {
    given = cast->getType();
    user = ParentStmt(cast, context);
  }
  const auto *call = llvm::dyn_cast_or_null<clang::CallExpr>(user);
  return call != nullptr && call->getDirectCallee() != nullptr &&
         given->isPointerType() && given->getPointeeType().isConstQualified();
}

// Whether the lvalue `x` is only read: the base of a member, given to a call as
// const, or loaded or decayed to a pointer whose value is only read
// (ValueOnlyRead).
bool OnlyRead(const Expr *x, ASTContext &context) {
  const Stmt *parent = ParentStmt(x, context);
  if (llvm::isa_and_nonnull<clang::MemberExpr>(parent) ||
      GivenAsConst(parent, context)) {
    return true;  // a member's one child is its base
  }
  const auto *cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);
  clang::CastKind kind =
      cast == nullptr ? clang::CK_Dependent : cast->getCastKind();
  if (kind != clang::CK_LValueToRValue &&
      kind != clang::CK_ArrayToPointerDecay) {
    return false;
  }
  return ValueOnlyRead(cast, context);
}

// The fields whose stores may change `field`: itself and, when it is a
// member of a union (directly, or through anonymous records), every field
// held by value anywhere in that union, which overlays it.
absl::flat_hash_set<const clang::FieldDecl *> Overlay(
    const clang::FieldDecl *field) {
  absl::flat_hash_set<const clang::FieldDecl *> fields = {field};
  std::vector<const clang::RecordDecl *> work;
  for (const clang::RecordDecl *record = field->getParent();;
       record = llvm::cast<clang::RecordDecl>(record->getParent())) {
    if (record->isUnion()) {
      work.push_back(record);
    }
    if (!record->isAnonymousStructOrUnion()) {
      break;
    }
  }
  // By value only, so the walk ends: a record cannot hold itself.
  while (!work.empty()) {
    const clang::RecordDecl *record = work.back();
    work.pop_back();
    for (const clang::FieldDecl *member : record->fields()) {
      fields.insert(member);
      const clang::Type *type = member->getType()->getBaseElementTypeUnsafe();
      // A member held by value has a complete type (C11 6.7.2.1p3), so its
      // record is a definition, whose fields are listed.
      if (const clang::RecordDecl *held = type->getAsRecordDecl()) {
        work.push_back(held->getDefinitionOrSelf());
      }
    }
  }
  return fields;
}

// Whether `field` holds one value in all of `f` as far as `f` itself goes:
// every member expression of the census that names it, or a field that
// overlays it in a union (Overlay), from any object, is only read
// (OnlyRead) (O9, O10).
bool Engine::FieldUnchanged(const clang::FieldDecl *field,
                            const FunctionDecl *f) {
  absl::flat_hash_set<const clang::FieldDecl *> overlay = Overlay(field);
  ASTContext &context = f->getASTContext();
  return absl::c_all_of(FactsOf(f).nodes.stmts, [&](const Stmt *s) {
    const auto *member = llvm::dyn_cast<clang::MemberExpr>(s);
    const auto *named =
        member == nullptr
            ? nullptr
            : llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
    return named == nullptr || !overlay.contains(named) ||
           OnlyRead(member, context);
  });
}

std::optional<Path> Engine::PathOf(const Expr *e, const FunctionDecl *f,
                                   const clang::FieldDecl *last) {
  std::vector<std::string> fields;
  std::vector<const clang::FieldDecl *> declared;
  if (last != nullptr) {
    if (!FieldUnchanged(last, f)) {
      return std::nullopt;
    }
    fields.push_back(last->getName().str());
    declared.push_back(last);
  }
  const Expr *at = e->IgnoreParenImpCasts();
  while (const auto *member = llvm::dyn_cast<clang::MemberExpr>(at)) {
    // In C a member expression names a field (C++'s static members and
    // methods are other declarations).
    const auto *field = llvm::cast<clang::FieldDecl>(member->getMemberDecl());
    if (!FieldUnchanged(field, f)) {
      return std::nullopt;
    }
    declared.push_back(field);
    if (!field->isAnonymousStructOrUnion()) {
      fields.insert(fields.begin(), field->getName().str());
    }
    at = member->getBase()->IgnoreParenImpCasts();
  }
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(at);
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  if (var == nullptr || !Invariant(var, f) ||
      !absl::c_all_of(RefsTo(var, f), [&](const clang::DeclRefExpr *use) {
        return OnlyRead(use, f->getASTContext());
      })) {
    return std::nullopt;
  }
  fields.insert(fields.begin(), var->getName().str());
  return Path{.var = var,
              .text = absl::StrJoin(fields, "."),
              .fields = std::move(declared)};
}

// Whether every value of an integer `from_bits` wide, signed or not, is a
// value of one `to_bits` wide: a conversion between them keeps the value.
// A signed one has a bit less for the value and holds negative values, which
// only a signed one does: it keeps the value when it has the sign it needs
// and as many bits for the value. Of widths alone, as a width may be more
// than any type here holds the bounds of (__int128, _BitInt).
bool Preserves(unsigned from_bits, bool from_signed, unsigned to_bits,
               bool to_signed) {
  auto value_bits = [](unsigned bits, bool is_signed) {
    return bits - static_cast<unsigned>(is_signed);
  };
  return (to_signed || !from_signed) &&
         value_bits(from_bits, from_signed) <= value_bits(to_bits, to_signed);
}

bool IsSigned(clang::QualType type) {
  return type->isSignedIntegerOrEnumerationType();
}

// `cond` as a guard literal a consumer may prune on (design: "Guards"): a
// field of struct fuse_conn reached by a path whose variable and fields the
// function never changes (PathOf), alone, negated by `!`, or compared with
// an integer constant in a type that holds every value of the field,
// printed against the field's declaration (`fuse_conn.minor < 9`); any
// other condition is `opaque`, with no text to match.
std::string Engine::Literal(const Expr *cond, const FunctionDecl *f) {
  ASTContext &context = f->getASTContext();
  const Expr *e = cond->IgnoreParenImpCasts();
  const auto *negation = llvm::dyn_cast<clang::UnaryOperator>(e);
  bool negated = negation != nullptr && negation->getOpcode() == clang::UO_LNot;
  e = negated ? negation->getSubExpr()->IgnoreParenImpCasts() : e;
  const auto *compare = llvm::dyn_cast<clang::BinaryOperator>(e);
  compare = compare != nullptr && compare->isComparisonOp() ? compare : nullptr;
  e = compare != nullptr ? compare->getLHS()->IgnoreParenImpCasts() : e;
  const auto *member = llvm::dyn_cast<clang::MemberExpr>(e);
  const auto *field =
      member == nullptr
          ? nullptr
          : llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
  if (field == nullptr || OuterRecord(field) != "fuse_conn" ||
      !PathOf(member, f)) {
    return "opaque";
  }
  std::string atom = absl::StrCat("fuse_conn.", field->getName().str());
  if (compare != nullptr) {
    // The comparison is of the field's value only when its operand type
    // holds every value of the field: a signed field compared as unsigned
    // is not (a negative value compares as a large one). A constant bound
    // makes that type an integer's.
    std::optional<int64_t> bound = Int(compare->getRHS(), context);
    clang::QualType operand = compare->getLHS()->getType();
    if (!bound ||
        !Preserves(FieldBits(field, context), IsSigned(field->getType()),
                   context.getIntWidth(operand), IsSigned(operand))) {
      return "opaque";
    }
    absl::StrAppend(&atom, " ", compare->getOpcodeStr().str(), " ", *bound);
  }
  return negated ? Negated(atom) : atom;
}

// The index of the parameter `e` names; -1 for anything else. `e` is stored
// by an element of the function's CFG, so the parameter is the function's:
// another's, a prototype's, is in scope only in the prototype (C11 6.2.1p4),
// which the CFG does not hold (CFG.cpp, VisitDeclSubExpr).
int ParamIndex(const Expr *e) {
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(e->IgnoreParenImpCasts());
  const auto *param = ref == nullptr
                          ? nullptr
                          : llvm::dyn_cast<clang::ParmVarDecl>(ref->getDecl());
  if (param == nullptr) {
    return -1;
  }
  return static_cast<int>(param->getFunctionScopeIndex());
}

// `e` past the members a reference to an anonymous struct or union adds.
const Expr *Named(const Expr *e) {
  const Expr *at = e->IgnoreParenImpCasts();
  for (;;) {
    const auto *member = llvm::dyn_cast<clang::MemberExpr>(at);
    const auto *field =
        member == nullptr
            ? nullptr
            : llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
    if (field == nullptr || !field->isAnonymousStructOrUnion()) {
      return at;
    }
    at = member->getBase()->IgnoreParenImpCasts();
  }
}

// The `name` of the qstr whose `len` is `len`, the string the length
// counts. The record is the field's, as the base may be the qstr or a
// pointer to it.
const clang::FieldDecl *QstrName(const clang::FieldDecl *len) {
  const clang::FieldDecl *name = nullptr;
  for (const clang::FieldDecl *candidate : OuterRecordDecl(len)->fields()) {
    name = candidate->getName() == "name" ? candidate : name;
  }
  return name;
}

// `strlen(x) + 1`, or `q.len + 1` of a struct qstr q: the size of a C
// string (D8); or `q.len`, the string without its terminator (O14). The string
// must be a path from a variable the function
// never changes, which the same element's value must be (Refusal): x, or
// q's `name`; a form whose string is not such a path is Top.
std::optional<Value> Engine::StringSize(const Expr *e, const FunctionDecl *f) {
  ASTContext &context = f->getASTContext();
  const auto *add = llvm::dyn_cast<clang::BinaryOperator>(e);
  bool whole = add != nullptr && add->getOpcode() == clang::BO_Add &&
               Int(add->getRHS(), context) == 1;
  const Expr *len = whole ? add->getLHS()->IgnoreParenImpCasts() : e;
  const auto *call = llvm::dyn_cast<clang::CallExpr>(len);
  const auto *member = llvm::dyn_cast<clang::MemberExpr>(len);
  const auto *field =
      member == nullptr
          ? nullptr
          : llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
  bool qstr = field != nullptr && field->getName() == "len" &&
              OuterRecord(field) == "qstr";
  const Expr *string = nullptr;
  const clang::FieldDecl *name = nullptr;
  if (qstr) {
    string = Named(member->getBase());
    name = QstrName(field);
  } else if (whole && call != nullptr && call->getDirectCallee() != nullptr &&
             Symbol(call->getDirectCallee()) == "strlen" &&
             call->getNumArgs() == 1) {
    string = call->getArg(0);
  } else {
    return std::nullopt;
  }
  // The length counts the string only while it is the qstr's: a store to
  // `len`, or to `hash_len` that overlays it (Overlay), from any qstr, may
  // make it another's.
  if (qstr && !FieldUnchanged(field, f)) {
    return Top(absl::StrCat("`", Text(e, context),
                            "`: the function stores the qstr's `len`, or a "
                            "field that overlays it"));
  }
  std::optional<Path> path = PathOf(string, f, name);
  if (!path) {
    return Top(absl::StrCat("`", Text(e, context), "`: the string `",
                            Text(string, context),
                            "` is not a variable the function never changes"));
  }
  if (qstr) {
    path->fields.push_back(field);
  }
  return Value{.kind = whole ? Value::kStrlen1 : Value::kChars,
               .text = Text(string, context),
               .param = ParamIndex(string),
               .var = path->var,
               .path = std::move(path->text),
               .fields = std::move(path->fields)};
}

// The local struct whose address `e` is; null for anything else.
const VarDecl *AddressedStruct(const Expr *e) {
  const auto *address =
      llvm::dyn_cast<clang::UnaryOperator>(e->IgnoreParenImpCasts());
  if (address == nullptr || address->getOpcode() != clang::UO_AddrOf) {
    return nullptr;
  }
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(address->getSubExpr()->IgnoreParens());
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  return var != nullptr && var->hasLocalStorage() &&
                 var->getType()->isStructureType()
             ? var
             : nullptr;
}

// What an in_args element's value is stored from: a path from a variable
// the function never changes, the string a strlen+1 size may name (D8), the
// address of a local struct (O11), or a literal that starts with a NUL (O14).
Value Engine::StringOf(const Expr *e, const FunctionDecl *f) {
  std::string text = Text(e, f->getASTContext());
  if (const VarDecl *local = AddressedStruct(e)) {
    return {.kind = Value::kAddress, .text = text, .var = local};
  }
  const auto *literal =
      llvm::dyn_cast<clang::StringLiteral>(e->IgnoreParenImpCasts());
  if (literal != nullptr && literal->getCharByteWidth() == 1 &&
      (literal->getLength() == 0 || literal->getCodeUnit(0) == 0)) {
    return {.kind = Value::kNul, .text = text};
  }
  std::optional<Path> path = PathOf(e, f);
  if (!path) {
    return Top(absl::StrCat("`", text,
                            "` is not a path from a variable the function "
                            "never changes"));
  }
  return {.kind = Value::kEq,
          .text = text,
          .var = path->var,
          .path = std::move(path->text),
          .fields = std::move(path->fields)};
}

// The integer variable `e` loads, when the function never changes it.
const VarDecl *Engine::UnchangedInteger(const Expr *e, const FunctionDecl *f) {
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(e->IgnoreParenImpCasts());
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  return var != nullptr && var->getType()->isIntegerType() && Invariant(var, f)
             ? var
             : nullptr;
}

Value Engine::Classify(const Expr *e, const FunctionDecl *f) {
  ASTContext &context = f->getASTContext();
  std::string text = Text(e, context);
  if (std::optional<int64_t> n = Int(e, context)) {
    return Const(*n, text);
  }
  const Expr *bare = e->IgnoreParenImpCasts();
  if (std::optional<Value> string = StringSize(bare, f)) {
    return *string;
  }
  if (const VarDecl *var = UnchangedInteger(bare, f)) {
    return {.kind = Value::kEq,
            .text = text,
            .param = ParamIndex(bare),
            .var = var};
  }
  return Top(absl::StrCat("`", text,
                          "` is not a constant, strlen+1 or a variable the "
                          "function never changes"));
}

// The values `e` may have, each with the conditions it has under: a
// conditional operator is one value per arm.
std::vector<std::pair<Value, Guards>> Engine::Arms(const Expr *e,
                                                   const FunctionDecl *f) {
  std::vector<std::pair<Value, Guards>> out;
  std::vector<std::pair<const Expr *, Guards>> work = {{e, {}}};
  while (!work.empty()) {
    auto [next, guards] = std::move(work.back());
    work.pop_back();
    const auto *cond =
        llvm::dyn_cast<clang::ConditionalOperator>(next->IgnoreParenImpCasts());
    if (cond == nullptr) {
      out.emplace_back(Classify(next, f), std::move(guards));
      continue;
    }
    std::string literal = Literal(cond->getCond(), f);
    Guards yes = guards;
    yes.insert(literal);
    guards.insert(Negated(literal));
    work.emplace_back(cond->getTrueExpr(), std::move(yes));
    work.emplace_back(cond->getFalseExpr(), std::move(guards));
  }
  return out;
}

// Whether `n` has at most `value_bits` bits, and no sign.
bool FitsBits(int64_t n, unsigned value_bits) {
  return n >= 0 && (value_bits >= std::numeric_limits<int64_t>::digits ||
                    n >> value_bits == 0);
}

// Whether the integer variable `holder`, given `v`, holds what a size or an
// opcode then takes from it as from `v` itself (O14): a number of its type, a
// variable each of whose values is one, or a string's size when it has all the
// bits of one, an `unsigned`.
bool Keeps(const VarDecl *holder, const Value &v) {
  const ASTContext &context = holder->getASTContext();
  unsigned bits = context.getIntWidth(holder->getType());
  bool is_signed = IsSigned(holder->getType());
  Origin origin = kValueForms[v.kind].origin;
  if (origin == Origin::kNumber) {
    // The negative ones of a signed type mirror the others: -n - 1.
    int64_t n = is_signed && v.number < 0 ? ~v.number : v.number;
    return FitsBits(n, bits - static_cast<unsigned>(is_signed));
  }
  if (origin == Origin::kString) {
    return bits >= context.getIntWidth(context.UnsignedIntTy);
  }
  return origin == Origin::kVariable &&
         Preserves(v.var->getASTContext().getIntWidth(v.var->getType()),
                   IsSigned(v.var->getType()), bits, is_signed);
}

// The values `e` may have, each with the conditions it has under: those of its
// arms, and in the place of a local that never changes those its initialiser
// gives it, when the local keeps each (O14).
std::vector<std::pair<Value, Guards>> Engine::Alternatives(
    const Expr *e, const FunctionDecl *f) {
  std::vector<std::pair<Value, Guards>> out;
  for (auto &[value, guards] : Arms(e, f)) {
    std::vector<std::pair<Value, Guards>> given;
    if (value.kind == Value::kEq && value.param < 0) {
      given = Arms(value.var->getInit(), f);
    }
    bool known = !given.empty() && absl::c_all_of(given, [&](const auto &arm) {
      return arm.first.kind != Value::kEq && Keeps(value.var, arm.first);
    });
    if (!known) {
      out.emplace_back(std::move(value), std::move(guards));
      continue;
    }
    for (auto &[arm, conditions] : given) {
      if (kValueForms[arm.kind].origin == Origin::kString) {
        arm.bits = f->getASTContext().getIntWidth(value.var->getType());
      }
      conditions.insert(guards.begin(), guards.end());
      out.emplace_back(std::move(arm), std::move(conditions));
    }
  }
  return out;
}

// `action` unless the CFG does not hold its statement, so that no transfer
// would apply it (step 2), it is in an operand C does not evaluate (step
// 3), or another reference already acts there. The plan of a refused
// function is not run, whose CFG may not have been read.
Action Checked(Action action, const clang::DeclRefExpr *ref, const Stmt *key,
               const Facts &facts, const Plan &plan, ASTContext &context) {
  if (action.kind == Action::kEscape || !facts.refused.empty()) {
    return action;
  }
  std::string text = Text(key, context);
  if (!facts.elements.contains(key)) {
    return Escape(
        absl::StrCat("`", text, "` is not an element of Clang's CFG"));
  }
  if (facts.nodes.unevaluated.contains(ref)) {
    return Escape(
        absl::StrCat("`", text, "` is in an operand that is not evaluated"));
  }
  if (plan.Find(key) != nullptr) {
    return Escape(absl::StrCat("`", text, "` uses the object twice"));
  }
  return action;
}

// Whether the operands of `s` are evaluated in an order the compiler takes: a
// call's arguments, an operator's operands, the elements of an initialiser
// (C11 6.5p3, 6.5.2.2p10, 6.7.9p23) and the operands of assembly. C orders
// those of a comma, a logical operator and a conditional, and the statements
// of any other statement.
bool IsUnordered(const Stmt *s) {
  const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(s);
  if (binary != nullptr &&
      (binary->isLogicalOp() || binary->getOpcode() == clang::BO_Comma)) {
    return false;
  }
  return llvm::isa<Expr, clang::GCCAsmStmt>(s) &&
         !llvm::isa<clang::AbstractConditionalOperator>(s);
}

// Whether `parent` evaluates `child` as one of its operands. Clang's map gives
// an initialiser list for the parent of what either of its forms holds, so a
// designated element, or one in a list with no braces, is a child twice; the
// semantic form holds what is evaluated.
bool Evaluates(const clang::DynTypedNode &parent,
               const clang::DynTypedNode &child) {
  const auto *list = parent.get<clang::InitListExpr>();
  if (list == nullptr) {
    return true;
  }
  const clang::InitListExpr *semantic = list->getSemanticForm();
  return absl::c_linear_search((semantic == nullptr ? list : semantic)->inits(),
                               child.get<Expr>());
}

// The expressions with two operands that each act on the object, in an order
// C leaves open (IsUnordered): Clang's CFG has one order of them, and the
// kernel may be built with another. `keys` are the statements that act. One
// within another is in order: its value is needed first, or it is a store in
// the other's operand, which C lets no program make of the same field (C11
// 6.5p2).
std::vector<const Stmt *> Unsequenced(const std::vector<const Stmt *> &keys,
                                      ASTContext &context) {
  std::vector<const Stmt *> found;
  // The operands of each node that act on the object, or hold what does.
  absl::flat_hash_map<const void *, absl::flat_hash_set<const void *>> under;
  std::vector<clang::DynTypedNode> work;
  work.reserve(keys.size());
  for (const Stmt *key : keys) {
    work.push_back(clang::DynTypedNode::create(*key));
  }
  while (!work.empty()) {
    clang::DynTypedNode node = work.back();
    work.pop_back();
    for (const clang::DynTypedNode &parent : context.getParents(node)) {
      auto &operands = under[parent.getMemoizationData()];
      // An operand seen before was followed up from there.
      if (!Evaluates(parent, node) ||
          !operands.insert(node.getMemoizationData()).second) {
        continue;
      }
      const auto *s = parent.get<Stmt>();
      if (s != nullptr && operands.size() == 2 && IsUnordered(s)) {
        found.push_back(s);
      }
      work.push_back(parent);
    }
  }
  return found;
}

// The plan of `subject` (a root, or a parameter that points to a struct
// fuse_args) in `f`: every reference to it is classified, and one the
// analysis does not recognise is an escape (O1, O2). A refused function's
// references are classified too, for the rows of its sends.
Plan Engine::BuildPlan(const FunctionDecl *f, const VarDecl *subject) {
  const Facts &facts = FactsOf(f);
  Plan plan = {.refused = facts.refused};
  std::vector<const Stmt *> keys;
  for (const clang::DeclRefExpr *ref : RefsTo(subject, f)) {
    const Stmt *key = ref;
    Action action = UseOf(ref, f, key);
    if (action.kind == Action::kRead) {
      plan.loads_values = plan.loads_values || action.group == kInValues;
      continue;
    }
    action =
        Checked(std::move(action), ref, key, facts, plan, f->getASTContext());
    plan.actions.emplace_back(key, std::move(action));
    keys.push_back(key);
  }
  if (!plan.Escapes().empty()) {
    return plan;  // refused whatever the order
  }
  for (auto &[key, action] : plan.actions) {
    if (action.index_slot >= 0) {
      // An index is loaded before or after what else the statement does.
      absl::flat_hash_set<const Stmt *> below;
      Below(below).TraverseStmt(key);
      bool alone = absl::c_none_of(keys, [&](const Stmt *other) {
        return other != key && below.contains(other);
      });
      action.index_slot = alone ? action.index_slot : -1;
    }
  }
  for (const Stmt *s : Unsequenced(keys, f->getASTContext())) {
    plan.actions.emplace_back(
        s, Escape(absl::StrCat("`", Text(s, f->getASTContext()),
                               "` acts on the object twice with no sequence "
                               "point between")));
  }
  return plan;
}

// The calls of `plan`, of `f`, whose callee has no summary, or one that is not
// derived, or that leads back to `f`, made escapes; the callees are summarised
// first (O2). A value of a shape names a variable, not the run of the function
// it is of, so a function twice on one chain of calls would have its two runs'
// values mixed up (Returned). With each call that leads back to its own
// function refused, whatever the parameter, the functions of a chain that is
// run are all different, the root's included (O13).
void Engine::Resolve(Plan &plan, const FunctionDecl *f) const {
  for (auto &[key, action] : plan.actions) {
    if (action.kind != Action::kCall) {
      continue;
    }
    std::string name = action.callee->getName().str();
    auto it = summaries_.find(Key(Definition(action.callee), action.param));
    std::string why;
    if (it == summaries_.end()) {
      why = absl::StrCat(name, " calls itself with the object");
    } else if (!it->second.ok) {
      why = it->second.why;
    } else if (it->second.reaches.contains(f)) {
      why = absl::StrCat("the calls it makes lead back to ",
                         std::string_view(f->getName()),
                         ", whose two runs the analysis does not tell apart");
    } else {
      continue;
    }
    action = Escape(absl::StrCat("`", Text(action.call, f->getASTContext()),
                                 "` passes it to ", name, ": ", why));
  }
}

// Whether `action`, resolved, sends the object.
bool Engine::Sends(const Action &action) const {
  if (action.kind == Action::kSend) {
    return true;
  }
  return action.kind == Action::kCall &&
         summaries_.find(Key(Definition(action.callee), action.param))
             ->second.sends;
}

// What the reference `ref` does, and in `key` the statement that does it.
Action Engine::UseOf(const clang::DeclRefExpr *ref, const FunctionDecl *f,
                     const Stmt *&key) {
  if (ref->getType()->isPointerType()) {
    return PointerUse(ref, f, key);
  }
  return ObjectUse(ref, f, key);
}

Action Engine::PointerUse(const clang::DeclRefExpr *ref, const FunctionDecl *f,
                          const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const Stmt *load = ParentStmt(ref, context);
  if (!IsLoad(load)) {
    return Escape(absl::StrCat("the pointer `", Text(ref, context),
                               "` is changed or its address taken"));
  }
  // A member whose base is the pointer's value is `->` (`.` takes a record).
  const auto *me =
      llvm::dyn_cast_or_null<clang::MemberExpr>(ParentStmt(load, context));
  if (me != nullptr) {
    return FieldUse(me, f, key);
  }
  return AddressUse(llvm::cast<Expr>(load), f, key);
}

Action Engine::ObjectUse(const clang::DeclRefExpr *ref, const FunctionDecl *f,
                         const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const Stmt *parent = ParentStmt(ref, context);
  if (const auto *me = llvm::dyn_cast_or_null<clang::MemberExpr>(parent)) {
    return FieldUse(me, f, key);
  }
  const auto *address = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  if (address != nullptr && address->getOpcode() == clang::UO_AddrOf) {
    return AddressUse(address, f, key);
  }
  if (IsLoad(parent)) {
    return Read(kInValues);  // a copy of the whole object out of it
  }
  if (const clang::BinaryOperator *assign = Assignment(parent)) {
    key = assign;
    return {.kind = Action::kClobber,
            .why = absl::StrCat("the whole object is stored by `",
                                Text(assign, context), "`")};
  }
  return Escape(absl::StrCat("`",
                             Text(parent != nullptr ? parent : ref, context),
                             "` uses the object"));
}

// `e` is the object's address: a call's argument, the store into a request
// (the send), or anything else (an escape).
Action Engine::AddressUse(const Expr *e, const FunctionDecl *f,
                          const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const Stmt *parent = ParentStmt(e, context);
  if (const auto *call = llvm::dyn_cast_or_null<clang::CallExpr>(parent)) {
    key = call;
    return CallUse(call, e, f);
  }
  if (const clang::BinaryOperator *assign = SendStore(parent, context)) {
    key = assign;
    return {.kind = Action::kSend};
  }
  return Escape(absl::StrCat("`", Text(parent != nullptr ? parent : e, context),
                             "` takes its address"));
}

Action Engine::CallUse(const clang::CallExpr *call, const Expr *e,
                       const FunctionDecl *f) {
  std::string text = Text(call, f->getASTContext());
  const FunctionDecl *callee = call->getDirectCallee();
  if (callee == nullptr) {
    return Escape(absl::StrCat("`", text, "` passes it to an indirect call"));
  }
  auto index = static_cast<unsigned>(std::distance(
      call->arg_begin(),
      std::find_if(call->arg_begin(), call->arg_end(),
                   [&](const Expr *arg) { return arg->IgnoreParens() == e; })));
  // `e`, a `struct fuse_args *`, is the argument itself, with no conversion
  // to a parameter of another type between: it is past the parameters
  // (variadic, or no prototype), or the callee is a builtin that converts no
  // argument (SemaChecking.cpp, BuiltinLaunder).
  if (index >= callee->getNumParams() ||
      !IsArgsPointer(callee->getParamDecl(index)->getType())) {
    return Escape(absl::StrCat("`", text, "` passes it to ",
                               callee->getName().str(),
                               " as other than a struct fuse_args *"));
  }
  bool stage = options_.stages.contains(callee->getName().str());
  return {.kind = stage ? Action::kStage : Action::kCall,
          .call = call,
          .callee = callee,
          .param = static_cast<int>(index)};
}

// The slot of the object `array` is a field of that `index` loads; -1 when it
// is anything else. Each names the object by its variable (ObjectUse,
// PointerUse).
int SlotLoaded(const Expr *index, const clang::MemberExpr *array) {
  auto object = [](const clang::MemberExpr *member) {
    return llvm::dyn_cast<clang::DeclRefExpr>(
        member->getBase()->IgnoreParenImpCasts());
  };
  const auto *member =
      llvm::dyn_cast<clang::MemberExpr>(index->IgnoreParenImpCasts());
  const clang::DeclRefExpr *base = member == nullptr ? nullptr : object(member);
  if (base == nullptr || base->getDecl() != object(array)->getDecl()) {
    return -1;
  }
  auto slot = static_cast<int>(std::distance(
      kSlotNames.begin(),
      absl::c_find(kSlotNames,
                   std::string_view(member->getMemberDecl()->getName()))));
  return slot < kInSize0 ? slot : -1;
}

// An access to a field of the object, `me`.
Action FieldUse(const clang::MemberExpr *me, const FunctionDecl *f,
                const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const auto *field = llvm::dyn_cast<clang::FieldDecl>(me->getMemberDecl());
  std::string name = me->getMemberDecl()->getName().str();
  const auto *named = absl::c_find(kSlotNames, name);
  if (std::distance(kSlotNames.begin(), named) < kInSize0) {
    return SlotUse(me,
                   static_cast<int>(std::distance(kSlotNames.begin(), named)),
                   -1, field, f, key);
  }
  if (absl::c_linear_search(kUntracked, name)) {
    return SlotUse(me, -1, -2, field, f, key);
  }
  if (name != "in_args" && name != "out_args") {
    return Escape(absl::StrCat("the field ", name, " is not known"));
  }
  int group = name == "in_args" ? 0 : 1;
  const auto *decay =
      llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(ParentStmt(me, context));
  const auto *element = llvm::dyn_cast_or_null<clang::ArraySubscriptExpr>(
      ParentStmt(decay, context));
  const clang::ConstantArrayType *bound =
      context.getAsConstantArrayType(me->getType());
  // The one implicit cast of an array is its decay to a pointer (it is never
  // loaded: C11 6.3.2.1p3), and a subscript that is the decay's parent has it
  // for its base: getBase is the pointer operand, `a[i]` or `i[a]` alike, and
  // an index is an integer.
  if (element == nullptr || bound == nullptr ||
      bound->getZExtSize() > static_cast<uint64_t>(GroupSize(group))) {
    return Escape(absl::StrCat("`", Text(me, context),
                               "` is used other than by an index"));
  }
  std::optional<int64_t> index = Int(element->getIdx(), context);
  if (index &&
      (*index < 0 || static_cast<uint64_t>(*index) >= bound->getZExtSize())) {
    return Escape(
        absl::StrCat("`", Text(element, context), "` is outside the array"));
  }
  int slot = index ? GroupBase(group) + static_cast<int>(*index) : -1;
  Action action = ElementUse(element, slot, group, f, key);
  if (!index) {
    action.index_slot = SlotLoaded(element->getIdx(), me);
    action.elements = static_cast<int64_t>(bound->getZExtSize());
  }
  return action;
}

// A use of `element`, in_args[i] or out_args[i].
Action ElementUse(const clang::ArraySubscriptExpr *element, int slot, int group,
                  const FunctionDecl *f, const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const Stmt *parent = ParentStmt(element, context);
  if (const auto *part = llvm::dyn_cast_or_null<clang::MemberExpr>(parent)) {
    const auto *field = llvm::dyn_cast<clang::FieldDecl>(part->getMemberDecl());
    std::string name = part->getMemberDecl()->getName().str();
    if (name == "size") {
      return SlotUse(part, slot, group, field, f, key);
    }
    if (name != "value") {
      return Escape(
          absl::StrCat("the field ", name, " of an element is not known"));
    }
    if (group == 0) {  // in_args[i].value
      return SlotUse(part, slot < 0 ? -1 : slot - kInSize0 + kInValue0,
                     kInValues, field, f, key);
    }
    return SlotUse(part, -1, -2, field, f, key);  // out_args[i].value
  }
  if (IsLoad(parent)) {
    return Read(group == 0 ? kInValues : group);
  }
  if (const clang::BinaryOperator *assign = Assignment(parent)) {
    key = assign;
    return {.kind = Action::kClobber,
            .slot = slot,
            .group = group,
            .rhs = assign->getRHS(),
            .why = absl::StrCat("a whole element is copied by `",
                                Text(assign, context), "`")};
  }
  return Escape(
      absl::StrCat("`", Text(parent != nullptr ? parent : element, context),
                   "` takes the address of an element"));
}

// The bits of `field` its values are made of: its width, or its type's, not
// the storage's (a _Bool holds one bit in a byte).
unsigned FieldBits(const clang::FieldDecl *field, const ASTContext &context) {
  return field->isBitField() ? field->getBitWidthValue()
                             : context.getIntWidth(field->getType());
}

Action::Op OpOf(clang::BinaryOperatorKind kind) {
  switch (kind) {
    case clang::BO_Assign:
      return Action::kAssign;
    case clang::BO_AddAssign:
      return Action::kAdd;
    case clang::BO_SubAssign:
      return Action::kSub;
    default:
      return Action::kOtherOp;
  }
}

// A read of, or a store to, the slot `leaf` names; group -2 is a field that
// is not tracked, which may be read or stored but not have its address taken.
Action SlotUse(const Expr *leaf, int slot, int group,
               const clang::FieldDecl *field, const FunctionDecl *f,
               const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const Stmt *parent = ParentStmt(leaf, context);
  if (IsLoad(parent)) {
    return Read(group);
  }
  Action action = {.kind = Action::kStore,
                   .slot = slot,
                   .group = group,
                   .bits = FieldBits(field, context),
                   .field_signed = IsSigned(field->getType())};
  const auto *unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  if (const clang::BinaryOperator *binary = Assignment(parent)) {
    key = binary;
    action.rhs = binary->getRHS();
    action.op = OpOf(binary->getOpcode());
  } else if (unary != nullptr && unary->isIncrementDecrementOp()) {
    key = unary;
    action.op = unary->isIncrementOp() ? Action::kInc : Action::kDec;
  } else {
    return Escape(absl::StrCat("`",
                               Text(parent != nullptr ? parent : leaf, context),
                               "` takes the address of a field"));
  }
  return group == -2 ? Read() : action;
}

// `v` as the field `action` stores stores it, or Top when it cannot hold
// it. An unchanged variable in a size is the size only when the field
// holds every value of its type (the only slots an Eq is derived in); else it
// wraps, and the size is known only by another field that holds the same.
Value Fit(const Action &action, const Value &v, int slot) {
  unsigned bits = action.bits;
  Origin origin = kValueForms[v.kind].origin;
  if (origin == Origin::kString && slot < kInSize0) {
    return Top(absl::StrCat("a string length is stored in ", kSlotNames[slot]));
  }
  if (origin == Origin::kString && v.bits != 0 && v.bits < bits) {
    return Top(absl::StrCat("the size of `", v.text,
                            "` was kept in a variable narrower than ",
                            kSlotNames[slot]));
  }
  if (origin == Origin::kVariable && slot < kInValue0) {
    clang::QualType type = v.var->getType();
    Value stored = v;
    bool wraps = slot >= kInSize0 &&
                 !Preserves(v.var->getASTContext().getIntWidth(type),
                            IsSigned(type), bits, action.field_signed);
    stored.kind = wraps ? Value::kWraps : Value::kEq;
    stored.bits = bits;
    stored.is_signed = action.field_signed;
    return stored;
  }
  if (origin != Origin::kNumber) {
    return v;
  }
  // A signed field has a bit for the sign: `int : 1` holds 0 and -1.
  if (!FitsBits(v.number, bits - static_cast<unsigned>(action.field_signed))) {
    return Top(absl::StrCat("the value ", v.number, " does not fit ",
                            kSlotNames[slot]));
  }
  return v;
}

// The slots a store or a clobber hits; a whole in_args element's clobber
// hits its value too.
std::vector<int> SlotsOf(const Action &action) {
  std::vector<int> slots = {action.slot};
  if (action.slot < 0) {
    int base = action.group < 0 ? 0 : GroupBase(action.group);
    int count = action.group < 0 ? kTracked : GroupSize(action.group);
    slots.clear();
    for (int i = base; i < base + count; ++i) {
      slots.push_back(i);
    }
  }
  if (action.kind == Action::kClobber && action.group == 0) {
    std::vector<int> values;
    values.reserve(slots.size());
    for (int size : slots) {
      values.push_back(size - kInSize0 + kInValue0);
    }
    slots.insert(slots.end(), values.begin(), values.end());
  }
  return slots;
}

// The value a store of `value` leaves in `slot`.
Value Stored(const Action &action, const Fields &fields, const Value &value,
             int slot, const std::string &text) {
  if (IsConst(fields[kStage], 1)) {
    return Top(absl::StrCat("stored after the post-funnel stage ",
                            fields[kStage].text));
  }
  if (action.slot < 0) {
    return Top(absl::StrCat(
        "`", text, "` stores at an index the analysis cannot evaluate"));
  }
  if (action.op == Action::kAssign) {
    return Fit(action, value, slot);
  }
  // A compound store: `value` is the constant it adds, if any.
  if (value.kind != Value::kConst) {
    return Top(absl::StrCat("`", text, "` is not interpreted"));
  }
  if (fields[slot].kind != Value::kConst) {
    return Top(
        absl::StrCat("`", text, "` changes a value that is not a constant"));
  }
  return Fit(action, Const(fields[slot].number + value.number, text), slot);
}

// What a compound store by one operator adds: `sign` times one, or times its
// right operand; no sum when `sign` is 0.
struct Addend {
  int sign = 0;
  bool one = false;
};
// With no default, as FormOf.
consteval Addend AddendOf(Action::Op op) {
  switch (op) {
    case Action::kInc:
      return {.sign = 1, .one = true};
    case Action::kDec:
      return {.sign = -1, .one = true};
    case Action::kAdd:
      return {.sign = 1};
    case Action::kSub:
      return {.sign = -1};
    case Action::kAssign:
    case Action::kOtherOp:
      return {};
  }
}
consteval std::array<Addend, Action::kOps> Addends() {
  std::array<Addend, Action::kOps> addends;
  for (size_t op = 0; op < addends.size(); ++op) {
    addends[op] = AddendOf(static_cast<Action::Op>(op));
  }
  return addends;
}
constexpr std::array<Addend, Action::kOps> kAddends = Addends();

// What a compound store adds: ++ and -- one, += and -= their constant.
Value Delta(const Action &action, const ASTContext &context) {
  const Addend &addend = kAddends[action.op];
  if (addend.sign == 0) {
    return Top("");
  }
  std::optional<int64_t> n =
      addend.one ? std::optional<int64_t>(1) : Int(action.rhs, context);
  return n ? Const(addend.sign * *n, "") : Top("");
}

// `action` with the element it stores in, where its index is what another slot
// holds and that is a constant within the array (O13).
Action Located(Action action, const Fields &fields) {
  if (action.index_slot < 0) {
    return action;
  }
  const Value &index = fields[action.index_slot];
  if (index.kind == Value::kConst && index.number < action.elements) {
    action.slot = GroupBase(action.group) + static_cast<int>(index.number);
  }
  return action;
}

// The value of `rhs` when it is `x++` or `x--` of a slot whose value is known:
// what the slot held before. The operand is an element of the CFG before the
// store that takes its value, so the slot holds the changed one by then.
std::optional<Value> Before(const Expr *rhs, const Plan &plan,
                            const Fields &fields, const ASTContext &context) {
  const auto *unary =
      llvm::dyn_cast<clang::UnaryOperator>(rhs->IgnoreParenImpCasts());
  if (unary == nullptr || !unary->isPostfix()) {
    return std::nullopt;
  }
  const Action *changed = plan.Find(unary);
  if (changed == nullptr || changed->slot < 0 ||
      fields[changed->slot].kind != Value::kConst) {
    return std::nullopt;
  }
  int64_t added = unary->isIncrementOp() ? 1 : -1;
  return Const(fields[changed->slot].number - added, Text(rhs, context));
}

Shapes Engine::ApplyStore(const Action &action, const Stmt *s,
                          const FunctionDecl *f, const Plan &plan,
                          const Shapes &state) {
  std::string text = Text(s, f->getASTContext());
  std::vector<std::pair<Value, Guards>> alternatives = {
      {Delta(action, f->getASTContext()), {}}};
  bool plain = action.op == Action::kAssign && action.group != kInValues;
  if (action.op == Action::kAssign && !plain) {
    alternatives = {{StringOf(action.rhs, f), {}}};
  } else if (plain) {
    alternatives = Alternatives(action.rhs, f);
  }
  return MapShapes(state, [&](const Fields &fields) {
    Action at = Located(action, fields);
    std::optional<Value> before =
        plain ? Before(action.rhs, plan, fields, f->getASTContext())
              : std::nullopt;
    std::vector<Outcome> outcomes;
    for (const auto &[value, literals] : alternatives) {
      Fields next = fields;
      for (int slot : SlotsOf(at)) {
        next[slot] = Stored(at, fields, before ? *before : value, slot, text);
      }
      outcomes.emplace_back(std::move(next), literals);
    }
    return outcomes;
  });
}

// What a whole element or object copied over `slot` leaves in it: the size of
// one element is a copied one (O13), unless the post-funnel stage has run.
Value Clobbered(const Action &action, const Fields &fields, int slot,
                const ASTContext &context) {
  bool size = action.slot >= 0 && action.group == 0 && slot < kInValue0;
  if (!size || IsConst(fields[kStage], 1)) {
    return Top(action.why);
  }
  return {.kind = Value::kCopied,
          .text = action.why,
          .path = Text(action.rhs, context)};
}

// `v`, a value of the variables of `callee`, where it is not known.
Value OwnValue(const Value &v, const FunctionDecl *callee) {
  return Top(absl::StrCat("the summary of ",
                          std::string_view(callee->getName()), " gives `",
                          v.text, "`, a value of its own"));
}

// The slots of `fields`, sizes, flags and opcode, that hold the integer
// parameter `index` of `callee`.
std::vector<int> SlotsOfParameter(const Fields &fields,
                                  const FunctionDecl *callee, unsigned index) {
  std::vector<int> slots;
  for (int slot = 0; slot < kInValue0; ++slot) {
    const Value &v = fields[slot];
    if (v.var == callee->getParamDecl(index) &&
        (v.kind == Value::kEq || v.kind == Value::kWraps)) {
      slots.push_back(slot);
    }
  }
  return slots;
}

// What `slot` holds when `old`, the parameter `index` of `callee`, is given
// `value`: converted to the parameter and then to the field. A string's size
// has the width of the narrowest variable it was kept in, the parameter among
// them, which Fit sets against the field's.
Value NumberGiven(const Value &old, Value value, int slot,
                  const FunctionDecl *callee, unsigned index) {
  const VarDecl *param = callee->getParamDecl(index);
  if (!Keeps(param, value)) {
    return OwnValue(old, callee);
  }
  if (kValueForms[value.kind].origin == Origin::kString) {
    unsigned width = param->getASTContext().getIntWidth(param->getType());
    value.bits = value.bits == 0 ? width : std::min(value.bits, width);
  }
  return Fit({.bits = old.bits, .field_signed = old.is_signed}, value, slot);
}

// `fields`, a shape `callee` gives, with each size, flag and opcode that is an
// integer parameter of it replaced by what the call `call` in `f` gives for
// it, all the slots of one parameter by the same value: a shape for each value
// the arguments may have (O14).
std::vector<Outcome> Engine::WithNumbers(const Fields &fields,
                                         const FunctionDecl *callee,
                                         const clang::CallExpr *call,
                                         const FunctionDecl *f) {
  std::vector<Outcome> outcomes = {{fields, {}}};
  for (unsigned index = 0; index < callee->getNumParams(); ++index) {
    std::vector<int> slots = SlotsOfParameter(fields, callee, index);
    if (slots.empty()) {
      continue;
    }
    // A definition in another unit may have more parameters than the call has
    // arguments.
    std::vector<std::pair<Value, Guards>> given = {{Top(""), {}}};
    if (index < call->getNumArgs()) {
      given = Alternatives(call->getArg(index), f);
    }
    std::vector<Outcome> next;
    for (const Outcome &so_far : outcomes) {
      for (const auto &[value, conditions] : given) {
        Outcome outcome = so_far;
        outcome.second.insert(conditions.begin(), conditions.end());
        for (int slot : slots) {
          outcome.first[slot] =
              NumberGiven(fields[slot], value, slot, callee, index);
        }
        next.push_back(std::move(outcome));
      }
    }
    outcomes = std::move(next);
  }
  return outcomes;
}

// An argument a callee reads a string by: what it is a path to, `object`, and
// whether it is that one's address.
struct StringArgument {
  const Expr *object = nullptr;  // null when a string cannot be reached so
  bool addressed = false;
};

// The argument of `call` for `param`, whose string the callee reaches by
// `fields` from it, a path's text or empty. The callee reads fields of the
// record its parameter points to; another's, which a conversion on the way
// made of it, are other bytes. And the address of a string's own variable is no
// string.
StringArgument ArgumentFor(const clang::CallExpr *call,
                           const clang::ParmVarDecl *param,
                           std::string_view fields) {
  const Expr *arg =
      call->getArg(param->getFunctionScopeIndex())->IgnoreParenImpCasts();
  const auto *address = llvm::dyn_cast<clang::UnaryOperator>(arg);
  bool addressed =
      address != nullptr && address->getOpcode() == clang::UO_AddrOf;
  bool same = fields.empty() ? !addressed
                             : arg->getType()->isPointerType() &&
                                   ASTContext::hasSameUnqualifiedType(
                                       arg->getType()->getPointeeType(),
                                       param->getType()->getPointeeType());
  if (!same) {
    return {};
  }
  return {.object = addressed ? address->getSubExpr()->IgnoreParens() : arg,
          .addressed = addressed};
}

// `text`, a callee's of a string it reaches from `param`, with what the caller
// writes for the parameter in its place; `path` where it does not begin with
// the parameter's name.
std::string TextGiven(std::string_view text, const clang::ParmVarDecl *param,
                      const StringArgument &arg, const std::string &path,
                      const ASTContext &context) {
  if (!absl::ConsumePrefix(&text, std::string_view(param->getName()))) {
    return path;
  }
  bool dot = arg.addressed && absl::ConsumePrefix(&text, "->");
  return absl::StrCat(Text(arg.object, context), dot ? "." : "", text);
}

// `v`, a string or an element's value by a path from a variable of `callee`,
// in its caller `f`: when the variable is a parameter whose argument in `call`
// is a path from an unchanged variable of `f`, or the address of what one
// leads to, the path goes on from there, if `f` leaves the fields the callee
// read unchanged too (O14). Anything else is the callee's own.
Value Engine::StringGiven(const Value &v, const FunctionDecl *callee,
                          const clang::CallExpr *call, const FunctionDecl *f) {
  const auto *param = llvm::dyn_cast<clang::ParmVarDecl>(v.var);
  if (param == nullptr || v.path.empty() ||
      param->getFunctionScopeIndex() >= call->getNumArgs() ||
      &callee->getASTContext() != &f->getASTContext()) {
    return OwnValue(v, callee);
  }
  std::string_view fields = v.path;
  fields.remove_prefix(param->getName().size());
  StringArgument arg = ArgumentFor(call, param, fields);
  std::optional<Path> path =
      arg.object == nullptr ? std::nullopt : PathOf(arg.object, f);
  if (!path || !absl::c_all_of(v.fields, [&](const clang::FieldDecl *field) {
        return FieldUnchanged(field, f);
      })) {
    return OwnValue(v, callee);
  }
  Value given = v;
  given.var = path->var;
  given.param = ParamIndex(arg.object);
  given.path = absl::StrCat(path->text, fields);
  given.text = TextGiven(v.text, param, arg, given.path, f->getASTContext());
  given.fields.insert(given.fields.end(), path->fields.begin(),
                      path->fields.end());
  return given;
}

// `shapes`, a callee's at its exit or at a send, after the call `call` of it
// in `f`, whose shape had `guards`: a value of the callee's parameters is the
// arguments', and one of its other variables is not the caller's.
Shapes Engine::Returned(const Shapes &shapes, const Guards &guards,
                        const FunctionDecl *callee, const clang::CallExpr *call,
                        const FunctionDecl *f) {
  return MapShapes(shapes, [&](const Fields &fields) {
    std::vector<Outcome> outcomes = WithNumbers(fields, callee, call, f);
    for (auto &[next, conditions] : outcomes) {
      for (Value &v : next) {
        if (v.var != nullptr && v.var->getDeclContext() == callee) {
          v = StringGiven(v, callee, call, f);
        }
      }
      conditions.insert(guards.begin(), guards.end());
    }
    return outcomes;
  });
}

// A call whose callee's effect is derived (Resolve made every other one an
// escape, and an escaped plan is not run): what its body gives when run from
// each shape of `state` by itself (O13). One that has not been run yet is
// asked for and gives nothing: the run this call is in is then made again
// (Evaluate). In a funnel member named as waiting for the reply
// (SliceOptions::synchronous), the callee's sends are marked as its: the
// request is finished when `f` returns (O7).
void Engine::ApplyCall(const Action &action, const Stmt *s,
                       const FunctionDecl *f, Shapes &state,
                       FlowResult &result) {
  const FunctionDecl *body = Definition(action.callee);
  Shapes sends;
  Shapes exit;
  for (const auto &[fields, guards] : state) {
    CalleeRun wanted(Key(body, action.param), fields);
    auto it = runs_.find(wanted);
    if (it == runs_.end()) {
      missing_.push_back(std::move(wanted));
      continue;
    }
    const FlowResult &flow = it->second;
    Merge(exit, Returned(flow.exit, guards, body, action.call, f));
    for (const SendSite &send : flow.sends) {
      Merge(sends, Returned(send.shapes, guards, body, action.call, f));
    }
  }
  if (options_.synchronous.contains(f->getName().str())) {
    sends = EachShape(sends, [&](const Fields &fields) {
      Fields next = fields;
      next[kSync] = Const(1, f->getName().str());
      return next;
    });
  }
  result.AddSend(s, action.callee->getName().str(), sends);
  state = std::move(exit);
}

// Whether Apply has an arm for `kind` other than its last, which makes the
// action's slots Top. With no default, so a new kind does not compile
// (-Wswitch) until it is placed here and in Apply, whose own arms are an if
// chain: a switch there would have arms no run takes, as a plan holds no
// read (BuildPlan) and one with an escape is not run (Plan::Escapes).
consteval bool HasArm(Action::Kind kind) {
  switch (kind) {
    case Action::kStage:
    case Action::kSend:
    case Action::kCall:
    case Action::kStore:
      return true;
    case Action::kClobber:
    case Action::kRead:
    case Action::kEscape:
      return false;
  }
}
static_assert(HasArm(Action::kStore) && !HasArm(Action::kClobber));

// The action of a plan that is run. The last arm refuses: a kind that came
// to it unplanned would make its slots Top, never act as a store.
void Engine::Apply(const Action &action, const Stmt *s, const FunctionDecl *f,
                   const Plan &plan, Shapes &state, FlowResult &result) {
  if (action.kind == Action::kStage) {
    state = EachShape(state, [&](const Fields &fields) {
      Fields next = fields;
      next[kStage] = Const(1, action.callee->getName().str());
      return next;
    });
  } else if (action.kind == Action::kSend) {
    result.AddSend(s, "-", state);
    // After the send the request holds the object, and the kernel may
    // change any field before this function stores it again (O7).
    state = EachShape(state, [&](const Fields &fields) {
      Fields next = AllTop(fields,
                           "a send hands the object to the request, "
                           "which may change it");
      next[kStage] = Const(0, "");
      return next;
    });
  } else if (action.kind == Action::kCall) {
    ApplyCall(action, s, f, state, result);
  } else if (action.kind == Action::kStore) {
    state = ApplyStore(action, s, f, plan, state);
  } else {
    state = EachShape(state, [&](const Fields &fields) {
      Action at = Located(action, fields);
      Fields next = fields;
      for (int slot : SlotsOf(at)) {
        next[slot] = Clobbered(at, fields, slot, f->getASTContext());
      }
      return next;
    });
  }
}

// The summaries of the functions on `stack` and of every callee their
// objects are passed to, computed callees first with an explicit stack; a
// cycle makes the calls in it unsummarisable (a callee whose summary is
// missing when it is resolved).
void Engine::Summarise(std::vector<Key> stack) {
  absl::btree_set<Key> entered;
  auto push_callees = [&](const Plan &of) {
    for (const auto &[key, action] : of.actions) {
      if (action.callee == nullptr) {
        continue;
      }
      Key callee(Definition(action.callee), action.param);
      if (!summaries_.contains(callee) && !entered.contains(callee)) {
        stack.push_back(callee);
      }
    }
  };
  while (!stack.empty()) {
    Key key = stack.back();
    const FunctionDecl *f = key.first;
    if (summaries_.contains(key)) {
      stack.pop_back();
    } else if (f->doesThisDeclarationHaveABody() &&
               entered.insert(key).second) {
      push_callees(
          BuildPlan(f, f->getParamDecl(static_cast<unsigned>(key.second))));
    } else {
      summaries_[key] = Compute(f, key.second);
      stack.pop_back();
    }
  }
}

Summary Engine::Compute(const FunctionDecl *body, int param) {
  if (!body->doesThisDeclarationHaveABody()) {
    return {.why = absl::StrCat(body->getName().str(),
                                " has no body in the units given")};
  }
  const VarDecl *subject = body->getParamDecl(static_cast<unsigned>(param));
  Plan plan = BuildPlan(body, subject);
  Resolve(plan, body);
  if (std::vector<std::string> escapes = plan.Escapes(); !escapes.empty()) {
    return {.why = absl::StrJoin(escapes, "; ")};
  }
  bool sends = absl::c_any_of(
      plan.actions, [&](const auto &keyed) { return Sends(keyed.second); });
  bool loads_values = LoadsValues(plan);
  absl::flat_hash_set<const FunctionDecl *> reaches = {body};
  for (const auto &[key, action] : plan.actions) {
    if (action.kind == Action::kCall) {
      // Every callee's summary is there and derived, or the plan has an escape.
      const Summary &callee =
          summaries_.find(Key(Definition(action.callee), action.param))->second;
      reaches.insert(callee.reaches.begin(), callee.reaches.end());
    }
  }
  return {.ok = true,
          .plan = std::move(plan),
          .sends = sends,
          .loads_values = loads_values,
          .reaches = std::move(reaches)};
}

// The literal each edge out of `block` adds to the guards: the condition of
// an if or a loop on its first edge, its negation on the second; none for
// other terminators.
std::vector<std::pair<const clang::CFGBlock *, std::string>> Engine::Edges(
    const clang::CFGBlock &block, const FunctionDecl *f) {
  const Stmt *terminator = block.getTerminatorStmt();
  const Expr *condition = nullptr;
  if (const auto *s = llvm::dyn_cast_or_null<clang::IfStmt>(terminator)) {
    condition = s->getCond();
  } else if (const auto *s =
                 llvm::dyn_cast_or_null<clang::WhileStmt>(terminator)) {
    condition = s->getCond();
  } else if (const auto *s =
                 llvm::dyn_cast_or_null<clang::ForStmt>(terminator)) {
    condition = s->getCond();
  } else if (const auto *s =
                 llvm::dyn_cast_or_null<clang::DoStmt>(terminator)) {
    condition = s->getCond();
  }
  std::string literal = condition == nullptr ? "" : Literal(condition, f);
  std::vector<std::pair<const clang::CFGBlock *, std::string>> edges;
  size_t edge = 0;
  // A conditional terminator's first edge is its true branch, every other
  // its false one (CFG.h, CFGBlock: "if | Then Block; Else Block"; a loop's
  // condition block likewise has the body first, CFGBuilder's
  // VisitWhileStmt, VisitForStmt and VisitDoStmt).
  for (const clang::CFGBlock::AdjacentBlock &succ : block.succs()) {
    std::string taken;
    if (condition != nullptr) {
      taken = edge == 0 ? literal : Negated(literal);
    }
    for (const clang::CFGBlock *target : Targets(succ)) {
      edges.emplace_back(target, taken);
    }
    ++edge;
  }
  return edges;
}

Shapes Labelled(const Shapes &state, const std::string &literal) {
  if (literal.empty()) {
    return state;
  }
  return MapShapes(state, [&](const Fields &fields) {
    return std::vector<Outcome>{{fields, {literal}}};
  });
}

// The state the declaration of the root `subject` gives it. The work holds
// no null: the loop runs only with an initialiser, and a semantic list has
// every element set (SemaInit.cpp, FillInEmptyInitializations fills a
// struct's fields, and InitListExpr::setArrayFiller an array's holes).
Fields InitialFields(const VarDecl *subject, const ASTContext &context) {
  const Expr *init = subject->getInit();
  std::vector<const Expr *> work = {init};
  bool zero = init != nullptr;
  while (zero && !work.empty()) {
    const Expr *e = work.back();
    work.pop_back();
    if (const auto *list = llvm::dyn_cast<clang::InitListExpr>(e)) {
      work.insert(work.end(), list->inits().begin(), list->inits().end());
      if (list->getArrayFiller() != nullptr) {
        work.push_back(list->getArrayFiller());
      }
    } else if (!llvm::isa<clang::ImplicitValueInitExpr>(e)) {
      zero = Int(e, context) == 0;
    }
  }
  // `= {}` or any initialiser that is all zero, as FUSE_ARGS's (fuse_i.h).
  if (zero) {
    return Filled(Const(0, "{}"));
  }
  Fields fields = Filled(Top(
      init == nullptr ? std::string("the object has no initialiser")
                      : absl::StrCat("the initialiser `", Text(init, context),
                                     "` is not all zero")));
  fields[kStage] = Const(0, "");
  return fields;
}

void Engine::Transfer(const clang::CFGBlock &block, const FunctionDecl *f,
                      const VarDecl *subject, const Plan &plan, Shapes &state,
                      FlowResult &result) {
  for (const clang::CFGElement &element : block) {
    // An element of another kind refuses the function (AddElement), whose
    // plan is then not run. A declaration of several variables is one
    // synthetic DeclStmt per variable in the CFG (CFGBuilder::VisitDeclStmt).
    const Stmt *s = element.castAs<clang::CFGStmt>().getStmt();
    const auto *decl = llvm::dyn_cast<clang::DeclStmt>(s);
    if (decl != nullptr && *decl->decl_begin() == subject) {
      state = {{InitialFields(subject, f->getASTContext()), {}}};
    } else if (const Action *action = plan.Find(s)) {
      Apply(*action, s, f, plan, state, result);
    }
  }
}

// The shapes at each send and at the exit of `f`, for one object, from
// `initial` at its entry: a worklist over every block and every edge of the
// CFG to a fixpoint (O4).
FlowResult Engine::Run(const FunctionDecl *f, const VarDecl *subject,
                       const Plan &plan, const Shapes &initial) {
  FlowResult result;
  const clang::CFG &cfg = *FactsOf(f).cfg;
  absl::btree_map<unsigned, Shapes> in = {
      {cfg.getEntry().getBlockID(), initial}};
  std::vector<const clang::CFGBlock *> work = {&cfg.getEntry()};
  while (!work.empty()) {
    const clang::CFGBlock *block = work.back();
    work.pop_back();
    Shapes state = in.find(block->getBlockID())->second;
    Transfer(*block, f, subject, plan, state, result);
    for (const auto &[target, literal] : Edges(*block, f)) {
      auto [it, fresh] = in.try_emplace(target->getBlockID());
      if (Merge(it->second, Labelled(state, literal)) || fresh) {
        work.push_back(target);
      }
    }
  }
  if (auto it = in.find(cfg.getExit().getBlockID()); it != in.end()) {
    result.exit = it->second;
  }
  return result;
}

// What `address`, the address of a local struct, is taken for: the first
// argument of a memset whose value is discarded, a store of the whole struct;
// the value stored in an in_args element, no change of it; or an escape.
LocalUse AddressOfLocal(const clang::UnaryOperator *address, const Plan &plan,
                        ASTContext &context) {
  const Stmt *user = ParentStmt(address, context);
  while (llvm::isa_and_nonnull<clang::ImplicitCastExpr>(user)) {
    user = ParentStmt(user, context);
  }
  const auto *call = llvm::dyn_cast_or_null<clang::CallExpr>(user);
  if (call != nullptr && call->getBuiltinCallee() == clang::Builtin::BImemset &&
      call->getArg(0)->IgnoreParenImpCasts() == address &&
      ValueUnused(call, context)) {
    return {.kind = LocalUse::kStore, .key = call};
  }
  const Action *action = user == nullptr ? nullptr : plan.Find(user);
  bool stored = action != nullptr && action->kind == Action::kStore &&
                action->group == kInValues && ValueUnused(user, context);
  return {.kind = stored ? LocalUse::kLoad : LocalUse::kEscape};
}

// What the reference `ref` to a local struct does to it. `plan` is of the
// object its address may be stored in.
LocalUse Engine::UseOfLocal(const clang::DeclRefExpr *ref, const Plan &plan,
                            const FunctionDecl *f) {
  ASTContext &context = f->getASTContext();
  const clang::FieldDecl *field = nullptr;
  const Stmt *at = ref;
  const Stmt *parent = ParentStmt(at, context);
  // The field named, itself or a part of it: a member of its own, or of the
  // anonymous record that it is.
  while (const auto *member =
             llvm::dyn_cast_or_null<clang::MemberExpr>(parent)) {
    field = at == ref
                ? llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl())
                : nullptr;
    at = member;
    parent = ParentStmt(at, context);
  }
  if (IsLoad(parent)) {
    return {.kind = LocalUse::kLoad};
  }
  if (const clang::BinaryOperator *assign = Assignment(parent)) {
    // The value is the variable's in an integer field, converted to it.
    bool kept = assign->getOpcode() == clang::BO_Assign && field != nullptr &&
                field->getType()->isIntegerType();
    return {.kind = LocalUse::kStore,
            .key = assign,
            .store = {
                .field = field,
                .var = kept ? UnchangedInteger(assign->getRHS(), f) : nullptr}};
  }
  const auto *unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  if (unary != nullptr && unary->isIncrementDecrementOp()) {
    return {.kind = LocalUse::kStore, .key = unary, .store = {.field = field}};
  }
  if (unary != nullptr && at == ref) {
    // An lvalue's other unary operators take its address or are not listed.
    return AddressOfLocal(unary, plan, context);
  }
  return {};
}

// Every store to the struct `local` by the statement that makes it, or nothing
// when it has an alias but the one `plan`'s object holds, or a store that
// steps 2, 3 or 5 of the closure refuse in the object.
std::optional<FieldStores> Engine::StoresOf(const VarDecl *local,
                                            const Plan &plan,
                                            const FunctionDecl *f) {
  const Facts &facts = FactsOf(f);
  FieldStores stores;
  std::vector<const Stmt *> keys;
  keys.reserve(plan.actions.size());
  for (const auto &[key, action] : plan.actions) {
    keys.push_back(key);
  }
  for (const clang::DeclRefExpr *ref : RefsTo(local, f)) {
    LocalUse use = UseOfLocal(ref, plan, f);
    if (use.kind == LocalUse::kLoad) {
      continue;
    }
    if (use.kind == LocalUse::kEscape || !facts.elements.contains(use.key) ||
        facts.nodes.unevaluated.contains(ref)) {
      return std::nullopt;
    }
    stores.emplace(use.key, use.store);
    keys.push_back(use.key);
  }
  if (!Unsequenced(keys, f->getASTContext()).empty()) {
    return std::nullopt;
  }
  return stores;
}

// `held` after the element `s` of the CFG, which may declare `local` or store
// in it.
void ApplyFieldStore(const Stmt *s, const VarDecl *local,
                     const FieldStores &stores, Held &held) {
  const auto *decl = llvm::dyn_cast<clang::DeclStmt>(s);
  if (decl != nullptr && *decl->decl_begin() == local) {
    held.clear();
  }
  auto it = stores.find(s);
  if (it == stores.end()) {
    return;
  }
  const auto &[field, var] = it->second;
  if (field == nullptr) {
    held.clear();
    return;
  }
  held.erase(field);
  if (var != nullptr) {
    held.emplace(field, var);
  }
}

// Takes out of `into` what `from` does not hold; whether it took anything.
bool Intersect(Held &into, const Held &from) {
  size_t before = into.size();
  absl::erase_if(into, [&](const auto &entry) {
    auto it = from.find(entry.first);
    return it == from.end() || it->second != entry.second;
  });
  return into.size() != before;
}

// The fields of `local` that hold an unchanged variable's value whatever path
// led to `site`: a worklist over every edge, as Run's, whose states only
// shrink. The last visit of a block is with its last state.
Held Engine::HeldAt(const Stmt *site, const VarDecl *local,
                    const FieldStores &stores, const FunctionDecl *f) {
  Held at_site;
  const clang::CFGBlock &entry = FactsOf(f).cfg->getEntry();
  absl::btree_map<unsigned, Held> in = {{entry.getBlockID(), {}}};
  std::vector<const clang::CFGBlock *> work = {&entry};
  while (!work.empty()) {
    const clang::CFGBlock *block = work.back();
    work.pop_back();
    Held held = in.find(block->getBlockID())->second;
    for (const clang::CFGElement &element : *block) {
      const Stmt *s = element.castAs<clang::CFGStmt>().getStmt();
      if (s == site) {
        at_site = held;
      }
      ApplyFieldStore(s, local, stores, held);
    }
    for (const clang::CFGBlock *target : Successors(*block)) {
      auto [it, fresh] = in.try_emplace(target->getBlockID(), held);
      if (fresh || Intersect(it->second, held)) {
        work.push_back(target);
      }
    }
  }
  return at_site;
}

// Whether a value of in_args, the address of a local struct, may be loaded by
// the function of `plan` or one it hands the object to, a stage too; so may
// one whose effect is not derived.
bool Engine::LoadsValues(const Plan &plan) const {
  return plan.loads_values ||
         absl::c_any_of(plan.actions, [&](const auto &keyed) {
           const Action &action = keyed.second;
           if (action.callee == nullptr) {
             return false;
           }
           auto it =
               summaries_.find(Key(Definition(action.callee), action.param));
           return it == summaries_.end() || !it->second.ok ||
                  it->second.loads_values;
         });
}

// The first field of the struct `local` that holds what the size `v` does: the
// same variable's value converted to an integer of the same width and sign, in
// the struct's first `sent` bytes. Null when there is none.
const clang::FieldDecl *CountOf(const Value &v, const VarDecl *local,
                                const Held &held, int64_t sent) {
  const ASTContext &context = local->getASTContext();
  // A local's type is complete: the definition.
  for (const clang::FieldDecl *field :
       local->getType()->getAsRecordDecl()->getDefinitionOrSelf()->fields()) {
    auto it = held.find(field);
    if (it != held.end() && it->second == v.var &&
        FieldBits(field, context) == v.bits &&
        IsSigned(field->getType()) == v.is_signed &&
        context.getFieldOffset(field) + v.bits <=
            static_cast<uint64_t>(sent) * context.getCharWidth()) {
      return field;
    }
  }
  return nullptr;
}

// `fields`, a shape at `site`, with each size that a field of the first
// argument's struct holds too named by that field (O11).
Fields Engine::Counted(Fields fields, const Stmt *site, const Plan &plan,
                       const FunctionDecl *f) {
  const Value &first = fields[kInValue0];
  const Value &sent = fields[kInSize0];
  if (first.kind != Value::kAddress || sent.kind != Value::kConst ||
      fields[kInNumargs].number == 0 || LoadsValues(plan)) {
    return fields;
  }
  std::optional<FieldStores> stores = StoresOf(first.var, plan, f);
  if (!stores) {
    return fields;
  }
  Held held = HeldAt(site, first.var, *stores, f);
  for (int slot = kInSize1; slot < kInValue0; ++slot) {
    Value &v = fields[slot];
    if (v.kind != Value::kEq && v.kind != Value::kWraps) {
      continue;
    }
    if (const clang::FieldDecl *field =
            CountOf(v, first.var, held, sent.number)) {
      v = {.kind = Value::kCounted,
           .text = absl::StrCat("len == arg0.",
                                std::string_view(field->getParent()->getName()),
                                ".", std::string_view(field->getName()))};
    }
  }
  return fields;
}

// `fields` with each size of one byte whose element's value is a literal that
// starts with a NUL named as that NUL (O14).
Fields Terminated(Fields fields) {
  for (int i = 0; i < kInSizes; ++i) {
    if (IsConst(fields[kInSize0 + i], 1) &&
        fields[kInValue0 + i].kind == Value::kNul) {
      fields[kInSize0 + i] = fields[kInValue0 + i];
    }
  }
  return fields;
}

// The run of `f`, for one object, from `initial` at its entry, once every
// callee it reaches has been run from the shape it is called with: a run that
// asks for one is made again after it, with an explicit stack. It ends: no
// callee whose effect is derived calls itself with the object (Summarise), and
// each run asks for finitely many shapes (Run's own fixpoint).
FlowResult Engine::Evaluate(const FunctionDecl *f, const VarDecl *subject,
                            const Plan &plan, const Shapes &initial) {
  for (;;) {
    missing_.clear();
    FlowResult result = Run(f, subject, plan, initial);
    if (missing_.empty()) {
      return result;
    }
    std::vector<CalleeRun> stack = std::move(missing_);
    while (!stack.empty()) {
      CalleeRun next = stack.back();
      const auto &[key, fields] = next;
      const FunctionDecl *body = key.first;
      missing_.clear();
      FlowResult flow =
          Run(body, body->getParamDecl(static_cast<unsigned>(key.second)),
              summaries_.find(key)->second.plan, {{fields, {}}});
      if (missing_.empty()) {
        runs_.insert_or_assign(next, std::move(flow));
        stack.pop_back();
      } else {
        absl::c_move(missing_, std::back_inserter(stack));
      }
    }
  }
}

// The item of a value a row prints: of a copied size, what is copied.
std::string Item(const Value &v) {
  if (v.kind != Value::kConst) {
    return absl::StrCat(kValueForms[v.kind].head, "[",
                        v.kind == Value::kCopied ? v.path : v.text, "]");
  }
  if (v.text == absl::StrCat(v.number)) {
    return v.text;
  }
  return absl::StrCat(v.number, "[", v.text, "]");
}

// Why `v` in `slot` gives no row; nothing when it gives one.
std::optional<std::string> SlotRefusal(const Value &v, int slot) {
  if (v.kind == Value::kTop || v.kind == Value::kCopied) {
    return absl::StrCat(kSlotNames[slot], ": ", v.text);
  }
  if (v.kind == Value::kWraps) {
    return absl::StrCat(kSlotNames[slot], ": `", v.text, "` has values ",
                        kSlotNames[slot], " cannot hold");
  }
  if (v.kind == Value::kEq && v.param >= 0 && slot < kInSize0) {
    return absl::StrCat(kSlotNames[slot], ": `", v.text,
                        "` is a parameter: the values its callers give are "
                        "not derived");
  }
  if (slot >= kValueForms[v.kind].first_slot) {
    return std::nullopt;
  }
  return absl::StrCat(kSlotNames[slot], ": `", v.text, "` is not a constant");
}

// Why the size in `slot` gives no row for want of its string: a strlen+1
// size names a string only when the same element's value is stored from
// that string's path (D8); a reply's element has no value slot.
std::optional<std::string> StringRefusal(const Fields &fields, int slot) {
  const Value &v = fields[slot];
  if (v.kind != Value::kStrlen1 && v.kind != Value::kChars) {
    return std::nullopt;
  }
  bool request = slot < kInSize0 + kInSizes;
  const Value &value = fields[request ? slot - kInSize0 + kInValue0 : slot];
  if (request && value.kind == Value::kEq && value.var == v.var &&
      value.path == v.path) {
    return std::nullopt;
  }
  return absl::StrCat(
      kSlotNames[slot],
      v.kind == Value::kStrlen1 ? ": strlen+1 of `" : ": the length of `",
      v.text, "`, but its element's value is not that string");
}

// Whether the size in `slot` is one of the request's extension, copied whole,
// by what the shape itself says: a row may then say so and no more (O13).
bool IsExtension(const Fields &fields, int slot) {
  return fields[slot].kind == Value::kCopied && IsConst(fields[kIsExt], 1) &&
         IsConst(fields[kExtIdx], slot - kInSize0);
}

// Why the size in `slot`, of an element the request or its reply has, gives no
// row.
std::optional<std::string> SizeRefusal(const Fields &fields, int slot) {
  if (IsExtension(fields, slot)) {
    return std::nullopt;
  }
  std::optional<std::string> why = SlotRefusal(fields[slot], slot);
  return why ? why : StringRefusal(fields, slot);
}

// Why `fields` gives no row: the first slot, in slot order, that is not
// derived among those the request's shape reads.
std::optional<std::string> Refusal(const Fields &fields) {
  for (int slot = 0; slot < kInSize0; ++slot) {
    if (std::optional<std::string> why = SlotRefusal(fields[slot], slot)) {
      return why;
    }
  }
  for (int group = 0; group < 2; ++group) {
    int64_t count = fields[CountSlot(group)].number;
    if (count > GroupSize(group)) {
      return absl::StrCat(kSlotNames[CountSlot(group)], ": ", count,
                          " is more than the array holds");
    }
    for (int slot = GroupBase(group); slot < GroupBase(group) + count; ++slot) {
      if (std::optional<std::string> why = SizeRefusal(fields, slot)) {
        return why;
      }
    }
  }
  // A request that outlives the call holds the object after the function
  // goes on: its later stores, and its end, are the request's (O7).
  if (!IsConst(fields[kSync], 1)) {
    return "the request outlives the call: no funnel member that waits for "
           "the reply sends it";
  }
  return std::nullopt;
}

std::string Items(const Fields &fields, int group) {
  std::vector<std::string> items;
  auto count = static_cast<int>(fields[CountSlot(group)].number);
  items.reserve(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    items.push_back(Item(fields[GroupBase(group) + i]));
  }
  return items.empty() ? std::string("-") : absl::StrJoin(items, ";");
}

std::string RowOf(const Fields &fields, const Guards &guards,
                  std::string_view head, std::string_view via) {
  std::string op = fields[kOpcode].kind == Value::kConst
                       ? absl::StrCat(" | op=", Item(fields[kOpcode]))
                       : "";
  if (std::optional<std::string> why = Refusal(fields)) {
    return absl::StrCat(head, " not derived: ", *why, op);
  }
  std::vector<std::string> flags;
  flags.reserve(kFlagSlots.size());
  for (int slot : kFlagSlots) {
    flags.push_back(absl::StrCat(kSlotNames[slot], ":", fields[slot].number));
  }
  return absl::StrCat(
      head, " derived | via=", via, op, " | in=", Items(fields, 0),
      " | out=", Items(fields, 1), " | flags=", absl::StrJoin(flags, ","),
      " | compat=", IsConst(fields[kStage], 1) ? "adjusted" : "none",
      " | guard=", guards.empty() ? "-" : absl::StrJoin(guards, " && "));
}

// `where` with the number of `site` among the sends of its function.
std::string SiteHead(const std::string &where,
                     const std::vector<const Stmt *> &sites, const Stmt *s) {
  return absl::StrCat(where, "#",
                      std::distance(sites.begin(), absl::c_find(sites, s)) + 1);
}

void Engine::RowsOfRoot(const std::string &where, const FunctionDecl *f,
                        const VarDecl *var,
                        const std::vector<const Stmt *> &sites,
                        absl::btree_set<std::string> &rows) {
  Plan plan = BuildPlan(f, var);
  std::vector<Key> callees;
  for (const auto &[key, action] : plan.actions) {
    if (action.callee != nullptr) {
      callees.emplace_back(Definition(action.callee), action.param);
    }
  }
  Summarise(std::move(callees));
  Resolve(plan, f);
  if (std::vector<std::string> escapes = plan.Escapes(); !escapes.empty()) {
    for (const std::string &why : escapes) {
      rows.insert(absl::StrCat(where, " not derived: the object `",
                               var->getName().str(), "` escapes: ", why));
    }
    Fields top = Filled(Top(absl::StrCat("the object escapes: ", escapes[0])));
    for (const auto &[key, action] : plan.actions) {
      if (Sends(action)) {
        rows.insert(RowOf(top, {}, SiteHead(where, sites, key), "-"));
      }
    }
    return;
  }
  Value initial = llvm::isa<clang::ParmVarDecl>(var)
                      ? Top("the object is a parameter, whose fields its "
                            "caller gives")
                      : Top("the object is not initialised");
  FlowResult flow = Evaluate(f, var, plan, {{Filled(initial), {}}});
  for (const SendSite &send : flow.sends) {
    SendRows(SiteHead(where, sites, send.site), send, plan, f, rows);
  }
}

// The rows of the shapes of one send in `f`.
void Engine::SendRows(const std::string &head, const SendSite &send,
                      const Plan &plan, const FunctionDecl *f,
                      absl::btree_set<std::string> &rows) {
  for (const auto &[fields, guards] : send.shapes) {
    Fields named = Terminated(Counted(fields, send.site, plan, f));
    if (named[kOpcode].kind == Value::kEq && named[kOpcode].param >= 0) {
      ExpandedRows(head, send, named, guards, f, rows);
    } else {
      rows.insert(RowOf(named, guards, head, send.via));
    }
  }
}

// The sends of `f` in source order: the calls of a function whose summary
// sends, and the stores into a request's `args`; their place is the #N of
// the rows.
std::vector<const Stmt *> Engine::SendSites(const FunctionDecl *f) {
  std::vector<const Stmt *> sites;
  for (const Stmt *s : FactsOf(f).nodes.stmts) {
    const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
    const FunctionDecl *callee =
        call == nullptr ? nullptr : call->getDirectCallee();
    bool sends = RequestArgsStore(s) != nullptr;
    for (unsigned i = 0; callee != nullptr && i < callee->getNumParams() &&
                         i < call->getNumArgs();
         ++i) {
      sends = sends || (IsArgsPointer(callee->getParamDecl(i)->getType()) &&
                        SummaryFor(Key(Definition(callee), i)).sends);
    }
    if (sends) {
      sites.push_back(s);
    }
  }
  return sites;
}

constexpr std::string_view kNotFollowed =
    "which is not a local struct fuse_args or a parameter";

// Whether `type` holds a struct fuse_req by value, so that a copy of it
// copies a request's args.
bool HoldsRequest(clang::QualType type) { return MayHold(type, "fuse_req"); }

bool IsNull(const Expr *e, ASTContext &context) {
  return e->isNullPointerConstant(context, Expr::NPC_ValueDependentIsNotNull) !=
         Expr::NPCK_NotNull;
}

// Whether `init` is the semantic list of a struct fuse_req and sets its args
// to other than zero (a union's list is UnionUse's). A struct's semantic
// list holds one element per named field, in order, each set (an unset one
// is an ImplicitValueInitExpr): SemaInit.cpp, FillInEmptyInitializations
// resizes it to numStructUnionElements and fills every field but an unnamed
// bit-field.
bool ArgsInitialised(const clang::InitListExpr *init, ASTContext &context) {
  const clang::RecordDecl *record = init->getType()->getAsRecordDecl();
  if (!init->isSemanticForm() || record == nullptr || record->isUnion() ||
      record->getName() != "fuse_req") {
    return false;
  }
  unsigned index = 0;
  // An initialiser list's type is complete (C11 6.7.9p3): the definition.
  for (const clang::FieldDecl *field :
       record->getDefinitionOrSelf()->fields()) {
    if (field->isUnnamedBitField()) {
      continue;
    }
    const Expr *e = init->getInit(index++);
    if (field->getName() == "args" &&
        !llvm::isa<clang::ImplicitValueInitExpr>(e) && !IsNull(e, context)) {
      return true;
    }
  }
  return false;
}

// Why the cast `cast` may set a request's args unseen: it copies a whole
// struct fuse_req, or turns into an integer or a pointer to another type
// (memcpy's void *) the address of a request, or of what holds a pointer to
// one, whose bytes are then a pointer of another type; empty otherwise.
std::string RequestCast(const clang::CastExpr *cast,
                        const ASTContext &context) {
  std::string text = absl::StrCat("`", Text(cast, context), "`");
  if (cast->getCastKind() == clang::CK_LValueToRValue &&
      HoldsRequest(cast->getType())) {
    return absl::StrCat(text, " copies a whole struct fuse_req");
  }
  clang::QualType from = cast->getSubExpr()->getType();
  clang::QualType to = cast->getType();
  if (!from->isPointerType()) {
    return "";
  }
  bool other =
      cast->getCastKind() == clang::CK_PointerToIntegral ||
      (to->isPointerType() &&
       to->getPointeeType().getCanonicalType().getUnqualifiedType() !=
           from->getPointeeType().getCanonicalType().getUnqualifiedType());
  if (!other) {
    return "";
  }
  std::string_view what;
  if (HoldsRequest(from->getPointeeType())) {
    what = " converts a struct fuse_req's address to `";
  } else if (MayPointTo(from->getPointeeType(), "fuse_req")) {
    what = " converts the address of a pointer to a struct fuse_req to `";
  }
  return what.empty() ? "" : absl::StrCat(text, what, to.getAsString(), "`");
}

// Why the store `store` into a request's args is not a send the plan
// follows: it stores other than a subject or null, or its value is kept.
std::string StoreUse(const clang::BinaryOperator *store, const FunctionDecl *f,
                     ASTContext &context) {
  const Expr *rhs = store->getRHS();
  std::string sent = absl::StrCat("`", Text(store, context), "` sends `",
                                  Text(rhs, context), "`, ");
  if (IsNull(rhs, context) ||
      (IsSubject(rhs, f) && ValueUnused(store, context))) {
    return "";
  }
  return absl::StrCat(
      sent, IsSubject(rhs, f) ? "but its value is used" : kNotFollowed);
}

// What a union of type `type` is to a request, when a use of one member may
// write the args another member holds or points to; empty for any other type.
std::string_view RequestUnion(clang::QualType type) {
  if (!type->isUnionType()) {
    return "";
  }
  if (HoldsRequest(type)) {
    return "a union that holds a struct fuse_req";
  }
  return MayPointTo(type, "fuse_req")
             ? "a union that points to a struct fuse_req"
             : "";
}

// Why `s` may write the bytes of a request's args through a union: it is a
// member, any member, or an initialiser of a RequestUnion (F7); empty
// otherwise.
std::string UnionUse(const Stmt *s, const ASTContext &context) {
  std::string_view what;
  std::string_view use;
  if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(s)) {
    clang::QualType base = member->getBase()->getType();
    what = RequestUnion(member->isArrow() ? base->getPointeeType() : base);
    use = "` is a member of ";
  } else if (const auto *list = llvm::dyn_cast<clang::InitListExpr>(s)) {
    what = RequestUnion(list->getType());
    use = "` sets ";
  }
  return what.empty() ? "" : absl::StrCat("`", Text(s, context), use, what);
}

// The first argument of `call` that no parameter of its callee's prototype
// takes (a variadic function's, or any where there is no prototype) and that
// points to a request, or to a struct fuse_args that is no subject of `f`: no
// conversion names what the callee makes of it. A subject so passed is an
// escape (CallUse). Null when there is none.
const Expr *Unmatched(const clang::CallExpr *call, const FunctionDecl *f) {
  const auto *prototype = call->getCallee()
                              ->getType()
                              ->getPointeeType()
                              ->getAs<clang::FunctionProtoType>();
  unsigned parameters = prototype == nullptr ? 0 : prototype->getNumParams();
  for (unsigned i = parameters; i < call->getNumArgs(); ++i) {
    const Expr *arg = call->getArg(i);
    clang::QualType type = arg->getType();
    if ((type->isPointerType() && HoldsRequest(type->getPointeeType())) ||
        (IsArgsPointer(type) && !IsSubject(arg, f))) {
      return arg;
    }
  }
  return nullptr;
}

// Why `s` may set a request's args other than by a send the analysis
// follows; empty when it does not.
std::string RequestUse(const Stmt *s, const FunctionDecl *f,
                       ASTContext &context) {
  const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
  if (const Expr *arg = call == nullptr ? nullptr : Unmatched(call, f)) {
    return absl::StrCat("`", Text(call, context), "` passes `",
                        Text(arg, context), "` to no parameter of the callee");
  }
  if (IsAssemblyGiven(s, "fuse_req")) {
    return absl::StrCat("`", Text(s, context),
                        "` gives assembly a struct fuse_req");
  }
  if (const clang::BinaryOperator *store = RequestArgsStore(s)) {
    return StoreUse(store, f, context);
  }
  const auto *member = llvm::dyn_cast<clang::MemberExpr>(s);
  if (member != nullptr && IsRequestArgs(member)) {
    // The member is an lvalue: the store that is its parent stores into it
    // (Assignment), and is judged as a send above.
    const Stmt *parent = ParentStmt(member, context);
    if (IsLoad(parent) || RequestArgsStore(parent) != nullptr) {
      return "";
    }
    return absl::StrCat("`", Text(parent != nullptr ? parent : s, context),
                        "` uses a request's args by a form the analysis "
                        "does not recognise");
  }
  if (std::string why = UnionUse(s, context); !why.empty()) {
    return why;
  }
  const auto *list = llvm::dyn_cast<clang::InitListExpr>(s);
  if (list != nullptr && ArgsInitialised(list, context)) {
    return absl::StrCat("`", Text(list, context),
                        "` sets a request's args in an initialiser");
  }
  const auto *cast = llvm::dyn_cast<clang::CastExpr>(s);
  return cast == nullptr ? "" : RequestCast(cast, context);
}

// The funnel closure at its choke point, the field fuse_req::args (O3,
// D6): every use of it in `nodes` is a read, a send of a subject the plan
// follows, or a row; so is every initialiser that sets it, every copy of
// a whole struct fuse_req and every conversion of a request's address.
void RequestRows(const std::string &where, const FunctionDecl *f,
                 const Nodes &nodes, const std::vector<const Stmt *> &sites,
                 ASTContext &context, absl::btree_set<std::string> &rows) {
  for (const Stmt *s : nodes.stmts) {
    std::string why = RequestUse(s, f, context);
    if (!why.empty()) {
      rows.insert(absl::StrCat(
          RequestArgsStore(s) != nullptr ? SiteHead(where, sites, s) : where,
          " not derived: ", why));
    }
  }
}

// The funnel closure (O3): a send, or a call whose effect is not derived,
// of an object that is not a subject is a row, for the analysis cannot
// follow that object to it.
void Engine::ClosureRows(const std::string &where, const FunctionDecl *f,
                         const std::vector<const Stmt *> &sites,
                         absl::btree_set<std::string> &rows) {
  const Nodes &nodes = FactsOf(f).nodes;
  for (const Stmt *s : nodes.stmts) {
    if (const auto *call = llvm::dyn_cast<clang::CallExpr>(s)) {
      CallClosureRows(where, f, sites, call, rows);
    }
  }
  RequestRows(where, f, nodes, sites, f->getASTContext(), rows);
}

void Engine::CallClosureRows(const std::string &where, const FunctionDecl *f,
                             const std::vector<const Stmt *> &sites,
                             const clang::CallExpr *call,
                             absl::btree_set<std::string> &rows) {
  ASTContext &context = f->getASTContext();
  const FunctionDecl *callee = call->getDirectCallee();
  for (unsigned i = 0; callee != nullptr && i < callee->getNumParams() &&
                       i < call->getNumArgs();
       ++i) {
    if (!IsArgsPointer(callee->getParamDecl(i)->getType()) ||
        IsSubject(call->getArg(i), f)) {
      continue;
    }
    const Summary &summary = SummaryFor(Key(Definition(callee), i));
    std::string sent =
        absl::StrCat("`", Text(call, context), "` sends `",
                     Text(call->getArg(i), context), "`, ", kNotFollowed);
    if (!summary.ok) {
      rows.insert(absl::StrCat(where, " not derived: ", sent, ", to ",
                               callee->getName().str(),
                               ", whose effect is not derived: ", summary.why));
    } else if (summary.sends) {
      rows.insert(
          absl::StrCat(SiteHead(where, sites, call), " not derived: ", sent));
    }
  }
}

// Whether `ref`, to a function, is the callee of a call.
bool IsCallee(const clang::DeclRefExpr *ref, ASTContext &context) {
  const auto *call = llvm::dyn_cast_or_null<clang::CallExpr>(
      ParentStmt(ParentStmt(ref, context), context));
  return call != nullptr && call->getCallee()->IgnoreParenImpCasts() == ref;
}

// The functions `decl` calls other than by a call expression: those whose
// address it takes, and its variables' cleanup functions.
std::vector<const FunctionDecl *> CalledIndirectly(const clang::Decl *decl,
                                                   ASTContext &context) {
  Nodes nodes = NodesOf(decl);
  std::vector<const FunctionDecl *> taken = nodes.cleanups;
  for (const Stmt *s : nodes.stmts) {
    const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s);
    const auto *fn =
        ref == nullptr ? nullptr : llvm::dyn_cast<FunctionDecl>(ref->getDecl());
    if (fn != nullptr && !IsCallee(ref, context)) {
      taken.push_back(fn);
    }
  }
  return taken;
}

// Adds the uses of functions in `decl`: its calls, but those in operands that
// are not evaluated (O12), its other references to one, and the one it is an
// alias of.
void Engine::AddUses(const clang::Decl *decl, ASTContext &context) {
  for (const FunctionDecl *taken : CalledIndirectly(decl, context)) {
    uses_[Symbol(taken)].taken.push_back(taken);
  }
  if (const auto *alias = decl->getAttr<clang::AliasAttr>()) {
    uses_[alias->getAliasee().str()].aliased = true;
  }
  const auto *caller = llvm::dyn_cast<FunctionDecl>(decl);
  if (caller == nullptr || !caller->doesThisDeclarationHaveABody()) {
    return;
  }
  const Nodes &nodes = FactsOf(caller).nodes;
  for (const Stmt *s : nodes.stmts) {
    const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
    if (call != nullptr && call->getDirectCallee() != nullptr &&
        !nodes.inert.contains(call)) {
      uses_[Symbol(call->getDirectCallee())].calls.push_back(
          {.call = call, .caller = caller});
    }
  }
}

// The uses of the functions of the symbol of `f` in every unit, each
// function's calls in source order.
const Uses &Engine::UsesOf(const FunctionDecl *f) {
  if (uses_.empty()) {
    for (ASTContext *context : units_) {
      for (const clang::Decl *decl :
           context->getTranslationUnitDecl()->decls()) {
        AddUses(decl, *context);
      }
    }
  }
  return uses_[Symbol(f)];
}

// Whether `declared`, of the symbol of `f`, is `f`: its unit's definition, or,
// where that has none, any definition of the symbol, as a linker finds it.
bool Calls(const FunctionDecl *declared, const FunctionDecl *f) {
  return declared->getDefinition() == nullptr || declared->getDefinition() == f;
}

// The rows of one shape of a send in `f` whose op is a parameter of `f`: one
// for each call of `f` in any unit and each value it gives (O15).
void Engine::ExpandedRows(const std::string &head, const SendSite &send,
                          const Fields &fields, const Guards &guards,
                          const FunctionDecl *f,
                          absl::btree_set<std::string> &rows) {
  auto refuse = [&](std::string_view why) {
    rows.insert(absl::StrCat(head, " not derived: opcode: `",
                             fields[kOpcode].text, "` is a parameter, and ",
                             why));
  };
  const Uses &uses = UsesOf(f);
  if (absl::c_any_of(uses.taken, [&](const FunctionDecl *declared) {
        return Calls(declared, f);
      })) {
    refuse("the function's address is taken: it may be called with any");
    return;
  }
  if (uses.aliased) {
    refuse(
        "the function has another symbol by an alias: it may be called with "
        "any");
    return;
  }
  // How many calls of `f` each caller makes, so far.
  absl::flat_hash_map<const FunctionDecl *, int> made;
  for (const auto &[call, caller] : uses.calls) {
    if (!Calls(call->getDirectCallee(), f)) {
      continue;
    }
    std::string place = Where(caller, root_);
    std::string via =
        absl::StrCat(send.via, " | caller=", place, "#", ++made[caller]);
    if (FactsOf(caller).unlisted) {
      refuse(absl::StrCat("`", Text(call, caller->getASTContext()), "` in ",
                          place, " is in a function that is not analysed"));
      continue;
    }
    for (auto &[given, conditions] : WithNumbers(fields, f, call, caller)) {
      if (given[kOpcode].kind != Value::kConst) {
        refuse(absl::StrCat("`", Text(call, caller->getASTContext()), "` in ",
                            place, " gives no constant for it"));
        continue;
      }
      conditions.insert(guards.begin(), guards.end());
      rows.insert(RowOf(given, conditions, head, via));
    }
  }
  if (made.empty()) {
    refuse("no unit given calls the function");
  }
}

// A function that sends, or whose effect is not derived, and that is called
// other than by a call expression anywhere in the units, by a pointer or as
// a variable's cleanup function: a send so made is one no row follows (O3).
void Engine::AddressTakenRows(std::string_view kernel, std::string_view root,
                              absl::btree_set<std::string> &rows) {
  for (ASTContext *context : units_) {
    for (const clang::Decl *decl : context->getTranslationUnitDecl()->decls()) {
      for (const FunctionDecl *fn : CalledIndirectly(decl, *context)) {
        if (MaySend(fn)) {
          rows.insert(absl::StrCat(
              kernel, " ", Where(Definition(fn), root),
              " not derived: its address is taken, and it sends the object "
              "or its effect is not derived: a send through the pointer is "
              "not derived"));
        }
      }
    }
  }
}

// Whether `fn` sends an object it is given, or its effect on one is not
// derived.
bool Engine::MaySend(const FunctionDecl *fn) {
  for (unsigned i = 0; i < fn->getNumParams(); ++i) {
    if (!IsArgsPointer(fn->getParamDecl(i)->getType())) {
      continue;
    }
    const Summary &summary = SummaryFor(Key(Definition(fn), i));
    if (!summary.ok || summary.sends) {
      return true;
    }
  }
  return false;
}

constexpr std::string_view kDerivedRow = " derived | ";
constexpr std::string_view kRefusedRow = " not derived";

// The rows with every send site derived whole or not at all: when any row
// of a site (`KERNEL FILE:FUNC#N`, the head its rows share) is a refusal,
// each of its derived shapes becomes a refusal that keeps its text, so the
// derived rows of a site are all its shapes or none (the table's promise;
// a reader of the derived rows alone must not take a part for the whole).
std::vector<std::string> WholeSites(const absl::btree_set<std::string> &rows) {
  absl::flat_hash_set<std::string_view> refused;
  for (std::string_view row : rows) {
    size_t at = row.find(kRefusedRow);
    if (at != std::string_view::npos &&
        absl::StrContains(row.substr(0, at), '#')) {
      refused.insert(row.substr(0, at));
    }
  }
  absl::btree_set<std::string> whole;
  for (const std::string &row : rows) {
    std::string_view text = row;
    // A row that is no refusal is RowOf's `HEAD derived | ...`, so `at` is
    // its head's end.
    size_t at = text.find(kDerivedRow);
    if (!absl::StrContains(text, kRefusedRow) &&
        refused.contains(text.substr(0, at))) {
      whole.insert(absl::StrCat(text.substr(0, at),
                                " not derived: site not wholly derived | ",
                                text.substr(at + kDerivedRow.size())));
    } else {
      whole.insert(row);
    }
  }
  return {whole.begin(), whole.end()};
}

// The rows of `f`, which has a body. Every declaration of every unit is
// looked up, here and in RowsOfDeclaration (design, "Every kind is listed"),
// so the rules meet a kind they were not written for only in one that has the
// row that says so.
void Engine::RowsOfFunction(const std::string &where, const FunctionDecl *f,
                            absl::btree_set<std::string> &rows) {
  if (const std::optional<std::string> &why = FactsOf(f).unlisted) {
    rows.insert(absl::StrCat(
        where, " not derived: the function is not analysed: ", *why));
  }
  std::vector<const Stmt *> sites = SendSites(f);
  for (const VarDecl *var : Roots(f)) {
    RowsOfRoot(where, f, var, sites, rows);
  }
  ClosureRows(where, f, sites, rows);
}

// Whether `code`, assembly outside every function, is the entry EXPORT_SYMBOL
// writes (include/linux/export.h, ___EXPORT_SYMBOL at v6.12, v6.18 and v7.3):
// data in a section of its own, statement by statement, and nothing more.
bool ExportsASymbol(std::string_view code) {
  constexpr auto kStatements = std::to_array<std::string_view>(
      {R"(.section ".export_symbol","a")", "__export_symbol_", ".asciz ",
       ".asci", ".balign ", ".quad ", ".previous"});
  std::vector<std::string_view> statements =
      absl::StrSplit(code, absl::ByAnyChar(";\n"));
  return absl::c_equal(statements, kStatements,
                       [](std::string_view statement, std::string_view start) {
                         return absl::StartsWith(
                             absl::StripAsciiWhitespace(statement), start);
                       });
}

// The rows of `decl`, a declaration at file scope that runs no code. Assembly
// may define a function that sends, or give one of C's another symbol, so in
// fs/fuse's own files it is a row; that of the kernel's other headers is
// assumed to know nothing of fs/fuse.
void RowsOfDeclaration(const std::string &where, const clang::Decl *decl,
                       ASTContext &context,
                       absl::btree_set<std::string> &rows) {
  if (std::optional<std::string> why = UnlistedKind(decl, EngineKinds())) {
    rows.insert(
        absl::StrCat(where, " not derived: it is not analysed: ", *why));
  }
  if (const auto *var = llvm::dyn_cast<VarDecl>(decl)) {
    // A file-scope initialiser may set a request's args (D6).
    RequestRows(where, nullptr, NodesOf(var), {}, context, rows);
  }
  const auto *assembly = llvm::dyn_cast<clang::FileScopeAsmDecl>(decl);
  if (assembly != nullptr && absl::StrContains(where, " fs/fuse/") &&
      !ExportsASymbol(assembly->getAsmString())) {
    // By its first statement, a section's name in the kernel's macros: what
    // follows has the source's line and a counter in it.
    std::string code = assembly->getAsmString();
    std::vector<std::string_view> statements =
        absl::StrSplit(code, absl::ByAnyChar(";\n"));
    rows.insert(
        absl::StrCat(where,
                     " not derived: assembly outside every function, which may "
                     "send, starts `",
                     OneLine(statements[0]), "`"));
  }
}

std::vector<std::string> Engine::Rows(std::string_view kernel,
                                      std::string_view root) {
  root_ = root;
  absl::btree_set<std::string> rows;
  for (ASTContext *context : units_) {
    for (const clang::Decl *decl : context->getTranslationUnitDecl()->decls()) {
      const auto *f = llvm::dyn_cast<FunctionDecl>(decl);
      std::string where = absl::StrCat(kernel, " ", Where(decl, root));
      if (f != nullptr && f->doesThisDeclarationHaveABody()) {
        RowsOfFunction(where, f, rows);
      } else {
        RowsOfDeclaration(where, decl, *context, rows);
      }
    }
  }
  AddressTakenRows(kernel, root, rows);
  return WholeSites(rows);
}

}  // namespace

absl::StatusOr<std::vector<std::string>> KernelRows(
    std::string_view kernel, std::span<ASTContext *const> units,
    std::string_view root, const SliceOptions &options) {
  // The rules rest on C: a binary operator converts an lvalue to its value
  // but as a store's target (Assignment), a member expression names a field,
  // and no function has another's body within its own. An option that is not
  // listed may be another language's, or change what a listed kind means.
  for (const ASTContext *context : units) {
    if (std::optional<std::string> why =
            UnlistedOption(*context, EngineKinds())) {
      const clang::SourceManager &sm = context->getSourceManager();
      std::string_view file =
          sm.getFilename(sm.getLocForStartOfFile(sm.getMainFileID()));
      return absl::InvalidArgumentError(
          absl::StrCat(file, " is not plain C: ", *why));
    }
  }
  // A waiting member's identity, and a stage's, is its name: one no unit
  // defines is wrong for this kernel, and would refuse every row, or have the
  // stage's stores taken for the function's, unseen.
  auto defined = [&](std::string_view name) {
    return absl::c_any_of(units, [&](const ASTContext *context) {
      return absl::c_any_of(
          context->getTranslationUnitDecl()->decls(),
          [&](const clang::Decl *decl) {
            const auto *f = llvm::dyn_cast<FunctionDecl>(decl);
            return f != nullptr && f->doesThisDeclarationHaveABody() &&
                   std::string_view(f->getName()) == name;
          });
    });
  };
  using Named =
      std::pair<std::string_view, const absl::btree_set<std::string> *>;
  for (const auto &[what, names] :
       {Named("the funnel member named as waiting for the reply, ",
              &options.synchronous),
        Named("the post-funnel stage named, ", &options.stages)}) {
    for (const std::string &name : *names) {
      if (!defined(name)) {
        return absl::NotFoundError(
            absl::StrCat(what, name, ", is defined in no unit given"));
      }
    }
  }
  Engine engine(units, options);
  return engine.Rows(kernel, root);
}

absl::StatusOr<std::unique_ptr<clang::ASTUnit>> ParseUnit(
    std::string_view code, const std::vector<std::string> &arguments,
    std::string_view file_name) {
  // The last word on warnings: only an attribute Clang does not know, which it
  // leaves out of the tree, is one, and it is an error. `-w` would hide it
  // whatever came after (DiagnosticIDs.cpp, IgnoreAllWarnings).
  std::vector<std::string> checked = arguments;
  checked.insert(checked.end(),
                 {"-Wno-everything", "-Werror=unknown-attributes"});
  std::unique_ptr<clang::ASTUnit> unit =
      clang::tooling::buildASTFromCodeWithArgs(code, checked, file_name);
  if (unit == nullptr || unit->getDiagnostics().hasErrorOccurred()) {
    return absl::InvalidArgumentError(
        absl::StrCat("Clang could not parse ", file_name));
  }
  if (unit->getDiagnostics().getIgnoreAllWarnings()) {
    return absl::InvalidArgumentError(
        absl::StrCat(file_name, ": -w hides an attribute Clang does not know"));
  }
  return unit;
}

absl::StatusOr<std::vector<std::string>> RowsOfSources(
    std::span<const SourceFile> files, const SliceOptions &options) {
  std::vector<std::unique_ptr<clang::ASTUnit>> units;
  std::vector<ASTContext *> contexts;
  for (const SourceFile &file : files) {
    absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit =
        ParseUnit(file.code, {"-std=gnu11"}, file.name);
    if (!unit.ok()) {
      return unit.status();
    }
    contexts.push_back(&(*unit)->getASTContext());
    units.push_back(*std::move(unit));
  }
  return KernelRows("k", contexts, "", options);
}

}  // namespace dcfs
