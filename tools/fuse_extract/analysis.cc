// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/analysis.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/strip.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/Stmt.h"
#include "clang/Analysis/CFG.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Lex/Lexer.h"
#include "clang/Tooling/Tooling.h"

namespace dcfs {
namespace {

using clang::ASTContext;
using clang::Expr;
using clang::FunctionDecl;
using clang::Stmt;
using clang::VarDecl;

// The tracked slots (design: "The lattice"): the scalar fields, then the
// sizes of in_args[0..3] and out_args[0..1].
enum Slot : int {
  kOpcode, kInNumargs, kOutNumargs, kExtIdx, kIsExt, kInPages, kOutPages,
  kOutArgvar, kPageZeroing, kPageReplace, kNoreply,
  kInSize0, kInSize1, kInSize2, kInSize3, kOutSize0, kOutSize1, kSlots
};
constexpr const char *kSlotNames[kSlots] = {
    "opcode", "in_numargs", "out_numargs", "ext_idx", "is_ext", "in_pages",
    "out_pages", "out_argvar", "page_zeroing", "page_replace", "noreply",
    "in_args[0].size", "in_args[1].size", "in_args[2].size", "in_args[3].size",
    "out_args[0].size", "out_args[1].size"};
constexpr int kMaxShapes = 32;

struct Value {
  enum Kind { kEntry, kConst, kStrlen1, kEq, kTop };
  Kind kind = kTop;
  int64_t number = 0;
  std::string text;  // source text, or the reason of a Top
  friend auto operator<=>(const Value &, const Value &) = default;
};
Value Top(std::string reason) { return {Value::kTop, 0, std::move(reason)}; }
Value Const(int64_t n, std::string text) {
  return {Value::kConst, n, std::move(text)};
}

using Fields = std::array<Value, kSlots>;
using Shapes = std::map<Fields, std::set<std::string>>;

Fields Filled(const Value &v) {
  Fields f;
  f.fill(v);
  return f;
}
Shapes Single(const Fields &f) { return {{f, {}}}; }

// Adds `from` to `into`; true when `into` changed. Two guards of one shape
// keep the literals both have; more than kMaxShapes shapes become one Top.
bool Merge(Shapes &into, const Shapes &from) {
  bool changed = false;
  for (const auto &[fields, guards] : from) {
    auto [it, fresh] = into.try_emplace(fields, guards);
    if (fresh) {
      changed = true;
      continue;
    }
    std::set<std::string> common;
    std::ranges::set_intersection(it->second, guards,
                                  std::inserter(common, common.begin()));
    if (common != it->second) {
      it->second = std::move(common);
      changed = true;
    }
  }
  if (into.size() > kMaxShapes) {
    into = Single(Filled(Top("more than 32 shapes reach this point")));
    changed = true;
  }
  return changed;
}

bool IsRecord(clang::QualType type, std::string_view name) {
  const clang::RecordDecl *record = type.getCanonicalType()->getAsRecordDecl();
  return record != nullptr && record->getName() == name;
}
bool IsFuseArgsPointer(clang::QualType type) {
  return type->isPointerType() && IsRecord(type->getPointeeType(), "fuse_args");
}

int ScalarSlot(std::string_view field) {
  for (int i = 0; i <= kNoreply; ++i) {
    if (field == kSlotNames[i]) {
      return i;
    }
  }
  return -1;
}

bool IsUntrackedField(std::string_view f) {
  static const std::set<std::string_view> kUntracked = {
      "nodeid", "uid", "gid", "pid", "force", "nocreds", "user_pages",
      "may_block", "is_pinned", "invalidate_vmap", "abort_on_kill",
      "zero_copy", "end", "vmap_base"};
  return kUntracked.contains(f);
}

int BitWidth(int slot) {
  if (slot == kOpcode) {
    return 32;
  }
  return slot >= kInNumargs && slot <= kExtIdx ? 8 : 1;
}

// A constant `n` stored in `slot` as the C type of the slot holds it; a
// Top when it would be truncated.
Value Fit(int slot, Value v) {
  if (v.kind != Value::kConst) {
    return slot >= kInSize0 || v.kind == Value::kTop ? v
                                                     : Top("a size is stored "
                                                           "in a scalar");
  }
  int bits = slot >= kInSize0 ? 32 : BitWidth(slot);
  if (v.number < 0 || v.number >= (int64_t{1} << bits)) {
    return Top(absl::StrCat("the value ", v.number, " does not fit ",
                            kSlotNames[slot]));
  }
  return v;
}

// What one statement of the function does to the object (design: "The
// transfer function").
struct Alt {
  Value value;
  std::vector<std::string> literals;
};
struct Action {
  enum Kind { kInit, kStore, kElem, kSend, kSummary };
  Kind kind = kStore;
  int slot = -1;
  int group = -1;  // 0 in sizes, 1 out sizes: for a size of unknown index
  int op = 0;      // 0 =, 1 +=, 2 ++, 3 other compound
  std::vector<Alt> alts;
  const FunctionDecl *callee = nullptr;
};
struct Plan {
  std::map<const Stmt *, Action> actions;
  std::string escape;
  std::vector<const clang::CallExpr *> sends;
};

// One function's context: parent queries, source text, constants.
class Engine {
 public:
  Engine(ASTContext &context, std::string_view root, const Funnels &funnels,
         const SliceOptions &options)
      : context_(context), root_(root), funnels_(funnels), options_(options) {}

  ASTContext &context() { return context_; }
  const Funnels &funnels() const { return funnels_; }
  const SliceOptions &options() const { return options_; }

  std::string Text(const Stmt *s) {
    const clang::SourceManager &sm = context_.getSourceManager();
    clang::CharSourceRange range =
        sm.getExpansionRange(s->getSourceRange());
    std::string text =
        clang::Lexer::getSourceText(range, sm, context_.getLangOpts()).str();
    std::string squeezed;
    for (std::string_view word : absl::StrSplit(text, absl::ByAsciiWhitespace(),
                                                absl::SkipEmpty())) {
      absl::StrAppend(&squeezed, squeezed.empty() ? "" : " ", word);
    }
    return squeezed;
  }

  std::string Where(const FunctionDecl *f) {
    const clang::SourceManager &sm = context_.getSourceManager();
    std::string file = sm.getFilename(sm.getExpansionLoc(f->getLocation())).str();
    if (!root_.empty() && absl::StartsWith(file, root_)) {
      file = std::string(absl::StripPrefix(file.substr(root_.size()), "/"));
    }
    return absl::StrCat(file, ":", f->getName().str());
  }

  // The parent of `s` past parentheses, null when it is not a statement.
  const Stmt *Parent(const Stmt *s) {
    for (;;) {
      auto parents = context_.getParents(*s);
      if (parents.size() != 1) {
        return nullptr;
      }
      s = parents[0].get<Stmt>();
      if (s == nullptr || !llvm::isa<clang::ParenExpr>(s)) {
        return s;
      }
    }
  }

  std::optional<int64_t> Int(const Expr *e) {
    clang::Expr::EvalResult result;
    if (e->isValueDependent() || !e->EvaluateAsInt(result, context_)) {
      return std::nullopt;
    }
    return result.Val.getInt().getExtValue();
  }

  // Whether the variable is never written and its address never taken
  // in `f`, so that one name is one value (design: "Eq").
  bool Invariant(const VarDecl *var, const FunctionDecl *f);

  std::vector<Alt> Alternatives(const Expr *rhs, const FunctionDecl *f);
  Plan BuildPlan(const FunctionDecl *f, const VarDecl *subject, bool pointer);
  const struct Summary &SummaryOf(const FunctionDecl *helper);

 private:
  void Expand(const Expr *e, std::vector<std::string> literals,
              const FunctionDecl *f, std::vector<Alt> &out);
  Value Classify(const Expr *e, const FunctionDecl *f);

  ASTContext &context_;
  std::string root_;
  const Funnels &funnels_;
  const SliceOptions &options_;
  std::map<const FunctionDecl *, std::unique_ptr<struct Summary>> summaries_;
};

class UseFinder : public clang::RecursiveASTVisitor<UseFinder> {
 public:
  explicit UseFinder(const VarDecl *var) : var_(var) {}
  bool VisitDeclRefExpr(clang::DeclRefExpr *ref) {
    if (ref->getDecl() == var_) {
      refs.push_back(ref);
    }
    return true;
  }
  std::vector<const clang::DeclRefExpr *> refs;

 private:
  const VarDecl *var_;
};

bool Engine::Invariant(const VarDecl *var, const FunctionDecl *f) {
  if (!var->hasLocalStorage() || var->isStaticLocal() ||
      (!llvm::isa<clang::ParmVarDecl>(var) && !var->hasInit())) {
    return false;
  }
  UseFinder finder(var);
  finder.TraverseStmt(f->getBody());
  for (const clang::DeclRefExpr *ref : finder.refs) {
    const Stmt *parent = Parent(ref);
    const auto *cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);
    if (cast == nullptr || cast->getCastKind() != clang::CK_LValueToRValue) {
      return false;
    }
  }
  return true;
}

Value Engine::Classify(const Expr *e, const FunctionDecl *f) {
  std::string text = Text(e);
  if (std::optional<int64_t> n = Int(e)) {
    return Const(*n, text);
  }
  e = e->IgnoreParenImpCasts();
  if (const auto *add = llvm::dyn_cast<clang::BinaryOperator>(e);
      add != nullptr && add->getOpcode() == clang::BO_Add) {
    for (int side = 0; side < 2; ++side) {
      const Expr *one = side == 0 ? add->getRHS() : add->getLHS();
      const Expr *len = (side == 0 ? add->getLHS() : add->getRHS())
                            ->IgnoreParenImpCasts();
      if (Int(one) != 1) {
        continue;
      }
      if (const auto *call = llvm::dyn_cast<clang::CallExpr>(len);
          call != nullptr && call->getDirectCallee() != nullptr &&
          call->getDirectCallee()->getName() == "strlen" &&
          call->getNumArgs() == 1) {
        return {Value::kStrlen1, 0, Text(call->getArg(0))};
      }
      if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(len);
          member != nullptr && member->getMemberDecl()->getName() == "len") {
        return {Value::kStrlen1, 0, Text(member->getBase())};
      }
    }
  }
  if (const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(e);
      ref != nullptr && llvm::isa<VarDecl>(ref->getDecl()) &&
      Invariant(llvm::cast<VarDecl>(ref->getDecl()), f)) {
    return {Value::kEq, 0, text};
  }
  return Top(absl::StrCat("the stored value `", text,
                          "` is not a constant, strlen+1 or a variable that "
                          "the function never changes"));
}

void Engine::Expand(const Expr *e, std::vector<std::string> literals,
                    const FunctionDecl *f, std::vector<Alt> &out) {
  e = e->IgnoreParenImpCasts();
  if (const auto *cond = llvm::dyn_cast<clang::ConditionalOperator>(e)) {
    std::string text = Text(cond->getCond());
    auto yes = literals;
    yes.push_back(text);
    auto no = literals;
    no.push_back(absl::StrCat("!(", text, ")"));
    Expand(cond->getTrueExpr(), yes, f, out);
    Expand(cond->getFalseExpr(), no, f, out);
    return;
  }
  out.push_back({Classify(e, f), std::move(literals)});
}

std::vector<Alt> Engine::Alternatives(const Expr *rhs, const FunctionDecl *f) {
  std::vector<Alt> alts;
  Expand(rhs, {}, f, alts);
  return alts;
}

// What the access `me` (a member of a fuse_args) is and how it is used.
struct Access {
  enum Use { kRead, kStore, kElemStore, kIgnore, kOther };
  Use use = kOther;
  int slot = -1;
  int group = -1;
  int op = 0;
  const Stmt *statement = nullptr;  // the store, when there is one
  std::string why;
};

constexpr int GroupBase(int group) { return group == 0 ? kInSize0 : kOutSize0; }
constexpr int GroupSize(int group) { return group == 0 ? 4 : 2; }

Access ClassifyAccess(Engine &engine, const clang::MemberExpr *me) {
  Access access;
  std::string field = me->getMemberDecl()->getName().str();
  const Stmt *leaf = me;
  if (IsUntrackedField(field)) {
    access.use = Access::kIgnore;
    return access;
  }
  int slot = ScalarSlot(field);
  if (slot < 0) {
    if (field != "in_args" && field != "out_args") {
      access.why = absl::StrCat("an access to field ", field);
      return access;
    }
    int group = field == "in_args" ? 0 : 1;
    const Stmt *decay = engine.Parent(me);
    const auto *cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(decay);
    const Stmt *sub = cast == nullptr ? nullptr : engine.Parent(cast);
    const auto *element = llvm::dyn_cast_or_null<clang::ArraySubscriptExpr>(sub);
    if (cast == nullptr || cast->getCastKind() != clang::CK_ArrayToPointerDecay ||
        element == nullptr || element->getBase()->IgnoreParens() != cast) {
      access.why = absl::StrCat("the address of ", field, " is taken");
      access.group = group;
      return access;
    }
    std::optional<int64_t> index = engine.Int(element->getIdx());
    access.group = group;
    if (index && (*index < 0 || *index >= GroupSize(group))) {
      access.why = absl::StrCat("an index outside ", field);
      return access;
    }
    if (index) {
      access.slot = GroupBase(group) + static_cast<int>(*index);
    }
    const Stmt *parent = engine.Parent(element);
    if (const auto *size = llvm::dyn_cast_or_null<clang::MemberExpr>(parent)) {
      std::string name = size->getMemberDecl()->getName().str();
      if (name == "value") {
        access.use = Access::kIgnore;
        return access;
      }
      if (name != "size" || size->isArrow()) {
        access.why = absl::StrCat("an access to ", name, " of an argument");
        return access;
      }
      leaf = size;
    } else {
      leaf = element;
      const auto *assign = llvm::dyn_cast_or_null<clang::BinaryOperator>(
          engine.Parent(leaf));
      const auto *read = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(
          engine.Parent(leaf));
      if (assign != nullptr && assign->getOpcode() == clang::BO_Assign &&
          assign->getLHS()->IgnoreParens() == leaf) {
        access.use = Access::kElemStore;
        access.statement = assign;
        access.why = absl::StrCat("a whole-element copy into ", field);
      } else if (read != nullptr &&
                 read->getCastKind() == clang::CK_LValueToRValue) {
        access.use = Access::kRead;
      } else {
        access.why = absl::StrCat("the address of an element of ", field);
      }
      return access;
    }
  } else {
    access.slot = slot;
  }
  const Stmt *parent = engine.Parent(leaf);
  if (const auto *cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(parent);
      cast != nullptr && cast->getCastKind() == clang::CK_LValueToRValue) {
    access.use = Access::kRead;
  } else if (const auto *binary =
                 llvm::dyn_cast_or_null<clang::BinaryOperator>(parent);
             binary != nullptr && binary->isAssignmentOp() &&
             binary->getLHS()->IgnoreParens() == leaf) {
    access.use = Access::kStore;
    access.statement = binary;
    access.op = binary->getOpcode() == clang::BO_Assign       ? 0
                : binary->getOpcode() == clang::BO_AddAssign ? 1
                                                             : 3;
  } else if (const auto *unary =
                 llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
             unary != nullptr && unary->isIncrementDecrementOp()) {
    access.use = Access::kStore;
    access.statement = unary;
    access.op = unary->isIncrementOp() ? 2 : 3;
  } else {
    access.why = absl::StrCat("the address of ", field, " is taken");
  }
  return access;
}

struct Summary {
  bool ok = false;
  std::string why;
  Shapes shapes;
};

// The CFG walk of one function for one object (design: "The engine").
class Flow {
 public:
  Flow(Engine &engine, const FunctionDecl *f, const VarDecl *subject,
       const Plan &plan)
      : engine_(engine), f_(f), subject_(subject), plan_(plan) {}

  // `entry` holds at the function's start; the shapes at each send and at
  // the exit are left in the members.
  bool Run(const Fields &entry, const std::set<int> &written);

  std::map<const Stmt *, Shapes> at_send;
  Shapes exit;

 private:
  void Transfer(const clang::CFGBlock &block, Shapes &state);
  void Apply(const Action &action, const Stmt *stmt, Shapes &state);

  Engine &engine_;
  const FunctionDecl *f_;
  const VarDecl *subject_;
  const Plan &plan_;
  std::set<int> written_;
};

Shapes MapFields(const Shapes &in, auto &&change) {
  Shapes out;
  for (const auto &[fields, guards] : in) {
    change(fields, guards, out);
  }
  return out;
}

void Flow::Apply(const Action &action, const Stmt *stmt, Shapes &state) {
  switch (action.kind) {
    case Action::kInit:
      state = Single(action.alts[0].value.kind == Value::kConst
                         ? Filled(action.alts[0].value)
                         : Filled(action.alts[0].value));
      return;
    case Action::kElem:
      state = MapFields(state, [&](const Fields &fields,
                                   const std::set<std::string> &guards,
                                   Shapes &out) {
        Fields next = fields;
        Value top = Top("a whole-element copy or an unknown index stores into "
                        "the sizes");
        for (int i = 0; i < GroupSize(action.group); ++i) {
          if (action.slot < 0 || action.slot == GroupBase(action.group) + i) {
            next[GroupBase(action.group) + i] = top;
          }
        }
        Merge(out, {{next, guards}});
      });
      return;
    case Action::kSend:
      Merge(at_send[stmt], state);
      state = MapFields(state, [&](const Fields &fields,
                                   const std::set<std::string> &guards,
                                   Shapes &out) {
        Fields next = fields;
        for (int slot : written_) {
          next[slot] = Top("a function of the kernel stores into it after "
                           "the send");
        }
        Merge(out, {{next, guards}});
      });
      return;
    case Action::kSummary: {
      const Summary &summary = engine_.SummaryOf(action.callee);
      state = MapFields(state, [&](const Fields &fields,
                                   const std::set<std::string> &guards,
                                   Shapes &out) {
        for (const auto &[effect, ignored] : summary.shapes) {
          Fields next = fields;
          for (int i = 0; i < kSlots; ++i) {
            if (effect[i].kind == Value::kConst) {
              next[i] = effect[i];
            } else if (effect[i].kind != Value::kEntry) {
              next[i] = Top(absl::StrCat("the summary of ",
                                         action.callee->getName().str(),
                                         " gives no constant"));
            }
          }
          Merge(out, {{next, guards}});
        }
      });
      return;
    }
    case Action::kStore:
      break;
  }
  state = MapFields(state, [&](const Fields &fields,
                               const std::set<std::string> &guards,
                               Shapes &out) {
    std::vector<Alt> alts = action.alts;
    if (action.op != 0) {
      alts = {{Top("a compound assignment or decrement"), {}}};
    }
    for (const Alt &alt : alts) {
      Fields next = fields;
      std::set<std::string> next_guards = guards;
      next_guards.insert(alt.literals.begin(), alt.literals.end());
      Value value = alt.value;
      if (action.op == 1 || action.op == 2) {
        value = Top("not computed");
      }
      std::vector<int> slots;
      if (action.slot >= 0) {
        slots = {action.slot};
      } else {
        for (int i = 0; i < GroupSize(action.group); ++i) {
          slots.push_back(GroupBase(action.group) + i);
        }
      }
      for (int slot : slots) {
        next[slot] = action.slot < 0 ? Top("an unknown index stores a size")
                                     : Fit(slot, value);
      }
      Merge(out, {{next, next_guards}});
    }
  });
}

}  // namespace
}  // namespace dcfs
