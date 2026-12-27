// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/analysis.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/optional_ref.h"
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
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/Path.h"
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
// values of in_args[0..3] (what a strlen+1 size must be the string of, D8), its
// completion, and six that are not fields of it.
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
  kEnd,  // the completion, `end` (O23)
  // The integer field beside the object, in the struct that holds it, that was
  // last given an unchanged variable, and that variable (O18).
  kHeld,
  // Whether a post-funnel stage ran (O8): 1 until the request is sent, 2 after.
  kStage,
  // At a send, 1 when a funnel member that waits for the reply made it (O7);
  // any other value elsewhere.
  kSync,
  kAlone,  // whether the object is in no other struct (O21)
  kSent,   // whether a request that may not be finished holds it
  // 1 once its pointer was stored where the analysis does not follow it, with
  // the records the pointer was then to (O23).
  kKept,
  // The constant that the last call given the object returned, and the variable
  // that holds it, null until one does (O24); Top when that is not known.
  kResult,
  kSlots
};
constexpr int kTracked = kStage;
// What kSync is in the run of a funnel member that waits for the reply.
constexpr int64_t kWaiting = 2;
constexpr int kInSizes = 4;
constexpr int kOutSizes = 2;
constexpr std::array<std::string_view, kSlots> kSlotNames = {"opcode",
                                                             "in_numargs",
                                                             "out_numargs",
                                                             "in_pages",
                                                             "out_pages",
                                                             "out_argvar",
                                                             "is_ext",
                                                             "ext_idx",
                                                             "noreply",
                                                             "page_zeroing",
                                                             "page_replace",
                                                             "in_args[0].size",
                                                             "in_args[1].size",
                                                             "in_args[2].size",
                                                             "in_args[3].size",
                                                             "out_args[0].size",
                                                             "out_args[1].size",
                                                             "in_args[0].value",
                                                             "in_args[1].value",
                                                             "in_args[2].value",
                                                             "in_args[3].value",
                                                             "end",
                                                             "held",
                                                             "stage",
                                                             "synchronous",
                                                             "alone",
                                                             "sent",
                                                             "kept",
                                                             "result"};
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
// No group: what Action::group says of a use that gives an element's value the
// address of what is beside the object (O16).
constexpr int kHoldsBeside = 3;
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

// Where a field beside the object lies in the struct that holds the object
// (O16): the fields that lead to it from where they leave the way to the
// object, each as StepTo writes it, the first with how far from the object that
// is (FieldOf): the same for each unit's declarations.
using Place = std::vector<std::string>;

struct Value {
  enum class Kind : int {
    kConst,
    kStrlen1,
    kChars,    // the length of a string, without its terminator
    kNul,      // a string literal that starts with a NUL; the size of its one
               // byte, in a row
    kEq,       // the value of an unchanged variable
    kWraps,    // the same, in a size that does not hold each of its values
    kAddress,  // the address of a local struct, `var`, or of the struct at
               // `place` beside the object
    kCounted,  // what a field of the first argument holds (Engine::Counted);
               // when that is the one at `place` beside the object, `number` is
               // where it ends in its struct, in bits (O18)
    kCopied,   // the size of an element copied whole, from `path` (O13)
    kFunction,  // the function of the symbol `text`, a completion
    kOverlaid,  // what the field `text` of another member of a union holds, in
                // the bytes of the opcode (O23)
    kTop
  };
  static constexpr size_t kKinds = static_cast<size_t>(Kind::kTop) + 1;
  Kind kind = Kind::kTop;
  int64_t number = 0;
  std::string text = {};  // the source text, or why it is Top or Copied
  int param = -1;         // the parameter an Eq or a string names
  // A string's, or the Eq's in an in_args value slot: the variable and the
  // path of fields from it (Engine::PathOf) the value must be, and those
  // fields, with a qstr's `len` when that is the length. A Top's path is the
  // source text of the value, when a store of it is all that is not derived.
  const VarDecl *absl_nullable var = nullptr;
  std::string path = {};
  std::vector<const clang::FieldDecl *> fields = {};
  // The width and the sign of the field an Eq or a Wraps is stored in, to which
  // C converts the variable (Fit); or the width of the narrowest variable a
  // string's size was kept in, 0 when it was in none.
  unsigned bits = 0;
  bool is_signed = false;
  // A Top read back from a field of a local struct, `fields` of `var`: the
  // statement that stores it (O20).
  const Stmt *absl_nullable load = nullptr;
  Place place = {};

  bool operator==(const Value &other) const = default;
  template <typename H>
  friend H AbslHashValue(H h, const Value &v) {
    return H::combine(std::move(h), v.kind, v.number, v.text, v.param, v.var,
                      v.path, v.fields, v.bits, v.is_signed, v.load, v.place);
  }
};

// Whether `a` is before `b`, which is another value. A field added to Value is
// added here too: two values that differ in one left out are the same to the
// maps of shapes, and one of two shapes is dropped.
bool IsBefore(const Value &a, const Value &b) {
  if (a.kind != b.kind) {
    return a.kind < b.kind;
  }
  if (a.number != b.number) {
    return a.number < b.number;
  }
  if (int order = a.text.compare(b.text); order != 0) {
    return order < 0;
  }
  auto rest = [](const Value &v) {
    return std::tie(v.param, v.var, v.path, v.fields, v.bits, v.is_signed,
                    v.load, v.place);
  };
  return rest(a) < rest(b);
}
static_assert(
    IsEnumerator<Value::Kind::kTop>() &&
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
// element the extension (Refusal), in no slot by itself, and a Top in the one
// that may be left unsaid (IsUnsaid).
consteval ValueForm FormOf(Value::Kind kind) {
  switch (kind) {
    case Value::Kind::kConst:
      return {.origin = Origin::kNumber, .first_slot = 0, .head = ""};
    case Value::Kind::kStrlen1:
      return {
          .origin = Origin::kString, .first_slot = kInSize0, .head = "cstr"};
    case Value::Kind::kChars:
      return {
          .origin = Origin::kString, .first_slot = kInSize0, .head = "chars"};
    case Value::Kind::kNul:
      return {.origin = Origin::kNone, .first_slot = kInSize0, .head = "nul"};
    case Value::Kind::kEq:
      return {
          .origin = Origin::kVariable, .first_slot = kInSize0, .head = "eq"};
    case Value::Kind::kWraps:
    case Value::Kind::kAddress:
      return {.origin = Origin::kVariable};
    case Value::Kind::kCounted:
      return {
          .origin = Origin::kVariable, .first_slot = kInSize0, .head = "bytes"};
    case Value::Kind::kCopied:
      return {.origin = Origin::kNone, .head = "ext"};
    case Value::Kind::kFunction:
      return {.origin = Origin::kNone};
    case Value::Kind::kOverlaid:
      return {.origin = Origin::kNone, .first_slot = 0, .head = "any"};
    case Value::Kind::kTop:
      return {.origin = Origin::kNone, .head = "any"};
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
  return {.kind = Value::Kind::kTop, .text = std::move(why)};
}
Value Const(int64_t n, std::string text) {
  return {.kind = Value::Kind::kConst, .number = n, .text = std::move(text)};
}
bool IsConst(const Value &v, int64_t n) {
  return v.kind == Value::Kind::kConst && v.number == n;
}

// The one copy of `value`: two that are the same are at one address. The
// pointers in it are only compared, so one of a unit that is gone does no harm.
const Value *absl_nonnull Interned(Value value) {
  // The keys stay put too: a shape has the address of each of its values.
  static absl::NoDestructor<absl::node_hash_set<Value>> values;
  return &*values->insert(std::move(value)).first;
}

// The value of each slot, by its one copy: the maps of shapes compare little
// else, and nearly all they compare are the same.
class Fields {
 public:
  explicit Fields(const Value &every) { values_.fill(Interned(every)); }

  const Value &operator[](size_t slot) const { return *values_[slot]; }
  void Set(size_t slot, Value value) {
    values_[slot] = Interned(std::move(value));
  }
  // Every slot of the object.
  void SetTracked(const Value &value) {
    std::fill_n(values_.begin(), kTracked, Interned(value));
  }

  friend bool operator<(const Fields &a, const Fields &b) {
    if (a.values_ == b.values_) {
      return false;
    }
    auto [in_a, in_b] = std::ranges::mismatch(a.values_, b.values_);
    return IsBefore(**in_a, **in_b);
  }

 private:
  std::array<const Value *, kSlots> values_ = {};
};
using Guards = absl::btree_set<std::string>;
using Shapes = absl::btree_map<Fields, Guards>;
using Outcome = std::pair<Fields, Guards>;

const Fields &Saturated() {
  static const absl::NoDestructor<Fields> kSaturated(
      Fields(Top("more than 32 shapes reach this point")));
  return *kSaturated;
}
// `f` with every slot of the object Top, for a request had it.
Fields Changed(Fields f) {
  f.SetTracked(
      Top("a send hands the object to the request, which may change it"));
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
      Merge(out, {{next, std::move(extra)}});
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

// The fields that lead from a struct to the one struct fuse_args it holds, the
// first first; none from a struct fuse_args.
using Way = std::vector<const clang::FieldDecl *>;

// The way from a `type` to the object it holds by value, through structs alone;
// nothing when it holds none, more than one, one in a union or in an array, or
// may hold one in a kind of type the analysis does not list (O16).
std::optional<Way> FindWay(clang::QualType type) {
  Way way;
  while (!IsRecord(type, "fuse_args")) {
    const clang::RecordDecl *record =
        type.getCanonicalType()->getAsRecordDecl();
    if (record == nullptr || record->isUnion()) {
      return std::nullopt;
    }
    Way holders;
    absl::c_copy_if(record->getDefinitionOrSelf()->fields(),
                    std::back_inserter(holders),
                    [](const clang::FieldDecl *absl_nonnull field) {
                      return MayHold(field->getType(), "fuse_args");
                    });
    if (holders.size() != 1) {
      return std::nullopt;
    }
    way.push_back(holders[0]);
    type = holders[0]->getType();
  }
  return way;
}

// A field as one of a Place: its record and its place among the record's
// fields, after a `|` in a union and a `.` in a struct.
std::string StepTo(const clang::FieldDecl *absl_nonnull field) {
  const clang::RecordDecl *record = field->getParent();
  return absl::StrCat(record->isUnion() ? "|" : ".",
                      std::string_view(record->getName()), "#",
                      field->getFieldIndex());
}

// Whether the bytes at `a` and at `b`, beside one object, may be the same:
// one is in the other, or they part in a union. Two members of a struct have
// bytes of their own (C11 6.7.2.1p15), and so do the fields that leave the way
// to the object in two different structs of it.
bool Overlap(const Place &a, const Place &b) {
  auto [at_a, at_b] = absl::c_mismatch(a, b);
  return at_a == a.end() || at_b == b.end() || absl::StartsWith(*at_a, "|");
}

// What a variable of a function names (O16, O17): the object of the variable
// `subject`, or what holds it, `way` before it; or, where `place` is not
// empty, what lies there beside that object.
struct Name {
  const VarDecl *absl_nullable subject = nullptr;
  Way way = {};
  Place place = {};
  // What is beside the object was left on the way to it, so has some way left.
  bool IsObject() const { return way.empty(); }
};
using Names = absl::flat_hash_map<const VarDecl *, Name>;

// What the field `field` of what `name` names is; not of the object itself. A
// struct on the way to the object may have no name of its own, or hold another
// of its type's name, so how many fields are left of the way says which it is:
// from there on a field's place in its record is one place.
Name FieldOf(Name name, const clang::FieldDecl *absl_nonnull field) {
  if (!name.place.empty()) {
    name.place.push_back(StepTo(field));
  } else if (name.way.front() == field) {
    name.way.erase(name.way.begin());
  } else {
    name.place.push_back(absl::StrCat(StepTo(field), "@", name.way.size()));
  }
  return name;
}

// What the lvalue `e` is, by its chain of fields from one of `names`: nothing
// when it is not from one, or is a part of the object itself.
std::optional<Name> NameOfLvalue(const Expr *absl_nonnull e,
                                 const Names &names) {
  std::vector<const clang::FieldDecl *> chain;
  const Expr *at = e->IgnoreParens();
  bool arrow = false;
  while (const auto *member = llvm::dyn_cast<clang::MemberExpr>(at)) {
    chain.push_back(llvm::cast<clang::FieldDecl>(member->getMemberDecl()));
    arrow = member->isArrow();
    at = member->getBase()->IgnoreParens();
    if (arrow) {
      at = at->IgnoreParenImpCasts();
      break;
    }
  }
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(at);
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  auto it = names.find(var);
  if (it == names.end() || var->getType()->isPointerType() != arrow) {
    return std::nullopt;
  }
  Name name = it->second;
  absl::c_reverse(chain);
  for (const clang::FieldDecl *field : chain) {
    if (name.IsObject()) {
      return std::nullopt;
    }
    name = FieldOf(std::move(name), field);
  }
  return name;
}

// What the pointer `e` points to: the address of what NameOfLvalue names, or
// one of `names` that is a pointer.
std::optional<Name> NameOfPointer(const Expr *absl_nonnull e,
                                  const Names &names) {
  const Expr *bare = e->IgnoreParenImpCasts();
  const auto *address = llvm::dyn_cast<clang::UnaryOperator>(bare);
  if (address != nullptr && address->getOpcode() == clang::UO_AddrOf) {
    return NameOfLvalue(address->getSubExpr(), names);
  }
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(bare);
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  // A variable whose value is a pointer is one: a struct has none of its own.
  auto it = names.find(var);
  return it == names.end() ? std::nullopt : std::optional<Name>(it->second);
}

// `text` with one space for each run of white space, for a row.
std::string OneLine(std::string_view text) {
  return absl::StrJoin(
      absl::StrSplit(text, absl::ByAnyChar(" \t\n"), absl::SkipEmpty()), " ");
}

std::string Text(const Stmt *absl_nonnull s, const ASTContext &context) {
  return SourceText(*s, context);
}

// The file and the name of `d`, or `-` when it has none.
std::string Where(const clang::Decl *absl_nonnull d, std::string_view root) {
  const clang::SourceManager &sm = d->getASTContext().getSourceManager();
  std::string_view file = sm.getFilename(sm.getExpansionLoc(d->getLocation()));
  if (!root.empty() && absl::ConsumePrefix(&file, root)) {
    absl::ConsumePrefix(&file, "/");
  }
  // Clang 23 names a header that is included as "./x.h" so, where 22 did not.
  llvm::SmallString<0> plain(file);
  llvm::sys::path::remove_dots(plain);
  const auto *named = llvm::dyn_cast<clang::NamedDecl>(d);
  return absl::StrCat(plain.str().str(), ":",
                      named == nullptr ? "-" : named->getNameAsString());
}

// The parent of `s`, past parentheses; none when it has not exactly one.
clang::DynTypedNode Parent(const Stmt *absl_nonnull s, ASTContext &context) {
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
const Stmt *absl_nullable ParentStmt(const Stmt *absl_nullable s,
                                     ASTContext &context) {
  if (s == nullptr) {
    return nullptr;
  }
  const Stmt *of = s;
  return Parent(of, context).get<Stmt>();
}

std::optional<int64_t> Int(const Expr *absl_nonnull e,
                           const ASTContext &context) {
  Expr::EvalResult result;
  if (!e->EvaluateAsInt(result, context)) {
    return std::nullopt;
  }
  return result.Val.getInt().tryExtValue();
}

bool IsNull(const Expr *absl_nonnull e, ASTContext &context) {
  return e->isNullPointerConstant(context, Expr::NPC_ValueDependentIsNotNull) !=
         Expr::NPCK_NotNull;
}

bool IsLoad(const Stmt *absl_nullable s) {
  const auto *cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(s);
  return cast != nullptr && cast->getCastKind() == clang::CK_LValueToRValue;
}

// `parent`, the parent of an lvalue, when it is a binary operator: then an
// assignment (plain or compound) to that lvalue. C converts every operand
// of a binary operator to its value except an assignment's left (C11
// 6.3.2.1p2; a comma's left too: SemaExprCXX.cpp, IgnoredValueConversions,
// and AnalysisTest's `comma`), so an lvalue whose parent is a binary
// operator is the left operand of an assignment. C++ does not (KernelRows).
const clang::BinaryOperator *absl_nullable Assignment(
    const Stmt *absl_nullable parent) {
  return llvm::dyn_cast_or_null<clang::BinaryOperator>(parent);
}

// Every node of one declaration, once each, in source order: its statements,
// its variables (parameters included) and the cleanup functions they name, by
// a visitor over the whole declaration, type locations, parameters,
// attributes and both forms of each initialiser included (design: "The writer
// closure", step 1).
struct Nodes {
  std::vector<const Stmt *> stmts = {};
  std::vector<const VarDecl *> vars = {};
  std::vector<const FunctionDecl *> cleanups = {};
  // Every statement in an operand that Clang's CFG holds but C does not
  // evaluate (step 3), marked from the operand down.
  absl::flat_hash_set<const Stmt *> unevaluated = {};
  // Every statement in an operand of sizeof, alignof or typeof, which neither
  // evaluates (O12): a reference there is no use.
  absl::flat_hash_set<const Stmt *> inert = {};
};

// Every statement under one node, declarations' initialisers and types
// included: the same visitor as the census, so the same nodes.
class Below final : public WholeTreeVisitor {
 public:
  explicit Below(absl::flat_hash_set<const Stmt *> &into) : into_(into) {}
  bool VisitStmt(const Stmt *absl_nonnull s) override {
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
unsigned FirstUnevaluated(const clang::CallExpr *absl_nonnull call) {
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

  bool VisitStmt(const Stmt *absl_nonnull s) override {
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

  bool VisitVarDecl(const VarDecl *absl_nonnull var) override {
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

Nodes NodesOf(const clang::Decl *absl_nonnull decl) {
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
  Nodes nodes = {};
  std::optional<std::string> unlisted = std::nullopt;
  std::unique_ptr<clang::CFG> absl_nullable cfg = {};
  absl::flat_hash_set<const Stmt *> elements = {};
  absl::flat_hash_set<const Stmt *> once = {};
  std::string refused = {};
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

Facts FactsOfFunction(const FunctionDecl *absl_nonnull f) {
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

// Whether `lhs` is a request's `args` member: the funnel's store (O3).
bool IsRequestArgs(const Expr *absl_nonnull lhs) {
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
const clang::BinaryOperator *absl_nullable RequestArgsStore(
    const Stmt *absl_nullable s) {
  const auto *assign = llvm::dyn_cast_or_null<clang::BinaryOperator>(s);
  return assign != nullptr && assign->getOpcode() == clang::BO_Assign &&
                 IsRequestArgs(assign->getLHS())
             ? assign
             : nullptr;
}

// Whether `s` is, by itself, what the statement `parent` runs on a condition,
// or before a loop or between its turns.
bool IsArm(const Stmt *absl_nonnull s, const Stmt *absl_nullable parent) {
  if (const auto *chosen = llvm::dyn_cast_or_null<clang::IfStmt>(parent)) {
    return chosen->getThen() == s || chosen->getElse() == s;
  }
  if (const auto *loop = llvm::dyn_cast_or_null<clang::WhileStmt>(parent)) {
    return loop->getBody() == s;
  }
  if (const auto *loop = llvm::dyn_cast_or_null<clang::DoStmt>(parent)) {
    return loop->getBody() == s;
  }
  const auto *loop = llvm::dyn_cast_or_null<clang::ForStmt>(parent);
  return loop != nullptr &&
         (loop->getBody() == s || loop->getInit() == s || loop->getInc() == s);
}

// Whether the value of `s` is discarded: it is what an if or a loop runs, or
// its parent is a compound statement of which it is not the value, the last
// statement of a statement expression. Anywhere else the value may be kept
// (S1).
bool ValueUnused(const Stmt *absl_nonnull s, ASTContext &context) {
  auto parents = context.getParents(*s);
  if (parents.size() == 1 && IsArm(s, parents[0].get<Stmt>())) {
    return true;
  }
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
const clang::BinaryOperator *absl_nullable SendStore(
    const Stmt *absl_nonnull parent, ASTContext &context) {
  const clang::BinaryOperator *assign = RequestArgsStore(parent);
  if (assign == nullptr || !ValueUnused(assign, context)) {
    return nullptr;
  }
  return assign;
}

// What a statement does to the object (design: "The transfer function").
struct Action {
  enum class Kind {
    kRead,
    kStore,
    kClobber,
    kNeighbour,  // a store beside the object, somewhere at `place` (O16)
    kCall,
    kSend,
    kStage,
    kFree,   // the object's memory is given back, or its one pointer is given
             // NULL (O22)
    kMake,   // that pointer is given a new object, by `callee` or of zeros, or
             // one of those kept of `records` (O23)
    kKeep,   // its pointer, or one beside it, is stored where another function
             // may find it, as one to each of `records` (O23)
    kClear,  // what holds the object is all set to zero
    kEscape
  };
  enum Op : int { kAssign, kAdd, kSub, kInc, kDec, kOtherOp };
  static constexpr size_t kOps = kOtherOp + 1;
  Kind kind = Kind::kEscape;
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
  const Expr *absl_nullable rhs = nullptr;
  const clang::CallExpr *absl_nullable call = nullptr;
  const FunctionDecl *absl_nullable callee = nullptr;
  int param = -1;
  // Of kNeighbour: where it stores, and, for a plain store of `rhs` in one
  // integer field, that field.
  Place place = {};
  const clang::FieldDecl *absl_nullable field = nullptr;
  std::vector<std::string> records = {};
  std::string why = {};
};
static_assert(
    IsEnumerator<Action::kOtherOp>() &&
    !IsEnumerator<static_cast<Action::Op>(static_cast<int>(Action::kOps))>());
// The call that `action`, one that calls, is of, and the function that it gives
// the object to.
const clang::CallExpr *absl_nonnull CallOf(const Action &action) {
  const clang::CallExpr *call = action.call;
  return call;
}
const FunctionDecl *absl_nonnull CalleeOf(const Action &action) {
  const FunctionDecl *callee = action.callee;
  return callee;
}
Action Escape(std::string why) { return {.why = std::move(why)}; }
// A use that changes nothing: a load of the slot group `group`, kInValues when
// it is of a value of in_args or out_args or of what holds one, or
// kHoldsBeside.
Action Read(int group = -1) {
  return {.kind = Action::Kind::kRead, .group = group};
}

// What a function, with those it hands the object to, does with the values of
// the elements of in_args and out_args.
struct ValueUses {
  // Whether it loads one, alone or in its element or the object: an address
  // another object may be stored through (O11).
  bool loads = false;
  // Whether it gives one the address of what is beside the object (O16), from
  // which container_of reaches the object.
  bool holds_beside = false;
  void Add(const ValueUses &other) {
    loads = loads || other.loads;
    holds_beside = holds_beside || other.holds_beside;
  }
};

// The actions of one function on one object, keyed by the CFG element that
// performs them, in source order.
struct Plan {
  const VarDecl *absl_nonnull subject;
  std::vector<std::pair<const Stmt *, Action>> actions = {};
  std::string refused = {};  // why the whole function is not analysed
  ValueUses values = {};     // of the function by itself
  const Action *absl_nullable Find(const Stmt *absl_nonnull s) const {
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
      if (action.kind == Action::Kind::kEscape) {
        out.push_back(action.why);
      }
    }
    return out;
  }
};

using Key = std::pair<const FunctionDecl *, int>;

// What is known of a function's effect on one parameter wherever it is called:
// whether it is derived, else why not; the plan its body is run by then;
// whether it, or a function it hands the object to, sends the object, and what
// they do with the elements' values; and the definitions that run with the
// object, by any parameter, while it does: its own and those of every call down
// the chain.
struct Summary {
  bool ok = false;
  std::string why = {};
  Plan plan = {};
  bool sends = false;
  bool stores = false;  // in the object, but for its completion
  bool beside = false;  // beside it, or gives others its pointer
  bool counts = false;  // beside it, what may count a size
  ValueUses values = {};
  absl::flat_hash_set<const FunctionDecl *> reaches = {};
};

struct SendSite {
  const Stmt *absl_nonnull site;
  std::string via = {};
  Shapes shapes = {};
};

struct FlowResult {
  std::vector<SendSite> sends = {};
  Shapes exit = {};
  Shapes
      kept;  // what others may find of the object while the run goes on (O23)
  // Whether something may be stored in the object, or in the field beside it
  // that counts an argument, while a request that was not waited for has it
  // (O22).
  bool late = false;
  void AddSend(const Stmt *absl_nonnull site, const std::string &via,
               const Shapes &shapes) {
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
// A call in `f` of `body`, given the object: whether it is of a funnel member
// that waits for the reply, whether it may send, and the records the object may
// be found as when it gives others its pointer (Engine::RecordsDown).
struct Called {
  const clang::CallExpr *absl_nonnull call;
  const FunctionDecl *absl_nonnull body;
  const FunctionDecl *absl_nonnull f;
  bool waits = false;
  bool sends = false;
  std::vector<std::string> records = {};
};

// What a statement stores in a local struct (O11): the field, null for a part
// of one or more than one, and the unchanged variable whose value it holds
// then, null for any other value.
struct FieldStore {
  const clang::FieldDecl *absl_nullable field = nullptr;
  const VarDecl *absl_nullable var = nullptr;
};
using FieldStores = absl::flat_hash_map<const Stmt *, FieldStore>;
// The fields of a local struct that hold an unchanged variable's value.
using Held = absl::flat_hash_map<const clang::FieldDecl *, const VarDecl *>;

// What an element of a CFG says of kResult (O24): that it is `constant`; that
// `stored`, or the function's own result where that is null, is given what the
// last call given the object returned (`by_call`), or what `loaded` holds; or,
// of anything else that is `stored`, or returned, that it is not known.
struct ResultStep {
  bool returns = false;
  const VarDecl *absl_nullable stored = nullptr;
  std::optional<int64_t> constant = std::nullopt;
  bool by_call = false;
  const VarDecl *absl_nullable loaded = nullptr;
};

// An edge out of a block: where it leads, what the guards gain, and which of
// the block's it is, the first where a test holds.
struct Edge {
  const clang::CFGBlock *absl_nullable target = nullptr;
  std::string literal = {};
  size_t index = 0;
};

// What one reference to a local struct does: a load, a store by the statement
// `key`, or neither, which may make an alias of it.
struct LocalUse {
  enum class Kind { kLoad, kStore, kEscape };
  Kind kind = Kind::kEscape;
  const Stmt *absl_nullable key = nullptr;
  FieldStore store = {};
};

Action FieldUse(const clang::MemberExpr *absl_nonnull me,
                const FunctionDecl *absl_nonnull f, const Stmt *&key);
Action ElementUse(const clang::ArraySubscriptExpr *absl_nonnull element,
                  int slot, int group, const FunctionDecl *absl_nonnull f,
                  const Stmt *&key);
Action SlotUse(const Expr *absl_nonnull leaf, int slot, int group,
               const clang::FieldDecl *absl_nonnull field,
               const FunctionDecl *absl_nonnull f, const Stmt *&key);
unsigned FieldBits(const clang::FieldDecl *absl_nonnull field,
                   const ASTContext &context);
clang::QualType HolderOf(const VarDecl *absl_nonnull var);
Value KeptAs(const Value &kept, const std::vector<std::string> &records);
Shapes KeptFor(const Shapes &shapes, const std::vector<std::string> &records);
Fields WithoutLoads(Fields fields);

// A chain of fields from a variable the function never changes, as
// `entry->d_name.name`: the variable and the fields' names, anonymous ones
// left out, joined by dots (Engine::PathOf).
struct Path {
  const VarDecl *absl_nullable var = nullptr;
  std::string text = {};
  std::vector<const clang::FieldDecl *> fields = {};  // the anonymous ones too
};

// Every call of a function by a symbol, with the function that makes it and
// the declaration it is called by, and the declarations of that symbol whose
// address is taken (O15).
struct Call {
  const clang::CallExpr *absl_nonnull call;
  const FunctionDecl *absl_nonnull caller;
};
struct Uses {
  std::vector<Call> calls = {};
  std::vector<const FunctionDecl *> taken = {};
  bool aliased = false;  // another symbol is an alias of it (attribute alias)
};

// What a pointer is given (O22): no object, a new one of zeros, or one that a
// callee makes of zeros and returns; or something else.
struct Made {
  enum class Kind { kUnknown, kNone, kZeroed, kByCallee, kTaken };
  Kind kind = Kind::kUnknown;
  const clang::CallExpr *absl_nullable call = nullptr;
  std::string record = {};  // of kTaken: what the pointer is to (O23)
};

// Whether `made` is an object nobody else has a pointer to.
bool IsNew(const Made &made) {
  return made.kind == Made::Kind::kZeroed || made.kind == Made::Kind::kByCallee;
}

// What a pointer that is not followed is to, by its type (O23): an object in a
// struct `record`, or, with `way` left to the object, a part of that struct;
// and the pointer to the struct, or to the union it is in, that it was made of.
struct Taken {
  std::string record = {};
  Way way = {};
  const Expr *absl_nonnull base;
};

// A followed pointer of a function, by its plan, to an object in a `type`:
// whether the function stores in the object by it or sends it, or a caller may
// later, and whether it does, or may do, any of the first two or store beside
// it what counts a size (Engine::PointersUsed).
struct Used {
  clang::QualType type = {};
  Plan plan = {};
  bool cares = false;
  bool acts = false;
};

// The struct a pointer of some type leads to that holds an object some function
// keeps the pointer of: the pointer's own record, or a member of it when it is
// a union, `member`.
struct KeptRecord {
  std::string name = {};
  const clang::FieldDecl *absl_nullable member = nullptr;
};

// A function that some request names as its completion, the parameter that is
// given the object, and the objects of the requests found so far that name it.
struct Completed {
  const FunctionDecl *absl_nonnull f;
  int param = -1;
  Shapes objects = {};
};

// What a chain of members reaches from a pointer to a kept struct: a `field` of
// the object, or, when that is null, what `name` says of the `holder`; or, with
// `elsewhere`, another member of the union the struct is in.
struct Reached {
  std::vector<const clang::MemberExpr *> chain = {};
  clang::QualType holder = {};
  Name name = {};
  const clang::MemberExpr *absl_nullable field = nullptr;
  bool elsewhere = false;
};

// A root of `f`, and whether its plan does nothing that a kept object is told
// by (Engine::IsIdle).
struct Root {
  const FunctionDecl *absl_nonnull f;
  const VarDecl *absl_nonnull var;
  Plan plan = {};
  bool idle = false;
};

// An expression of `f` that gives a pointer to a kept object, which the
// analysis does not follow.
struct Handle {
  const FunctionDecl *absl_nonnull f;
  const Expr *absl_nonnull e;
  KeptRecord kept = {};
};

// What becomes of such a pointer (UseOfPointer, UseOfMember).
struct Handled {
  enum class Kind {
    kNothing,   // a look, a copy of it as what it is, or what a plan has
    kMember,    // `member`, a field of what it leads to
    kGiven,     // it is argument `index` of `call`, of a function known by name
    kValue,     // the value of an element of the object is loaded
    kOverlaid,  // `member`, another member of the object's union, is stored in
    kBeside,    // what `name` places beside the object, in `holder`, is stored
    kLeaked,    // or its address is taken
    kUnknown    // anything else, `by`, and `why` it may do anything
  };
  Kind kind = Kind::kUnknown;
  const Stmt *absl_nullable by = nullptr;
  std::string_view why = {};
  const clang::MemberExpr *absl_nullable member = nullptr;
  const clang::CallExpr *absl_nullable call = nullptr;
  unsigned index = 0;
  clang::QualType holder = {};
  Name name = {};
};

// An lvalue as its fields and elements, from the pointer it is reached by: the
// field of a struct fuse_args it is, or is in; whether it is in a struct that
// holds one; and the pointer, null when it is a variable or in one (O21).
struct Chain {
  const clang::FieldDecl *absl_nullable part = nullptr;
  bool carried = false;
  const Expr *absl_nullable pointer = nullptr;
};

// What one value a pointer may have says of it (Engine::StepFrom): that it may
// be to an object a request holds, that it is to an element of a reply, and the
// pointer it is made of, null when there is none to look at.
struct Step {
  bool lone = false;
  bool replies = false;
  const Expr *absl_nullable next = nullptr;
};

// Where an object that a request holds is: in no other struct, or in one, whose
// pointer no memory has (O21).
enum class Whereabouts : size_t { kOnItsOwn, kInAStruct };
constexpr size_t kWhereabouts = 2;

// What a pointer in some function may be to such an object, or to the struct it
// is in.
struct Pointee {
  bool lone = false;     // it may point to it, or into it
  bool replies = false;  // and then to nothing but a reply's element
  std::optional<Key> param = std::nullopt;  // it may when this parameter may
};

class Engine {
 public:
  Engine(std::span<ASTContext *const> units, const SliceOptions &options);

  std::vector<std::string> Rows(std::string_view kernel, std::string_view root);

 private:
  const FunctionDecl *absl_nonnull Definition(
      const FunctionDecl *absl_nonnull f) const;
  const Facts &FactsOf(const FunctionDecl *absl_nonnull f);
  std::vector<const clang::DeclRefExpr *> RefsTo(
      const VarDecl *absl_nonnull var, const FunctionDecl *absl_nonnull f);
  const std::optional<Way> &WayFrom(clang::QualType type);
  bool IsCarrierPointer(clang::QualType type);
  bool IsRoot(const VarDecl *absl_nonnull var);
  bool IsHeapRoot(const VarDecl *absl_nonnull var,
                  const FunctionDecl *absl_nonnull f);
  Made MadeBy(const Expr *absl_nonnull e, clang::QualType object,
              const FunctionDecl *absl_nonnull f);
  bool Makes(const Expr *absl_nonnull e, clang::QualType object,
             const FunctionDecl *absl_nonnull f);
  const VarDecl *absl_nullable MadeIn(const FunctionDecl *absl_nonnull f) const;
  const VarDecl *absl_nullable MadeSoFar(const FunctionDecl *absl_nonnull f);
  void FindMakers();
  bool IsZeroed(const Expr *absl_nonnull e, clang::QualType object,
                const FunctionDecl *absl_nonnull f);
  bool LoadedOnce(const VarDecl *absl_nonnull var,
                  const clang::CompoundStmt *absl_nullable block,
                  const FunctionDecl *absl_nonnull f);
  bool AllocatesZeros(const Expr *absl_nonnull e, clang::QualType object,
                      const FunctionDecl *absl_nonnull f);
  std::optional<int64_t> SizeGiven(const Expr *absl_nonnull e,
                                   const FunctionDecl *absl_nonnull f);
  const VarDecl *absl_nonnull SubjectOf(const Key &key);
  bool ReturnsMade(const Stmt *absl_nullable parent,
                   const FunctionDecl *absl_nonnull f);
  Action Making(const Expr *absl_nonnull value,
                const VarDecl *absl_nonnull subject,
                const FunctionDecl *absl_nonnull f);
  Shapes ObjectMade(const Action &action, const VarDecl *absl_nonnull subject,
                    const FunctionDecl *absl_nonnull f);
  bool OnlyLoaded(const VarDecl *absl_nonnull var,
                  const FunctionDecl *absl_nonnull f);
  std::optional<Name> NameGiven(const VarDecl *absl_nonnull var,
                                const FunctionDecl *absl_nonnull f,
                                const Names &names);
  std::optional<Name> NameAssigned(const VarDecl *absl_nonnull var,
                                   const FunctionDecl *absl_nonnull f,
                                   const Names &names);
  const VarDecl *absl_nullable SubjectGiven(const clang::DynTypedNode &user,
                                            const FunctionDecl *absl_nonnull f);
  const Expr *absl_nullable ContainedPointer(const Expr *absl_nonnull init,
                                             const FunctionDecl *absl_nonnull f,
                                             int64_t &offset);
  std::optional<Name> NameOfOuter(const Expr *absl_nonnull init,
                                  const FunctionDecl *absl_nonnull f,
                                  const Names &names);
  std::optional<Way> SubjectWay(const VarDecl *absl_nonnull var,
                                const FunctionDecl *absl_nonnull f);
  const Names &NamesOf(const FunctionDecl *absl_nonnull f);
  bool IsSubject(const Expr *absl_nonnull arg,
                 const FunctionDecl *absl_nullable f);
  std::vector<const clang::DeclRefExpr *> RefsNaming(
      const VarDecl *absl_nonnull subject, const FunctionDecl *absl_nonnull f);
  std::vector<const VarDecl *> Roots(const FunctionDecl *absl_nonnull f);
  bool Invariant(const VarDecl *absl_nonnull var,
                 const FunctionDecl *absl_nonnull f);
  const Summary &SummaryFor(Key key);
  std::vector<const Stmt *> SendSites(const FunctionDecl *absl_nonnull f);
  void ClosureRows(const std::string &where, const FunctionDecl *absl_nonnull f,
                   const std::vector<const Stmt *> &sites,
                   absl::btree_set<std::string> &rows);
  void AddressTakenRows(std::string_view kernel, std::string_view root,
                        absl::btree_set<std::string> &rows);
  bool MaySend(const FunctionDecl *absl_nonnull fn);
  void CallClosureRows(const std::string &where,
                       const FunctionDecl *absl_nonnull f,
                       const std::vector<const Stmt *> &sites,
                       const clang::CallExpr *absl_nonnull call,
                       absl::btree_set<std::string> &rows);
  bool RowsOfKept(const std::string &where, const FunctionDecl *absl_nonnull f,
                  const std::vector<const Stmt *> &sites,
                  const clang::CallExpr *absl_nonnull call, unsigned index,
                  absl::btree_set<std::string> &rows);
  std::string StoreUse(const clang::BinaryOperator *absl_nonnull store,
                       const FunctionDecl *absl_nullable f,
                       ASTContext &context);
  const Expr *absl_nullable Unmatched(const clang::CallExpr *absl_nonnull call,
                                      const FunctionDecl *absl_nullable f);
  std::string RequestUse(const Stmt *absl_nonnull s,
                         const FunctionDecl *absl_nullable f,
                         ASTContext &context);
  void RequestRows(const std::string &where,
                   const FunctionDecl *absl_nullable f, const Nodes &nodes,
                   const std::vector<const Stmt *> &sites, ASTContext &context,
                   absl::btree_set<std::string> &rows);
  void RowsOfDeclaration(const std::string &where,
                         const clang::Decl *absl_nonnull decl,
                         ASTContext &context,
                         absl::btree_set<std::string> &rows);

  Plan BuildPlan(const FunctionDecl *absl_nonnull f,
                 const VarDecl *absl_nonnull subject);
  void Resolve(Plan &plan, const FunctionDecl *absl_nonnull f) const;
  bool Sends(const Action &action) const;
  Action UseOf(const clang::DeclRefExpr *absl_nonnull ref,
               const FunctionDecl *absl_nonnull f, const Stmt *&key);
  Action PointerStore(const clang::DeclRefExpr *absl_nonnull ref,
                      const Name &name, const FunctionDecl *absl_nonnull f,
                      const Stmt *&key);
  Action ObjectUse(const Expr *absl_nonnull object,
                   const VarDecl *absl_nonnull subject,
                   const FunctionDecl *absl_nonnull f, const Stmt *&key);
  Action NeighbourUse(const Expr *absl_nonnull at, const Name &name,
                      const FunctionDecl *absl_nonnull f, const Stmt *&key);
  Action NeighbourAddress(const Expr *absl_nonnull e, const Name &name,
                          const FunctionDecl *absl_nonnull f, const Stmt *&key);
  bool IsElementValue(const Expr *absl_nonnull lhs,
                      const VarDecl *absl_nonnull subject,
                      const FunctionDecl *absl_nonnull f);
  bool Contained(const clang::ParmVarDecl *absl_nonnull param,
                 const FunctionDecl *absl_nonnull f);
  Action AddressUse(const Expr *absl_nonnull e,
                    const VarDecl *absl_nonnull subject,
                    const FunctionDecl *absl_nonnull f, const Stmt *&key);
  std::optional<Action> Keeping(const Expr *absl_nonnull e,
                                const FunctionDecl *absl_nonnull f,
                                const Stmt *&key);
  clang::QualType HolderNamed(const Expr *absl_nonnull e, const Name &name);
  Action CallUse(const clang::CallExpr *absl_nonnull call,
                 const Expr *absl_nonnull e,
                 const FunctionDecl *absl_nonnull f);

  bool FieldUnchanged(const clang::FieldDecl *absl_nonnull field,
                      const FunctionDecl *absl_nonnull f);
  // The path `e` names, with `last` after it when given (a qstr's name).
  std::optional<Path> PathOf(
      const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f,
      const clang::FieldDecl *absl_nullable last = nullptr);
  size_t ConditionOf(const Expr *absl_nonnull load);
  const Expr *absl_nullable VariableTested(const Expr *absl_nonnull cond,
                                           const FunctionDecl *absl_nonnull f);
  std::string Literal(const Expr *absl_nonnull cond,
                      const FunctionDecl *absl_nonnull f);
  const clang::FieldDecl *absl_nullable FieldTested(
      const Expr *absl_nonnull load, bool zero,
      const VarDecl *absl_nonnull local, int64_t sent,
      const FieldStores &stores, const Stmt *absl_nonnull site,
      const FunctionDecl *absl_nonnull f);
  std::string Resolved(std::string_view literal, const Fields &fields,
                       const Stmt *absl_nonnull site, const Plan &plan,
                       const FunctionDecl *absl_nonnull f);
  const std::vector<Edge> &Edges(const clang::CFGBlock &block,
                                 const FunctionDecl *absl_nonnull f);
  std::optional<Value> StringSize(const Expr *absl_nonnull e,
                                  const FunctionDecl *absl_nonnull f);
  Value StringOf(const Expr *absl_nonnull e,
                 const FunctionDecl *absl_nonnull f);
  Value ElementValue(const Expr *absl_nonnull e,
                     const FunctionDecl *absl_nonnull f, const Plan &plan);
  std::optional<Value> SizeBeside(const Action &action,
                                  const FunctionDecl *absl_nonnull f,
                                  const Plan &plan);
  Value Classify(const Expr *absl_nonnull e,
                 const FunctionDecl *absl_nonnull f);
  std::vector<std::pair<Value, Guards>> Arms(
      const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f);
  std::vector<std::pair<Value, Guards>> Alternatives(
      const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f);
  std::vector<std::pair<Value, Guards>> ValuesStored(
      const Action &action, const Stmt *absl_nonnull s,
      const FunctionDecl *absl_nonnull f, const Plan &plan);
  const std::vector<std::pair<Value, Guards>> &ValuesOf(
      const Action &action, const Stmt *absl_nonnull s,
      const FunctionDecl *absl_nonnull f, const Plan &plan);
  Shapes ApplyStore(const Action &action, const Stmt *absl_nonnull s,
                    const FunctionDecl *absl_nonnull f, const Plan &plan,
                    const Shapes &state);
  Shapes ApplyNeighbour(const Action &action,
                        const FunctionDecl *absl_nonnull f,
                        const Shapes &state);
  Fields CountedAsSent(Fields fields);

  // Objects whose pointer is kept in memory (O23).
  std::optional<KeptRecord> KeptIn(clang::QualType pointer);
  std::optional<Taken> TakenFrom(const Expr *absl_nonnull e,
                                 const FunctionDecl *absl_nonnull f);
  std::optional<Taken> TakenPart(const Expr *absl_nonnull lvalue);
  std::vector<std::string> RecordsDown(clang::QualType from, size_t left);
  clang::QualType HolderIn(clang::QualType type);
  void FindKeepable();
  std::vector<Used> PointersUsed(const FunctionDecl *absl_nonnull f);
  bool MayShare(clang::QualType a, clang::QualType b);
  bool Acts(const Handle &handle);
  Reached ReachedBy(const clang::MemberExpr *absl_nonnull member,
                    const KeptRecord &kept, ASTContext &context);
  std::optional<std::string> OtherPointer(const Used &one,
                                          const std::vector<Used> &used,
                                          const std::vector<Handle> &handles);
  void FindMixed(const std::vector<const FunctionDecl *> &functions);
  bool Freeing(const Key &key);
  void NoteFreeing(const FunctionDecl *absl_nonnull completion);
  void FindFreeing();
  bool NamesCompletion(const FunctionDecl *absl_nonnull f);
  void SaturateAll(std::string_view why);
  bool IsIdle(const Plan &plan) const;
  void StoreBeside(const Plan &plan, const FunctionDecl *absl_nonnull f);
  std::vector<std::string> RecordsOf(const Root &root);
  void SettleRoot(const Root &root);
  void SettleKept();
  bool HandlesKept(const FunctionDecl *absl_nonnull f);
  std::vector<const FunctionDecl *> Callees(const FunctionDecl *absl_nonnull f);
  bool TouchesKept(const clang::CallExpr *absl_nonnull call);
  bool ReachesKept(const FunctionDecl *absl_nonnull body);
  bool IsRequests(const Expr *absl_nonnull e,
                  const FunctionDecl *absl_nonnull f);
  void RefuseRequests(const FunctionDecl *absl_nonnull f);
  void RefuseElsewhere(const FunctionDecl *absl_nonnull f);
  bool Leaves(const FunctionDecl *absl_nonnull f,
              const VarDecl *absl_nonnull subject, const Plan &plan);
  bool CountsSize(const Action &action) const;
  void FindSent();
  bool EndFrees(const Fields &fields) const;
  void AddClears(const VarDecl *absl_nonnull subject,
                 const FunctionDecl *absl_nonnull f, Plan &plan,
                 std::vector<const Stmt *> &keys);
  void Join(const Shapes &shapes);
  Shapes Found(const Shapes &shapes);
  Fields AsFound(const Fields &fields, bool finished);
  Shapes Unnamed(const Shapes &shapes, const FunctionDecl *absl_nonnull f);
  void NoteCompleted(const std::vector<SendSite> &sends,
                     const FunctionDecl *absl_nonnull f);
  void FindCompletions();
  void AddCompletions(const FunctionDecl *absl_nonnull f, bool as_completion);
  void Complete(Completed &completion);
  void RefuseUnrecognised();
  void RefuseGiven(const VarDecl *absl_nonnull var, ASTContext &context);
  std::string HeldElsewhere(clang::QualType type, bool pointed);
  std::vector<clang::QualType> PartsOf(clang::QualType type, bool whole);
  std::string ReachedElsewhere(const Expr *absl_nonnull e);
  void Keep(const Shapes &shapes, const FunctionDecl *absl_nonnull f);
  void Saturate(const std::string &record, std::string_view why);
  void LetOthersRun(const clang::CallExpr *absl_nonnull call, Shapes &state,
                    FlowResult &result);
  std::vector<Outcome> GivenByCallers(const Fields &fields,
                                      const FunctionDecl *absl_nonnull f);
  bool IsHandle(const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f);
  void MakeUnfollowed(const Expr *absl_nonnull e, const KeptRecord &kept,
                      const FunctionDecl *absl_nonnull f);
  void KeepMade(const FunctionDecl *absl_nonnull body,
                const std::string &record);
  absl::flat_hash_set<const Stmt *> GivenNew(
      const FunctionDecl *absl_nonnull f);
  std::vector<Handle> HandlesOf(const FunctionDecl *absl_nonnull f);
  Handled UseOfPointer(const Expr *absl_nonnull e, bool part,
                       const FunctionDecl *absl_nonnull f);
  Handled UseOfMember(const clang::MemberExpr *absl_nonnull member,
                      const KeptRecord &kept,
                      const FunctionDecl *absl_nonnull f);
  Handled UseOf(const Handle &handle);
  void ApplyHandle(const Handle &handle);
  void LoadsValue(const std::string &record,
                  const FunctionDecl *absl_nonnull f);
  void StoreOverlaid(const std::string &record,
                     const clang::FieldDecl *absl_nonnull member);
  void Leak(const std::string &record, clang::QualType holder,
            const Name &name);
  FlowResult RunOnKept(const clang::CallExpr *absl_nonnull call, unsigned index,
                       const std::string &record,
                       const FunctionDecl *absl_nonnull f);
  Plan RootPlan(const FunctionDecl *absl_nonnull f,
                const VarDecl *absl_nonnull var);
  FlowResult RootFlow(const FunctionDecl *absl_nonnull f,
                      const VarDecl *absl_nonnull var, const Plan &plan);
  Fields InitialFields(const VarDecl *absl_nonnull subject);

  const VarDecl *absl_nullable UnchangedInteger(
      const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f);
  const VarDecl *absl_nullable PlainInteger(const Expr *absl_nonnull e,
                                            const FunctionDecl *absl_nonnull f);
  LocalUse UseOfLocal(const clang::DeclRefExpr *absl_nonnull ref,
                      const Plan &plan, const FunctionDecl *absl_nonnull f);
  std::optional<FieldStores> StoresOf(const VarDecl *absl_nonnull local,
                                      const Plan &plan,
                                      const FunctionDecl *absl_nonnull f);
  Held HeldAt(const Stmt *absl_nonnull site, const VarDecl *absl_nonnull local,
              const FieldStores &stores, const FunctionDecl *absl_nonnull f);
  ValueUses ValuesUsed(const Plan &plan) const;
  const clang::FieldDecl *absl_nullable ReadBack(
      const Value &v, const VarDecl *absl_nonnull local,
      const FieldStores &stores, const Stmt *absl_nonnull site, int64_t sent,
      const FunctionDecl *absl_nonnull f);
  bool HoldsSince(const Stmt *absl_nonnull from, const Stmt *absl_nonnull site,
                  const clang::FieldDecl *absl_nonnull field,
                  const VarDecl *absl_nonnull local, const FieldStores &stores,
                  bool once, const FunctionDecl *absl_nonnull f);
  Fields Counted(Fields fields, const Stmt *absl_nonnull site, const Plan &plan,
                 const FunctionDecl *absl_nonnull f);

  std::vector<Outcome> WithNumbers(const Fields &fields,
                                   const FunctionDecl *absl_nonnull callee,
                                   const clang::CallExpr *absl_nonnull call,
                                   const FunctionDecl *absl_nonnull f);
  Value StringGiven(const Value &v, const FunctionDecl *absl_nonnull callee,
                    const clang::CallExpr *absl_nonnull call,
                    const FunctionDecl *absl_nonnull f);
  Shapes Returned(const Shapes &shapes, const Guards &guards,
                  const FunctionDecl *absl_nonnull callee,
                  const clang::CallExpr *absl_nonnull call,
                  const FunctionDecl *absl_nonnull f);
  const Uses &UsesOf(const FunctionDecl *absl_nonnull f);

  void EscapeRows(const std::string &where, const Plan &plan,
                  const std::vector<const Stmt *> &sites,
                  absl::btree_set<std::string> &rows) const;
  std::vector<const FunctionDecl *> Bodies() const;
  Fields GivenBack(Fields fields);
  Fields Finished(const Fields &fields);
  Chain ChainOf(const Expr *absl_nonnull lvalue);
  Pointee RequestsObject(const Expr *absl_nonnull pointer,
                         const FunctionDecl *absl_nonnull f, Whereabouts where);
  Step StepFrom(const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f,
                Whereabouts where);
  std::vector<Step> StepsFrom(const Expr *absl_nonnull pointer,
                              const FunctionDecl *absl_nonnull f,
                              Whereabouts where, Pointee &pointee);
  bool LeadsToObject(clang::QualType pointer, Whereabouts where);
  std::vector<const Expr *> StoresTo(const VarDecl *absl_nonnull var,
                                     const FunctionDecl *absl_nonnull f);
  bool MayBeRequests(const Pointee &pointee, Whereabouts where);
  bool IsExposed(const Key &param, Whereabouts where);
  const absl::btree_set<Key> &Exposed(Whereabouts where);
  std::vector<int> StoredThrough(const Expr *absl_nonnull lvalue,
                                 const FunctionDecl *absl_nonnull f,
                                 Whereabouts where);
  const Expr *absl_nullable StoredLvalue(const Stmt *absl_nonnull s);
  std::vector<const Expr *> GivenAway(const Stmt *absl_nonnull s,
                                      const FunctionDecl *absl_nonnull f);
  std::vector<int> StoredByOthers(const Stmt *absl_nonnull s,
                                  const FunctionDecl *absl_nonnull f,
                                  Whereabouts where);
  void LookAtDowncasts(const FunctionDecl *absl_nonnull f);
  void AddOthers(const FunctionDecl *absl_nonnull f, Whereabouts where);
  const absl::btree_map<int, std::string> &OthersSlots(Whereabouts where);

  void RunMissing();
  FlowResult Evaluate(const FunctionDecl *absl_nonnull f,
                      const VarDecl *absl_nonnull subject, const Plan &plan,
                      const Shapes &initial);
  void AddUses(const clang::Decl *absl_nonnull decl, ASTContext &context);
  Value Outlived(const Fields &fields) const;
  void SendRows(const std::string &head, const SendSite &send, const Plan &plan,
                bool outlives, const FunctionDecl *absl_nonnull f,
                absl::btree_set<std::string> &rows);
  void ExpandedRows(const std::string &head, const SendSite &send,
                    const Fields &fields, const Guards &guards,
                    const FunctionDecl *absl_nonnull f,
                    absl::btree_set<std::string> &rows);

  void Summarise(std::vector<Key> stack);
  Summary Compute(const FunctionDecl *absl_nonnull body, int param);
  FlowResult Run(const FunctionDecl *absl_nonnull f,
                 const VarDecl *absl_nonnull subject, const Plan &plan,
                 const Shapes &initial);
  void Transfer(const clang::CFGBlock &block,
                const FunctionDecl *absl_nonnull f,
                const VarDecl *absl_nonnull subject, const Plan &plan,
                Shapes &state, FlowResult &result);
  void Perform(const Stmt *absl_nonnull s, const FunctionDecl *absl_nonnull f,
               const Plan &plan, Shapes &state, FlowResult &result);
  bool IsByName(const VarDecl *absl_nonnull var,
                const FunctionDecl *absl_nonnull f);
  void AddValue(const Expr *absl_nonnull value,
                const FunctionDecl *absl_nonnull f, const Plan &plan,
                ResultStep &step);
  void NoteResult(const Stmt *absl_nonnull s,
                  const FunctionDecl *absl_nonnull f, const Plan &plan,
                  Shapes &state);
  void Apply(const Action &action, const Stmt *absl_nonnull s,
             const FunctionDecl *absl_nonnull f, const Plan &plan,
             Shapes &state, FlowResult &result);
  void ApplyPointer(const Action &action, const FunctionDecl *absl_nonnull f,
                    const Plan &plan, Shapes &state, FlowResult &result);
  size_t WaySize(const VarDecl *absl_nonnull param);
  Fields AfterCall(const Fields &left, const Fields &before,
                   const Called &called);
  void ApplyCall(const Action &action, const Stmt *absl_nonnull s,
                 const FunctionDecl *absl_nonnull f, clang::QualType holder,
                 Shapes &state, FlowResult &result);

  void RowsOfRoot(const std::string &where, const FunctionDecl *absl_nonnull f,
                  const VarDecl *absl_nonnull var,
                  const std::vector<const Stmt *> &sites,
                  absl::btree_set<std::string> &rows);
  void RowsOfFunction(const std::string &where,
                      const FunctionDecl *absl_nonnull f,
                      absl::btree_set<std::string> &rows);

  std::span<ASTContext *const> units_;
  const SliceOptions &options_;
  absl::btree_map<Key, Summary> summaries_;
  // The definitions with external linkage of every unit, by symbol (O6);
  // null for a symbol that is a static function's in some unit, where a
  // reference by a label means that one and in another unit does not.
  absl::btree_map<std::string, const FunctionDecl *> definitions_;
  // Owned apart: FactsOf, NamesOf and WayFrom hand out references that later
  // inserts keep.
  absl::flat_hash_map<const FunctionDecl *, std::unique_ptr<Facts>> facts_;
  absl::flat_hash_map<const FunctionDecl *, std::unique_ptr<Names>> names_;
  absl::flat_hash_map<const clang::RecordDecl *,
                      std::unique_ptr<std::optional<Way>>>
      ways_;
  // The edges out of each block, and the values each store in one object's plan
  // may store. Owned apart, as FactsOf's.
  absl::flat_hash_map<const clang::CFGBlock *,
                      std::unique_ptr<std::vector<Edge>>>
      edges_;
  absl::flat_hash_map<std::pair<const Stmt *, const VarDecl *>,
                      std::unique_ptr<std::vector<std::pair<Value, Guards>>>>
      values_;
  // What each callee gave from each shape it was run from (O13), and the runs
  // the last one asked for and did not find.
  absl::btree_map<CalleeRun, FlowResult> runs_;
  std::vector<CalleeRun> missing_;
  // The uses of every function by symbol, read when one is first asked for:
  // empty until then, as every unit that has a send has a call.
  absl::flat_hash_map<std::string, Uses> uses_;
  // The parameters that may point to an object a request holds, and the slots
  // of it that may be stored in, once they are asked for, by where it is (O21).
  std::array<absl::btree_set<Key>, kWhereabouts> exposed_;
  std::array<absl::btree_map<int, std::string>, kWhereabouts> others_;
  std::array<bool, kWhereabouts> exposed_asked_ = {};
  std::array<bool, kWhereabouts> others_asked_ = {};
  // The pointer whose object each function that makes one returns (O22).
  absl::flat_hash_map<const FunctionDecl *, const VarDecl *> makers_;
  // The pointers container_of takes to give another name (O22; and null, which
  // is none), and those it takes to give a pointer to a carrier, once
  // OthersSlots has looked.
  absl::flat_hash_set<const Expr *> downcasts_;
  absl::flat_hash_set<const Expr *> outward_;
  // The records some object of which is made and kept in memory, and the shapes
  // such an object may have whenever a function takes its pointer from there
  // (O23), with whether they grew; the completions that may do something to
  // one; the symbols of those that free their object on every path; the places
  // beside an object whose address is kept; the calls that clear a followed
  // object by another pointer to it; and the functions with two pointers that
  // may be to one object, where one stores.
  absl::btree_set<std::string> keepable_;
  // Of each of those, itself and the ones it is in or holds: a pointer to one
  // may be to an object that is found by one to another.
  absl::btree_map<std::string, absl::btree_set<std::string>> alike_;
  absl::btree_map<std::string, Shapes> kept_;
  bool kept_changed_ = false;
  std::vector<Completed> completions_;
  absl::btree_set<std::string> freeing_;
  absl::btree_set<Place> leaked_;
  // HeldElsewhere's answers.
  absl::flat_hash_map<const clang::Type *, std::string> held_elsewhere_;
  absl::flat_hash_set<const Stmt *> cleared_;
  absl::flat_hash_map<const FunctionDecl *, std::string> mixed_;
  absl::flat_hash_map<const FunctionDecl *, bool> touches_;
  absl::flat_hash_set<const FunctionDecl *> by_pointer_;
  // The structs beside an object that are sent (FindSent).
  absl::btree_set<Place> sent_;
  // The loads of the variables some condition tests, and the place of each.
  std::vector<const Expr *> conditions_;
  absl::flat_hash_map<const Stmt *, size_t> condition_of_;
  std::string root_;  // stripped from file names (Rows)
};

// The symbol the assembler knows `f` by: the label an asm or a `#pragma
// redefine_extname` gives any of its declarations, else its name (Mangle.cpp,
// mangleName; a \1 before a label is LLVM's mark for a name taken as it is).
std::string Symbol(const FunctionDecl *absl_nonnull f) {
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
const FunctionDecl *absl_nonnull Engine::Definition(
    const FunctionDecl *absl_nonnull f) const {
  if (f->getDefinition() != nullptr) {
    return f->getDefinition();
  }
  auto it = definitions_.find(Symbol(f));
  return f->isExternallyVisible() && it != definitions_.end() &&
                 it->second != nullptr
             ? it->second
             : f;
}

const Facts &Engine::FactsOf(const FunctionDecl *absl_nonnull f) {
  auto it = facts_.find(f);
  if (it == facts_.end()) {
    it = facts_.emplace(f, std::make_unique<Facts>(FactsOfFunction(f))).first;
  }
  return *it->second;
}

const Summary &Engine::SummaryFor(Key key) {
  Summarise({key});
  return summaries_.find(key)->second;
}

// Every reference to `var` in all of `f`, by the census (step 1), but one in an
// operand that is not evaluated, which is no use of it (O12).
std::vector<const clang::DeclRefExpr *> Engine::RefsTo(
    const VarDecl *absl_nonnull var, const FunctionDecl *absl_nonnull f) {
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

// The way from a `type` to the object it holds (FindWay), read once for each
// record.
const std::optional<Way> &Engine::WayFrom(clang::QualType type) {
  auto [it, fresh] =
      ways_.try_emplace(type.getCanonicalType()->getAsRecordDecl());
  if (fresh) {
    it->second = std::make_unique<std::optional<Way>>(FindWay(type));
  }
  return *it->second;
}

// Whether `type` points to a carrier: a struct fuse_args, or a struct that
// holds one a way leads to.
bool Engine::IsCarrierPointer(clang::QualType type) {
  return type->isPointerType() && WayFrom(type->getPointeeType()).has_value();
}

// A root: a carrier of automatic storage, a local or a parameter by value
// (design: "Subjects").
bool Engine::IsRoot(const VarDecl *absl_nonnull var) {
  return var->hasLocalStorage() && WayFrom(var->getType()).has_value();
}

// Whether every use of `var` in `f` loads it.
bool Engine::OnlyLoaded(const VarDecl *absl_nonnull var,
                        const FunctionDecl *absl_nonnull f) {
  return absl::c_all_of(RefsTo(var, f),
                        [&](const clang::DeclRefExpr *absl_nonnull ref) {
                          return IsLoad(ParentStmt(ref, f->getASTContext()));
                        });
}

// What the pointer stores of one name do, by the element of the CFG that does
// it (NameAssigned): make it the object's name, or take that away.
using NameStores = absl::flat_hash_map<const Stmt *, bool>;

// Whether `named` holds at the end of `block`, given that it does or does not
// at its start; nothing when a load in it is of no name.
std::optional<bool> NamedAfter(const clang::CFGBlock &block, bool named,
                               const NameStores &stores,
                               const absl::flat_hash_set<const Stmt *> &loads) {
  for (const clang::CFGElement &element : block) {
    const Stmt *s = element.castAs<clang::CFGStmt>().getStmt();
    if (loads.contains(s) && !named) {
      return std::nullopt;
    }
    auto it = stores.find(s);
    named = it == stores.end() ? named : it->second;
  }
  return named;
}

// Whether every path of `cfg` to each of `loads` ran an element of `stores`
// that gives the name after any that takes it away: a must-analysis from false
// at the entry, a worklist whose states only fall.
bool NamedAtEach(const clang::CFG &cfg, const NameStores &stores,
                 const absl::flat_hash_set<const Stmt *> &loads) {
  absl::btree_map<unsigned, bool> in = {{cfg.getEntry().getBlockID(), false}};
  std::vector<const clang::CFGBlock *> work = {&cfg.getEntry()};
  while (!work.empty()) {
    const clang::CFGBlock *block = work.back();
    work.pop_back();
    std::optional<bool> after =
        NamedAfter(*block, in.find(block->getBlockID())->second, stores, loads);
    if (!after) {
      return false;
    }
    bool named = *after;
    for (const clang::CFGBlock *target : Successors(*block)) {
      auto [it, fresh] = in.try_emplace(target->getBlockID(), named);
      bool falls = it->second && !named;
      it->second = it->second && named;
      if (fresh || falls) {
        work.push_back(target);
      }
    }
  }
  return true;
}

// Whether `a` and `b` are the same part of one object, or of what is beside it.
bool SameName(const Name &a, const Name &b) {
  return std::tie(a.subject, a.way, a.place) ==
         std::tie(b.subject, b.way, b.place);
}

// What each of `given`, values of the pointer type `type`, is the address of,
// when that is one part of one thing `names` has; nothing when it is not, or
// there is none.
std::optional<Name> OneName(const std::vector<const Expr *> &given,
                            clang::QualType type, const Names &names) {
  std::optional<Name> name;
  for (const Expr *value : given) {
    bool same_type = ASTContext::hasSameUnqualifiedType(
        value->IgnoreParenImpCasts()->getType(), type);
    std::optional<Name> one =
        same_type ? NameOfPointer(value, names) : std::nullopt;
    if (!one || (name && !SameName(*name, *one))) {
      name.reset();
      return name;
    }
    name = std::move(one);
  }
  return name;
}

// The declaration of `var` among the elements of `cfg`, where its lifetime
// begins again; null when there is none (a parameter's).
const Stmt *absl_nullable DeclarationOf(const VarDecl *absl_nonnull var,
                                        const clang::CFG &cfg) {
  for (const clang::CFGBlock *block : cfg) {
    for (const clang::CFGElement &element : *block) {
      const auto *decl = llvm::dyn_cast<clang::DeclStmt>(
          element.castAs<clang::CFGStmt>().getStmt());
      if (decl != nullptr && *decl->decl_begin() == var) {
        return decl;
      }
    }
  }
  return nullptr;
}

// What `var`, a local pointer, names, when it is given by assignments, each the
// address of one part of what holds one object, or of what is beside it (O17).
// The object is another each time its own variable is declared or stored in, so
// each load of `var` must come after such an assignment with none of those
// between, on every path (NamedAtEach). A load the CFG does not hold is not
// known to.
std::optional<Name> Engine::NameAssigned(const VarDecl *absl_nonnull var,
                                         const FunctionDecl *absl_nonnull f,
                                         const Names &names) {
  const Facts &facts = FactsOf(f);
  ASTContext &context = f->getASTContext();
  if (!facts.refused.empty()) {
    return std::nullopt;
  }
  // Each value it is given, by its declaration or a plain store.
  std::vector<const Expr *> given;
  NameStores stores;
  absl::flat_hash_set<const Stmt *> loads;
  stores.emplace(DeclarationOf(var, *facts.cfg), var->hasInit());
  if (var->hasInit()) {
    given.push_back(var->getInit());
  }
  for (const clang::DeclRefExpr *ref : RefsTo(var, f)) {
    const Stmt *parent = ParentStmt(ref, context);
    const clang::BinaryOperator *assign = Assignment(parent);
    if (IsLoad(parent)) {
      loads.insert(parent);
      continue;
    }
    if (assign == nullptr || assign->getOpcode() != clang::BO_Assign ||
        !ValueUnused(assign, context)) {
      return std::nullopt;
    }
    stores.emplace(assign, true);
    given.push_back(assign->getRHS());
  }
  std::optional<Name> name = OneName(given, var->getType(), names);
  if (!name || !absl::c_all_of(loads, [&](const Stmt *absl_nonnull load) {
        return facts.elements.contains(load);
      })) {
    return std::nullopt;
  }
  const VarDecl *subject = name->subject;
  stores.emplace(DeclarationOf(subject, *facts.cfg), false);
  for (const clang::DeclRefExpr *ref : RefsTo(subject, f)) {
    const Stmt *parent = ParentStmt(ref, context);
    if (Assignment(parent) != nullptr) {
      stores.insert_or_assign(parent, false);
    }
  }
  return NamedAtEach(*facts.cfg, stores, loads) ? name : std::nullopt;
}

// The one arm of the conditional `e` that is not NULL, or `e` when it is no
// such conditional: a pointer that is one or the other is the first wherever
// what it points to is used, as NULL points to nothing (C11 6.5.3.2p4).
const Expr *absl_nullable ButNull(const Expr *absl_nonnull e,
                                  ASTContext &context) {
  while (const auto *chosen = llvm::dyn_cast<clang::ConditionalOperator>(
             e->IgnoreParenImpCasts())) {
    if (IsNull(chosen->getFalseExpr(), context)) {
      e = chosen->getTrueExpr();
    } else if (IsNull(chosen->getTrueExpr(), context)) {
      e = chosen->getFalseExpr();
    } else {
      break;
    }
  }
  return e;
}

// The parent of `e` past the conditionals of which it is the arm that is not
// NULL (ButNull).
clang::DynTypedNode ParentButNull(const Expr *absl_nonnull e,
                                  ASTContext &context) {
  clang::DynTypedNode node = Parent(e, context);
  const auto *chosen = node.get<clang::ConditionalOperator>();
  while (chosen != nullptr && chosen->getCond()->IgnoreParens() != e &&
         ButNull(chosen, context)->IgnoreParens() == e) {
    node = Parent(chosen, context);
    chosen = node.get<clang::ConditionalOperator>();
  }
  return node;
}

// What `var`, a local pointer, names, when it is another name (O17): its
// initialiser is the address of a part of what holds the object, or of what is
// beside it, or one of `names` that is a pointer, of the very type it points
// to; and it is only ever loaded. What a name points to is the same in the
// whole function, so the initialiser gives one value whenever it runs.
std::optional<Name> Engine::NameGiven(const VarDecl *absl_nonnull var,
                                      const FunctionDecl *absl_nonnull f,
                                      const Names &names) {
  if (!var->getType()->isPointerType() || !var->hasLocalStorage() ||
      llvm::isa<clang::ParmVarDecl>(var) ||
      var->hasAttr<clang::AsmLabelAttr>()) {
    return std::nullopt;
  }
  if (!var->hasInit() || !OnlyLoaded(var, f)) {
    return NameAssigned(var, f, names);
  }
  const Expr *init =
      ButNull(var->getInit(), f->getASTContext())->IgnoreParenImpCasts();
  if (!init->getType()->isPointerType() ||
      !ASTContext::hasSameUnqualifiedType(init->getType()->getPointeeType(),
                                          var->getType()->getPointeeType())) {
    return std::nullopt;
  }
  std::optional<Name> name = NameOfPointer(init, names);
  if (!name) {
    name = NameOfOuter(init, f, names);
  }
  // What is reached from a pointer that may be given another object is not one.
  const VarDecl *subject = name ? name->subject : nullptr;
  if (subject == nullptr ||
      (subject->getType()->isPointerType() && !Invariant(subject, f))) {
    name.reset();
    return name;
  }
  // Only now is the conversion the name's, and no escape (AddressUse).
  int64_t offset = 0;
  downcasts_.insert(ContainedPointer(init, f, offset));
  return name;
}

// What the kernel's container_of (include/linux/container_of.h, v6.12, v6.18
// and v7.3) subtracts an offset from, in a statement expression whose value is
// `(TYPE *)((void *)PTR - OFFSET)`: PTR, itself or in a variable of its own
// that is only that; null when `init` is anything else.
const Expr *absl_nullable Engine::ContainedPointer(
    const Expr *absl_nonnull init, const FunctionDecl *absl_nonnull f,
    int64_t &offset) {
  const auto *block = llvm::dyn_cast<clang::StmtExpr>(init);
  const auto *value =
      block == nullptr
          ? nullptr
          : llvm::dyn_cast_or_null<Expr>(block->getSubStmt()->body_back());
  const auto *cast =
      value == nullptr
          ? nullptr
          : llvm::dyn_cast<clang::CStyleCastExpr>(value->IgnoreParens());
  const auto *minus = cast == nullptr
                          ? nullptr
                          : llvm::dyn_cast<clang::BinaryOperator>(
                                cast->getSubExpr()->IgnoreParenImpCasts());
  if (minus == nullptr || minus->getOpcode() != clang::BO_Sub ||
      !minus->getType()->isVoidPointerType()) {
    return nullptr;
  }
  offset = Int(minus->getRHS(), f->getASTContext()).value_or(-1);
  const Expr *from = minus->getLHS()->IgnoreParenImpCasts();
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(from);
  const auto *held =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  if (held != nullptr && held->hasInit() && RefsTo(held, f).size() == 1) {
    from = held->getInit()->IgnoreParenImpCasts();
  }
  const auto *bytes = llvm::dyn_cast<clang::CStyleCastExpr>(from);
  return bytes == nullptr ? nullptr : bytes->getSubExpr()->IgnoreParens();
}

// What `init` names when it is container_of from a pointer to a part of what
// holds an object, to a struct that holds that part where the offset says: the
// object from further out (O22). A pointer to anything else would be the
// kernel's own fault, as it is in container_of.
std::optional<Name> Engine::NameOfOuter(const Expr *absl_nonnull init,
                                        const FunctionDecl *absl_nonnull f,
                                        const Names &names) {
  int64_t offset = 0;
  const Expr *inner = ContainedPointer(init, f, offset);
  std::optional<Name> name =
      inner == nullptr ? std::nullopt : NameOfPointer(inner, names);
  std::optional<Way> outer = WayFrom(init->getType()->getPointeeType());
  if (!name || !name->place.empty() || !outer ||
      name->way.size() > outer->size() ||
      !std::equal(name->way.rbegin(), name->way.rend(), outer->rbegin())) {
    return std::nullopt;
  }
  Way way = *std::move(outer);
  const ASTContext &context = f->getASTContext();
  uint64_t bits = 0;
  for (const clang::FieldDecl *field :
       std::span(way).first(way.size() - name->way.size())) {
    bits += context.getFieldOffset(field);
  }
  if (offset < 0 ||
      bits != static_cast<uint64_t>(offset) * context.getCharWidth()) {
    return std::nullopt;
  }
  return Name{.subject = name->subject, .way = std::move(way)};
}

// The way from the subject `var` of `f` to its object: from a root, or from
// what a parameter of `f` points to (a body may declare another function's: a
// prototype's). Nothing when `var` is no subject.
std::optional<Way> Engine::SubjectWay(const VarDecl *absl_nonnull var,
                                      const FunctionDecl *absl_nonnull f) {
  if (IsRoot(var)) {
    return WayFrom(var->getType());
  }
  if (!IsCarrierPointer(var->getType())) {
    return std::nullopt;
  }
  bool subject = llvm::isa<clang::ParmVarDecl>(var) ? var->getDeclContext() == f
                                                    : IsHeapRoot(var, f);
  return subject ? WayFrom(var->getType()->getPointeeType()) : std::nullopt;
}

// Whether `subject`, a root or a parameter, is a root whose object is on the
// heap: a pointer that is no parameter.
bool OnHeap(const VarDecl *absl_nonnull subject) {
  return subject->getType()->isPointerType() &&
         !llvm::isa<clang::ParmVarDecl>(subject);
}

// Whether `var`, a local pointer, is a root on the heap (O22): each store to it
// gives it a new object of zeros or none, some an object, and every other use
// loads it.
bool Engine::IsHeapRoot(const VarDecl *absl_nonnull var,
                        const FunctionDecl *absl_nonnull f) {
  clang::QualType object = var->getType()->getPointeeType();
  std::vector<const Expr *> given = StoresTo(var, f);
  auto kind = [&](const Expr *absl_nonnull e) {
    return MadeBy(e, object, f).kind;
  };
  return var->hasLocalStorage() && !var->hasAttr<clang::AsmLabelAttr>() &&
         absl::c_none_of(given,
                         [&](const Expr *absl_nonnull e) {
                           return kind(e) == Made::Kind::kUnknown;
                         }) &&
         absl::c_any_of(given, [&](const Expr *absl_nonnull e) {
           return kind(e) != Made::Kind::kNone;
         });
}

// What the pointer `e` in `f` points to, for one to an `object`.
Made Engine::MadeBy(const Expr *absl_nonnull e, clang::QualType object,
                    const FunctionDecl *absl_nonnull f) {
  if (IsNull(e, f->getASTContext())) {
    return {.kind = Made::Kind::kNone};
  }
  if (IsZeroed(e, object, f)) {
    return {.kind = Made::Kind::kZeroed};
  }
  const auto *call = llvm::dyn_cast<clang::CallExpr>(e->IgnoreParenImpCasts());
  const FunctionDecl *callee =
      call == nullptr ? nullptr : call->getDirectCallee();
  bool made =
      callee != nullptr &&
      ASTContext::hasSameUnqualifiedType(
          callee->getReturnType(), f->getASTContext().getPointerType(object)) &&
      MadeIn(Definition(callee)) != nullptr;
  if (made) {
    return {.kind = Made::Kind::kByCallee, .call = call};
  }
  std::optional<Taken> taken = TakenFrom(e, f);
  return taken ? Made{.kind = Made::Kind::kTaken,
                      .record = std::move(taken->record)}
               : Made{};
}

// The one variable whose value each return of the function with these `nodes`
// gives, but those of NULL; null when there is none.
const VarDecl *absl_nullable VariableReturned(const Nodes &nodes,
                                              ASTContext &context) {
  absl::flat_hash_set<const VarDecl *> returned;
  for (const Stmt *s : nodes.stmts) {
    const auto *back = llvm::dyn_cast<clang::ReturnStmt>(s);
    const Expr *value = back == nullptr ? nullptr : back->getRetValue();
    if (value != nullptr && !IsNull(value, context)) {
      const auto *ref =
          llvm::dyn_cast<clang::DeclRefExpr>(value->IgnoreParenImpCasts());
      returned.insert(ref == nullptr ? nullptr
                                     : llvm::dyn_cast<VarDecl>(ref->getDecl()));
    }
  }
  return returned.size() == 1 ? *returned.begin() : nullptr;
}

// The one local pointer whose object `f` returns (FindMakers); null when there
// is none.
const VarDecl *absl_nullable Engine::MadeIn(
    const FunctionDecl *absl_nonnull f) const {
  auto it = makers_.find(f);
  return it == makers_.end() ? nullptr : it->second;
}

// The local pointer whose value each return of `f` gives, or NULL, when every
// store to it is NULL, new zeroed memory or what one of the makers found so far
// returns; null when there is none.
const VarDecl *absl_nullable Engine::MadeSoFar(
    const FunctionDecl *absl_nonnull f) {
  ASTContext &context = f->getASTContext();
  const VarDecl *made = VariableReturned(FactsOf(f).nodes, context);
  if (made == nullptr || !made->hasLocalStorage() ||
      llvm::isa<clang::ParmVarDecl>(made)) {
    return nullptr;
  }
  std::vector<const Expr *> given = StoresTo(made, f);
  std::erase_if(given,
                [&](const Expr *absl_nonnull e) { return IsNull(e, context); });
  bool new_one =
      !given.empty() &&
      absl::c_all_of(given, [&, &engine = *this](const Expr *absl_nonnull e) {
        return IsNew(engine.MadeBy(e, made->getType()->getPointeeType(), f));
      });
  return new_one ? made : nullptr;
}

// Puts in makers_ each function that makes an object and returns it, one that
// has it from another maker after that one: until a round finds none.
void Engine::FindMakers() {
  std::vector<const FunctionDecl *> work = Bodies();
  std::erase_if(work, [&engine = *this](const FunctionDecl *absl_nonnull f) {
    return !engine.IsCarrierPointer(f->getReturnType());
  });
  size_t before = work.size() + 1;
  while (work.size() != before) {
    before = work.size();
    std::erase_if(work, [&engine = *this](const FunctionDecl *absl_nonnull f) {
      const VarDecl *made = engine.MadeSoFar(f);
      if (made != nullptr) {
        engine.makers_.emplace(f, made);
      }
      return made != nullptr;
    });
  }
}

// The expression whose value `e` has, without the statement expressions that
// end in it, and without casts; and the body of the innermost of those, null
// when there is none.
std::pair<const Expr *, const clang::CompoundStmt *> ValueOfBlock(
    const Expr *absl_nonnull e) {
  const clang::CompoundStmt *body = nullptr;
  e = e->IgnoreParenCasts();
  while (const auto *block = llvm::dyn_cast<clang::StmtExpr>(e)) {
    const auto *value =
        llvm::dyn_cast_or_null<Expr>(block->getSubStmt()->body_back());
    if (value == nullptr) {
      break;
    }
    body = block->getSubStmt();
    e = value->IgnoreParenCasts();
  }
  return {e, body};
}

// Whether `e` in `f` is a pointer to new zeroed memory of the size of an
// `object`, or NULL, and the only one: what a statement expression ends in
// (alloc_hooks, include/linux/alloc_tag.h, kzalloc_obj, slab.h) and what each
// store gives a variable that is loaded once are looked through.
bool Engine::IsZeroed(const Expr *absl_nonnull e, clang::QualType object,
                      const FunctionDecl *absl_nonnull f) {
  std::vector<const Expr *> work = {e};
  absl::flat_hash_set<const VarDecl *> seen;
  while (!work.empty()) {
    auto [at, block] = ValueOfBlock(work.back());
    work.pop_back();
    const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(at);
    const auto *var =
        ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
    if (var == nullptr) {
      if (!AllocatesZeros(at, object, f)) {
        return false;
      }
      continue;
    }
    std::vector<const Expr *> given = StoresTo(var, f);
    if (given.empty() || !LoadedOnce(var, block, f) ||
        !seen.insert(var).second) {
      return false;
    }
    absl::c_move(given, std::back_inserter(work));
  }
  return true;
}

// Whether `block` itself declares `var`.
bool Declares(const clang::CompoundStmt *absl_nonnull block,
              const VarDecl *absl_nonnull var) {
  return absl::c_any_of(block->body(), [&](const Stmt *absl_nonnull s) {
    const auto *decl = llvm::dyn_cast<clang::DeclStmt>(s);
    return decl != nullptr && absl::c_linear_search(decl->decls(), var);
  });
}

// Whether `var` is a local whose value is loaded at one place, and no more than
// once for each object it is given. That is so where the CFG runs the load at
// most once. It is so too where the load is the value of the statement
// expression with the body `block`, and that declares the variable: the body is
// left once for each time it is entered, and a variable is a new one each time
// (C11 6.2.4p6). `block` is null when the load is the value of none. A
// parameter's caller, and what is not local, may give it anything.
bool Engine::LoadedOnce(const VarDecl *absl_nonnull var,
                        const clang::CompoundStmt *absl_nullable block,
                        const FunctionDecl *absl_nonnull f) {
  if (!var->hasLocalStorage() || llvm::isa<clang::ParmVarDecl>(var)) {
    return false;
  }
  std::vector<const Stmt *> loads;
  for (const clang::DeclRefExpr *use : RefsTo(var, f)) {
    const Stmt *parent = ParentStmt(use, f->getASTContext());
    if (IsLoad(parent)) {
      loads.push_back(parent);
    }
  }
  const clang::CompoundStmt *body = block;
  return loads.size() == 1 && (FactsOf(f).once.contains(loads[0]) ||
                               (body != nullptr && Declares(body, var)));
}

// Whether `e` is a call of kzalloc's function, by its symbol (v7.3's takes a
// token too, which says where the memory is from), for the size of an `object`,
// with flags that do not ask for memory that is not zeroed: a constant without
// ___GFP_SKIP_ZERO_BIT (include/linux/gfp_types.h), where the unit has that
// enumerator.
bool Engine::AllocatesZeros(const Expr *absl_nonnull e, clang::QualType object,
                            const FunctionDecl *absl_nonnull f) {
  ASTContext &context = f->getASTContext();
  const auto *call = llvm::dyn_cast<clang::CallExpr>(e);
  if (call == nullptr || call->getDirectCallee() == nullptr) {
    return false;
  }
  std::string symbol = Symbol(call->getDirectCallee());
  if (symbol != "kzalloc_noprof" && symbol != "_kzalloc_noprof") {
    return false;
  }
  std::optional<int64_t> flags = Int(call->getArg(1), context);
  int64_t skip = 0;
  for (const clang::NamedDecl *named : context.getTranslationUnitDecl()->lookup(
           &context.Idents.get("___GFP_SKIP_ZERO_BIT"))) {
    if (const auto *bit = llvm::dyn_cast<clang::EnumConstantDecl>(named)) {
      skip = int64_t{1} << bit->getInitVal().getExtValue();
    }
  }
  return flags && (*flags & skip) == 0 &&
         SizeGiven(call->getArg(0), f) ==
             context.getTypeSizeInChars(object).getQuantity();
}

// The size `e` gives, when it is a constant, or a variable that never changes
// whose initialiser is one, or slab.h's size_mul of two; nothing else.
std::optional<int64_t> Engine::SizeGiven(const Expr *absl_nonnull e,
                                         const FunctionDecl *absl_nonnull f) {
  ASTContext &context = f->getASTContext();
  if (std::optional<int64_t> n = Int(e, context)) {
    return n;
  }
  const VarDecl *var = UnchangedInteger(e, f);
  const auto *call = var == nullptr || !var->hasInit()
                         ? nullptr
                         : llvm::dyn_cast<clang::CallExpr>(
                               var->getInit()->IgnoreParenImpCasts());
  if (call == nullptr || call->getDirectCallee() == nullptr ||
      Symbol(call->getDirectCallee()) != "size_mul") {
    return std::nullopt;
  }
  // As small as a struct is large: a product that wraps is none's size.
  std::optional<int64_t> size = Int(call->getArg(0), context);
  bool one = Int(call->getArg(1), context) == 1;
  return one ? size : std::nullopt;
}

// Every variable of `f` that names an object or what is beside one: its
// subjects, and each other name of one of them, declared after what it is
// initialised from.
const Names &Engine::NamesOf(const FunctionDecl *absl_nonnull f) {
  auto [it, fresh] = names_.try_emplace(f);
  if (!fresh) {
    return *it->second;
  }
  it->second = std::make_unique<Names>();
  Names &names = *it->second;
  for (const VarDecl *var : FactsOf(f).nodes.vars) {
    // Another name first: what it is given is no other object (O23).
    if (std::optional<Name> name = NameGiven(var, f, names)) {
      names.emplace(var, *std::move(name));
    } else if (std::optional<Way> way = SubjectWay(var, f)) {
      names.emplace(var, Name{.subject = var, .way = *std::move(way)});
    }
  }
  return names;
}

// Whether the pointer `arg` is to a subject of `f`, or to a part of it on the
// way to its object: the plan of that subject follows it. `f` is null for a
// file-scope initialiser. The funnel closure (O3), the roots and the plans are
// all of NamesOf.
bool Engine::IsSubject(const Expr *absl_nonnull arg,
                       const FunctionDecl *absl_nullable f) {
  const FunctionDecl *in = f;
  if (in == nullptr) {
    return false;
  }
  // What is beside the object is none, whatever type it was converted to.
  std::optional<Name> name = NameOfPointer(arg, NamesOf(in));
  return name && name->place.empty();
}

// Every reference in `f` to `subject`, by whatever name, but those that are no
// use (RefsTo), in the census's order.
std::vector<const clang::DeclRefExpr *> Engine::RefsNaming(
    const VarDecl *absl_nonnull subject, const FunctionDecl *absl_nonnull f) {
  std::vector<const clang::DeclRefExpr *> refs;
  const Names &names = NamesOf(f);
  const Nodes &nodes = FactsOf(f).nodes;
  for (const Stmt *s : nodes.stmts) {
    const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(s);
    if (ref == nullptr || nodes.inert.contains(ref)) {
      continue;
    }
    auto name = names.find(llvm::dyn_cast<VarDecl>(ref->getDecl()));
    if (name != names.end() && name->second.subject == subject) {
      refs.push_back(ref);
    }
  }
  return refs;
}

std::vector<const VarDecl *> Engine::Roots(const FunctionDecl *absl_nonnull f) {
  std::vector<const VarDecl *> roots;
  const Names &names = NamesOf(f);
  absl::c_copy_if(FactsOf(f).nodes.vars, std::back_inserter(roots),
                  [&](const VarDecl *absl_nonnull var) {
                    auto it = names.find(var);
                    return it != names.end() && it->second.subject == var &&
                           (OnHeap(var) || !var->getType()->isPointerType());
                  });
  return roots;
}

// Whether `var`, an integer or a pointer, holds one value in all of `f`: a
// parameter, or a local whose initialiser the CFG runs at most once, that is
// only ever read, never written or address-taken. Its references are the
// census's, so one in a type counts (step 4). An initialiser the CFG does
// not hold is not known to run once, and a variable in a register by name (an
// asm label) may be changed by assembly that does not name it.
bool Engine::Invariant(const VarDecl *absl_nonnull var,
                       const FunctionDecl *absl_nonnull f) {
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
  return OnlyLoaded(var, f);
}

// The record `field` belongs to, past anonymous structs and unions
// (dcache.h's qstr keeps `len` in one).
const clang::RecordDecl *absl_nonnull OuterRecordDecl(
    const clang::FieldDecl *absl_nonnull field) {
  const clang::RecordDecl *record = field->getParent();
  while (record->isAnonymousStructOrUnion()) {
    record = llvm::cast<clang::RecordDecl>(record->getParent());
  }
  return record;
}
std::string_view OuterRecord(const clang::FieldDecl *absl_nonnull field) {
  return OuterRecordDecl(field)->getName();
}

// What a literal starts with that is a condition on a variable of the function,
// by its place in Engine::conditions_: no row has one (Resolved).
constexpr std::string_view kCondition = "?";
constexpr std::string_view kNot = "!(";

bool IsCondition(std::string_view literal) {
  absl::ConsumePrefix(&literal, kNot);
  return absl::StartsWith(literal, kCondition);
}

// The literal that holds where `literal` does not; `opaque` stays opaque.
std::string Negated(const std::string &literal) {
  std::string_view inner = literal;
  if (IsCondition(literal) && absl::ConsumePrefix(&inner, kNot)) {
    absl::ConsumeSuffix(&inner, ")");
    return std::string(inner);
  }
  return literal == "opaque" ? literal : absl::StrCat(kNot, literal, ")");
}

// `guards` where the variables of the function that had them are none: a
// condition on one says nothing there.
Guards WithoutConditions(const Guards &guards) {
  Guards out;
  for (const std::string &literal : guards) {
    out.insert(IsCondition(literal) ? "opaque" : literal);
  }
  return out;
}
Shapes WithoutConditions(const Shapes &shapes) {
  Shapes out;
  for (const auto &[fields, guards] : shapes) {
    Merge(out, {{fields, WithoutConditions(guards)}});
  }
  return out;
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
bool ConsumesHarmlessly(const Stmt *absl_nonnull parent,
                        const Stmt *absl_nonnull at) {
  // `child` is `at`: the walk's nodes are past parentheses (Parent).
  auto is = [&](const Expr *absl_nullable child) {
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
bool CarriesValue(const Stmt *absl_nonnull parent) {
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
bool Dereferences(const Stmt *absl_nonnull parent, bool carried) {
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(parent);
  return (unary != nullptr && unary->getOpcode() == clang::UO_Deref) ||
         llvm::isa<clang::ArraySubscriptExpr>(parent) ||
         (carried && llvm::isa<clang::MemberExpr>(parent));
}

// Whether the walk of ValueOnlyRead ends at `parent`, the parent of the
// value `at`, and its verdict there: a dereference (read when loaded), a
// member (read when by `->`, which a carried value Dereferences instead),
// or a harmless consumer; nothing when the walk goes on.
std::optional<bool> Ends(const Stmt *absl_nonnull parent,
                         const Stmt *absl_nonnull at, bool carried,
                         ASTContext &context) {
  if (Dereferences(parent, carried)) {
    // Or measured: sizeof(*x).
    const Stmt *user = ParentStmt(parent, context);
    return IsLoad(user) ||
           llvm::isa_and_nonnull<clang::UnaryExprOrTypeTraitExpr>(user);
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
const Stmt *absl_nullable Carried(const Stmt *absl_nonnull parent,
                                  ASTContext &context) {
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
bool ValueOnlyRead(const Expr *absl_nonnull value, ASTContext &context) {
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
bool GivenAsConst(const Stmt *absl_nullable parent, ASTContext &context) {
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
bool OnlyRead(const Expr *absl_nonnull x, ASTContext &context) {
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
    const clang::FieldDecl *absl_nonnull field) {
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
bool Engine::FieldUnchanged(const clang::FieldDecl *absl_nonnull field,
                            const FunctionDecl *absl_nonnull f) {
  absl::flat_hash_set<const clang::FieldDecl *> overlay = Overlay(field);
  ASTContext &context = f->getASTContext();
  return absl::c_all_of(
      FactsOf(f).nodes.stmts, [&](const Stmt *absl_nonnull s) {
        const auto *member = llvm::dyn_cast<clang::MemberExpr>(s);
        const auto *named =
            member == nullptr
                ? nullptr
                : llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
        return named == nullptr || !overlay.contains(named) ||
               OnlyRead(member, context);
      });
}

std::optional<Path> Engine::PathOf(const Expr *absl_nonnull e,
                                   const FunctionDecl *absl_nonnull f,
                                   const clang::FieldDecl *absl_nullable last) {
  std::vector<std::string> fields;
  std::vector<const clang::FieldDecl *> declared;
  if (const clang::FieldDecl *field = last; field != nullptr) {
    if (!FieldUnchanged(field, f)) {
      return std::nullopt;
    }
    fields.push_back(field->getName().str());
    declared.push_back(field);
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
      !absl::c_all_of(RefsTo(var, f),
                      [&](const clang::DeclRefExpr *absl_nonnull use) {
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

// The place of `load`, the load of a variable some condition tests, in
// conditions_.
size_t Engine::ConditionOf(const Expr *absl_nonnull load) {
  auto [it, fresh] = condition_of_.try_emplace(load, conditions_.size());
  if (fresh) {
    conditions_.push_back(load);
  }
  return it->second;
}

// `atom`, of the field `field` of the connection, with the comparison `compare`
// of it, if any; empty when that is not of the field's value. Its operand's
// type must hold every value of the field: a signed field compared as unsigned
// is not (a negative value compares as a large one). A constant bound makes
// that type an integer's.
std::string Compared(std::string atom,
                     const clang::FieldDecl *absl_nonnull field,
                     const clang::BinaryOperator *absl_nullable compare,
                     const ASTContext &context) {
  if (compare == nullptr) {
    return atom;
  }
  std::optional<int64_t> bound = Int(compare->getRHS(), context);
  clang::QualType operand = compare->getLHS()->getType();
  if (!bound ||
      !Preserves(FieldBits(field, context), IsSigned(field->getType()),
                 context.getIntWidth(operand), IsSigned(operand))) {
    return "";
  }
  return absl::StrCat(atom, " ", compare->getOpcodeStr().str(), " ", *bound);
}

// The load of a variable that `cond` is, or is the negation of (PlainInteger);
// null for any other condition.
const Expr *absl_nullable Engine::VariableTested(
    const Expr *absl_nonnull cond, const FunctionDecl *absl_nonnull f) {
  const Expr *e = cond->IgnoreParenImpCasts();
  const auto *negation = llvm::dyn_cast<clang::UnaryOperator>(e);
  if (negation != nullptr && negation->getOpcode() == clang::UO_LNot) {
    e = negation->getSubExpr()->IgnoreParenImpCasts();
  }
  const auto *load =
      llvm::isa<clang::DeclRefExpr>(e)
          ? llvm::dyn_cast_or_null<Expr>(ParentStmt(e, f->getASTContext()))
          : nullptr;
  // An integer variable in a condition is loaded there.
  return load != nullptr && PlainInteger(e, f) != nullptr ? load : nullptr;
}

// `cond` as a guard literal a consumer may prune on (design: "Guards"): a
// field of struct fuse_conn reached by a path whose variable and fields the
// function never changes (PathOf), alone, negated by `!`, or compared with
// an integer constant in a type that holds every value of the field,
// printed against the field's declaration (`fuse_conn.minor < 9`); any
// other condition is `opaque`, with no text to match.
std::string Engine::Literal(const Expr *absl_nonnull cond,
                            const FunctionDecl *absl_nonnull f) {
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
  if (const Expr *load = VariableTested(cond, f)) {
    std::string atom = absl::StrCat(kCondition, ConditionOf(load));
    return negated ? Negated(atom) : atom;
  }
  if (field == nullptr || OuterRecord(field) != "fuse_conn" ||
      !PathOf(member, f)) {
    return "opaque";
  }
  std::string atom =
      Compared(absl::StrCat("fuse_conn.", field->getName().str()), field,
               compare, context);
  if (atom.empty()) {
    return "opaque";
  }
  return negated ? Negated(atom) : atom;
}

// The index of the parameter `e` names; -1 for anything else. `e` is stored
// by an element of the function's CFG, so the parameter is the function's:
// another's, a prototype's, is in scope only in the prototype (C11 6.2.1p4),
// which the CFG does not hold (CFG.cpp, VisitDeclSubExpr).
int ParamIndex(const Expr *absl_nonnull e) {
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
const Expr *absl_nonnull Named(const Expr *absl_nonnull e) {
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
const clang::FieldDecl *absl_nonnull QstrName(
    const clang::FieldDecl *absl_nonnull len) {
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
std::optional<Value> Engine::StringSize(const Expr *absl_nonnull e,
                                        const FunctionDecl *absl_nonnull f) {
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
  return Value{.kind = whole ? Value::Kind::kStrlen1 : Value::Kind::kChars,
               .text = Text(string, context),
               .param = ParamIndex(string),
               .var = path->var,
               .path = std::move(path->text),
               .fields = std::move(path->fields)};
}

// The local struct whose address `e` is; null for anything else.
const VarDecl *absl_nullable AddressedStruct(const Expr *absl_nonnull e) {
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
Value Engine::StringOf(const Expr *absl_nonnull e,
                       const FunctionDecl *absl_nonnull f) {
  std::string text = Text(e, f->getASTContext());
  if (const VarDecl *local = AddressedStruct(e)) {
    return {.kind = Value::Kind::kAddress, .text = text, .var = local};
  }
  const auto *literal =
      llvm::dyn_cast<clang::StringLiteral>(e->IgnoreParenImpCasts());
  if (literal != nullptr && literal->getCharByteWidth() == 1 &&
      (literal->getLength() == 0 || literal->getCodeUnit(0) == 0)) {
    return {.kind = Value::Kind::kNul, .text = text};
  }
  std::optional<Path> path = PathOf(e, f);
  if (!path) {
    return Top(absl::StrCat("`", text,
                            "` is not a path from a variable the function "
                            "never changes"));
  }
  return {.kind = Value::Kind::kEq,
          .text = text,
          .var = path->var,
          .path = std::move(path->text),
          .fields = std::move(path->fields)};
}

// The integer variable `e` loads, when the function never changes it.
const VarDecl *absl_nullable Engine::UnchangedInteger(
    const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f) {
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(e->IgnoreParenImpCasts());
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  return var != nullptr && var->getType()->isIntegerType() && Invariant(var, f)
             ? var
             : nullptr;
}

// The local integer variable `e` loads, or gives a value by an assignment whose
// own value it is (C11 6.5.16p3), when the function reads and stores it by its
// name alone, so that each store of it is a statement that says so
// (VariableStored). Null for anything else.
const VarDecl *absl_nullable Engine::PlainInteger(
    const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f) {
  const Expr *bare = e->IgnoreParenImpCasts();
  const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(bare);
  if (assign != nullptr && assign->isAssignmentOp()) {
    bare = assign->getLHS()->IgnoreParens();
  }
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(bare);
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  return var != nullptr && IsByName(var, f) ? var : nullptr;
}

// Whether `f` reads and stores its integer variable `var` by its name alone.
bool Engine::IsByName(const VarDecl *absl_nonnull var,
                      const FunctionDecl *absl_nonnull f) {
  return var->getType()->isIntegerType() && var->hasLocalStorage() &&
         !var->hasAttr<clang::AsmLabelAttr>() &&
         absl::c_all_of(RefsTo(var, f), [&](const auto *absl_nonnull use) {
           const Stmt *parent = ParentStmt(use, f->getASTContext());
           const auto *unary =
               llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
           return IsLoad(parent) || Assignment(parent) != nullptr ||
                  (unary != nullptr && unary->isIncrementDecrementOp());
         });
}

// The variable the statement `s`, an element of the CFG, gives a value, or
// declares again; null when it does neither.
const VarDecl *absl_nullable VariableStored(const Stmt *absl_nonnull s) {
  if (const auto *decl = llvm::dyn_cast<clang::DeclStmt>(s)) {
    return llvm::dyn_cast<VarDecl>(*decl->decl_begin());
  }
  const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(s);
  const Expr *stored = nullptr;
  if (assign != nullptr && assign->isAssignmentOp()) {
    stored = assign->getLHS();
  } else if (unary != nullptr && unary->isIncrementDecrementOp()) {
    stored = unary->getSubExpr();
  }
  const auto *ref =
      stored == nullptr
          ? nullptr
          : llvm::dyn_cast<clang::DeclRefExpr>(stored->IgnoreParens());
  return ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
}

Value Engine::Classify(const Expr *absl_nonnull e,
                       const FunctionDecl *absl_nonnull f) {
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
    return {.kind = Value::Kind::kEq,
            .text = text,
            .param = ParamIndex(bare),
            .var = var};
  }
  Value unknown =
      Top(absl::StrCat("`", text,
                       "` is not a constant, strlen+1 or a variable the "
                       "function never changes"));
  unknown.path = text;
  // It may be read back from a field of a local struct (O20).
  const auto *member = llvm::dyn_cast<clang::MemberExpr>(bare);
  const auto *ref = member == nullptr ? nullptr
                                      : llvm::dyn_cast<clang::DeclRefExpr>(
                                            member->getBase()->IgnoreParens());
  // By `.`: the base of `->` is a load of the variable, not the variable.
  if (ref != nullptr && member->getType()->isIntegerType()) {
    unknown.var = llvm::dyn_cast<VarDecl>(ref->getDecl());
    unknown.fields = {llvm::cast<clang::FieldDecl>(member->getMemberDecl())};
  } else {
    unknown.var = PlainInteger(bare, f);  // or what a variable holds then
  }
  return unknown;
}

// The values `e` may have, each with the conditions it has under: a
// conditional operator is one value per arm.
std::vector<std::pair<Value, Guards>> Engine::Arms(
    const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f) {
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
    if (IsCondition(literal)) {
      guards.insert("opaque");
    }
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
bool Keeps(const VarDecl *absl_nonnull holder, const Value &v) {
  const ASTContext &context = holder->getASTContext();
  unsigned bits = context.getIntWidth(holder->getType());
  bool is_signed = IsSigned(holder->getType());
  Origin origin = kValueForms[static_cast<size_t>(v.kind)].origin;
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
    const Expr *absl_nonnull e, const FunctionDecl *absl_nonnull f) {
  std::vector<std::pair<Value, Guards>> out;
  for (auto &[value, guards] : Arms(e, f)) {
    std::vector<std::pair<Value, Guards>> given;
    const VarDecl *holder = value.var;
    if (value.kind == Value::Kind::kEq && value.param < 0) {
      given = Arms(holder->getInit(), f);
    }
    bool known = !given.empty() && absl::c_all_of(given, [&](const auto &arm) {
      return arm.first.kind != Value::Kind::kEq && Keeps(holder, arm.first);
    });
    if (!known) {
      out.emplace_back(std::move(value), std::move(guards));
      continue;
    }
    for (auto &[arm, conditions] : given) {
      if (kValueForms[static_cast<size_t>(arm.kind)].origin ==
          Origin::kString) {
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
// 3), as `use`, what acts there, is, or another reference already acts there.
// The plan of a refused function is not run, whose CFG may not have been read.
Action Checked(Action action, const Stmt *absl_nonnull use,
               const Stmt *absl_nonnull key, const Facts &facts,
               const Plan &plan, ASTContext &context) {
  if (action.kind == Action::Kind::kEscape || !facts.refused.empty()) {
    return action;
  }
  std::string text = Text(key, context);
  if (!facts.elements.contains(key)) {
    return Escape(
        absl::StrCat("`", text, "` is not an element of Clang's CFG"));
  }
  if (facts.nodes.unevaluated.contains(use)) {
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
bool IsUnordered(const Stmt *absl_nonnull s) {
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

// Makes unknown each index in `plan`, one of a slot, that its statement may
// load before or after what else of `keys` it does.
void ForgetMovedIndices(const std::vector<const Stmt *> &keys, Plan &plan) {
  for (auto &[key, action] : plan.actions) {
    if (action.index_slot < 0) {
      continue;
    }
    absl::flat_hash_set<const Stmt *> below;
    Below(below).TraverseStmt(key);
    const Stmt *store = key;
    bool alone = absl::c_none_of(keys, [&](const Stmt *absl_nonnull other) {
      return other != store && below.contains(other);
    });
    action.index_slot = alone ? action.index_slot : -1;
  }
}

// The plan of `subject` (a root, or a parameter that points to a carrier) in
// `f`: every reference to it, by each of its names, is classified, and one the
// analysis does not recognise is an escape (O1, O2). A refused function's
// references are classified too, for the rows of its sends.
Plan Engine::BuildPlan(const FunctionDecl *absl_nonnull f,
                       const VarDecl *absl_nonnull subject) {
  const Facts &facts = FactsOf(f);
  Plan plan = {.subject = subject, .refused = facts.refused};
  std::vector<const Stmt *> keys;
  if (OnHeap(subject) && subject->hasInit()) {
    // What gives a root on the heap its object by its initialiser is keyed by
    // that as the CFG holds it, an element before the declaration's: without
    // parentheses, and what _Generic or __builtin_choose_expr chose in its
    // place (CFG.cpp, CFGBuilder::Visit).
    const Expr *init = subject->getInit()->IgnoreParens();
    keys.push_back(init);
    plan.actions.emplace_back(
        init, Checked(Making(init, subject, f), init, init, facts, plan,
                      f->getASTContext()));
  }
  for (const clang::DeclRefExpr *ref : RefsNaming(subject, f)) {
    const Stmt *key = ref;
    Action action = UseOf(ref, f, key);
    if (action.kind == Action::Kind::kRead) {
      plan.values.Add({.loads = action.group == kInValues,
                       .holds_beside = action.group == kHoldsBeside});
      continue;
    }
    action =
        Checked(std::move(action), ref, key, facts, plan, f->getASTContext());
    plan.actions.emplace_back(key, std::move(action));
    keys.push_back(key);
  }
  AddClears(subject, f, plan, keys);
  if (auto it = mixed_.find(f);
      it != mixed_.end() && subject->getType()->isPointerType()) {
    plan.actions.emplace_back(
        nullptr,
        Escape(absl::StrCat("another pointer of the function may be to the "
                            "object: ",
                            it->second,
                            ", and stores in it or gives it to a function")));
  }
  if (!plan.Escapes().empty()) {
    return plan;  // refused whatever the order
  }
  ForgetMovedIndices(keys, plan);
  for (const Stmt *s : Unsequenced(keys, f->getASTContext())) {
    plan.actions.emplace_back(
        s, Escape(absl::StrCat("`", Text(s, f->getASTContext()),
                               "` acts on the object twice with no sequence "
                               "point between")));
  }
  return plan;
}

// What giving `value` to `subject`, a root on the heap of `f`, does: it has a
// new object, or none.
Action Engine::Making(const Expr *absl_nonnull value,
                      const VarDecl *absl_nonnull subject,
                      const FunctionDecl *absl_nonnull f) {
  Made made = MadeBy(value, subject->getType()->getPointeeType(), f);
  if (made.kind == Made::Kind::kNone) {
    return {.kind = Action::Kind::kFree};
  }
  if (made.kind == Made::Kind::kTaken) {
    return {.kind = Action::Kind::kMake, .records = {std::move(made.record)}};
  }
  return {
      .kind = Action::Kind::kMake,
      .call = made.call,
      .callee = made.call == nullptr ? nullptr : made.call->getDirectCallee()};
}

// The calls of `plan`, of `f`, whose callee has no summary, or one that is not
// derived, or that leads back to `f`, made escapes; the callees are summarised
// first (O2). A value of a shape names a variable, not the run of the function
// it is of, so a function twice on one chain of calls would have its two runs'
// values mixed up (Returned). With each call that leads back to its own
// function refused, whatever the parameter, the functions of a chain that is
// run are all different, the root's included (O13).
void Engine::Resolve(Plan &plan, const FunctionDecl *absl_nonnull f) const {
  for (auto &[key, action] : plan.actions) {
    bool runs =
        action.kind == Action::Kind::kCall ||
        (action.kind == Action::Kind::kMake && action.callee != nullptr);
    if (!runs) {
      continue;
    }
    std::string name = action.callee->getName().str();
    auto it = summaries_.find(Key(Definition(CalleeOf(action)), action.param));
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
    action = Escape(absl::StrCat("`", Text(CallOf(action), f->getASTContext()),
                                 "` passes it to ", name, ": ", why));
  }
}

// Whether `action`, resolved, sends the object.
bool Engine::Sends(const Action &action) const {
  if (action.kind == Action::Kind::kSend) {
    return true;
  }
  return action.kind == Action::Kind::kCall &&
         summaries_.find(Key(Definition(CalleeOf(action)), action.param))
             ->second.sends;
}

// What the reference `ref`, by the pointer `name` of `f`, does when it does not
// load it, and in `key` the statement: a store that gives another name the
// address (NameAssigned), or a root on the heap an object or none (IsHeapRoot);
// anything else changes it.
Action Engine::PointerStore(const clang::DeclRefExpr *absl_nonnull ref,
                            const Name &name,
                            const FunctionDecl *absl_nonnull f,
                            const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const clang::BinaryOperator *assign = Assignment(ParentStmt(ref, context));
  const VarDecl *subject = name.subject;
  if (assign != nullptr && ref->getDecl() != subject) {
    return Read();
  }
  if (assign != nullptr && OnHeap(subject) && ValueUnused(assign, context)) {
    key = assign;
    return Making(assign->getRHS(), subject, f);
  }
  return Escape(absl::StrCat("the pointer `", Text(ref, context),
                             "` is changed or its address taken"));
}

// What the reference `ref`, by one of the names of `f`, does, and in `key` the
// statement that does it: the fields named from it are followed for as long as
// they lead to the object, and then to what is beside it (O16).
Action Engine::UseOf(const clang::DeclRefExpr *absl_nonnull ref,
                     const FunctionDecl *absl_nonnull f, const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  Name name = NamesOf(f).at(llvm::cast<VarDecl>(ref->getDecl()));
  const VarDecl *subject = name.subject;
  const Expr *at = ref;
  const Stmt *parent = ParentStmt(ref, context);
  if (ref->getType()->isPointerType()) {
    if (!IsLoad(parent)) {
      return PointerStore(ref, name, f, key);
    }
    at = llvm::cast<Expr>(parent);
    parent = ParentStmt(at, context);
    // A member whose base is the pointer's value is `->` (`.` takes a record).
    if (!llvm::isa_and_nonnull<clang::MemberExpr>(parent)) {
      return name.place.empty() ? AddressUse(at, subject, f, key)
                                : NeighbourAddress(at, name, f, key);
    }
  }
  while (const auto *me = llvm::dyn_cast_or_null<clang::MemberExpr>(parent)) {
    if (name.IsObject()) {
      return FieldUse(me, f, key);
    }
    name = FieldOf(std::move(name),
                   llvm::cast<clang::FieldDecl>(me->getMemberDecl()));
    at = me;
    parent = ParentStmt(at, context);
  }
  return name.place.empty() ? ObjectUse(at, subject, f, key)
                            : NeighbourUse(at, name, f, key);
}

// The use of `at` a row shows: its parent, or itself where that is no
// statement, but a declaration.
const Stmt *absl_nonnull Shown(const Stmt *absl_nullable parent,
                               const Stmt *absl_nonnull at) {
  const Stmt *shown = parent;
  return shown == nullptr ? at : shown;
}

Action NeighbourEscape(const Stmt *absl_nonnull s, const ASTContext &context) {
  return Escape(absl::StrCat("`", Text(s, context),
                             "` takes the address of a neighbour of the "
                             "object"));
}

// The load or the store that `parent`, the parent of the lvalue `at`, makes of
// it at `place` beside the object; nothing when it is neither.
std::optional<Action> NeighbourAccess(const Expr *absl_nonnull at,
                                      const Stmt *absl_nullable parent,
                                      const Place &place, const Stmt *&key) {
  if (IsLoad(parent)) {
    return Read();
  }
  Action action = {.kind = Action::Kind::kNeighbour, .place = place};
  if (const clang::BinaryOperator *assign = Assignment(parent)) {
    key = assign;
    const auto *member = llvm::dyn_cast<clang::MemberExpr>(at);
    if (assign->getOpcode() == clang::BO_Assign && member != nullptr &&
        member->getType()->isIntegerType()) {
      action.rhs = assign->getRHS();
      action.field = llvm::cast<clang::FieldDecl>(member->getMemberDecl());
    }
    return action;
  }
  const auto *unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  if (unary != nullptr && unary->isIncrementDecrementOp()) {
    key = unary;
    return action;
  }
  return std::nullopt;
}

// A use of the lvalue `at`, which `name` places beside the object: a load, a
// store, or its address (O16).
Action Engine::NeighbourUse(const Expr *absl_nonnull at, const Name &name,
                            const FunctionDecl *absl_nonnull f,
                            const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const Stmt *parent = ParentStmt(at, context);
  if (std::optional<Action> access =
          NeighbourAccess(at, parent, name.place, key)) {
    return *std::move(access);
  }
  const auto *unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  if (unary != nullptr && unary->getOpcode() == clang::UO_AddrOf) {
    return NeighbourAddress(unary, name, f, key);
  }
  return NeighbourEscape(Shown(parent, at), context);
}

// The place of the argument `e` of `call` among its arguments.
unsigned ArgumentIndex(const clang::CallExpr *absl_nonnull call,
                       const Expr *absl_nonnull e) {
  return static_cast<unsigned>(std::distance(
      call->arg_begin(), std::find_if(call->arg_begin(), call->arg_end(),
                                      [&](const Expr *absl_nonnull arg) {
                                        return arg->IgnoreParens() == e;
                                      })));
}

// Whether `parent`, the parent of the pointer value `at`, makes an lvalue of
// what the pointer points to, or of an element of the array it points into.
bool PointsThrough(const Stmt *absl_nullable parent) {
  const auto *unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  return (unary != nullptr && unary->getOpcode() == clang::UO_Deref) ||
         llvm::isa_and_nonnull<clang::ArraySubscriptExpr, clang::MemberExpr>(
             parent);
}

// The variable `user`, the parent of a value, gives the value: that of its
// declaration, or of a plain store; null for any other.
const VarDecl *absl_nullable VariableGiven(const clang::DynTypedNode &user) {
  const auto *assign = user.get<clang::BinaryOperator>();
  const auto *ref = assign == nullptr || assign->getOpcode() != clang::BO_Assign
                        ? nullptr
                        : llvm::dyn_cast<clang::DeclRefExpr>(
                              assign->getLHS()->IgnoreParens());
  return ref == nullptr ? user.get<VarDecl>()
                        : llvm::dyn_cast<VarDecl>(ref->getDecl());
}

// The subject of the followed name that `user`, the parent of a pointer value,
// gives the pointer to: its declaration, or an assignment to it; null when it
// gives it to none.
const VarDecl *absl_nullable Engine::SubjectGiven(
    const clang::DynTypedNode &user, const FunctionDecl *absl_nonnull f) {
  const Names &names = NamesOf(f);
  auto it = names.find(VariableGiven(user));
  return it == names.end() ? nullptr : it->second.subject;
}

// The struct that the pointer `e`, to what `name` places beside an object, is
// made from: what the variable it starts at points to, further out than the
// subject when container_of made it.
clang::QualType Engine::HolderNamed(const Expr *absl_nonnull e,
                                    const Name &name) {
  const Expr *at = e->IgnoreParenImpCasts();
  if (const auto *address = llvm::dyn_cast<clang::UnaryOperator>(at)) {
    at = address->getSubExpr()->IgnoreParens();
  }
  while (const auto *member = llvm::dyn_cast<clang::MemberExpr>(at)) {
    at = member->getBase()->IgnoreParenImpCasts();
  }
  // The name was found from the variable it starts at (NameOfLvalue).
  clang::QualType type = llvm::cast<clang::DeclRefExpr>(at)->getType();
  // The name of what is beside the object starts at no holder of it.
  const VarDecl *subject = name.subject;
  return IsCarrierPointer(type) ? type->getPointeeType() : HolderOf(subject);
}

// A use of `e`, the address of what `name` places beside the object, by which
// container_of could reach the object: it is contained (O16) when it is
// another name's initialiser, whose own uses are looked at; when it only
// loads or stores there; when it is stored in an element of the object itself,
// which only the transport reads, or the object escapes (RowsOfRoot); or when a
// call gives it to a parameter whose every use is such. Else it is an escape.
Action Engine::NeighbourAddress(const Expr *absl_nonnull e, const Name &name,
                                const FunctionDecl *absl_nonnull f,
                                const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  clang::DynTypedNode node = Parent(e, context);
  if (SubjectGiven(node, f) == name.subject) {
    return Read();
  }
  const Stmt *parent = node.get<Stmt>();
  std::optional<Action> through =
      PointsThrough(parent)
          ? NeighbourAccess(llvm::cast<Expr>(parent),
                            ParentStmt(parent, context), name.place, key)
          : std::nullopt;
  if (through) {
    through->field = nullptr;  // somewhere at the place, not said where
    return *std::move(through);
  }
  const Stmt *user = parent;
  while (llvm::isa_and_nonnull<clang::ImplicitCastExpr>(user)) {
    user = ParentStmt(user, context);  // to void *
  }
  const auto *assign = llvm::dyn_cast_or_null<clang::BinaryOperator>(user);
  const VarDecl *subject = name.subject;
  if (assign != nullptr && assign->getOpcode() == clang::BO_Assign &&
      ValueUnused(assign, context) &&
      IsElementValue(assign->getLHS(), subject, f)) {
    return Read(kHoldsBeside);
  }
  const auto *call = llvm::dyn_cast_or_null<clang::CallExpr>(parent);
  if (call != nullptr && call->getDirectCallee() != nullptr) {
    const FunctionDecl *body = Definition(call->getDirectCallee());
    unsigned index = ArgumentIndex(call, e);
    if (index < body->getNumParams() &&
        Contained(body->getParamDecl(index), body)) {
      key = call;
      return {.kind = Action::Kind::kNeighbour, .place = name.place};
    }
  }
  // Given to a function as what it is, by which container_of may find the
  // object later: kept, when its record may be (O23).
  std::vector<std::string> records;
  if (call != nullptr && call->getDirectCallee() != nullptr &&
      name.subject->getType()->isPointerType()) {
    records = RecordsDown(HolderNamed(e, name), name.way.size());
  }
  if (!records.empty()) {
    key = call;
    return {.kind = Action::Kind::kKeep,
            .place = name.place,
            .records = std::move(records)};
  }
  return NeighbourEscape(Shown(parent, e), context);
}

// Whether `lhs` is the value of an element of the object of `subject`.
bool Engine::IsElementValue(const Expr *absl_nonnull lhs,
                            const VarDecl *absl_nonnull subject,
                            const FunctionDecl *absl_nonnull f) {
  const auto *value = llvm::dyn_cast<clang::MemberExpr>(lhs->IgnoreParens());
  const auto *element = value == nullptr
                            ? nullptr
                            : llvm::dyn_cast<clang::ArraySubscriptExpr>(
                                  value->getBase()->IgnoreParens());
  const auto *array = element == nullptr
                          ? nullptr
                          : llvm::dyn_cast<clang::MemberExpr>(
                                element->getBase()->IgnoreParenImpCasts());
  if (array == nullptr) {
    return false;
  }
  std::optional<Name> owner = array->isArrow()
                                  ? NameOfPointer(array->getBase(), NamesOf(f))
                                  : NameOfLvalue(array->getBase(), NamesOf(f));
  return owner && owner->subject == subject && owner->IsObject();
}

// Whether every use of `param` in all of `f` loads or stores through it, so
// that no pointer made of it is left, or goes further, than the bytes it was
// given.
bool Engine::Contained(const clang::ParmVarDecl *absl_nonnull param,
                       const FunctionDecl *absl_nonnull f) {
  if (!f->doesThisDeclarationHaveABody() || !FactsOf(f).refused.empty()) {
    return false;
  }
  ASTContext &context = f->getASTContext();
  return absl::c_all_of(
      RefsTo(param, f), [&](const clang::DeclRefExpr *absl_nonnull ref) {
        const Stmt *load = ParentStmt(ref, context);
        const Stmt *at = ParentStmt(load, context);
        if (!IsLoad(load) || !PointsThrough(at)) {
          return false;
        }
        const Stmt *parent = ParentStmt(at, context);
        while (llvm::isa_and_nonnull<clang::MemberExpr>(parent)) {
          parent = ParentStmt(parent, context);
        }
        const auto *unary =
            llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
        return IsLoad(parent) || Assignment(parent) != nullptr ||
               (unary != nullptr && unary->isIncrementDecrementOp());
      });
}

// A use of `object`, the object of `subject` itself or what holds it, whole.
Action Engine::ObjectUse(const Expr *absl_nonnull object,
                         const VarDecl *absl_nonnull subject,
                         const FunctionDecl *absl_nonnull f, const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const Stmt *parent = ParentStmt(object, context);
  const auto *address = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  if (address != nullptr && address->getOpcode() == clang::UO_AddrOf) {
    return AddressUse(address, subject, f, key);
  }
  if (IsLoad(parent)) {
    return Read(kInValues);  // a copy of the whole object out of it
  }
  if (const clang::BinaryOperator *assign = Assignment(parent)) {
    key = assign;
    return {.kind = Action::Kind::kClobber,
            .why = absl::StrCat("the whole object is stored by `",
                                Text(assign, context), "`")};
  }
  return Escape(absl::StrCat("`", Text(Shown(parent, object), context),
                             "` uses the object"));
}

// Whether `parent`, the parent of the pointer value `e`, only looks whether it
// is NULL or another pointer, or is a statement that does nothing else with it.
bool OnlyTested(const Stmt *absl_nullable parent, const Expr *absl_nonnull e) {
  const auto *unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  const auto *binary = llvm::dyn_cast_or_null<clang::BinaryOperator>(parent);
  const auto *chosen =
      llvm::dyn_cast_or_null<clang::ConditionalOperator>(parent);
  return (unary != nullptr && unary->getOpcode() == clang::UO_LNot) ||
         (binary != nullptr &&
          (binary->isComparisonOp() || binary->isLogicalOp())) ||
         (chosen != nullptr && chosen->getCond()->IgnoreParens() == e) ||
         llvm::isa_and_nonnull<clang::IfStmt, clang::WhileStmt, clang::DoStmt,
                               clang::ForStmt>(parent);
}

// Whether `parent` returns the object of `f` that is its caller's (MadeIn).
bool Engine::ReturnsMade(const Stmt *absl_nullable parent,
                         const FunctionDecl *absl_nonnull f) {
  const auto *back = llvm::dyn_cast_or_null<clang::ReturnStmt>(parent);
  const auto *ref = back == nullptr
                        ? nullptr
                        : llvm::dyn_cast<clang::DeclRefExpr>(
                              back->getRetValue()->IgnoreParenImpCasts());
  return ref != nullptr && ref->getDecl() == MadeIn(f);
}

// The call of kfree, known by its symbol, that `converted`, the parent of a
// pointer, gives the pointer to; null when it is anything else.
const clang::CallExpr *absl_nullable Frees(const Stmt *absl_nullable converted,
                                           ASTContext &context) {
  if (!llvm::isa_and_nonnull<clang::ImplicitCastExpr>(converted)) {
    return nullptr;
  }
  const auto *call =
      llvm::dyn_cast_or_null<clang::CallExpr>(ParentStmt(converted, context));
  return call != nullptr && call->getDirectCallee() != nullptr &&
                 Symbol(call->getDirectCallee()) == "kfree"
             ? call
             : nullptr;
}

// `e` is the object's address, or that of what holds it: another name's
// initialiser (O17), a call's argument, the store into a request (the send),
// what kfree takes, or anything else (an escape).
Action Engine::AddressUse(const Expr *absl_nonnull e,
                          const VarDecl *absl_nonnull subject,
                          const FunctionDecl *absl_nonnull f,
                          const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  clang::DynTypedNode node = Parent(e, context);
  const Stmt *parent = node.get<Stmt>();
  // Another name of the same object; to one of another object's it is given as
  // to memory (Keeping).
  if (SubjectGiven(ParentButNull(e, context), f) == subject ||
      downcasts_.contains(e) || OnlyTested(parent, e) ||
      ReturnsMade(parent, f)) {
    return Read();
  }
  if (const auto *call = llvm::dyn_cast_or_null<clang::CallExpr>(parent)) {
    key = call;
    return CallUse(call, e, f);
  }
  if (const clang::CallExpr *freed = Frees(parent, context)) {
    key = freed;
    return {.kind = Action::Kind::kFree, .call = freed};
  }
  if (const clang::BinaryOperator *assign = SendStore(parent, context)) {
    key = assign;
    return {.kind = Action::Kind::kSend};
  }
  if (std::optional<Action> keep = Keeping(e, f, key)) {
    return *std::move(keep);
  }
  return Escape(absl::StrCat("`", Text(Shown(parent, e), context),
                             "` takes its address"));
}

Action Engine::CallUse(const clang::CallExpr *absl_nonnull call,
                       const Expr *absl_nonnull e,
                       const FunctionDecl *absl_nonnull f) {
  std::string text = Text(call, f->getASTContext());
  const FunctionDecl *callee = call->getDirectCallee();
  if (callee == nullptr) {
    return Escape(absl::StrCat("`", text, "` passes it to an indirect call"));
  }
  unsigned index = ArgumentIndex(call, e);
  // `e`, a pointer to a struct fuse_args or to a struct that holds one, is the
  // argument itself, with no conversion to a parameter of another type
  // between: it is past the parameters (variadic, or no prototype), or the
  // callee is a builtin that converts no argument (SemaChecking.cpp,
  // BuiltinLaunder).
  if (index >= callee->getNumParams() ||
      !IsCarrierPointer(callee->getParamDecl(index)->getType())) {
    return Escape(absl::StrCat("`", text, "` passes it to ",
                               callee->getName().str(),
                               " as other than a struct fuse_args *"));
  }
  bool stage = options_.stages.contains(callee->getName().str());
  return {.kind = stage ? Action::Kind::kStage : Action::Kind::kCall,
          .call = call,
          .callee = callee,
          .param = static_cast<int>(index)};
}

// The slot of the object `array` is a field of that `index` loads, each by the
// one variable; -1 when it is anything else, the object by another name or in
// what holds it included.
int SlotLoaded(const Expr *absl_nonnull index,
               const clang::MemberExpr *absl_nonnull array) {
  auto object = [](const clang::MemberExpr *absl_nonnull member)
      -> const clang::Decl *absl_nullable {
    const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(
        member->getBase()->IgnoreParenImpCasts());
    return ref == nullptr ? nullptr : ref->getDecl();
  };
  const auto *member =
      llvm::dyn_cast<clang::MemberExpr>(index->IgnoreParenImpCasts());
  const clang::Decl *base = member == nullptr ? nullptr : object(member);
  if (base == nullptr || base != object(array)) {
    return -1;
  }
  auto slot = static_cast<int>(std::distance(
      kSlotNames.begin(),
      absl::c_find(kSlotNames,
                   std::string_view(member->getMemberDecl()->getName()))));
  return slot < kInSize0 ? slot : -1;
}

// An access to a field of the object, `me`.
Action FieldUse(const clang::MemberExpr *absl_nonnull me,
                const FunctionDecl *absl_nonnull f, const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const auto *field = llvm::dyn_cast<clang::FieldDecl>(me->getMemberDecl());
  std::string name = me->getMemberDecl()->getName().str();
  const auto *named = absl::c_find(kSlotNames, name);
  if (std::distance(kSlotNames.begin(), named) < kInSize0) {
    return SlotUse(me,
                   static_cast<int>(std::distance(kSlotNames.begin(), named)),
                   -1, field, f, key);
  }
  if (name == "end") {
    return SlotUse(me, kEnd, -1, field, f, key);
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

// A use of `part`, the value of an element, at `slot` of the group of sizes
// `group`. A reply's has no slot, but a load of it may store there (O18).
Action ValueUse(const clang::MemberExpr *absl_nonnull part, int slot, int group,
                const FunctionDecl *absl_nonnull f, const Stmt *&key) {
  const auto *field = llvm::dyn_cast<clang::FieldDecl>(part->getMemberDecl());
  if (group == 0) {  // in_args[i].value
    return SlotUse(part, slot < 0 ? -1 : slot - kInSize0 + kInValue0, kInValues,
                   field, f, key);
  }
  Action action = SlotUse(part, -1, -2, field, f, key);  // out_args[i].value
  return action.group == -2 ? Read(kInValues) : action;
}

// A use of `element`, in_args[i] or out_args[i].
Action ElementUse(const clang::ArraySubscriptExpr *absl_nonnull element,
                  int slot, int group, const FunctionDecl *absl_nonnull f,
                  const Stmt *&key) {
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
    return ValueUse(part, slot, group, f, key);
  }
  if (IsLoad(parent)) {
    return Read(kInValues);  // its value with it, a request's or a reply's
  }
  if (const clang::BinaryOperator *assign = Assignment(parent)) {
    key = assign;
    return {.kind = Action::Kind::kClobber,
            .slot = slot,
            .group = group,
            .rhs = assign->getRHS(),
            .why = absl::StrCat("a whole element is copied by `",
                                Text(assign, context), "`")};
  }
  return Escape(absl::StrCat("`", Text(Shown(parent, element), context),
                             "` takes the address of an element"));
}

// The bits of `field` its values are made of: its width, or its type's, not
// the storage's (a _Bool holds one bit in a byte).
unsigned FieldBits(const clang::FieldDecl *absl_nonnull field,
                   const ASTContext &context) {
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
Action SlotUse(const Expr *absl_nonnull leaf, int slot, int group,
               const clang::FieldDecl *absl_nonnull field,
               const FunctionDecl *absl_nonnull f, const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  const Stmt *parent = ParentStmt(leaf, context);
  if (IsLoad(parent)) {
    return Read(group);
  }
  Action action = {.kind = Action::Kind::kStore,
                   .slot = slot,
                   .group = group,
                   .bits = slot == kEnd ? 0 : FieldBits(field, context),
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
    return Escape(absl::StrCat("`", Text(Shown(parent, leaf), context),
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
  Origin origin = kValueForms[static_cast<size_t>(v.kind)].origin;
  if (origin == Origin::kString && slot < kInSize0) {
    return Top(absl::StrCat("a string length is stored in ",
                            kSlotNames[static_cast<size_t>(slot)]));
  }
  if (origin == Origin::kString && v.bits != 0 && v.bits < bits) {
    return Top(absl::StrCat("the size of `", v.text,
                            "` was kept in a variable narrower than ",
                            kSlotNames[static_cast<size_t>(slot)]));
  }
  if (origin == Origin::kVariable && v.var != nullptr && slot < kInValue0) {
    clang::QualType type = v.var->getType();
    Value stored = v;
    bool wraps = slot >= kInSize0 &&
                 !Preserves(v.var->getASTContext().getIntWidth(type),
                            IsSigned(type), bits, action.field_signed);
    stored.kind = wraps ? Value::Kind::kWraps : Value::Kind::kEq;
    stored.bits = bits;
    stored.is_signed = action.field_signed;
    return stored;
  }
  if (v.kind == Value::Kind::kCounted) {
    return v;  // SizeBeside's, of the field's width
  }
  if (origin != Origin::kNumber) {
    Value stored = v;
    if (v.load != nullptr) {  // read back, and converted to the field (O20)
      stored.bits = bits;
      stored.is_signed = action.field_signed;
    }
    return stored;
  }
  // A signed field has a bit for the sign: `int : 1` holds 0 and -1.
  if (!FitsBits(v.number, bits - static_cast<unsigned>(action.field_signed))) {
    return Top(absl::StrCat("the value ", v.number, " does not fit ",
                            kSlotNames[static_cast<size_t>(slot)]));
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
  if (action.kind == Action::Kind::kClobber && action.group == 0) {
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
             int slot, absl::FunctionRef<std::string()> text) {
  if (slot == kEnd) {
    // Which completion that request has is not known any more.
    return IsConst(fields[kSent], 1) ? Top("") : value;
  }
  if (IsConst(fields[kStage], 1)) {
    return Top(absl::StrCat("stored after the post-funnel stage ",
                            fields[kStage].text));
  }
  if (action.slot < 0) {
    return Top(absl::StrCat(
        "`", text(), "` stores at an index the analysis cannot evaluate"));
  }
  if (action.op == Action::kAssign) {
    return Fit(action, value, slot);
  }
  // A compound store: `value` is the constant it adds, if any.
  if (value.kind != Value::Kind::kConst) {
    return Top(absl::StrCat("`", text(), "` is not interpreted"));
  }
  if (fields[static_cast<size_t>(slot)].kind != Value::Kind::kConst) {
    return Top(
        absl::StrCat("`", text(), "` changes a value that is not a constant"));
  }
  return Fit(
      action,
      Const(fields[static_cast<size_t>(slot)].number + value.number, text()),
      slot);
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
  const Addend &addend = kAddends[static_cast<size_t>(action.op)];
  if (addend.sign == 0) {
    return Top("");
  }
  const Expr *rhs = action.rhs;  // of += and -=
  std::optional<int64_t> n =
      addend.one ? std::optional<int64_t>(1) : Int(rhs, context);
  return n ? Const(addend.sign * *n, "") : Top("");
}

// `action` with the element it stores in, where its index is what another slot
// holds and that is a constant within the array (O13).
Action Located(Action action, const Fields &fields) {
  if (action.index_slot < 0) {
    return action;
  }
  const Value &index = fields[static_cast<size_t>(action.index_slot)];
  if (index.kind == Value::Kind::kConst && index.number < action.elements) {
    action.slot = GroupBase(action.group) + static_cast<int>(index.number);
  }
  return action;
}

// The value of `rhs` when it is `x++` or `x--` of a slot whose value is known:
// what the slot held before. The operand is an element of the CFG before the
// store that takes its value, so the slot holds the changed one by then.
std::optional<Value> Before(const Expr *absl_nonnull rhs, const Plan &plan,
                            const Fields &fields, const ASTContext &context) {
  const auto *unary =
      llvm::dyn_cast<clang::UnaryOperator>(rhs->IgnoreParenImpCasts());
  if (unary == nullptr || !unary->isPostfix()) {
    return std::nullopt;
  }
  const Action *changed = plan.Find(unary);
  if (changed == nullptr || changed->slot < 0 ||
      fields[static_cast<size_t>(changed->slot)].kind != Value::Kind::kConst) {
    return std::nullopt;
  }
  int64_t added = unary->isIncrementOp() ? 1 : -1;
  return Const(fields[static_cast<size_t>(changed->slot)].number - added,
               Text(rhs, context));
}

// What the value of an element of the object of `plan` is stored from: the
// address of a struct beside it (O18), or what StringOf says.
Value Engine::ElementValue(const Expr *absl_nonnull e,
                           const FunctionDecl *absl_nonnull f,
                           const Plan &plan) {
  // The address of what holds the object, stored here, is an escape, and the
  // plan is not run.
  std::optional<Name> name = NameOfPointer(e, NamesOf(f));
  if (name && name->subject == plan.subject) {
    return {.kind = Value::Kind::kAddress,
            .text = Text(e, f->getASTContext()),
            .place = name->place};
  }
  return StringOf(e, f);
}

// What `rhs`, stored as a request's completion, is: none, a function, or not
// known.
Value Completion(const Expr *absl_nonnull rhs, ASTContext &context) {
  if (IsNull(rhs, context)) {
    return Const(0, "");
  }
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(rhs->IgnoreParenImpCasts());
  const auto *function =
      ref == nullptr ? nullptr : llvm::dyn_cast<FunctionDecl>(ref->getDecl());
  return function == nullptr
             ? Top("")
             : Value{.kind = Value::Kind::kFunction, .text = Symbol(function)};
}

// The text of a size that the field `field` of the first argument counts.
std::string CountedBy(const clang::FieldDecl *absl_nonnull field) {
  return absl::StrCat("len == arg0.",
                      std::string_view(field->getParent()->getName()), ".",
                      std::string_view(field->getName()));
}

// The size `action` stores when it is read from an integer field beside the
// object, as wide as the size and of its sign: what that field holds, until a
// store may change it (O20, O18). Nothing for any other store.
std::optional<Value> Engine::SizeBeside(const Action &action,
                                        const FunctionDecl *absl_nonnull f,
                                        const Plan &plan) {
  const auto *member =
      llvm::dyn_cast<clang::MemberExpr>(action.rhs->IgnoreParenImpCasts());
  if (member == nullptr || !member->getType()->isIntegerType() ||
      (action.group != 0 && action.group != 1)) {
    return std::nullopt;
  }
  const auto *field = llvm::cast<clang::FieldDecl>(member->getMemberDecl());
  std::optional<Name> name = NameOfLvalue(member, NamesOf(f));
  const ASTContext &context = f->getASTContext();
  // An integer is no part of the way to the object, so it is beside it.
  if (!name || name->subject != plan.subject ||
      FieldBits(field, context) != action.bits ||
      IsSigned(field->getType()) != action.field_signed) {
    return std::nullopt;
  }
  return Value{.kind = Value::Kind::kCounted,
               .number = static_cast<int64_t>(context.getFieldOffset(field)) +
                         action.bits,
               .text = CountedBy(field),
               .place = std::move(name->place)};
}

// The values the store `action`, made by `s`, may store, each with the
// conditions it has under; what a compound store adds.
std::vector<std::pair<Value, Guards>> Engine::ValuesStored(
    const Action &action, const Stmt *absl_nonnull s,
    const FunctionDecl *absl_nonnull f, const Plan &plan) {
  if (action.op != Action::kAssign) {
    return {{Delta(action, f->getASTContext()), {}}};
  }
  const Expr *rhs = action.rhs;  // of a plain store
  if (action.group == kInValues) {
    return {{ElementValue(rhs, f, plan), {}}};
  }
  if (action.slot == kEnd) {
    return {{Completion(rhs, f->getASTContext()), {}}};
  }
  if (std::optional<Value> beside = SizeBeside(action, f, plan)) {
    return {{*std::move(beside), {}}};
  }
  std::vector<std::pair<Value, Guards>> values = Alternatives(rhs, f);
  for (auto &[value, literals] : values) {
    bool read_back = value.kind == Value::Kind::kTop && value.var != nullptr;
    value.load = read_back ? s : nullptr;
  }
  return values;
}

// ValuesStored, asked for once of each store in the plan of one object.
const std::vector<std::pair<Value, Guards>> &Engine::ValuesOf(
    const Action &action, const Stmt *absl_nonnull s,
    const FunctionDecl *absl_nonnull f, const Plan &plan) {
  auto [it, fresh] = values_.try_emplace(std::pair(s, plan.subject));
  if (fresh) {
    it->second = std::make_unique<std::vector<std::pair<Value, Guards>>>(
        ValuesStored(action, s, f, plan));
  }
  return *it->second;
}

Shapes Engine::ApplyStore(const Action &action, const Stmt *absl_nonnull s,
                          const FunctionDecl *absl_nonnull f, const Plan &plan,
                          const Shapes &state) {
  auto text = [&] { return Text(s, f->getASTContext()); };
  const std::vector<std::pair<Value, Guards>> &alternatives =
      ValuesOf(action, s, f, plan);
  bool plain = action.op == Action::kAssign && action.group != kInValues;
  const Expr *rhs = action.rhs;
  return MapShapes(state, [&](const Fields &fields) {
    Action at = Located(action, fields);
    std::optional<Value> before =
        plain ? Before(rhs, plan, fields, f->getASTContext()) : std::nullopt;
    std::vector<Outcome> outcomes;
    for (const auto &[value, literals] : alternatives) {
      Fields next = fields;
      for (int slot : SlotsOf(at)) {
        next.Set(static_cast<size_t>(slot),
                 Stored(at, fields, before ? *before : value, slot, text));
      }
      outcomes.emplace_back(next, literals);
    }
    return outcomes;
  });
}

// The field of the first argument that `text`, a kCounted value's, names.
std::string_view CountingField(std::string_view text) {
  absl::ConsumePrefix(&text, "len == ");
  return text;
}

// A store beside the object: a size counted by a field it may touch is the
// field's no more, and the integer field it gives an unchanged variable is
// the one that holds it from here (O18).
Shapes Engine::ApplyNeighbour(const Action &action,
                              const FunctionDecl *absl_nonnull f,
                              const Shapes &state) {
  Value held = Top("");
  const clang::FieldDecl *field = action.field;
  const Expr *rhs = action.rhs;  // of a store in a field
  const VarDecl *var = field == nullptr ? nullptr : UnchangedInteger(rhs, f);
  if (var != nullptr) {
    const ASTContext &context = f->getASTContext();
    unsigned bits = FieldBits(field, context);
    held = {
        .kind = Value::Kind::kEq,
        .number = static_cast<int64_t>(context.getFieldOffset(field) + bits),
        .text = CountedBy(field),
        .var = var,
        .bits = bits,
        .is_signed = IsSigned(field->getType()),
        .place = action.place};
  }
  return EachShape(state, [&](const Fields &fields) {
    Fields next = fields;
    for (int slot = kInSize0; slot < kInValue0; ++slot) {
      const Value &v = next[static_cast<size_t>(slot)];
      if (v.kind == Value::Kind::kCounted && Overlap(v.place, action.place)) {
        next.Set(
            static_cast<size_t>(slot),
            Top(absl::StrCat("a store may have changed `",
                             CountingField(v.text), "`, which counts it")));
      }
    }
    if (var != nullptr || Overlap(next[kHeld].place, action.place)) {
      next.Set(kHeld, held);
    }
    return next;
  });
}

// `fields` with each size that holds the variable the field beside the object
// holds, as that field converts it, named by the field, which it then is
// whatever becomes of the variable (O18).
Fields CountedBeside(Fields fields) {
  const Value &held = fields[kHeld];
  for (int slot = kInSize1; slot < kInValue0; ++slot) {
    const Value &v = fields[static_cast<size_t>(slot)];
    // An integer variable, so `v` is its value too, a kEq or a kWraps.
    if (held.kind == Value::Kind::kEq && v.var == held.var &&
        v.bits == held.bits && v.is_signed == held.is_signed) {
      fields.Set(static_cast<size_t>(slot), {.kind = Value::Kind::kCounted,
                                             .number = held.number,
                                             .text = held.text,
                                             .place = held.place});
    }
  }
  return fields;
}

// What a whole element or object copied over `slot` leaves in it: the size of
// one element is a copied one (O13), unless the post-funnel stage has run.
Value Clobbered(const Action &action, const Fields &fields, int slot,
                const ASTContext &context) {
  bool size = action.slot >= 0 && action.group == 0 && slot < kInValue0;
  if (!size || IsConst(fields[kStage], 1)) {
    return Top(action.why);
  }
  const Expr *rhs = action.rhs;  // of a size
  return {.kind = Value::Kind::kCopied,
          .text = action.why,
          .path = Text(rhs, context)};
}

// `v`, a value of the variables of `callee`, where it is not known.
Value OwnValue(const Value &v, const FunctionDecl *absl_nonnull callee) {
  return Top(absl::StrCat("the summary of ",
                          std::string_view(callee->getName()), " gives `",
                          v.text, "`, a value of its own"));
}

// The slots of `fields`, sizes, flags and opcode, that hold the integer
// parameter `index` of `callee`.
std::vector<int> SlotsOfParameter(const Fields &fields,
                                  const FunctionDecl *absl_nonnull callee,
                                  unsigned index) {
  std::vector<int> slots;
  for (int slot = 0; slot < kInValue0; ++slot) {
    const Value &v = fields[static_cast<size_t>(slot)];
    if (v.var == callee->getParamDecl(index) &&
        (v.kind == Value::Kind::kEq || v.kind == Value::Kind::kWraps)) {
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
                  const FunctionDecl *absl_nonnull callee, unsigned index) {
  const VarDecl *param = callee->getParamDecl(index);
  if (!Keeps(param, value)) {
    return OwnValue(old, callee);
  }
  if (kValueForms[static_cast<size_t>(value.kind)].origin == Origin::kString) {
    unsigned width = param->getASTContext().getIntWidth(param->getType());
    value.bits = value.bits == 0 ? width : std::min(value.bits, width);
  }
  return Fit({.bits = old.bits, .field_signed = old.is_signed}, value, slot);
}

// `fields`, a shape `callee` gives, with each size, flag and opcode that is an
// integer parameter of it replaced by what the call `call` in `f` gives for
// it, all the slots of one parameter by the same value: a shape for each value
// the arguments may have (O14).
std::vector<Outcome> Engine::WithNumbers(
    const Fields &fields, const FunctionDecl *absl_nonnull callee,
    const clang::CallExpr *absl_nonnull call,
    const FunctionDecl *absl_nonnull f) {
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
          outcome.first.Set(static_cast<size_t>(slot),
                            NumberGiven(fields[static_cast<size_t>(slot)],
                                        value, slot, callee, index));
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
  const Expr *absl_nullable object =
      nullptr;  // null when a string cannot be reached so
  bool addressed = false;
};

// The argument of `call` for `param`, whose string the callee reaches by
// `fields` from it, a path's text or empty. The callee reads fields of the
// record its parameter points to; another's, which a conversion on the way
// made of it, are other bytes. And the address of a string's own variable is no
// string.
StringArgument ArgumentFor(const clang::CallExpr *absl_nonnull call,
                           const clang::ParmVarDecl *absl_nonnull param,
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
std::string TextGiven(std::string_view text,
                      const clang::ParmVarDecl *absl_nonnull param,
                      const StringArgument &arg, const std::string &path,
                      const ASTContext &context) {
  if (!absl::ConsumePrefix(&text, std::string_view(param->getName()))) {
    return path;
  }
  bool dot = arg.addressed && absl::ConsumePrefix(&text, "->");
  const Expr *object = arg.object;
  return absl::StrCat(Text(object, context), dot ? "." : "", text);
}

// `v`, a string or an element's value by a path from a variable of `callee`,
// in its caller `f`: when the variable is a parameter whose argument in `call`
// is a path from an unchanged variable of `f`, or the address of what one
// leads to, the path goes on from there, if `f` leaves the fields the callee
// read unchanged too (O14). Anything else is the callee's own.
Value Engine::StringGiven(const Value &v,
                          const FunctionDecl *absl_nonnull callee,
                          const clang::CallExpr *absl_nonnull call,
                          const FunctionDecl *absl_nonnull f) {
  if (v.kind ==
      Value::Kind::kTop) {  // read back from a struct that is gone (O20)
    Value unknown = Top(v.text);
    unknown.path = v.path;
    return unknown;
  }
  const auto *param = llvm::dyn_cast<clang::ParmVarDecl>(v.var);
  if (param == nullptr || v.path.empty() ||
      param->getFunctionScopeIndex() >= call->getNumArgs() ||
      &callee->getASTContext() != &f->getASTContext()) {
    return OwnValue(v, callee);
  }
  std::string_view fields = v.path;
  fields.remove_prefix(param->getName().size());
  StringArgument arg = ArgumentFor(call, param, fields);
  const Expr *object = arg.object;
  std::optional<Path> path =
      object == nullptr ? std::nullopt : PathOf(object, f);
  if (!path || !absl::c_all_of(v.fields,
                               [&](const clang::FieldDecl *absl_nonnull field) {
                                 return FieldUnchanged(field, f);
                               })) {
    return OwnValue(v, callee);
  }
  Value given = v;
  given.var = path->var;
  given.param = ParamIndex(object);
  given.path = absl::StrCat(path->text, fields);
  given.text = TextGiven(v.text, param, arg, given.path, f->getASTContext());
  given.fields.insert(given.fields.end(), path->fields.begin(),
                      path->fields.end());
  return given;
}

// `fields` with no variable that has kResult: it is one of another function.
Fields Unbound(Fields fields) {
  if (fields[kResult].var != nullptr) {
    fields.Set(kResult, Top(""));
  }
  return fields;
}

// `shapes`, a callee's at its exit or at a send, after the call `call` of it
// in `f`, whose shape had `guards`: a value of the callee's parameters is the
// arguments', and one of its other variables is not the caller's.
Shapes Engine::Returned(const Shapes &shapes, const Guards &guards,
                        const FunctionDecl *absl_nonnull callee,
                        const clang::CallExpr *absl_nonnull call,
                        const FunctionDecl *absl_nonnull f) {
  return MapShapes(shapes, [&](const Fields &fields) {
    std::vector<Outcome> outcomes =
        WithNumbers(Unbound(CountedBeside(fields)), callee, call, f);
    for (auto &[next, conditions] : outcomes) {
      auto of_callee = [&](const Value &v) {
        return v.var != nullptr && v.var->getDeclContext() == callee;
      };
      if (of_callee(next[kHeld])) {
        next.Set(kHeld, Top(""));  // CountedBeside has said what it holds
      }
      for (size_t slot = 0; slot < kSlots; ++slot) {
        if (of_callee(next[slot])) {
          next.Set(slot, StringGiven(next[slot], callee, call, f));
        }
      }
      conditions.insert(guards.begin(), guards.end());
    }
    return outcomes;
  });
}

// What kSync says of the sends of `flow`, a run of the funnel member `name`
// that waits for the reply.
Value WaitedFor(const FlowResult &flow, const std::string &name) {
  return flow.late ? Top("the funnel member that waits for the reply may store "
                         "in the object after it sent it")
                   : Const(1, name);
}

// `left`, what a callee leaves, or lets others find, of an object that was
// `before` the call: one whose pointer it gave to others may be found as each
// record from the caller's down to what the callee was given.
Fields KeptByCallee(Fields left, const Fields &before, const Called &called) {
  if (IsConst(left[kKept], 1) && left[kKept].text != before[kKept].text) {
    left.Set(kKept, KeptAs(left[kKept], called.records));
  }
  return left;
}

// A call whose callee's effect is derived (Resolve made every other one an
// escape, and an escaped plan is not run): what its body gives when run from
// each shape of `state` by itself (O13). One that has not been run yet is
// asked for and gives nothing: the run this call is in is then made again
// (Evaluate). A callee named as a funnel member that waits for the reply
// (SliceOptions::synchronous) returns once the requests it sent are finished:
// its sends are marked so, unless a path of it may store in the object after
// one, which the request then has and the row would not say (O7). An object
// whose pointer the callee keeps may be found again as the `holder` here too,
// by container_of from what the callee was given (O23).
void Engine::ApplyCall(const Action &action, const Stmt *absl_nonnull s,
                       const FunctionDecl *absl_nonnull f,
                       clang::QualType holder, Shapes &state,
                       FlowResult &result) {
  const FunctionDecl *body = Definition(CalleeOf(action));
  std::string name = body->getName().str();
  Called called = {
      .call = CallOf(action),
      .body = body,
      .f = f,
      .waits = options_.synchronous.contains(name),
      .sends = summaries_.find(Key(body, action.param))->second.sends,
      .records = RecordsDown(
          holder,
          WaySize(body->getParamDecl(static_cast<unsigned>(action.param))))};
  Shapes sends;
  Shapes exit;
  for (const auto &[fields, guards] : state) {
    CalleeRun wanted(Key(body, action.param), fields);
    if (called.waits) {
      wanted.second.Set(kSync, Const(kWaiting, ""));
    }
    wanted.second.Set(kResult, Top(""));
    auto it = runs_.find(wanted);
    if (it == runs_.end()) {
      missing_.push_back(std::move(wanted));
      continue;
    }
    const FlowResult &flow = it->second;
    result.late = result.late || flow.late;
    Merge(result.kept,
          EachShape(Returned(flow.kept, guards, body, called.call, f),
                    [&](const Fields &left) {
                      return KeptByCallee(left, fields, called);
                    }));
    Merge(exit, EachShape(Returned(flow.exit, guards, body, called.call, f),
                          [&](const Fields &left) {
                            return AfterCall(left, fields, called);
                          }));
    for (const SendSite &send : flow.sends) {
      Merge(sends,
            EachShape(Returned(send.shapes, guards, body, called.call, f),
                      [&](const Fields &sent) {
                        Fields next = sent;
                        next.Set(kSync, called.waits ? WaitedFor(flow, name)
                                                     : sent[kSync]);
                        next.Set(kResult, Top(""));
                        return next;
                      }));
    }
  }
  result.AddSend(s, action.callee->getName().str(), sends);
  state = std::move(exit);
}

// How many fields lead from what the parameter `param` points to to its object.
size_t Engine::WaySize(const VarDecl *absl_nonnull param) {
  return WayFrom(HolderOf(param)).value_or(Way{}).size();
}

// `left`, what the callee leaves at its exit, in the caller: an object a member
// waited for is the caller's again.
Fields Engine::AfterCall(const Fields &left, const Fields &before,
                         const Called &called) {
  Fields next = called.waits && IsConst(left[kSent], 1) ? Finished(left) : left;
  if (called.sends) {
    next = WithoutLoads(next);
  }
  next.Set(kSync, before[kSync]);
  if (called.waits) {
    next.Set(kResult, Top(""));  // the reply's, whatever the body says
  }
  return KeptByCallee(next, before, called);
}

// `fields`, of the object of the root `subject`, before any request has it and
// its pointer is kept.
Fields Unsent(Fields fields, const VarDecl *absl_nonnull subject) {
  for (int slot : {kStage, kSync, kSent, kKept}) {
    fields.Set(static_cast<size_t>(slot), Const(0, ""));
  }
  fields.Set(kResult, Top(""));
  fields.Set(kAlone,
             Const(IsRecord(subject->getType(), "fuse_args") ? 1 : 0, ""));
  return fields;
}

// The object `subject`, a root on the heap of `f`, is given by `action`: one of
// zeros, or what the callee that makes one leaves in it, run by itself as
// ApplyCall's are. What the pointer had before is no matter.
Shapes Engine::ObjectMade(const Action &action,
                          const VarDecl *absl_nonnull subject,
                          const FunctionDecl *absl_nonnull f) {
  if (!action.records.empty()) {
    return KeptFor(kept_[action.records[0]], action.records);
  }
  if (action.callee == nullptr) {
    return {{Unsent(Fields(Const(0, "{}")), subject), {}}};
  }
  const FunctionDecl *body = Definition(CalleeOf(action));
  CalleeRun wanted(Key(body, action.param), Fields(Value{}));
  auto it = runs_.find(wanted);
  if (it == runs_.end()) {
    missing_.push_back(std::move(wanted));
    return {};
  }
  return Returned(it->second.exit, {}, body, CallOf(action), f);
}

// Whether a plan that is run holds actions of `kind`: Apply has an arm for
// each, ApplyPointer's among them. With no default, so a new kind does not
// compile (-Wswitch) until it is placed here and in Apply, whose own arms are
// an if chain: a switch there would have arms no run takes, as a plan holds no
// read (BuildPlan) and one with an escape is not run (Plan::Escapes).
consteval bool HasArm(Action::Kind kind) {
  switch (kind) {
    case Action::Kind::kStage:
    case Action::Kind::kSend:
    case Action::Kind::kCall:
    case Action::Kind::kStore:
    case Action::Kind::kClobber:
    case Action::Kind::kNeighbour:
    case Action::Kind::kFree:
    case Action::Kind::kMake:
    case Action::Kind::kKeep:
    case Action::Kind::kClear:
      return true;
    case Action::Kind::kRead:
    case Action::Kind::kEscape:
      return false;
  }
}
static_assert(HasArm(Action::Kind::kClobber) && !HasArm(Action::Kind::kRead));

// `kept`, what kKept holds, with `records` added.
Value KeptAs(const Value &kept, const std::vector<std::string> &records) {
  absl::btree_set<std::string> names(records.begin(), records.end());
  if (IsConst(kept, 1)) {
    for (std::string_view name :
         absl::StrSplit(kept.text, ' ', absl::SkipEmpty())) {
      names.emplace(name);
    }
  }
  return Const(1, absl::StrJoin(names, " "));
}

// Whether the completion of a request with the shape `fields` gives its object
// back on every path: a request that is not waited for is finished once, and by
// then the object is gone (O23).
bool Engine::EndFrees(const Fields &fields) const {
  return fields[kEnd].kind == Value::Kind::kFunction &&
         freeing_.contains(fields[kEnd].text);
}

// Whether `action` may store what a request with the shape `fields` is told by:
// the object, which the post-funnel stage stores in too, or the field beside it
// that counts one of its arguments (ApplySend). What else is beside the object
// is the bytes of an argument, of which a row says nothing, or the reply's
// (O22). Another send stores nothing, but what waits for it gives the function
// the object back while the first request still has it (Finished). Nor does
// giving the pointer to others, who may store, but where they had it (O23). By
// the completion it is told what becomes of the object (EndFrees).
bool MayUndo(const Action &action, const Fields &fields) {
  if (action.kind == Action::Kind::kSend) {
    return true;
  }
  if (action.kind == Action::Kind::kKeep) {
    return !IsConst(fields[kKept], 1);
  }
  if (action.kind != Action::Kind::kNeighbour) {
    return action.kind == Action::Kind::kStore ||
           action.kind == Action::Kind::kClobber ||
           action.kind == Action::Kind::kStage ||
           action.kind == Action::Kind::kClear;
  }
  return absl::c_any_of(std::views::iota(size_t{kInSize0}, size_t{kInValue0}),
                        [&](size_t slot) {
                          const Value &v = fields[slot];
                          return v.kind == Value::Kind::kCounted &&
                                 Overlap(v.place, action.place);
                        });
}

// The store `s` of the object into a request.
void ApplySend(const Stmt *absl_nonnull s, Shapes &state, FlowResult &result) {
  // Another request that may not be finished has the object: what it is by now
  // is not known, whatever was stored since (O7).
  result.AddSend(s, "-", EachShape(state, [&](const Fields &fields) {
                   return IsConst(fields[kSent], 1) ? Changed(fields) : fields;
                 }));
  // From the send on the request holds the object, and the kernel may change
  // it until a funnel member that waits for the reply returns (ApplyCall). The
  // field that counts a size is told now, as the row will: the shape remembers
  // one field, and a later store may be to another (MayUndo).
  state = EachShape(state, [&](const Fields &fields) {
    Fields next = WithoutLoads(CountedBeside(fields));
    next.Set(kSent, Const(1, ""));
    Value stage = fields[kStage];
    stage.number *= 2;
    next.Set(kStage, std::move(stage));
    return next;
  });
}

// The struct whose object the subject `var` of a function is.
clang::QualType HolderOf(const VarDecl *absl_nonnull var) {
  clang::QualType type = var->getType();
  return type->isPointerType() ? type->getPointeeType() : type;
}

// `fields` once all of what holds the object is set to zero.
Fields Cleared(const Fields &fields) {
  Fields next = fields;
  next.SetTracked(IsConst(fields[kStage], 1)
                      ? Top("cleared after the post-funnel stage")
                      : Const(0, "{}"));
  next.Set(kHeld, Top(""));
  return next;
}

// `shapes` once others have the pointer, as one to each of `records` too.
Shapes KeptFor(const Shapes &shapes, const std::vector<std::string> &records) {
  return EachShape(shapes, [&](const Fields &fields) {
    Fields next = fields;
    next.Set(kKept, KeptAs(fields[kKept], records));
    return next;
  });
}

// The action of a plan that is run.
void Engine::Apply(const Action &action, const Stmt *absl_nonnull s,
                   const FunctionDecl *absl_nonnull f, const Plan &plan,
                   Shapes &state, FlowResult &result) {
  result.late =
      result.late || absl::c_any_of(state, [&](const auto &shape) {
        return IsConst(shape.first[kSent], 1) && MayUndo(action, shape.first);
      });
  if (action.kind == Action::Kind::kStage) {
    state = EachShape(state, [&](const Fields &fields) {
      Fields next = fields;
      next.Set(kStage, Const(1, action.callee->getName().str()));
      return next;
    });
  } else if (action.kind == Action::Kind::kSend) {
    ApplySend(s, state, result);
  } else if (action.kind == Action::Kind::kCall) {
    ApplyCall(action, s, f, HolderOf(plan.subject), state, result);
  } else if (action.kind == Action::Kind::kStore) {
    state = ApplyStore(action, s, f, plan, state);
  } else if (action.kind == Action::Kind::kNeighbour) {
    state = ApplyNeighbour(action, f, state);
  } else if (action.kind == Action::Kind::kClear) {
    state = EachShape(state, Cleared);
  } else if (action.kind == Action::Kind::kClobber) {
    state = EachShape(state, [&](const Fields &fields) {
      Action at = Located(action, fields);
      Fields next = fields;
      for (int slot : SlotsOf(at)) {
        next.Set(static_cast<size_t>(slot),
                 Clobbered(at, fields, slot, f->getASTContext()));
      }
      return next;
    });
  } else {
    ApplyPointer(action, f, plan, state, result);
  }
}

// An action on the pointer to the object: it is given another object or none,
// or others are given it. The object it was to is left where others may find
// it, if it is there; one given back (kfree) is gone.
void Engine::ApplyPointer(const Action &action,
                          const FunctionDecl *absl_nonnull f, const Plan &plan,
                          Shapes &state, FlowResult &result) {
  if (action.kind == Action::Kind::kKeep) {
    bool fresh = !action.place.empty() && leaked_.insert(action.place).second;
    kept_changed_ = kept_changed_ || fresh;
    state = KeptFor(state, action.records);
  }
  bool freed = action.kind == Action::Kind::kFree && action.call != nullptr;
  if (!freed) {
    Merge(result.kept, Found(state));
  }
  if (action.kind == Action::Kind::kFree) {
    state = {};  // no object is left on this path
  } else if (action.kind == Action::Kind::kMake) {
    state = ObjectMade(action, plan.subject, f);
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
      Key callee(Definition(CalleeOf(action)), action.param);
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
      push_callees(BuildPlan(f, SubjectOf(key)));
    } else {
      summaries_[key] = Compute(f, key.second);
      stack.pop_back();
    }
  }
}

// The object of a function a key names: its parameter, or, by -1, the one it
// makes and returns (Action::param of kMake).
const VarDecl *absl_nonnull Engine::SubjectOf(const Key &key) {
  // Such a key is of a function that makes one (Making).
  const VarDecl *made = key.second < 0 ? MadeIn(key.first) : nullptr;
  return key.second < 0
             ? made
             : key.first->getParamDecl(static_cast<unsigned>(key.second));
}

// Whether `action` itself stores in the object what a request is told by.
bool StoresInObject(const Action &action) {
  return (action.kind == Action::Kind::kStore && action.slot != kEnd) ||
         action.kind == Action::Kind::kClobber ||
         action.kind == Action::Kind::kStage ||
         action.kind == Action::Kind::kClear;
}

// Whether `action` may store beside the object what counts a size of it: in a
// struct some function sends as an argument (FindSent).
bool Engine::CountsSize(const Action &action) const {
  return action.kind == Action::Kind::kNeighbour &&
         absl::c_any_of(sent_, [&](const Place &place) {
           return Overlap(place, action.place);
         });
}

// Puts in sent_ each place beside an object that some function gives an element
// of in_args the address of: no other struct is one a size is counted in
// (CountedAsSent).
void Engine::FindSent() {
  for (const FunctionDecl *f : Bodies()) {
    for (const Stmt *s : FactsOf(f).nodes.stmts) {
      const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
      const auto *member =
          assign == nullptr || assign->getOpcode() != clang::BO_Assign
              ? nullptr
              : llvm::dyn_cast<clang::MemberExpr>(
                    assign->getLHS()->IgnoreParens());
      if (member == nullptr || member->getMemberDecl()->getName() != "value") {
        continue;
      }
      std::optional<Name> name = NameOfPointer(assign->getRHS(), NamesOf(f));
      if (name && !name->place.empty()) {
        sent_.insert(name->place);
      }
    }
  }
}

Summary Engine::Compute(const FunctionDecl *absl_nonnull body, int param) {
  if (!body->doesThisDeclarationHaveABody()) {
    return {.why = absl::StrCat(body->getName().str(),
                                " has no body in the units given")};
  }
  Plan plan = BuildPlan(body, SubjectOf(Key(body, param)));
  Resolve(plan, body);
  if (std::vector<std::string> escapes = plan.Escapes(); !escapes.empty()) {
    return {.why = absl::StrJoin(escapes, "; ")};
  }
  bool sends = absl::c_any_of(
      plan.actions, [&](const auto &keyed) { return Sends(keyed.second); });
  ValueUses values = ValuesUsed(plan);
  absl::flat_hash_set<const FunctionDecl *> reaches = {body};
  bool stores = false;
  bool beside = false;
  bool counts = false;
  for (const auto &[key, action] : plan.actions) {
    counts = counts || CountsSize(action);
    stores = stores || StoresInObject(action);
    beside = beside || action.kind == Action::Kind::kNeighbour ||
             action.kind == Action::Kind::kKeep;
    if (action.kind == Action::Kind::kCall) {
      // Every callee's summary is there and derived, or the plan has an escape.
      const Summary &callee =
          summaries_.find(Key(Definition(CalleeOf(action)), action.param))
              ->second;
      reaches.insert(callee.reaches.begin(), callee.reaches.end());
      stores = stores || callee.stores;
      beside = beside || callee.beside;
      counts = counts || callee.counts;
    }
  }
  return {.ok = true,
          .plan = std::move(plan),
          .sends = sends,
          .stores = stores,
          .beside = beside,
          .counts = counts,
          .values = values,
          .reaches = std::move(reaches)};
}

// The literal each edge out of `block` adds to the guards: the condition of
// an if or a loop on its first edge, its negation on the second; none for
// other terminators.
// Read once for each block, as a run comes to one many times.
const std::vector<Edge> &Engine::Edges(const clang::CFGBlock &block,
                                       const FunctionDecl *absl_nonnull f) {
  auto [it, fresh] = edges_.try_emplace(&block);
  if (!fresh) {
    return *it->second;
  }
  it->second = std::make_unique<std::vector<Edge>>();
  std::vector<Edge> &edges = *it->second;
  const Stmt *terminator = block.getTerminatorStmt();
  const Expr *condition = nullptr;
  if (const auto *if_stmt = llvm::dyn_cast_or_null<clang::IfStmt>(terminator)) {
    condition = if_stmt->getCond();
  } else if (const auto *while_stmt =
                 llvm::dyn_cast_or_null<clang::WhileStmt>(terminator)) {
    condition = while_stmt->getCond();
  } else if (const auto *for_stmt =
                 llvm::dyn_cast_or_null<clang::ForStmt>(terminator)) {
    condition = for_stmt->getCond();
  } else if (const auto *do_stmt =
                 llvm::dyn_cast_or_null<clang::DoStmt>(terminator)) {
    condition = do_stmt->getCond();
  }
  std::string literal = condition == nullptr ? "" : Literal(condition, f);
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
      edges.push_back({.target = target, .literal = taken, .index = edge});
    }
    ++edge;
  }
  return edges;
}

Shapes Labelled(const Shapes &state, const std::string &literal) {
  if (literal.empty()) {
    return state;
  }
  Shapes out;
  for (const auto &[fields, guards] : state) {
    Guards labelled = guards;
    if (IsCondition(literal)) {
      labelled.erase(Negated(literal));  // what it was in an earlier turn
      labelled.insert("opaque");         // and in what has no name for it
    }
    labelled.insert(literal);
    Merge(out, {{fields, std::move(labelled)}});
  }
  return out;
}

// Whether each value of `init`, a semantic initialiser, is zero. The work holds
// no null: a semantic list has every element set (SemaInit.cpp,
// FillInEmptyInitializations fills a struct's fields, and
// InitListExpr::setArrayFiller an array's holes).
bool IsAllZero(const Expr *absl_nonnull init, const ASTContext &context) {
  std::vector<const Expr *> work = {init};
  bool zero = true;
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
  return zero;
}

// Each field of a struct that `list`, the semantic list of one, gives a value,
// with that value: a list holds one element per named field, in order
// (ArgsInitialised).
std::vector<std::pair<const clang::FieldDecl *, const Expr *>> Elements(
    const clang::InitListExpr *absl_nonnull list) {
  std::vector<std::pair<const clang::FieldDecl *, const Expr *>> elements;
  for (const clang::FieldDecl *field :
       list->getType()->getAsRecordDecl()->getDefinitionOrSelf()->fields()) {
    if (!field->isUnnamedBitField()) {
      auto index = static_cast<unsigned>(elements.size());
      elements.emplace_back(field, list->getInit(index));
    }
  }
  return elements;
}

// The slots of the object that its field `field` is: one, or each of an
// array's; none for a field no row tells of, and every one for a field no rule
// knows.
std::vector<int> SlotsOfField(const clang::FieldDecl *absl_nonnull field) {
  std::string_view name = field->getName();
  auto slot = static_cast<int>(
      std::distance(kSlotNames.begin(), absl::c_find(kSlotNames, name)));
  if (slot < kInSize0) {
    return {slot};
  }
  if (name == "end") {
    return {kEnd};
  }
  if (name == "in_args" || name == "out_args") {
    return SlotsOf(
        {.kind = Action::Kind::kClobber, .group = name == "in_args" ? 0 : 1});
  }
  return absl::c_linear_search(kUntracked, name)
             ? std::vector<int>{}
             : SlotsOf({.kind = Action::Kind::kClobber});
}

// Puts in `fields` what the element `init` of the object's list gives its field
// `field`: a constant in a slot of its own; in an array, a value the analysis
// does not read in each of its slots.
void Initialise(const clang::FieldDecl *absl_nonnull field,
                const Expr *absl_nonnull init, const ASTContext &context,
                Fields &fields) {
  Value unknown =
      Top(absl::StrCat("the initialiser gives it `", Text(init, context), "`"));
  std::vector<int> slots = SlotsOfField(field);
  std::optional<int64_t> n =
      slots.size() == 1 && slots[0] != kEnd ? Int(init, context) : std::nullopt;
  for (int slot : slots) {
    fields.Set(static_cast<size_t>(slot),
               n ? Fit({.bits = FieldBits(field, context),
                        .field_signed = IsSigned(field->getType())},
                       Const(*n, Text(init, context)), slot)
                 : unknown);
  }
}

// What `init`, the initialiser of what holds the object `way` before it, gives
// the object: the element of its lists on the way, or the first on it that is
// no list, which gives the object and more. Null when there is none.
const Expr *absl_nullable ObjectInitialiser(const Expr *absl_nullable init,
                                            const Way &way) {
  for (const clang::FieldDecl *step : way) {
    const auto *list = llvm::dyn_cast_or_null<clang::InitListExpr>(init);
    if (list == nullptr) {
      return init;
    }
    for (const auto &[field, element] : Elements(list)) {
      init = field == step ? element : init;
    }
  }
  return init;
}

// The state the declaration of the root `subject` gives its object: what the
// lists of its initialiser give each field on the way to it, and then each of
// its own. What they leave out is zero, as all is in FUSE_ARGS's `{}`
// (fuse_i.h).
Fields Engine::InitialFields(const VarDecl *absl_nonnull subject) {
  const ASTContext &context = subject->getASTContext();
  const Expr *init = ObjectInitialiser(
      subject->getInit(), WayFrom(subject->getType()).value_or(Way{}));
  Fields fields = Fields(Const(0, "{}"));
  if (init == nullptr) {
    fields = Fields(Top("the object has no initialiser"));
  } else if (const auto *list = llvm::dyn_cast<clang::InitListExpr>(init)) {
    for (const auto &[field, element] : Elements(list)) {
      if (!IsAllZero(element, context)) {
        Initialise(field, element, context, fields);
      }
    }
  } else if (!IsAllZero(init, context)) {
    fields = Fields(Top(absl::StrCat("the initialiser `", Text(init, context),
                                     "` is not a list")));
  }
  return Unsent(fields, subject);
}

// What the statement `s` does to the object: its action in the plan, if any,
// and what others may do meanwhile when it calls (O23). What a callee given the
// object does is its run's.
void Engine::Perform(const Stmt *absl_nonnull s,
                     const FunctionDecl *absl_nonnull f, const Plan &plan,
                     Shapes &state, FlowResult &result) {
  const Action *action = plan.Find(s);
  if (action != nullptr) {
    Apply(*action, s, f, plan, state, result);
  }
  const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
  bool followed = action != nullptr && (action->kind == Action::Kind::kCall ||
                                        action->kind == Action::Kind::kStage);
  if (call != nullptr && !followed) {
    LetOthersRun(call, state, result);
  }
  NoteResult(s, f, plan, state);
}

// The value that `s`, a return or what gives a variable a value
// (VariableStored), gives; null for one it does not give plainly.
const Expr *absl_nullable ValueGiven(const Stmt *absl_nonnull s) {
  if (const auto *back = llvm::dyn_cast<clang::ReturnStmt>(s)) {
    return back->getRetValue();
  }
  if (const auto *decl = llvm::dyn_cast<clang::DeclStmt>(s)) {
    return llvm::cast<VarDecl>(*decl->decl_begin())->getInit();
  }
  const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
  return assign != nullptr && assign->getOpcode() == clang::BO_Assign
             ? assign->getRHS()
             : nullptr;
}

// kResult after `step`, where it was `result`.
Value ResultAfter(const ResultStep &step, const Value &result) {
  if (step.constant) {
    return Const(*step.constant, "");
  }
  bool given = step.by_call
                   ? result.var == nullptr
                   : step.loaded != nullptr && step.loaded == result.var;
  if (given && result.kind == Value::Kind::kConst) {
    Value next = result;
    next.var = step.stored;
    return next;
  }
  // What another variable is given is no matter to the one that has it.
  bool other = !step.returns && result.var != step.stored && !step.by_call;
  return other ? result : Top("");
}

// Whether `s` is a call that `plan` has the object given to.
bool IsFollowedCall(const Stmt *absl_nonnull s, const Plan &plan) {
  const Action *action = plan.Find(s);
  return action != nullptr && action->kind == Action::Kind::kCall;
}

// Puts in `step`, of `f`, what `value` is, which it returns or stores.
void Engine::AddValue(const Expr *absl_nonnull value,
                      const FunctionDecl *absl_nonnull f, const Plan &plan,
                      ResultStep &step) {
  const Expr *bare = value->IgnoreParenImpCasts();
  const VarDecl *stored = step.stored;
  // A conversion to another type may change it.
  if (ASTContext::hasSameUnqualifiedType(bare->getType(), value->getType())) {
    step.by_call =
        IsFollowedCall(bare, plan) && (step.returns || IsByName(stored, f));
    step.loaded = step.returns ? PlainInteger(bare, f) : nullptr;
  }
  if (step.returns) {
    step.constant = Int(value, f->getASTContext());
  }
}

// Keeps kResult (O24) past `s`, an element of the CFG of `f`. A call given the
// object has put its constant there (ApplyCall), and any other says that none
// is known before a variable has it.
void Engine::NoteResult(const Stmt *absl_nonnull s,
                        const FunctionDecl *absl_nonnull f, const Plan &plan,
                        Shapes &state) {
  if (llvm::isa<clang::CallExpr>(s)) {
    bool given = IsFollowedCall(s, plan);
    state = EachShape(state, [&](const Fields &fields) {
      Fields next = fields;
      next.Set(kResult, given || fields[kResult].var != nullptr
                            ? fields[kResult]
                            : Top(""));
      return next;
    });
    return;
  }
  ResultStep step = {.returns = llvm::isa<clang::ReturnStmt>(s),
                     .stored = VariableStored(s)};
  if (!step.returns && step.stored == nullptr) {
    return;
  }
  if (const Expr *value = ValueGiven(s)) {
    AddValue(value, f, plan, step);
  }
  state = EachShape(state, [&](const Fields &fields) {
    Fields next = fields;
    next.Set(kResult, ResultAfter(step, fields[kResult]));
    return next;
  });
}

// A test of a variable at the end of a block: whether it is `number`, on the
// edge with the index `equal`, and is not on the other.
struct ResultTest {
  const VarDecl *absl_nullable var = nullptr;
  int64_t number = 0;
  size_t equal = 0;
};

// What `block` tests last when that is a variable against a constant, or by
// itself against 0; nothing for any other test.
std::optional<ResultTest> TestOf(const clang::CFGBlock &block,
                                 const ASTContext &context) {
  const auto *test =
      llvm::dyn_cast_or_null<Expr>(block.getTerminatorCondition());
  if (test == nullptr || block.succ_size() != 2 ||
      llvm::isa<clang::SwitchStmt>(block.getTerminatorStmt())) {
    return std::nullopt;
  }
  test = test->IgnoreParenImpCasts();
  ResultTest found = {.equal = 1};
  const auto *compared = llvm::dyn_cast<clang::BinaryOperator>(test);
  if (compared != nullptr && compared->isEqualityOp()) {
    std::optional<int64_t> n = Int(compared->getRHS(), context);
    if (!n || !ASTContext::hasSameUnqualifiedType(
                  compared->getLHS()->getType(),
                  compared->getLHS()->IgnoreParenImpCasts()->getType())) {
      return std::nullopt;
    }
    found.number = *n;
    found.equal = compared->getOpcode() == clang::BO_EQ ? 0 : 1;
    test = compared->getLHS()->IgnoreParenImpCasts();
  }
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(test);
  found.var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  return found.var == nullptr ? std::nullopt : std::optional(found);
}

// Those of `state` that may take the edge `edge` past `test`.
Shapes Taking(const Shapes &state, absl::optional_ref<const ResultTest> test,
              size_t edge) {
  Shapes taking = state;
  absl::erase_if(taking, [&](const auto &shape) {
    const Value &result = shape.first[kResult];
    return test.has_value() && result.kind == Value::Kind::kConst &&
           result.var == test->var &&
           (result.number == test->number) != (edge == test->equal);
  });
  return taking;
}

void Engine::Transfer(const clang::CFGBlock &block,
                      const FunctionDecl *absl_nonnull f,
                      const VarDecl *absl_nonnull subject, const Plan &plan,
                      Shapes &state, FlowResult &result) {
  for (const clang::CFGElement &element : block) {
    // An element of another kind refuses the function (AddElement), whose
    // plan is then not run. A declaration of several variables is one
    // synthetic DeclStmt per variable in the CFG (CFGBuilder::VisitDeclStmt).
    const Stmt *s = element.castAs<clang::CFGStmt>().getStmt();
    const auto *decl = llvm::dyn_cast<clang::DeclStmt>(s);
    if (decl != nullptr && *decl->decl_begin() == subject) {
      // A pointer's initialiser, an action, has given it its object by now.
      if (!OnHeap(subject)) {
        state = {{InitialFields(subject), {}}};
      } else if (!subject->hasInit()) {
        state = {};
      }
    } else {
      Perform(s, f, plan, state, result);
    }
  }
}

// The edge out of `block` that is taken when `subject`, a pointer to the
// object, is NULL, by what the block tests last: that pointer, or whether it is
// or is not NULL. No object is there then. Nothing for any other test.
std::optional<size_t> NullEdge(const clang::CFGBlock &block,
                               const VarDecl *absl_nonnull subject,
                               ASTContext &context) {
  const auto *test =
      llvm::dyn_cast_or_null<Expr>(block.getTerminatorCondition());
  if (test == nullptr || !subject->getType()->isPointerType() ||
      block.succ_size() != 2 ||
      llvm::isa<clang::SwitchStmt>(block.getTerminatorStmt())) {
    return std::nullopt;
  }
  bool null_is_true = false;
  test = test->IgnoreParenImpCasts();
  while (const auto *negated = llvm::dyn_cast<clang::UnaryOperator>(test)) {
    if (negated->getOpcode() != clang::UO_LNot) {
      return std::nullopt;
    }
    null_is_true = !null_is_true;
    test = negated->getSubExpr()->IgnoreParenImpCasts();
  }
  const auto *compared = llvm::dyn_cast<clang::BinaryOperator>(test);
  if (compared != nullptr && compared->isEqualityOp() &&
      IsNull(compared->getRHS(), context)) {
    null_is_true = null_is_true != (compared->getOpcode() == clang::BO_EQ);
    test = compared->getLHS()->IgnoreParenImpCasts();
  }
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(test);
  if (ref == nullptr || ref->getDecl() != subject) {
    return std::nullopt;
  }
  return null_is_true ? 0 : 1;  // the first edge is of a test that holds
}

// The shapes at each send and at the exit of `f`, for one object, from
// `initial` at its entry: a worklist over every block and every edge of the
// CFG to a fixpoint (O4).
FlowResult Engine::Run(const FunctionDecl *absl_nonnull f,
                       const VarDecl *absl_nonnull subject, const Plan &plan,
                       const Shapes &initial) {
  FlowResult result;
  ASTContext &context = f->getASTContext();
  const clang::CFG &cfg = *FactsOf(f).cfg;
  absl::btree_map<unsigned, Shapes> in = {
      {cfg.getEntry().getBlockID(), initial}};
  // The block with the highest number first: Clang numbers a block after those
  // that follow it but by a loop's way back (CFGBuilder builds a function from
  // its end), so what leads to one has mostly come together by then.
  absl::btree_map<unsigned, const clang::CFGBlock *, std::greater<>> work = {
      {cfg.getEntry().getBlockID(), &cfg.getEntry()}};
  while (!work.empty()) {
    const clang::CFGBlock *block = work.begin()->second;
    work.erase(work.begin());
    Shapes state = in.find(block->getBlockID())->second;
    Transfer(*block, f, subject, plan, state, result);
    std::optional<size_t> null = NullEdge(*block, subject, context);
    std::optional<ResultTest> test = TestOf(*block, context);
    for (const auto &[target, literal, edge] : Edges(*block, f)) {
      auto [it, fresh] = in.try_emplace(target->getBlockID());
      Shapes taken = edge == null
                         ? Shapes{}  // no object
                         : Labelled(Taking(state, test, edge), literal);
      if (Merge(it->second, taken) || fresh) {
        work.try_emplace(target->getBlockID(), target);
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
LocalUse AddressOfLocal(const clang::UnaryOperator *absl_nonnull address,
                        const Plan &plan, ASTContext &context) {
  const Stmt *user = ParentStmt(address, context);
  while (llvm::isa_and_nonnull<clang::ImplicitCastExpr>(user)) {
    user = ParentStmt(user, context);
  }
  const auto *call = llvm::dyn_cast_or_null<clang::CallExpr>(user);
  if (call != nullptr && call->getBuiltinCallee() == clang::Builtin::BImemset &&
      call->getArg(0)->IgnoreParenImpCasts() == address &&
      ValueUnused(call, context)) {
    return {.kind = LocalUse::Kind::kStore, .key = call};
  }
  const Action *action = user == nullptr ? nullptr : plan.Find(user);
  bool stored = action != nullptr && action->kind == Action::Kind::kStore &&
                action->group == kInValues && ValueUnused(user, context);
  return {.kind = stored ? LocalUse::Kind::kLoad : LocalUse::Kind::kEscape};
}

// What the reference `ref` to a local struct does to it. `plan` is of the
// object its address may be stored in.
LocalUse Engine::UseOfLocal(const clang::DeclRefExpr *absl_nonnull ref,
                            const Plan &plan,
                            const FunctionDecl *absl_nonnull f) {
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
    return {.kind = LocalUse::Kind::kLoad};
  }
  if (const clang::BinaryOperator *assign = Assignment(parent)) {
    // The value is the variable's in an integer field, converted to it.
    bool kept = assign->getOpcode() == clang::BO_Assign && field != nullptr &&
                field->getType()->isIntegerType();
    return {
        .kind = LocalUse::Kind::kStore,
        .key = assign,
        .store = {.field = field,
                  .var = kept ? PlainInteger(assign->getRHS(), f) : nullptr}};
  }
  const auto *unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  if (unary != nullptr && unary->isIncrementDecrementOp()) {
    return {.kind = LocalUse::Kind::kStore,
            .key = unary,
            .store = {.field = field}};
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
std::optional<FieldStores> Engine::StoresOf(
    const VarDecl *absl_nonnull local, const Plan &plan,
    const FunctionDecl *absl_nonnull f) {
  const Facts &facts = FactsOf(f);
  FieldStores stores;
  std::vector<const Stmt *> keys;
  keys.reserve(plan.actions.size());
  for (const auto &[key, action] : plan.actions) {
    keys.push_back(key);
  }
  for (const clang::DeclRefExpr *ref : RefsTo(local, f)) {
    LocalUse use = UseOfLocal(ref, plan, f);
    if (use.kind == LocalUse::Kind::kLoad) {
      continue;
    }
    if (use.kind == LocalUse::Kind::kEscape ||
        !facts.elements.contains(use.key) ||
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
void ApplyFieldStore(const Stmt *absl_nonnull s,
                     const VarDecl *absl_nonnull local,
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
Held Engine::HeldAt(const Stmt *absl_nonnull site,
                    const VarDecl *absl_nonnull local,
                    const FieldStores &stores,
                    const FunctionDecl *absl_nonnull f) {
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
      if (const VarDecl *stored = VariableStored(s)) {
        absl::erase_if(
            held, [&](const auto &holds) { return holds.second == stored; });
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

// What the function of `plan` and those it hands the object to, a stage too, do
// with the elements' values. One whose effect is not derived may load any; that
// is a stage, whose stores are not the plan's (O8), or the plan has an escape.
ValueUses Engine::ValuesUsed(const Plan &plan) const {
  ValueUses values = plan.values;
  for (const auto &[key, action] : plan.actions) {
    if (action.callee == nullptr) {
      continue;
    }
    auto it = summaries_.find(Key(Definition(CalleeOf(action)), action.param));
    values.Add(it == summaries_.end() || !it->second.ok
                   ? ValueUses{.loads = true}
                   : it->second.values);
  }
  return values;
}

// The first field of the struct `local` that holds what the size `v` does: the
// same variable's value converted to an integer of the same width and sign, in
// the struct's first `sent` bytes. Null when there is none.
const clang::FieldDecl *absl_nullable CountOf(const Value &v,
                                              const VarDecl *absl_nonnull local,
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

// Whether `field` of a local struct is in the struct's first `sent` bytes.
bool IsSentWithin(const clang::FieldDecl *absl_nonnull field, int64_t sent,
                  const ASTContext &context) {
  return context.getFieldOffset(field) + FieldBits(field, context) <=
         static_cast<uint64_t>(sent) * context.getCharWidth();
}

// Where a walk over the CFG goes on: a block, the element in it, and whether
// what it looks for was stored in on the way.
struct Walk {
  const clang::CFGBlock *absl_nonnull block;
  size_t element = 0;
  bool stored = false;
};

// The walks that start after the element `from` of `cfg`.
std::vector<Walk> WalksAfter(const Stmt *absl_nonnull from,
                             const clang::CFG &cfg) {
  std::vector<Walk> walks;
  for (const clang::CFGBlock *block : cfg) {
    for (size_t i = 0; i < block->size(); ++i) {
      if ((*block)[i].castAs<clang::CFGStmt>().getStmt() == from) {
        walks.push_back({.block = block, .element = i + 1});
      }
    }
  }
  return walks;
}

// Takes `walk` through the rest of its block, and the statement it ended at:
// one that is `from` again, or `site`, when that is the `once` it is run or
// what is looked for was stored in before it. Null at the block's end.
const Stmt *absl_nullable WalkBlock(
    Walk &walk, const Stmt *absl_nonnull from, const Stmt *absl_nonnull site,
    bool once, absl::FunctionRef<bool(const Stmt *absl_nonnull)> stores) {
  for (; walk.element < walk.block->size(); ++walk.element) {
    const Stmt *s =
        (*walk.block)[walk.element].castAs<clang::CFGStmt>().getStmt();
    if (s == site && (once || walk.stored)) {
      return s;
    }
    walk.stored = walk.stored || stores(s);
    if (s == from) {
      return s;
    }
  }
  return nullptr;
}

// Whether the field `field` of the struct `local` is at `site` what it was when
// the element `from` of the CFG ran last: no path from there to `site`, but one
// by `from` again, stores in it. What a shape has of `from` it has from that
// last time, whatever other paths lead to `site`. With `once`, a shape that has
// been at `site` has nothing of `from` any more (WithoutLoads).
bool Engine::HoldsSince(const Stmt *absl_nonnull from,
                        const Stmt *absl_nonnull site,
                        const clang::FieldDecl *absl_nonnull field,
                        const VarDecl *absl_nonnull local,
                        const FieldStores &stores, bool once,
                        const FunctionDecl *absl_nonnull f) {
  auto stores_it = [&](const Stmt *absl_nonnull s) {
    const auto *decl = llvm::dyn_cast<clang::DeclStmt>(s);
    auto it = stores.find(s);
    return (decl != nullptr && *decl->decl_begin() == local) ||
           (it != stores.end() &&
            (it->second.field == nullptr || it->second.field == field));
  };
  std::vector<Walk> work = WalksAfter(from, *FactsOf(f).cfg);
  absl::flat_hash_set<std::pair<const clang::CFGBlock *, bool>> seen;
  while (!work.empty()) {
    Walk walk = work.back();
    work.pop_back();
    const Stmt *last = WalkBlock(walk, from, site, once, stores_it);
    if (last == site && walk.stored) {
      return false;
    }
    if (last != nullptr) {
      continue;
    }
    for (const clang::CFGBlock *next : Successors(*walk.block)) {
      if (seen.emplace(next, walk.stored).second) {
        work.push_back({.block = next, .stored = walk.stored});
      }
    }
  }
  return true;
}

// The field the size `v` was read back from, or that held what the variable it
// was read from did, when it is one of the struct `local`, sent within the
// struct's first `sent` bytes, that the size holds whole, and that no store may
// have changed on any path from there to `site` (O20). Null when there is none.
const clang::FieldDecl *absl_nullable Engine::ReadBack(
    const Value &v, const VarDecl *absl_nonnull local,
    const FieldStores &stores, const Stmt *absl_nonnull site, int64_t sent,
    const FunctionDecl *absl_nonnull f) {
  const Stmt *load = v.load;
  if (load == nullptr) {
    return nullptr;
  }
  // Of a variable: the field that held the same when the size was stored.
  const clang::FieldDecl *field =
      v.fields.empty() ? CountOf(v, local, HeldAt(load, local, stores, f), sent)
                       : v.fields[0];
  if (field == nullptr || (!v.fields.empty() && v.var != local)) {
    return nullptr;
  }
  bool whole = FieldBits(field, f->getASTContext()) == v.bits &&
               IsSigned(field->getType()) == v.is_signed &&
               IsSentWithin(field, sent, f->getASTContext());
  return whole && HoldsSince(load, site, field, local, stores,
                             /*once=*/true, f)
             ? field
             : nullptr;
}

// `fields`, a shape at `site`, with each size that a field of the first
// argument's struct holds too named by that field (O11, O20). Of a send that
// waits alone: what is stored in the struct after the site is not looked at.
Fields Engine::Counted(Fields fields, const Stmt *absl_nonnull site,
                       const Plan &plan, const FunctionDecl *absl_nonnull f) {
  const Value &first = fields[kInValue0];
  const Value &sent = fields[kInSize0];
  const VarDecl *local = first.var;
  if (local == nullptr || first.kind != Value::Kind::kAddress ||
      sent.kind != Value::Kind::kConst || fields[kInNumargs].number == 0 ||
      ValuesUsed(plan).loads) {
    return fields;
  }
  std::optional<FieldStores> stores = StoresOf(local, plan, f);
  if (!stores) {
    return fields;
  }
  Held held = HeldAt(site, local, *stores, f);
  for (int slot = kInSize1; slot < kInValue0; ++slot) {
    const Value &v = fields[static_cast<size_t>(slot)];
    bool variable = v.kind == Value::Kind::kEq || v.kind == Value::Kind::kWraps;
    if (const clang::FieldDecl *field =
            variable ? CountOf(v, local, held, sent.number)
                     : ReadBack(v, local, *stores, site, sent.number, f)) {
      fields.Set(static_cast<size_t>(slot),
                 {.kind = Value::Kind::kCounted, .text = CountedBy(field)});
    }
  }
  return fields;
}

// `fields`, a shape at a send, with each size a field beside the object counts
// refused unless that field is sent: the first argument is there, and is the
// struct the field is one of, as far as the field (O18). Nothing loads an
// element's value, by which the struct could be stored in, or the object would
// have escaped (RowsOfRoot).
Fields Engine::CountedAsSent(Fields fields) {
  const Value &first = fields[kInValue0];
  const Value &sent = fields[kInSize0];
  bool there = first.kind == Value::Kind::kAddress &&
               sent.kind == Value::Kind::kConst &&
               fields[kInNumargs].number != 0;
  for (int slot = kInSize1; slot < kInValue0; ++slot) {
    const Value &v = fields[static_cast<size_t>(slot)];
    if (v.kind != Value::Kind::kCounted || v.place.empty()) {
      continue;
    }
    Place record = v.place;
    record.pop_back();
    // Who has the address of a place beside it may store there unseen (O23).
    there = there && absl::c_none_of(leaked_, [&](const Place &leaked) {
              return Overlap(leaked, v.place);
            });
    if (!there || first.place != record ||
        v.number > sent.number * std::numeric_limits<uint8_t>::digits) {
      fields.Set(static_cast<size_t>(slot),
                 Top(absl::StrCat("`", CountingField(v.text),
                                  "`, which counts it, is not in the first "
                                  "argument as it is sent")));
    }
  }
  return fields;
}

// `fields` with each size of one byte whose element's value is a literal that
// starts with a NUL named as that NUL (O14).
Fields Terminated(Fields fields) {
  for (int i = 0; i < kInSizes; ++i) {
    auto size = static_cast<size_t>(kInSize0) + static_cast<size_t>(i);
    auto value = static_cast<size_t>(kInValue0) + static_cast<size_t>(i);
    if (IsConst(fields[size], 1) && fields[value].kind == Value::Kind::kNul) {
      fields.Set(size, fields[value]);
    }
  }
  return fields;
}

// The run of `f`, for one object, from `initial` at its entry, once every
// callee it reaches has been run from the shape it is called with: a run that
// asks for one is made again after it, with an explicit stack. It ends: no
// callee whose effect is derived calls itself with the object (Summarise), and
// each run asks for finitely many shapes (Run's own fixpoint).
FlowResult Engine::Evaluate(const FunctionDecl *absl_nonnull f,
                            const VarDecl *absl_nonnull subject,
                            const Plan &plan, const Shapes &initial) {
  for (;;) {
    missing_.clear();
    FlowResult result = Run(f, subject, plan, initial);
    if (missing_.empty()) {
      return result;
    }
    RunMissing();
  }
}

// The runs of callees the last run asked for, and those that they ask for.
void Engine::RunMissing() {
  std::vector<CalleeRun> stack = std::move(missing_);
  while (!stack.empty()) {
    CalleeRun next = stack.back();
    const auto &[key, fields] = next;
    const FunctionDecl *body = key.first;
    missing_.clear();
    Shapes entry;  // of an object it makes, none
    if (key.second >= 0) {
      entry = {{fields, {}}};
    }
    FlowResult flow =
        Run(body, SubjectOf(key), summaries_.find(key)->second.plan, entry);
    if (missing_.empty()) {
      flow.exit = WithoutConditions(flow.exit);
      flow.kept = WithoutConditions(flow.kept);
      for (SendSite &send : flow.sends) {
        send.shapes = WithoutConditions(send.shapes);
      }
      runs_.insert_or_assign(next, std::move(flow));
      stack.pop_back();
    } else {
      absl::c_move(missing_, std::back_inserter(stack));
    }
  }
}

// The item of a value a row prints: of a copied size, what is copied, and of
// one left unsaid, its source text.
std::string Item(const Value &v) {
  if (v.kind != Value::Kind::kConst) {
    bool by_path =
        v.kind == Value::Kind::kCopied || v.kind == Value::Kind::kTop;
    return absl::StrCat(kValueForms[static_cast<size_t>(v.kind)].head, "[",
                        by_path ? v.path : v.text, "]");
  }
  if (v.text == absl::StrCat(v.number)) {
    return v.text;
  }
  return absl::StrCat(v.number, "[", v.text, "]");
}

// Why `v` in `slot` gives no row; nothing when it gives one.
std::optional<std::string> SlotRefusal(const Value &v, int slot) {
  if (v.kind == Value::Kind::kTop || v.kind == Value::Kind::kCopied) {
    return absl::StrCat(kSlotNames[static_cast<size_t>(slot)], ": ", v.text);
  }
  if (v.kind == Value::Kind::kWraps) {
    return absl::StrCat(kSlotNames[static_cast<size_t>(slot)], ": `", v.text,
                        "` has values ", kSlotNames[static_cast<size_t>(slot)],
                        " cannot hold");
  }
  if (v.kind == Value::Kind::kEq && v.param >= 0 && slot < kInSize0) {
    return absl::StrCat(kSlotNames[static_cast<size_t>(slot)], ": `", v.text,
                        "` is a parameter: the values its callers give are "
                        "not derived");
  }
  if (slot >= kValueForms[static_cast<size_t>(v.kind)].first_slot) {
    return std::nullopt;
  }
  return absl::StrCat(kSlotNames[static_cast<size_t>(slot)], ": `", v.text,
                      "` is not a constant");
}

// Why the size in `slot` gives no row for want of its string: a strlen+1
// size names a string only when the same element's value is stored from
// that string's path (D8); a reply's element has no value slot.
std::optional<std::string> StringRefusal(const Fields &fields, int slot) {
  const Value &v = fields[static_cast<size_t>(slot)];
  if (v.kind != Value::Kind::kStrlen1 && v.kind != Value::Kind::kChars) {
    return std::nullopt;
  }
  bool request = slot < kInSize0 + kInSizes;
  int index = request ? slot - kInSize0 + kInValue0 : slot;
  const Value &value = fields[static_cast<size_t>(index)];
  if (request && value.kind == Value::Kind::kEq && value.var == v.var &&
      value.path == v.path) {
    return std::nullopt;
  }
  return absl::StrCat(
      kSlotNames[static_cast<size_t>(slot)],
      v.kind == Value::Kind::kStrlen1 ? ": strlen+1 of `" : ": the length of `",
      v.text, "`, but its element's value is not that string");
}

// Whether the size in `slot` is one of the request's extension, copied whole,
// by what the shape itself says: a row may then say so and no more (O13).
bool IsExtension(const Fields &fields, int slot) {
  return fields[static_cast<size_t>(slot)].kind == Value::Kind::kCopied &&
         IsConst(fields[kIsExt], 1) &&
         IsConst(fields[kExtIdx], slot - kInSize0);
}

// Whether the size in `slot` may be left unsaid (O19): it is the last reply's,
// the reply may be shorter (args.h, out_argvar), and it is the value of an
// expression the analysis does not read. The row says so and claims nothing.
bool IsUnsaid(const Fields &fields, int slot) {
  const Value &v = fields[static_cast<size_t>(slot)];
  return slot == kOutSize0 + fields[kOutNumargs].number - 1 &&
         IsConst(fields[kOutArgvar], 1) && v.kind == Value::Kind::kTop &&
         !v.path.empty();
}

// Why the size in `slot`, of an element the request or its reply has, gives no
// row.
std::optional<std::string> SizeRefusal(const Fields &fields, int slot) {
  if (IsExtension(fields, slot) || IsUnsaid(fields, slot)) {
    return std::nullopt;
  }
  std::optional<std::string> why =
      SlotRefusal(fields[static_cast<size_t>(slot)], slot);
  return why ? why : StringRefusal(fields, slot);
}

std::optional<std::string> SendRefusal(const Fields &fields);

// Why `fields` gives no row: the first slot, in slot order, that is not
// derived among those the request's shape reads.
std::optional<std::string> Refusal(const Fields &fields) {
  for (int slot = 0; slot < kInSize0; ++slot) {
    if (std::optional<std::string> why =
            SlotRefusal(fields[static_cast<size_t>(slot)], slot)) {
      return why;
    }
  }
  for (int group = 0; group < 2; ++group) {
    int64_t count = fields[static_cast<size_t>(CountSlot(group))].number;
    if (count > GroupSize(group)) {
      return absl::StrCat(kSlotNames[static_cast<size_t>(CountSlot(group))],
                          ": ", count, " is more than the array holds");
    }
    for (int slot = GroupBase(group); slot < GroupBase(group) + count; ++slot) {
      if (std::optional<std::string> why = SizeRefusal(fields, slot)) {
        return why;
      }
    }
  }
  return SendRefusal(fields);
}

// Why the send of `fields` gives no row, whatever its shape: a request that
// outlives the call holds the object after the function goes on, whose later
// stores, and whose end, are the request's (O7).
std::optional<std::string> SendRefusal(const Fields &fields) {
  if (fields[kSync].kind == Value::Kind::kTop) {
    return fields[kSync].text;
  }
  if (!IsConst(fields[kSync], 1)) {
    return "the request outlives the call: no funnel member that waits for "
           "the reply sends it";
  }
  return std::nullopt;
}

std::string Items(const Fields &fields, int group) {
  std::vector<std::string> items;
  auto count =
      static_cast<int>(fields[static_cast<size_t>(CountSlot(group))].number);
  items.reserve(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    items.push_back(Item(fields[static_cast<size_t>(GroupBase(group)) +
                                static_cast<size_t>(i)]));
  }
  return items.empty() ? std::string("-") : absl::StrJoin(items, ";");
}

// The field of a row that says the opcode. An object that is kept may be sent
// by one that finds it before another has made a request of it, as it was made
// or with other bytes in it (O23): that names no op, and says which bytes they
// are.
std::string OpcodeOf(const Fields &fields) {
  const Value &opcode = fields[kOpcode];
  if (opcode.kind == Value::Kind::kOverlaid) {
    return absl::StrCat(" | opcode=", Item(opcode));
  }
  if (IsConst(fields[kKept], 1) && IsConst(opcode, 0)) {
    return " | opcode=0[never stored]";
  }
  return opcode.kind == Value::Kind::kConst
             ? absl::StrCat(" | op=", Item(opcode))
             : "";
}

std::string RowOf(const Fields &fields, const Guards &guards,
                  std::string_view head, std::string_view via) {
  std::string op = OpcodeOf(fields);
  // Of an opcode that is another member's bytes nothing more is said: so may
  // the rest be.
  bool overlaid = fields[kOpcode].kind == Value::Kind::kOverlaid;
  std::optional<std::string> why =
      overlaid ? SendRefusal(fields) : Refusal(fields);
  if (why) {
    return absl::StrCat(head, " not derived: ", *why, op);
  }
  std::string end = absl::StrCat(
      " | compat=", IsConst(fields[kStage], 0) ? "none" : "adjusted",
      " | guard=", guards.empty() ? "-" : absl::StrJoin(guards, " && "));
  if (overlaid) {
    return absl::StrCat(head, " derived | via=", via, op,
                        " | in=any | out=any | flags=any", end);
  }
  std::vector<std::string> flags;
  flags.reserve(kFlagSlots.size());
  for (int slot : kFlagSlots) {
    flags.push_back(absl::StrCat(kSlotNames[static_cast<size_t>(slot)], ":",
                                 fields[static_cast<size_t>(slot)].number));
  }
  return absl::StrCat(head, " derived | via=", via, op,
                      " | in=", Items(fields, 0), " | out=", Items(fields, 1),
                      " | flags=", absl::StrJoin(flags, ","), end);
}

// `where` with the number of `site` among the sends of its function.
std::string SiteHead(const std::string &where,
                     const std::vector<const Stmt *> &sites,
                     const Stmt *absl_nonnull s) {
  return absl::StrCat(where, "#",
                      std::distance(sites.begin(), absl::c_find(sites, s)) + 1);
}

// The rows of an object that escapes by `plan`: each escape, and each of its
// sends.
void Engine::EscapeRows(const std::string &where, const Plan &plan,
                        const std::vector<const Stmt *> &sites,
                        absl::btree_set<std::string> &rows) const {
  std::vector<std::string> escapes = plan.Escapes();
  for (const std::string &why : escapes) {
    rows.insert(absl::StrCat(where, " not derived: the object `",
                             plan.subject->getName().str(),
                             "` escapes: ", why));
  }
  Fields top = Fields(Top(absl::StrCat("the object escapes: ", escapes[0])));
  for (const auto &[key, action] : plan.actions) {
    if (Sends(action)) {
      rows.insert(RowOf(top, {}, SiteHead(where, sites, key), "-"));
    }
  }
}

// The plan of the root `var` of `f`, every callee it runs summarised.
Plan Engine::RootPlan(const FunctionDecl *absl_nonnull f,
                      const VarDecl *absl_nonnull var) {
  Plan plan = BuildPlan(f, var);
  std::vector<Key> callees;
  for (const auto &[key, action] : plan.actions) {
    if (action.callee != nullptr) {
      callees.emplace_back(Definition(CalleeOf(action)), action.param);
    }
  }
  Summarise(std::move(callees));
  Resolve(plan, f);
  // The address of what is beside the object, loaded from an element, is an
  // alias container_of takes back to the object, whoever stored it there and
  // whoever loads it (O16). A callee that is not derived is an escape already.
  ValueUses values = plan.Escapes().empty() ? ValuesUsed(plan) : ValueUses{};
  if (values.loads && values.holds_beside) {
    plan.actions.emplace_back(
        nullptr, Escape("the value of an element is loaded, and one is the "
                        "address of a neighbour of the object"));
  }
  return plan;
}

// What the plan `plan` of the root `var` of `f` gives. What is kept of its
// object when the function returns is what others may find.
FlowResult Engine::RootFlow(const FunctionDecl *absl_nonnull f,
                            const VarDecl *absl_nonnull var, const Plan &plan) {
  Value initial = llvm::isa<clang::ParmVarDecl>(var)
                      ? Top("the object is a parameter, whose fields its "
                            "caller gives")
                      : Top("the object is not initialised");
  Shapes entry;  // of a pointer that has no object yet, none
  if (!OnHeap(var)) {
    entry = {{Unsent(Fields(initial), var), {}}};
  }
  FlowResult flow = Evaluate(f, var, plan, entry);
  Keep(flow.exit, f);
  Keep(flow.kept, f);
  NoteCompleted(flow.sends, f);
  return flow;
}

void Engine::RowsOfRoot(const std::string &where,
                        const FunctionDecl *absl_nonnull f,
                        const VarDecl *absl_nonnull var,
                        const std::vector<const Stmt *> &sites,
                        absl::btree_set<std::string> &rows) {
  Plan plan = RootPlan(f, var);
  if (!plan.Escapes().empty()) {
    EscapeRows(where, plan, sites, rows);
    return;
  }
  FlowResult flow = RootFlow(f, var, plan);
  // The request may outlive the call when the object does and nobody stores in
  // it any more: not `f`, nor what it calls, nor a caller it returns it to.
  bool outlives = OnHeap(var) && !flow.late && MadeIn(f) != var;
  for (const SendSite &send : flow.sends) {
    if (send.shapes.empty() && Sends(*plan.Find(send.site))) {
      rows.insert(absl::StrCat(SiteHead(where, sites, send.site),
                               " not derived: no shape reaches it: each path "
                               "to it stays in a callee, or has no object"));
    }
    SendRows(SiteHead(where, sites, send.site), send, plan, outlives, f, rows);
  }
}

// `literal`, a guard of a shape `fields` at `site`, as a row says it. A
// condition on a variable is one on the field of the first argument's struct, a
// local, that held the variable's value when it was tested last and holds it
// still: what the field converts it to is 0 when it is, and not when it is not
// if the field has each of its values (O10). Of a send that waits, as Counted.
std::string Engine::Resolved(std::string_view literal, const Fields &fields,
                             const Stmt *absl_nonnull site, const Plan &plan,
                             const FunctionDecl *absl_nonnull f) {
  if (!IsCondition(literal)) {
    return std::string(literal);
  }
  std::string_view place = literal;
  bool zero = absl::ConsumePrefix(&place, kNot);
  absl::ConsumeSuffix(&place, ")");
  absl::ConsumePrefix(&place, kCondition);
  size_t index = 0;
  const Value &first = fields[kInValue0];
  const Value &sent = fields[kInSize0];
  const VarDecl *local = first.var;
  std::optional<FieldStores> stores;
  if (absl::SimpleAtoi(place, &index) && IsConst(fields[kSync], 1) &&
      first.kind == Value::Kind::kAddress && local != nullptr &&
      sent.kind == Value::Kind::kConst && fields[kInNumargs].number != 0 &&
      !ValuesUsed(plan).loads) {
    stores = StoresOf(local, plan, f);
  }
  if (!stores) {
    return "opaque";
  }
  const clang::FieldDecl *field = FieldTested(conditions_[index], zero, local,
                                              sent.number, *stores, site, f);
  if (field == nullptr) {
    return "opaque";
  }
  std::string atom =
      absl::StrCat("arg0.", std::string_view(field->getParent()->getName()),
                   ".", std::string_view(field->getName()));
  return zero ? Negated(atom) : atom;
}

// The field of the struct `local`, in its first `sent` bytes, that held what
// the variable `load` loads did when it was tested, and holds that at `site`;
// that is not 0 when the variable is not, unless `zero`. Null when there is
// none.
const clang::FieldDecl *absl_nullable Engine::FieldTested(
    const Expr *absl_nonnull load, bool zero, const VarDecl *absl_nonnull local,
    int64_t sent, const FieldStores &stores, const Stmt *absl_nonnull site,
    const FunctionDecl *absl_nonnull f) {
  const VarDecl *tested = PlainInteger(load, f);
  const ASTContext &context = f->getASTContext();
  bool constant = Invariant(tested, f);
  Held then = HeldAt(constant ? site : load, local, stores, f);
  // In the struct's order, so that of two such fields it is always the first.
  for (const clang::FieldDecl *field :
       local->getType()->getAsRecordDecl()->getDefinitionOrSelf()->fields()) {
    auto held = then.find(field);
    if (held == then.end() || held->second != tested) {
      continue;
    }
    bool whole = zero || Preserves(context.getIntWidth(tested->getType()),
                                   IsSigned(tested->getType()),
                                   FieldBits(field, context),
                                   IsSigned(field->getType()));
    if (whole && IsSentWithin(field, sent, context) &&
        (constant || HoldsSince(load, site, field, local, stores,
                                /*once=*/false, f))) {
      return field;
    }
  }
  return nullptr;
}

// What kSync says of a send of `fields` that may outlive the call, by a
// function that does not touch the object again.
Value Engine::Outlived(const Fields &fields) const {
  if (IsConst(fields[kSync], 1)) {  // it was waited for
    return fields[kSync];
  }
  bool shared = IsConst(fields[kKept], 1) && !EndFrees(fields);
  return shared
             ? Top("the object is kept, and its completion does not free it: "
                   "others may store in it while the request has it")
             : Const(1, "");
}

// The rows of the shapes of one send in `f`, whose request may outlive the call
// when `outlives`.
void Engine::SendRows(const std::string &head, const SendSite &send,
                      const Plan &plan, bool outlives,
                      const FunctionDecl *absl_nonnull f,
                      absl::btree_set<std::string> &rows) {
  std::vector<std::pair<Fields, Guards>> shapes;
  for (const auto &[fields, guards] : send.shapes) {
    bool waited = IsConst(fields[kSync], 1);
    Fields named = Terminated(CountedAsSent(
        CountedBeside(waited ? Counted(fields, send.site, plan, f) : fields)));
    Guards resolved;
    for (const std::string &literal : guards) {
      resolved.insert(Resolved(literal, fields, send.site, plan, f));
    }
    named.Set(kSync, outlives ? Outlived(fields) : fields[kSync]);
    shapes.emplace_back(named, std::move(resolved));
  }
  // One that is as another in all a row says, and has every guard of the
  // other's and more, is that one's row.
  auto told = [&](const auto &shape) {
    return absl::c_any_of(shapes, [&](const auto &other) {
      return other.second.size() < shape.second.size() &&
             absl::c_includes(shape.second, other.second) &&
             RowOf(other.first, {}, head, send.via) ==
                 RowOf(shape.first, {}, head, send.via);
    });
  };
  for (const auto &shape : shapes) {
    const auto &[named, guards] = shape;
    if (told(shape)) {
      continue;
    }
    if (named[kOpcode].kind == Value::Kind::kEq && named[kOpcode].param >= 0) {
      ExpandedRows(head, send, named, guards, f, rows);
    } else {
      rows.insert(RowOf(named, guards, head, send.via));
    }
  }
}

// The sends of `f` in source order: the calls of a function whose summary
// sends, and the stores into a request's `args`; their place is the #N of
// the rows.
std::vector<const Stmt *> Engine::SendSites(
    const FunctionDecl *absl_nonnull f) {
  std::vector<const Stmt *> sites;
  for (const Stmt *s : FactsOf(f).nodes.stmts) {
    const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
    const FunctionDecl *callee =
        call == nullptr ? nullptr : call->getDirectCallee();
    bool sends = RequestArgsStore(s) != nullptr;
    for (unsigned i = 0; callee != nullptr && i < callee->getNumParams() &&
                         i < call->getNumArgs();
         ++i) {
      sends = sends || (IsCarrierPointer(callee->getParamDecl(i)->getType()) &&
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

// Whether `init` is the semantic list of a struct fuse_req and sets its args
// to other than zero (a union's list is UnionUse's). A struct's semantic
// list holds one element per named field, in order, each set (an unset one
// is an ImplicitValueInitExpr): SemaInit.cpp, FillInEmptyInitializations
// resizes it to numStructUnionElements and fills every field but an unnamed
// bit-field.
bool ArgsInitialised(const clang::InitListExpr *absl_nonnull init,
                     ASTContext &context) {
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
std::string RequestCast(const clang::CastExpr *absl_nonnull cast,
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
std::string Engine::StoreUse(const clang::BinaryOperator *absl_nonnull store,
                             const FunctionDecl *absl_nullable f,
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
std::string UnionUse(const Stmt *absl_nonnull s, const ASTContext &context) {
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
// points to a request, or to a carrier that is no subject of `f`: no conversion
// names what the callee makes of it. A subject so passed is an escape
// (CallUse). Null when there is none.
const Expr *absl_nullable Engine::Unmatched(
    const clang::CallExpr *absl_nonnull call,
    const FunctionDecl *absl_nullable f) {
  const auto *prototype = call->getCallee()
                              ->getType()
                              ->getPointeeType()
                              ->getAs<clang::FunctionProtoType>();
  unsigned parameters = prototype == nullptr ? 0 : prototype->getNumParams();
  for (unsigned i = parameters; i < call->getNumArgs(); ++i) {
    const Expr *arg = call->getArg(i);
    clang::QualType type = arg->getType();
    if ((type->isPointerType() && HoldsRequest(type->getPointeeType())) ||
        (IsCarrierPointer(type) && !IsSubject(arg, f))) {
      return arg;
    }
  }
  return nullptr;
}

// Why `s` may set a request's args other than by a send the analysis
// follows; empty when it does not.
std::string Engine::RequestUse(const Stmt *absl_nonnull s,
                               const FunctionDecl *absl_nullable f,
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
void Engine::RequestRows(const std::string &where,
                         const FunctionDecl *absl_nullable f,
                         const Nodes &nodes,
                         const std::vector<const Stmt *> &sites,
                         ASTContext &context,
                         absl::btree_set<std::string> &rows) {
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
void Engine::ClosureRows(const std::string &where,
                         const FunctionDecl *absl_nonnull f,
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

// Adds the rows of the sends of `call` in `f`, whose argument `index` is not
// followed, when it is a pointer to a kept object: of every shape one may have
// (O23). Whether it is.
bool Engine::RowsOfKept(const std::string &where,
                        const FunctionDecl *absl_nonnull f,
                        const std::vector<const Stmt *> &sites,
                        const clang::CallExpr *absl_nonnull call,
                        unsigned index, absl::btree_set<std::string> &rows) {
  std::optional<Taken> taken = TakenFrom(call->getArg(index), f);
  if (!taken) {
    return false;
  }
  FlowResult flow = RunOnKept(call, index, taken->record, f);
  std::string head = SiteHead(where, sites, call);
  for (const SendSite &send : flow.sends) {
    if (send.shapes.empty()) {
      rows.insert(absl::StrCat(head,
                               " not derived: no shape reaches it: no object "
                               "of its struct is kept"));
    }
    SendRows(head, send, Plan{}, !flow.late, f, rows);
  }
  return true;
}

void Engine::CallClosureRows(const std::string &where,
                             const FunctionDecl *absl_nonnull f,
                             const std::vector<const Stmt *> &sites,
                             const clang::CallExpr *absl_nonnull call,
                             absl::btree_set<std::string> &rows) {
  ASTContext &context = f->getASTContext();
  const FunctionDecl *callee = call->getDirectCallee();
  for (unsigned i = 0; callee != nullptr && i < callee->getNumParams() &&
                       i < call->getNumArgs();
       ++i) {
    if (!IsCarrierPointer(callee->getParamDecl(i)->getType()) ||
        IsSubject(call->getArg(i), f)) {
      continue;
    }
    const Summary &summary = SummaryFor(Key(Definition(callee), i));
    std::string sent =
        absl::StrCat("`", Text(call, context), "` sends `",
                     Text(call->getArg(i), context), "`, ", kNotFollowed);
    if (summary.ok && RowsOfKept(where, f, sites, call, i, rows)) {
      continue;
    }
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
bool IsCallee(const clang::DeclRefExpr *absl_nonnull ref, ASTContext &context) {
  const auto *call = llvm::dyn_cast_or_null<clang::CallExpr>(
      ParentStmt(ParentStmt(ref, context), context));
  return call != nullptr && call->getCallee()->IgnoreParenImpCasts() == ref;
}

// The functions `decl` calls other than by a call expression: those whose
// address it takes, and its variables' cleanup functions.
std::vector<const FunctionDecl *> CalledIndirectly(
    const clang::Decl *absl_nonnull decl, ASTContext &context) {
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
void Engine::AddUses(const clang::Decl *absl_nonnull decl,
                     ASTContext &context) {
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
const Uses &Engine::UsesOf(const FunctionDecl *absl_nonnull f) {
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
bool Calls(const FunctionDecl *absl_nonnull declared,
           const FunctionDecl *absl_nonnull f) {
  return declared->getDefinition() == nullptr || declared->getDefinition() == f;
}

// The records an object is made of.
bool IsObjectRecord(clang::QualType type) {
  return IsRecord(type, "fuse_args") || IsRecord(type, "fuse_in_arg") ||
         IsRecord(type, "fuse_arg");
}

bool IsPointerToObject(clang::QualType type) {
  return type->isPointerType() && IsObjectRecord(type->getPointeeType());
}

// What the lvalue `at` is a part of, or the pointer it is reached by: the base
// of a member, the array or the pointer of an element (an array that is an
// lvalue, in its place), or what `*` takes; null for a variable.
const Expr *absl_nullable BaseOf(const Expr *absl_nonnull at) {
  if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(at)) {
    return member->getBase()->IgnoreParens();
  }
  if (const auto *element = llvm::dyn_cast<clang::ArraySubscriptExpr>(at)) {
    const Expr *array = element->getBase()->IgnoreParens();
    const auto *decay = llvm::dyn_cast<clang::ImplicitCastExpr>(array);
    bool in_place = decay != nullptr &&
                    decay->getCastKind() == clang::CK_ArrayToPointerDecay;
    return in_place ? decay->getSubExpr()->IgnoreParens() : array;
  }
  // A unary operator that gives an lvalue is `*`, of a pointer, or one that
  // gives its operand (__extension__).
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(at);
  return unary == nullptr ? nullptr : unary->getSubExpr()->IgnoreParens();
}

Chain Engine::ChainOf(const Expr *absl_nonnull lvalue) {
  Chain chain;
  const Expr *at = lvalue->IgnoreParens();
  // Each step goes to the base; one that is a pointer's value ends the chain.
  while (at != nullptr) {
    const auto *member = llvm::dyn_cast<clang::MemberExpr>(at);
    if (member != nullptr) {
      const auto *field = llvm::cast<clang::FieldDecl>(member->getMemberDecl());
      chain.part = OuterRecord(field) == "fuse_args" ? field : chain.part;
      // A field that is an object, or holds one, is of what holds it.
      chain.carried = chain.carried || WayFrom(field->getType()).has_value();
    }
    const Expr *base = BaseOf(at);
    bool in_place = base != nullptr && base->isLValue();
    chain.pointer = in_place ? nullptr : base;
    at = in_place ? base : nullptr;
  }
  return chain;
}

// Whether `pointer` is of a type that may lead to an object that a request
// holds: to it, to an element of it, or to the struct it is in.
bool Engine::LeadsToObject(clang::QualType pointer, Whereabouts where) {
  return IsPointerToObject(pointer) ||
         (where == Whereabouts::kInAStruct && IsCarrierPointer(pointer));
}

// The one pointer that `from`, a pointer to a struct that holds an object, is
// made of: what an explicit conversion takes, what arithmetic moves, or what
// a statement expression or a comma ends with; `from` itself when it is none.
const Expr *absl_nonnull MadeOf(const Expr *absl_nonnull from) {
  if (const auto *cast = llvm::dyn_cast<clang::CStyleCastExpr>(from)) {
    return cast->getSubExpr()->IgnoreParenImpCasts();
  }
  const auto *block = llvm::dyn_cast<clang::StmtExpr>(from);
  if (block != nullptr) {
    // Of a pointer, so it ends with an expression.
    return llvm::cast<Expr>(block->getSubStmt()->body_back())
        ->IgnoreParenImpCasts();
  }
  const auto *sum = llvm::dyn_cast<clang::BinaryOperator>(from);
  if (sum == nullptr || sum->isAssignmentOp()) {
    return from;
  }
  const Expr *left = sum->getLHS()->IgnoreParenImpCasts();
  return sum->isAdditiveOp() && left->getType()->isPointerType()
             ? left
             : sum->getRHS()->IgnoreParenImpCasts();
}

// Whether the value of `from`, which is made of no other pointer and is no
// variable's, may be a request's object: what is loaded from memory is not, and
// what is no pointer is NULL.
bool MayGiveARequests(const Expr *absl_nonnull from) {
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(from);
  bool loaded = llvm::isa<clang::MemberExpr, clang::ArraySubscriptExpr>(from) ||
                (unary != nullptr && unary->getOpcode() == clang::UO_Deref);
  return llvm::isa<clang::CallExpr>(from) ||
         (!loaded && from->getType()->isPointerType());
}

// One step from the pointer value `e` of `f` towards what it may be to: whether
// it may be to an object a request holds, or the pointer it is made of. A
// pointer to a struct that holds an object is no request's when memory has it,
// nor when it is another type's made one: that conversion is looked at by
// itself (GivenAway). Any other expression may give one.
Step Engine::StepFrom(const Expr *absl_nonnull e,
                      const FunctionDecl *absl_nonnull f, Whereabouts where) {
  const Expr *from = e->IgnoreParenImpCasts();
  const auto *address = llvm::dyn_cast<clang::UnaryOperator>(from);
  if (address != nullptr && address->getOpcode() == clang::UO_AddrOf) {
    Chain chain = ChainOf(address->getSubExpr());
    bool replies = chain.part != nullptr && chain.part->getName() == "out_args";
    if (chain.pointer == nullptr ||
        (where == Whereabouts::kOnItsOwn && chain.carried)) {
      return {.replies = replies};
    }
    return {.lone = where == Whereabouts::kOnItsOwn,
            .replies = replies,
            .next = where == Whereabouts::kOnItsOwn ? nullptr : chain.pointer};
  }
  if (where == Whereabouts::kOnItsOwn || IsPointerToObject(from->getType())) {
    return {.lone = true};
  }
  int64_t offset = 0;
  const Expr *made_of = MadeOf(from);
  if (const Expr *inner = ContainedPointer(from, f, offset)) {
    made_of = inner;
  }
  if (made_of == from && !llvm::isa<clang::DeclRefExpr>(from)) {
    return {.lone = MayGiveARequests(from)};
  }
  return {.next = LeadsToObject(made_of->getType(), where) ? made_of : nullptr};
}

// What each value the variable `pointer` of `f` names may have is (StepFrom),
// or `pointer` itself when it names none; and, in `pointee`, what is known when
// it names a parameter, or what is not local. A name of a root is to what its
// plan follows.
std::vector<Step> Engine::StepsFrom(const Expr *absl_nonnull pointer,
                                    const FunctionDecl *absl_nonnull f,
                                    Whereabouts where, Pointee &pointee) {
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(pointer->IgnoreParenImpCasts());
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  if (std::optional<Name> name = NameOfPointer(pointer, NamesOf(f))) {
    var = name->subject;
    if (!LeadsToObject(var->getType(), where) || OnHeap(var)) {
      return {};
    }
  }
  if (const auto *param = llvm::dyn_cast_or_null<clang::ParmVarDecl>(var)) {
    Key key(f, static_cast<int>(param->getFunctionScopeIndex()));
    // One that is given another value in the function may be anything, and one
    // of two parameters is neither's alone.
    pointee.lone = pointee.lone || !OnlyLoaded(param, f) ||
                   (pointee.param && *pointee.param != key);
    pointee.param = key;
    return {};
  }
  if (var == nullptr) {
    return {StepFrom(pointer, f, where)};
  }
  if (!var->hasLocalStorage()) {
    pointee.lone = true;
    return {};
  }
  std::vector<Step> steps;
  for (const Expr *given : StoresTo(var, f)) {
    steps.push_back(StepFrom(given, f, where));
  }
  return steps;
}

// What `pointer`, in `f`, may be to an object that a request holds. The one
// alias of such an object is the request's `args` (O7): what is not known to be
// made of another pointer may be that. A parameter may when an argument may
// (Exposed).
Pointee Engine::RequestsObject(const Expr *absl_nonnull pointer,
                               const FunctionDecl *absl_nonnull f,
                               Whereabouts where) {
  Pointee pointee;
  std::vector<const Expr *> work = {pointer};
  absl::flat_hash_set<const Expr *> seen = {pointer};
  bool first = true;
  while (!work.empty()) {
    const Expr *at = work.back();
    work.pop_back();
    std::vector<Step> steps = StepsFrom(at, f, where, pointee);
    if (std::exchange(first, false)) {
      pointee.replies = !steps.empty() && absl::c_all_of(steps, &Step::replies);
    }
    for (const Step &step : steps) {
      pointee.lone = pointee.lone || step.lone;
      if (step.next != nullptr && seen.insert(step.next).second) {
        work.push_back(step.next);
      }
    }
  }
  return pointee;
}

// What each store to the local `var` in `f` gives it; `var` itself, which
// nothing is known of, when it is used other than by a load or a plain store.
std::vector<const Expr *> Engine::StoresTo(const VarDecl *absl_nonnull var,
                                           const FunctionDecl *absl_nonnull f) {
  ASTContext &context = f->getASTContext();
  std::vector<const Expr *> given;
  if (var->hasInit()) {
    given.push_back(var->getInit());
  }
  for (const clang::DeclRefExpr *ref : RefsTo(var, f)) {
    const Stmt *parent = ParentStmt(ref, context);
    const clang::BinaryOperator *assign = Assignment(parent);
    if (assign != nullptr && assign->getOpcode() == clang::BO_Assign) {
      given.push_back(assign->getRHS());
    } else if (!IsLoad(parent)) {
      given.push_back(ref);
    }
  }
  return given;
}

bool Engine::MayBeRequests(const Pointee &pointee, Whereabouts where) {
  return pointee.lone ||
         (pointee.param && Exposed(where).contains(*pointee.param));
}

// The parameters that point to a struct fuse_args or an element, or to what
// holds one, and may point to an object that a request holds, or into one: of a
// function that may be called with anything, or that some call gives such a
// pointer (O21). The set only grows, and a parameter is asked for while it
// does.
const absl::btree_set<Key> &Engine::Exposed(Whereabouts where) {
  absl::btree_set<Key> &exposed = exposed_[static_cast<size_t>(where)];
  if (std::exchange(exposed_asked_[static_cast<size_t>(where)], true)) {
    return exposed;
  }
  std::vector<Key> params;
  for (const FunctionDecl *f : Bodies()) {
    for (const clang::ParmVarDecl *param : f->parameters()) {
      if (LeadsToObject(param->getType(), where)) {
        params.emplace_back(f,
                            static_cast<int>(param->getFunctionScopeIndex()));
      }
    }
  }
  size_t before = 0;
  do {
    before = exposed.size();
    absl::c_copy_if(params, std::inserter(exposed, exposed.end()),
                    [&](const Key &param) { return IsExposed(param, where); });
  } while (exposed.size() != before);
  return exposed;
}

// Whether the parameter `param` may point to such an object by what is exposed
// so far.
bool Engine::IsExposed(const Key &param, Whereabouts where) {
  const auto &[f, index] = param;
  Uses uses = UsesOf(f);  // a copy: what is asked below may move it
  bool anyone = uses.aliased ||
                absl::c_any_of(uses.taken,
                               [&](const FunctionDecl *absl_nonnull declared) {
                                 return Calls(declared, f);
                               });
  return anyone || absl::c_any_of(uses.calls, [&](const Call &made) {
           auto at = static_cast<unsigned>(index);
           if (!Calls(made.call->getDirectCallee(), f)) {
             return false;
           }
           Pointee pointee =
               at < made.call->getNumArgs()
                   ? RequestsObject(made.call->getArg(at), made.caller, where)
                   : Pointee{.lone = true};
           return pointee.lone ||
                  (pointee.param &&
                   exposed_[static_cast<size_t>(where)].contains(
                       *pointee.param));
         });
}

// The slots of an object that a request holds that a store to `lvalue` in `f`
// may change.
std::vector<int> Engine::StoredThrough(const Expr *absl_nonnull lvalue,
                                       const FunctionDecl *absl_nonnull f,
                                       Whereabouts where) {
  Chain chain = ChainOf(lvalue);
  const Expr *pointer = chain.pointer;
  bool whole =
      chain.pointer != nullptr && chain.part == nullptr &&
      (IsObjectRecord(chain.pointer->getType()->getPointeeType()) ||
       (where == Whereabouts::kInAStruct && WayFrom(lvalue->getType())));
  if (chain.pointer == nullptr ||
      (where == Whereabouts::kOnItsOwn && chain.carried) ||
      (chain.part == nullptr && !whole)) {
    return {};
  }
  Pointee pointee = RequestsObject(pointer, f, where);
  if (!MayBeRequests(pointee, where)) {
    return {};
  }
  // An element of in_args at any index may be one of out_args.
  if (const clang::FieldDecl *part = chain.part;
      part != nullptr && part->getName() != "in_args") {
    return SlotsOfField(part);
  }
  return SlotsOf(
      {.kind = Action::Kind::kClobber, .group = pointee.replies ? 1 : -1});
}

// The lvalue `s` stores in, or takes the address of, to store through later,
// unless that is a pointer to an object or an element, or to what holds one,
// whose own stores are looked at; null when it does neither.
const Expr *absl_nullable Engine::StoredLvalue(const Stmt *absl_nonnull s) {
  const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(s);
  if (binary != nullptr && binary->isAssignmentOp()) {
    return binary->getLHS();
  }
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(s);
  if (unary == nullptr) {
    return nullptr;
  }
  const Expr *lvalue = unary->getSubExpr();
  bool address =
      unary->getOpcode() == clang::UO_AddrOf &&
      !IsObjectRecord(lvalue->getType()) &&
      !(lvalue->getType()->isRecordType() && WayFrom(lvalue->getType()));
  return unary->isIncrementDecrementOp() || address ? lvalue : nullptr;
}

// The pointers `s` makes one of another type of, or gives to what the analysis
// sees no stores of: a function with no body in the units, assembly. Not one
// converted to a truth value or to nothing, given back (Frees), or taken by
// container_of to what would hold the object, which is in nothing.
std::vector<const Expr *> Engine::GivenAway(
    const Stmt *absl_nonnull s, const FunctionDecl *absl_nonnull f) {
  std::vector<const Expr *> given;
  if (const auto *cast = llvm::dyn_cast<clang::CastExpr>(s)) {
    const Expr *from = cast->getSubExpr()->IgnoreParens();
    // A conversion is of a value; what takes an lvalue is a load or a decay.
    bool kept = from->isLValue() || IsPointerToObject(cast->getType()) ||
                IsCarrierPointer(cast->getType()) ||
                cast->getCastKind() == clang::CK_PointerToBoolean ||
                cast->getCastKind() == clang::CK_ToVoid ||
                outward_.contains(from) ||
                Frees(cast, f->getASTContext()) != nullptr;
    if (!kept) {
      given.push_back(from);
    }
  }
  if (const auto *call = llvm::dyn_cast<clang::CallExpr>(s)) {
    const FunctionDecl *callee = call->getDirectCallee();
    if (callee != nullptr &&
        !Definition(callee)->doesThisDeclarationHaveABody()) {
      given.assign(call->arg_begin(), call->arg_end());
    }
  }
  if (llvm::isa<clang::GCCAsmStmt>(s)) {
    // The children of an assembly statement are its operands.
    for (const Stmt *operand : s->children()) {
      given.push_back(llvm::cast<Expr>(operand));
    }
  }
  return given;
}

// Whether `s` is a member, any member, or an initialiser of a union that may
// hold a pointer to an object or an element: another member gives the pointer
// another type with no conversion, as UnionUse's of a request.
bool UsesObjectUnion(const Stmt *absl_nonnull s) {
  clang::QualType type;
  if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(s)) {
    type = member->getBase()->getType();
    type = member->isArrow() ? type->getPointeeType() : type;
  } else if (const auto *list = llvm::dyn_cast<clang::InitListExpr>(s)) {
    type = list->getType();
  }
  return !type.isNull() && type->isUnionType() &&
         (MayPointTo(type, "fuse_args") || MayPointTo(type, "fuse_in_arg") ||
          MayPointTo(type, "fuse_arg"));
}

// The slots of an object held by a request that the statement `s` of `f` may
// change: by a store, or by what it makes a pointer of another type of, by
// which anything may be stored.
std::vector<int> Engine::StoredByOthers(const Stmt *absl_nonnull s,
                                        const FunctionDecl *absl_nonnull f,
                                        Whereabouts where) {
  if (UsesObjectUnion(s)) {
    return SlotsOf({.kind = Action::Kind::kClobber});
  }
  std::vector<int> slots;
  if (const Expr *lvalue = StoredLvalue(s)) {
    slots = StoredThrough(lvalue, f, where);
  }
  for (const Expr *given : GivenAway(s, f)) {
    if (given->isLValue()) {  // an operand of assembly in its place
      absl::c_move(StoredThrough(given, f, where), std::back_inserter(slots));
    } else if (LeadsToObject(given->getType(), where) &&
               MayBeRequests(RequestsObject(given, f, where), where)) {
      slots = SlotsOf({.kind = Action::Kind::kClobber});
    }
  }
  return slots;
}

// Puts in outward_ each pointer container_of takes in `f` to give one to a
// carrier: a store by that names a field of the carrier, so StoredThrough sees
// what it is in.
void Engine::LookAtDowncasts(const FunctionDecl *absl_nonnull f) {
  for (const Stmt *s : FactsOf(f).nodes.stmts) {
    const auto *block = llvm::dyn_cast<clang::StmtExpr>(s);
    if (block != nullptr && IsCarrierPointer(block->getType())) {
      int64_t offset = 0;
      outward_.insert(ContainedPointer(block, f, offset));
    }
  }
}

// The slots that code other than the function a request is sent by may change
// while it waits: the stores of every unit, by a pointer that may be to the
// request's object, but those of the post-funnel stage, which the row speaks of
// (`compat=adjusted`: it holds where no branch of the stage ran). Each with the
// first statement that may.
const absl::btree_map<int, std::string> &Engine::OthersSlots(
    Whereabouts where) {
  if (!std::exchange(others_asked_[static_cast<size_t>(where)], true)) {
    for (const FunctionDecl *f : Bodies()) {
      if (!options_.stages.contains(f->getName().str())) {
        LookAtDowncasts(f);
        AddOthers(f, where);
      }
    }
  }
  return others_[static_cast<size_t>(where)];
}

// Adds to others_ what the statements of `f` may store in.
void Engine::AddOthers(const FunctionDecl *absl_nonnull f, Whereabouts where) {
  const Nodes &nodes = FactsOf(f).nodes;
  for (const Stmt *s : nodes.stmts) {
    if (nodes.inert.contains(s)) {
      continue;
    }
    for (int slot : StoredByOthers(s, f, where)) {
      others_[static_cast<size_t>(where)].try_emplace(
          slot, absl::StrCat(Where(f, root_), ": `",
                             Text(s, f->getASTContext()), "`"));
    }
  }
}

// ---- Objects whose pointer is kept in memory (O23) ----

// The record a `type` is, by its tag; empty for one with none, and for what is
// no record.
std::string TagOf(clang::QualType type) {
  const clang::RecordDecl *record = type.getCanonicalType()->getAsRecordDecl();
  return record == nullptr ? "" : record->getName().str();
}

// Whether `type` is a struct with a tag that holds an object a way leads to and
// more than it.
bool IsHolder(clang::QualType type, absl::optional_ref<const Way> way) {
  return way.has_value() && !way->empty() && !TagOf(type).empty();
}

// Of the type of an expression, which the message of a static_assert has none
// of.
std::optional<KeptRecord> Engine::KeptIn(clang::QualType pointer) {
  if (keepable_.empty() || pointer.isNull() || !pointer->isPointerType()) {
    return std::nullopt;
  }
  clang::QualType type = pointer->getPointeeType();
  if (!type->isUnionType()) {
    std::string tag = TagOf(type);
    return keepable_.contains(tag)
               ? std::optional<KeptRecord>(KeptRecord{.name = std::move(tag)})
               : std::nullopt;
  }
  for (const clang::FieldDecl *member :
       type->getAsRecordDecl()->getDefinitionOrSelf()->fields()) {
    std::string tag = TagOf(member->getType());
    if (keepable_.contains(tag)) {
      return KeptRecord{.name = std::move(tag), .member = member};
    }
  }
  return std::nullopt;
}

// What `&lvalue`, a pointer to what holds an object, is to, when that is a part
// of what a pointer to a kept struct leads to.
std::optional<Taken> Engine::TakenPart(const Expr *absl_nonnull lvalue) {
  const clang::FieldDecl *first = nullptr;
  const Expr *base = nullptr;
  const Expr *at = lvalue->IgnoreParens();
  while (const auto *member = llvm::dyn_cast<clang::MemberExpr>(at)) {
    first = llvm::cast<clang::FieldDecl>(member->getMemberDecl());
    at = member->getBase()->IgnoreParens();
    if (member->isArrow()) {
      base = at->IgnoreParenImpCasts();
      break;
    }
  }
  std::optional<KeptRecord> kept =
      base == nullptr ? std::nullopt : KeptIn(base->getType());
  if (!kept || (kept->member != nullptr && kept->member != first)) {
    return std::nullopt;
  }
  // A kept struct holds one object, so what holds one there is on the way.
  return Taken{.record = kept->name,
               .way = WayFrom(lvalue->getType()).value_or(Way{}),
               .base = base};
}

// What the pointer `e` of `f` is to, by its type, when an object of that struct
// may be kept: read from memory, returned by a function that is given back what
// is kept, made by container_of from what is in such a struct, or the address
// of a part of what such a pointer leads to. A conversion from another type is
// none (IsHandle).
std::optional<Taken> Engine::TakenFrom(const Expr *absl_nonnull e,
                                       const FunctionDecl *absl_nonnull f) {
  const Expr *bare = e->IgnoreParenImpCasts();
  if (!bare->getType()->isPointerType() ||
      !ASTContext::hasSameUnqualifiedType(bare->getType()->getPointeeType(),
                                          e->getType()->getPointeeType())) {
    return std::nullopt;
  }
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(bare);
  if (unary != nullptr && unary->getOpcode() == clang::UO_AddrOf) {
    return TakenPart(unary->getSubExpr());
  }
  int64_t offset = 0;
  bool read = llvm::isa<clang::DeclRefExpr, clang::MemberExpr, clang::CallExpr,
                        clang::ArraySubscriptExpr>(bare) ||
              (unary != nullptr && unary->getOpcode() == clang::UO_Deref) ||
              ContainedPointer(bare, f, offset) != nullptr;
  std::optional<KeptRecord> kept = KeptIn(bare->getType());
  if (!read || !kept) {
    return std::nullopt;
  }
  return Taken{
      .record = kept->name,
      .way = WayFrom(bare->getType()->getPointeeType()).value_or(Way{}),
      .base = bare};
}

// The records that may be kept on the way from a `from` to its object, the
// outermost first, but those with fewer than `left` fields of the way to go:
// each struct container_of may give for a pointer to what leaves the way there.
std::vector<std::string> Engine::RecordsDown(clang::QualType from,
                                             size_t left) {
  std::vector<std::string> records;
  Way way = WayFrom(from).value_or(Way{});
  for (size_t i = 0; way.size() - i >= std::max<size_t>(left, 1); ++i) {
    std::string tag = TagOf(i == 0 ? from : way[i - 1]->getType());
    if (keepable_.contains(tag)) {
      records.push_back(std::move(tag));
    }
  }
  return records;
}

// Whether `e` in `f` is a pointer to an `object` just made, or a local variable
// some store gives one.
bool Engine::Makes(const Expr *absl_nonnull e, clang::QualType object,
                   const FunctionDecl *absl_nonnull f) {
  auto made = [&, &engine = *this](const Expr *absl_nonnull given) {
    return IsNew(engine.MadeBy(given, object, f));
  };
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(e->IgnoreParenImpCasts());
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  return made(e) || (var != nullptr && var->hasLocalStorage() &&
                     absl::c_any_of(StoresTo(var, f), made));
}

// The struct `type` is, or a member of the union it is, that has a tag and
// holds an object a way leads to, and more; null when there is none.
clang::QualType Engine::HolderIn(clang::QualType type) {
  std::vector<clang::QualType> held = {type};
  if (type->isUnionType()) {
    held.clear();
    for (const clang::FieldDecl *member :
         type->getAsRecordDecl()->getDefinitionOrSelf()->fields()) {
      held.push_back(member->getType());
    }
  }
  auto found = absl::c_find_if(held, [&engine = *this](clang::QualType each) {
    return each->isStructureType() && IsHolder(each, engine.WayFrom(each));
  });
  return found == held.end() ? clang::QualType() : *found;
}

// Puts in keepable_ each struct, or the one a union holds, of which an object
// is made and its pointer stored in what is no local variable. An object of any
// other struct is refused where its pointer is stored, as before (AddressUse).
void Engine::FindKeepable() {
  absl::btree_map<std::string, clang::QualType> found;
  for (const FunctionDecl *f : Bodies()) {
    for (const Stmt *s : FactsOf(f).nodes.stmts) {
      const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
      bool stored =
          assign != nullptr && assign->getOpcode() == clang::BO_Assign &&
          assign->getType()->isPointerType() &&
          !llvm::isa<clang::DeclRefExpr>(assign->getLHS()->IgnoreParens());
      clang::QualType held = stored
                                 ? HolderIn(assign->getType()->getPointeeType())
                                 : clang::QualType();
      if (!held.isNull() &&
          Makes(assign->getRHS(), assign->getType()->getPointeeType(), f)) {
        found.try_emplace(TagOf(held), held);
      }
    }
  }
  for (const auto &[record, type] : found) {
    keepable_.insert(record);
  }
  for (const auto &[record, type] : found) {
    for (const std::string &part : RecordsDown(type, 0)) {
      alike_[part].insert(record);
      alike_[record].insert(part);
    }
  }
}

// Whether `f` has a pointer to what may be a kept object, or one itself.
bool Engine::HandlesKept(const FunctionDecl *absl_nonnull f) {
  return absl::c_any_of(
      FactsOf(f).nodes.stmts, [&engine = *this](const Stmt *absl_nonnull s) {
        const auto *e = llvm::dyn_cast<Expr>(s);
        // A static_assert's message has no type.
        return e != nullptr && !e->getType().isNull() &&
               (engine.KeptIn(e->getType()) ||
                engine.keepable_.contains(TagOf(e->getType())));
      });
}

// Whether what `call` runs may take a kept object's pointer from memory: a
// function called by a pointer may, one with no body in the units is assumed
// not to call back into them (design: "Ways this could still lose a path").
bool Engine::TouchesKept(const clang::CallExpr *absl_nonnull call) {
  if (call->getBuiltinCallee() != 0) {
    return false;
  }
  const FunctionDecl *callee = call->getDirectCallee();
  if (callee == nullptr) {
    return true;
  }
  const FunctionDecl *body = Definition(callee);
  return ReachesKept(body) || by_pointer_.contains(body);
}

// Whether `body`, or a function it calls, or one that calls, has a pointer to
// what may be a kept object; and, in by_pointer_, whether one of them calls a
// function by a pointer.
bool Engine::ReachesKept(const FunctionDecl *absl_nonnull body) {
  if (auto it = touches_.find(body); it != touches_.end()) {
    return it->second;
  }
  absl::flat_hash_set<const FunctionDecl *> seen = {body};
  std::vector<const FunctionDecl *> work = {body};
  bool touches = false;
  while (!work.empty()) {
    const FunctionDecl *f = work.back();
    work.pop_back();
    if (f == nullptr) {
      by_pointer_.insert(body);
    } else if (f->doesThisDeclarationHaveABody()) {
      touches = touches || HandlesKept(f);
      for (const FunctionDecl *next : Callees(f)) {
        if (seen.insert(next).second) {
          work.push_back(next);
        }
      }
    }
  }
  touches_[body] = touches;
  return touches;
}

// The definition of each function `f` calls, but a builtin; null for one called
// by a pointer.
std::vector<const FunctionDecl *> Engine::Callees(
    const FunctionDecl *absl_nonnull f) {
  std::vector<const FunctionDecl *> callees;
  for (const Stmt *s : FactsOf(f).nodes.stmts) {
    const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
    if (call != nullptr && call->getBuiltinCallee() == 0) {
      const FunctionDecl *callee = call->getDirectCallee();
      callees.push_back(callee == nullptr ? nullptr : Definition(callee));
    }
  }
  return callees;
}

// Whether the function of `key`, a completion, gives the object of the request
// it is given back (kfree) on every path, whatever the object holds.
bool Engine::Freeing(const Key &key) {
  const Summary &summary = SummaryFor(key);
  if (!summary.ok) {
    return false;
  }
  Plan plan = summary.plan;  // a run may summarise more
  const VarDecl *param = SubjectOf(key);
  Fields fields = Unsent(Fields(Top("a finished request's")), param);
  return Evaluate(key.first, param, plan, {{fields, {}}}).exit.empty();
}

// The function `s` stores as a request's completion; null when it stores none.
const FunctionDecl *absl_nullable CompletionStored(const Stmt *absl_nonnull s) {
  const auto *assign = llvm::dyn_cast<clang::BinaryOperator>(s);
  const auto *member =
      assign == nullptr
          ? nullptr
          : llvm::dyn_cast<clang::MemberExpr>(assign->getLHS()->IgnoreParens());
  const auto *field =
      member == nullptr ? nullptr
                        : llvm::cast<clang::FieldDecl>(member->getMemberDecl());
  if (field == nullptr || field->getName() != "end" ||
      OuterRecord(field) != "fuse_args") {
    return nullptr;
  }
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(
      assign->getRHS()->IgnoreParenImpCasts());
  return ref == nullptr ? nullptr
                        : llvm::dyn_cast<FunctionDecl>(ref->getDecl());
}

// Puts `completion` in freeing_ when it is one that frees: its type has it
// given one object, before v7.3 after the mount.
void Engine::NoteFreeing(const FunctionDecl *absl_nonnull completion) {
  for (unsigned i = 0; i < completion->getNumParams(); ++i) {
    if (IsCarrierPointer(completion->getParamDecl(i)->getType()) &&
        Freeing(Key(completion, i))) {
      freeing_.insert(Symbol(completion));
    }
  }
}

// Puts in freeing_ the symbol of each function some statement stores as a
// request's completion that is Freeing.
void Engine::FindFreeing() {
  for (const FunctionDecl *f : Bodies()) {
    for (const Stmt *s : FactsOf(f).nodes.stmts) {
      if (const FunctionDecl *completion = CompletionStored(s)) {
        NoteFreeing(Definition(completion));
      }
    }
  }
}

// Whether `plan`, of a pointer that is given kept objects alone, does nothing
// to one but free it or store beside it: whichever it is, it stays as it was.
bool Engine::IsIdle(const Plan &plan) const {
  return OnHeap(plan.subject) && plan.refused.empty() &&
         absl::c_all_of(plan.actions, [&engine = *this](const auto &keyed) {
           const Action &action = keyed.second;
           if (action.kind == Action::Kind::kCall) {
             const Summary &callee =
                 engine.summaries_
                     .find(
                         Key(engine.Definition(CalleeOf(action)), action.param))
                     ->second;
             return !callee.stores && !callee.sends && !callee.beside;
           }
           return action.kind == Action::Kind::kNeighbour ||
                  action.kind == Action::Kind::kFree ||
                  (action.kind == Action::Kind::kMake &&
                   !action.records.empty());
         });
}

// What the stores of an idle `plan` of `f` beside a kept object may do to any.
void Engine::StoreBeside(const Plan &plan, const FunctionDecl *absl_nonnull f) {
  absl::btree_set<std::string> records;
  for (const auto &[key, action] : plan.actions) {
    records.insert(action.records.begin(), action.records.end());
  }
  for (const auto &[key, action] : plan.actions) {
    for (const std::string &record : records) {
      if (action.kind == Action::Kind::kNeighbour) {
        Join(ApplyNeighbour(
            {.kind = Action::Kind::kNeighbour, .place = action.place}, f,
            kept_[record]));
      }
    }
  }
}

// Puts in completions_ each function that may do something to a kept
// object it is given and that some statement stores as a request's completion,
// but for those that free it on every path: who sends it meanwhile sends what
// is freed. One that may be called with an object no call or request shows, by
// a pointer or another symbol, may be given any, and leave it as anything.
void Engine::FindCompletions() {
  absl::flat_hash_map<std::string, size_t> named;
  for (const FunctionDecl *f : Bodies()) {
    for (const Stmt *s : FactsOf(f).nodes.stmts) {
      if (const FunctionDecl *completion = CompletionStored(s)) {
        ++named[Symbol(completion)];
      }
    }
  }
  for (const FunctionDecl *f : Bodies()) {
    const Uses &uses = UsesOf(f);
    bool by_pointer = !uses.taken.empty() || uses.aliased;
    bool as_completion = !uses.aliased && uses.taken.size() <= named[Symbol(f)];
    if (by_pointer && !freeing_.contains(Symbol(f))) {
      AddCompletions(f, as_completion);
    }
  }
}

// FindCompletions of `f`, for each parameter that is given an object, which is
// a request's or, unless `as_completion`, any.
void Engine::AddCompletions(const FunctionDecl *absl_nonnull f,
                            bool as_completion) {
  for (unsigned i = 0; i < f->getNumParams(); ++i) {
    if (!IsCarrierPointer(f->getParamDecl(i)->getType())) {
      continue;
    }
    const Summary &summary = SummaryFor(Key(f, i));
    // One that only sends has a row of its own (AddressTakenRows).
    if (!summary.ok || (!as_completion && (summary.stores || summary.beside))) {
      SaturateAll(absl::StrCat("one that ", Where(f, root_),
                               ", called by a pointer, is given may be any"));
    } else if (as_completion &&
               (summary.stores || summary.beside || summary.sends)) {
      completions_.push_back({.f = f, .param = static_cast<int>(i)});
    }
  }
}

// Adds what `completion` does to the objects it is given to the kept shapes.
void Engine::Complete(Completed &completion) {
  if (completion.objects.empty()) {
    return;
  }
  Key key(completion.f, completion.param);
  Plan plan = SummaryFor(key).plan;  // a run may summarise more
  FlowResult flow =
      Evaluate(completion.f, SubjectOf(key), plan, completion.objects);
  Keep(flow.exit, completion.f);
  Keep(flow.kept, completion.f);
  NoteCompleted(flow.sends, completion.f);
}

// Any shape may be that of any kept object, for `why`.
void Engine::SaturateAll(std::string_view why) {
  for (const std::string &record : keepable_) {
    Saturate(record, why);
  }
}

// The kept struct that a `type` holds by value where the analysis knows of no
// object: in an array, or in a struct that is no kept one itself, or in another
// member of a union than KeptIn takes when it is `pointed` to. Empty when it
// holds none so.
std::string Engine::HeldElsewhere(clang::QualType type, bool pointed) {
  std::vector<clang::QualType> work;
  if (!keepable_.contains(TagOf(type))) {
    work = PartsOf(type, /*whole=*/pointed);
  }
  absl::flat_hash_set<const clang::Type *> seen;
  while (!work.empty()) {
    clang::QualType at = work.back();
    work.pop_back();
    if (std::string tag = TagOf(at); keepable_.contains(tag)) {
      return tag;
    }
    if (seen.insert(at.getCanonicalType().getTypePtr()).second) {
      absl::c_move(PartsOf(at, /*whole=*/false), std::back_inserter(work));
    }
  }
  return "";
}

// The types of the elements or the fields of `type`; of a `whole` union but for
// the member a pointer to it is taken for one to (KeptIn).
std::vector<clang::QualType> Engine::PartsOf(clang::QualType type, bool whole) {
  if (const auto *array = llvm::dyn_cast<clang::ArrayType>(
          type.getCanonicalType().getTypePtr())) {
    return {array->getElementType()};
  }
  const clang::RecordDecl *record = type.getCanonicalType()->getAsRecordDecl();
  if (record == nullptr) {
    return {};
  }
  std::vector<clang::QualType> parts;
  bool taken = !whole || !record->isUnion();
  for (const clang::FieldDecl *field :
       record->getDefinitionOrSelf()->fields()) {
    if (!taken && keepable_.contains(TagOf(field->getType()))) {
      taken = true;
    } else {
      parts.push_back(field->getType());
    }
  }
  return parts;
}

// The kept struct that `e` reaches where no object is looked for: in what
// HeldElsewhere names, in a variable that is no function's own, or in a
// compound literal.
std::string Engine::ReachedElsewhere(const Expr *absl_nonnull e) {
  clang::QualType type = e->getType();
  if (type.isNull()) {  // a static_assert's message
    return "";
  }
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(e);
  const auto *var =
      ref == nullptr ? nullptr : llvm::dyn_cast<VarDecl>(ref->getDecl());
  // A literal has no name to follow it by.
  if (((var != nullptr && !var->hasLocalStorage()) ||
       llvm::isa<clang::CompoundLiteralExpr>(e)) &&
      keepable_.contains(TagOf(type))) {
    return TagOf(type);
  }
  if (type->isUnionType() &&
      llvm::isa<clang::DeclRefExpr, clang::CompoundLiteralExpr>(e)) {
    // One by itself, of which no pointer is taken for its member's.
    return HeldElsewhere(type, /*pointed=*/false);
  }
  clang::QualType to = type->isPointerType() ? type->getPointeeType() : type;
  auto [it, fresh] =
      held_elsewhere_.try_emplace(to.getCanonicalType().getTypePtr());
  if (fresh) {
    it->second = HeldElsewhere(to, /*pointed=*/true);
  }
  return it->second;
}

// Makes unknown every kept struct that some function reaches so, or that an
// initialiser at file scope gives the address of.
void Engine::RefuseUnrecognised() {
  for (const FunctionDecl *f : Bodies()) {
    RefuseElsewhere(f);
    RefuseRequests(f);
  }
  for (ASTContext *context : units_) {
    for (const clang::Decl *decl : context->getTranslationUnitDecl()->decls()) {
      if (const auto *var = llvm::dyn_cast<VarDecl>(decl)) {
        RefuseGiven(var, *context);
      }
    }
  }
}

// Makes unknown every kept struct that `f` reaches where no object is looked
// for.
void Engine::RefuseElsewhere(const FunctionDecl *absl_nonnull f) {
  for (const Stmt *s : FactsOf(f).nodes.stmts) {
    const auto *e = llvm::dyn_cast<Expr>(s);
    std::string record = e == nullptr ? "" : ReachedElsewhere(e);
    if (!record.empty()) {
      Saturate(record, absl::StrCat("one is in what ", Where(f, root_),
                                    " has, where no object is looked for"));
    }
  }
}

// Whether `e` of `f` is a pointer to an object, or to what holds one, that is
// none the analysis has: neither a followed one nor one to a kept struct, so
// that of a request (O7), which may have an object that was never kept.
bool Engine::IsRequests(const Expr *absl_nonnull e,
                        const FunctionDecl *absl_nonnull f) {
  return IsCarrierPointer(e->getType()) && !IsNull(e, f->getASTContext()) &&
         !NameOfPointer(e, NamesOf(f)) && !TakenFrom(e, f);
}

// Makes unknown every kept struct that `f` finds from such a pointer, by
// container_of, or that a function it gives one to may: that one, or one it
// calls, has a pointer to a kept struct.
void Engine::RefuseRequests(const FunctionDecl *absl_nonnull f) {
  ASTContext &context = f->getASTContext();
  auto refuse = [&, &engine = *this](const Stmt *absl_nonnull s) {
    engine.SaturateAll(absl::StrCat("`", Text(s, context), "` in ",
                                    Where(f, engine.root_),
                                    " may be one found from a request"));
  };
  for (const Stmt *s : FactsOf(f).nodes.stmts) {
    int64_t offset = 0;
    const auto *e = llvm::dyn_cast<Expr>(s);
    const Expr *inner = e == nullptr || !KeptIn(e->getType())
                            ? nullptr
                            : ContainedPointer(e, f, offset);
    if (inner != nullptr && IsRequests(inner, f)) {
      refuse(inner);
    }
    const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
    if (call == nullptr || call->getDirectCallee() == nullptr ||
        !ReachesKept(Definition(call->getDirectCallee()))) {
      continue;
    }
    for (const Expr *argument : call->arguments()) {
      if (IsRequests(argument, f)) {
        refuse(argument);
      }
    }
  }
}

// Makes unknown every kept struct that the initialiser of `var`, at file scope,
// has a pointer to.
void Engine::RefuseGiven(const VarDecl *absl_nonnull var, ASTContext &context) {
  for (const Stmt *s : NodesOf(var).stmts) {
    // C has no statement at file scope.
    const auto *e = llvm::cast<Expr>(s);
    std::optional<KeptRecord> kept = KeptIn(e->getType());
    if (kept && !IsNull(e, context)) {
      Saturate(kept->name,
               absl::StrCat("one is what ", Where(var, root_), " is given"));
    }
  }
}

// Whether `f` stores a request's completion.
bool Engine::NamesCompletion(const FunctionDecl *absl_nonnull f) {
  return absl::c_any_of(FactsOf(f).nodes.stmts, [](const Stmt *absl_nonnull s) {
    return CompletionStored(s) != nullptr;
  });
}

// Brings kept_ to its fixpoint: the shapes a kept object may have whenever some
// function takes its pointer from memory. Each function that has such a pointer
// is run from them, and what it leaves is among them. The shapes only grow, to
// where a point saturates (Merge).
void Engine::SettleKept() {
  if (keepable_.empty()) {
    return;
  }
  std::vector<const FunctionDecl *> functions = Bodies();
  std::erase_if(functions,
                [&engine = *this](const FunctionDecl *absl_nonnull f) {
                  return !engine.HandlesKept(f) && !engine.NamesCompletion(f);
                });
  FindMixed(functions);
  summaries_.clear();  // made before mixed_ was
  RefuseUnrecognised();
  FindFreeing();
  FindCompletions();
  std::vector<Root> roots;
  std::vector<Handle> handles;
  for (const FunctionDecl *f : functions) {
    for (const VarDecl *var : Roots(f)) {
      Plan plan = RootPlan(f, var);
      bool idle = IsIdle(plan);
      roots.push_back(
          {.f = f, .var = var, .plan = std::move(plan), .idle = idle});
    }
    absl::c_move(HandlesOf(f), std::back_inserter(handles));
  }
  do {
    kept_changed_ = false;
    runs_.clear();
    for (const Root &root : roots) {
      SettleRoot(root);
    }
    for (const Handle &handle : handles) {
      MakeUnfollowed(handle.e, handle.kept, handle.f);
      ApplyHandle(handle);
    }
    for (Completed &completion : completions_) {
      Complete(completion);
    }
  } while (kept_changed_);
  runs_.clear();
}

// The kept records that an object of `root` may be found as: by a pointer to
// what its own points to, and what that was made from, of which it is a part.
std::vector<std::string> Engine::RecordsOf(const Root &root) {
  std::vector<std::string> records = RecordsDown(HolderOf(root.var), 0);
  if (OnHeap(root.var)) {
    for (const Expr *value : StoresTo(root.var, root.f)) {
      Made made = MadeBy(value, HolderOf(root.var), root.f);
      if (made.kind == Made::Kind::kTaken) {
        records.push_back(std::move(made.record));
      }
    }
  }
  return records;
}

// Adds what the function of `root` does to the objects its pointer is given to
// the kept shapes.
void Engine::SettleRoot(const Root &root) {
  std::vector<std::string> escapes = root.plan.Escapes();
  if (escapes.empty() && root.var->getType()->isPointerType() &&
      ValuesUsed(root.plan).loads) {
    for (const std::string &record : RecordsOf(root)) {
      LoadsValue(record, root.f);
    }
  }
  if (root.idle) {
    StoreBeside(root.plan, root.f);
  } else if (escapes.empty()) {
    RootFlow(root.f, root.var, root.plan);
  } else {
    for (const std::string &record : RecordsOf(root)) {
      Saturate(record, absl::StrCat("one in ", Where(root.f, root_),
                                    " escapes: ", escapes[0]));
    }
  }
}

// `f` loads the value of an element of a kept `record`: the address of what may
// be beside the object, by which it may store there, and reach the object
// (O16).
void Engine::LoadsValue(const std::string &record,
                        const FunctionDecl *absl_nonnull f) {
  Saturate(record, absl::StrCat(Where(f, root_),
                                " loads the value of an element of it"));
}

// Adds each of `shapes`, of kept objects, to those that an object found as any
// of the records it is kept as may have.
void Engine::Join(const Shapes &shapes) {
  for (const auto &[fields, guards] : shapes) {
    for (std::string_view record :
         absl::StrSplit(fields[kKept].text, ' ', absl::SkipEmpty())) {
      if (Merge(kept_[std::string(record)], {{fields, guards}})) {
        kept_changed_ = true;
      }
    }
  }
}

// Any shape may be that of a kept `record`, for `why`.
void Engine::Saturate(const std::string &record, std::string_view why) {
  Fields fields = Fields(Top(absl::StrCat("the object is kept, and ", why)));
  for (int slot : {kStage, kSync, kAlone, kSent}) {
    fields.Set(static_cast<size_t>(slot), Const(0, ""));
  }
  fields.Set(kResult, Top(""));
  fields.Set(kKept, Const(1, absl::StrJoin(alike_[record], " ")));
  Join({{fields, {}}});
}

// The shapes `fields`, of a run of `f`, has for the values its callers give the
// parameters it names (O15); itself when it names none, or anyone may call `f`.
std::vector<Outcome> Engine::GivenByCallers(
    const Fields &fields, const FunctionDecl *absl_nonnull f) {
  bool named = false;
  for (unsigned i = 0; i < f->getNumParams(); ++i) {
    named = named || !SlotsOfParameter(fields, f, i).empty();
  }
  Uses uses = named ? UsesOf(f) : Uses{};
  if (uses.aliased ||
      absl::c_any_of(uses.taken, [&](const FunctionDecl *absl_nonnull use) {
        return Calls(use, f);
      })) {
    return {{fields, {}}};
  }
  std::vector<Outcome> outcomes;
  for (const auto &[call, caller] : uses.calls) {
    if (Calls(call->getDirectCallee(), f)) {
      absl::c_move(WithNumbers(fields, f, call, caller),
                   std::back_inserter(outcomes));
    }
  }
  return outcomes.empty() ? std::vector<Outcome>{{fields, {}}} : outcomes;
}

// Those of `shapes` whose pointer is kept, as others may find them there. One
// that a request may have is as that request leaves it, or, when its completion
// frees it, as it was: if the request was queued, who sends the object again
// has it freed twice, the kernel's own fault, and if it was not, nobody
// replied.
Shapes Engine::Found(const Shapes &shapes) {
  Shapes found;
  for (const auto &[fields, guards] : shapes) {
    if (IsConst(fields[kKept], 1)) {
      bool finished = IsConst(fields[kSent], 1) && !EndFrees(fields);
      Merge(found, {{AsFound(fields, finished), guards}});
    }
  }
  return found;
}

// `fields` as another function finds the object, after a request that had it is
// `finished`, if one did.
Fields Engine::AsFound(const Fields &fields, bool finished) {
  Fields left = CountedBeside(fields);
  if (finished) {
    left = GivenBack(left);
  }
  for (int slot : {kStage, kSync, kSent}) {
    left.Set(static_cast<size_t>(slot), Const(0, ""));
  }
  left.Set(kHeld, Top(""));
  left.Set(kResult, Top(""));
  return left;
}

// `shapes`, of a run of `f` that no other is in, in terms that are no
// function's.
Shapes Engine::Unnamed(const Shapes &shapes,
                       const FunctionDecl *absl_nonnull f) {
  Shapes unnamed;
  for (const auto &[fields, guards] : shapes) {
    for (auto &[given, conditions] : GivenByCallers(fields, f)) {
      for (size_t slot = 0; slot < kSlots; ++slot) {
        if (given[slot].var != nullptr) {
          given.Set(slot, OwnValue(given[slot], f));
        }
      }
      conditions.insert(guards.begin(), guards.end());
      Merge(unnamed, {{given, WithoutConditions(conditions)}});
    }
  }
  return unnamed;
}

// Adds what others may find of the objects of `shapes`, of a run of `f` that no
// other is in, to the kept shapes.
void Engine::Keep(const Shapes &shapes, const FunctionDecl *absl_nonnull f) {
  Join(Unnamed(Found(shapes), f));
}

// Notes the objects that the requests of `sends`, of a run of `f`, have for
// each function that one names as its completion, or for all when a request's
// is not known: the function is given the object as the request leaves it.
void Engine::NoteCompleted(const std::vector<SendSite> &sends,
                           const FunctionDecl *absl_nonnull f) {
  for (const SendSite &send : sends) {
    for (const auto &[fields, guards] : send.shapes) {
      const Value &end = fields[kEnd];
      Shapes left;
      if (!IsConst(end, 0)) {
        left = Unnamed({{AsFound(fields, /*finished=*/true), guards}}, f);
      }
      for (Completed &completion : completions_) {
        bool may_be = end.kind != Value::Kind::kFunction ||
                      end.text == Symbol(completion.f);
        if (!left.empty() && may_be && Merge(completion.objects, left)) {
          kept_changed_ = true;
        }
      }
    }
  }
}

// What `call`, which is not given the object, may do to it when its pointer is
// kept: what it is now is what others may find, and what they leave of any such
// object it may be after. That a request has it, or has not, is as it was.
void Engine::LetOthersRun(const clang::CallExpr *absl_nonnull call,
                          Shapes &state, FlowResult &result) {
  auto open = [](const auto &shape) { return IsConst(shape.first[kKept], 1); };
  if (absl::c_none_of(state, open) || !TouchesKept(call)) {
    return;
  }
  Merge(result.kept, Found(state));
  Shapes after = state;
  for (const auto &shape : state) {
    if (!open(shape)) {
      continue;
    }
    const Fields &before = shape.first;
    for (std::string_view record :
         absl::StrSplit(before[kKept].text, ' ', absl::SkipEmpty())) {
      Merge(after,
            EachShape(kept_[std::string(record)], [&](const Fields &fields) {
              Fields next = fields;
              for (int slot : {kStage, kSync, kSent, kResult}) {
                next.Set(static_cast<size_t>(slot),
                         before[static_cast<size_t>(slot)]);
              }
              return next;
            }));
    }
  }
  state = std::move(after);
}

// Adds to the plan of `subject`, a pointer `f` takes from memory once, the
// calls that set all of what it leads to to zero by the pointer it was made of,
// whose path the function never changes: `memset(ff->args, 0,
// sizeof(*ff->args))` after `ra = &ff->args->release_args`.
void Engine::AddClears(const VarDecl *absl_nonnull subject,
                       const FunctionDecl *absl_nonnull f, Plan &plan,
                       std::vector<const Stmt *> &keys) {
  const Facts &facts = FactsOf(f);
  std::optional<Taken> taken =
      OnHeap(subject) && subject->hasInit() && Invariant(subject, f)
          ? TakenFrom(subject->getInit(), f)
          : std::nullopt;
  std::optional<Path> path = taken ? PathOf(taken->base, f) : std::nullopt;
  if (!path) {
    return;
  }
  const ASTContext &context = f->getASTContext();
  clang::QualType whole = taken->base->getType()->getPointeeType();
  for (const Stmt *s : facts.nodes.stmts) {
    const auto *call = llvm::dyn_cast<clang::CallExpr>(s);
    if (call == nullptr ||
        call->getBuiltinCallee() != clang::Builtin::BImemset ||
        facts.nodes.inert.contains(call)) {
      continue;
    }
    const Expr *target = call->getArg(0)->IgnoreParenImpCasts();
    std::optional<Path> cleared = PathOf(target, f);
    bool all = cleared && cleared->var == path->var &&
               cleared->text == path->text &&
               Int(call->getArg(1), context) == 0 &&
               Int(call->getArg(2), context) ==
                   context.getTypeSizeInChars(whole).getQuantity();
    if (all) {
      plan.actions.emplace_back(
          call, Checked({.kind = Action::Kind::kClear}, call, call, facts, plan,
                        f->getASTContext()));
      keys.push_back(call);
      cleared_.insert(call);
    }
  }
}

// The keep that a store of `e`, a followed pointer to what holds the object or
// a part of it, makes, or a return of it (O23): others may have the pointer
// from then on, as one to what its type says. Nothing when no such struct is
// kept.
std::optional<Action> Engine::Keeping(const Expr *absl_nonnull e,
                                      const FunctionDecl *absl_nonnull f,
                                      const Stmt *&key) {
  ASTContext &context = f->getASTContext();
  std::optional<Name> name = NameOfPointer(e, NamesOf(f));
  std::string record = TagOf(e->getType()->getPointeeType());
  if (!name || !name->subject->getType()->isPointerType() ||
      !keepable_.contains(record)) {
    return std::nullopt;
  }
  clang::DynTypedNode node = ParentButNull(e, context);
  const auto *assign = node.get<clang::BinaryOperator>();
  bool stored = assign != nullptr && assign->getOpcode() == clang::BO_Assign &&
                ValueUnused(assign, context);
  const auto *back = node.get<clang::ReturnStmt>();
  if (stored) {
    key = assign;
  } else if (back != nullptr) {
    key = back;
  } else if (node.get<VarDecl>() != nullptr) {
    key = e;
  } else {
    return std::nullopt;
  }
  return Action{.kind = Action::Kind::kKeep, .records = {std::move(record)}};
}

// Whether `e` is where a pointer that is not followed, to what KeptIn says,
// comes from in `f`: a load, a call, container_of, a conversion of another
// type's, the address of what is no part of another such, nor of a followed
// object, that of a local struct among them, or an assignment or
// whatever else has a value. What only passes one on (PassedOn) is not: its
// uses are looked at from there. Nor is what an initialiser leaves out: NULL.
bool Engine::IsHandle(const Expr *absl_nonnull e,
                      const FunctionDecl *absl_nonnull f) {
  ASTContext &context = f->getASTContext();
  if (const auto *cast = llvm::dyn_cast<clang::CastExpr>(e)) {
    const Expr *from = cast->getSubExpr();
    if (cast->getCastKind() == clang::CK_LValueToRValue) {
      const auto *ref =
          llvm::dyn_cast<clang::DeclRefExpr>(from->IgnoreParens());
      return ref == nullptr ||
             !NamesOf(f).contains(llvm::dyn_cast<VarDecl>(ref->getDecl()));
    }
    // The last step of container_of is the whole's.
    const Stmt *block = ParentStmt(cast, context);
    const auto *whole =
        llvm::dyn_cast_or_null<clang::StmtExpr>(ParentStmt(block, context));
    int64_t offset = 0;
    bool same =
        from->getType()->isPointerType() &&
        ASTContext::hasSameUnqualifiedType(from->getType()->getPointeeType(),
                                           e->getType()->getPointeeType());
    return !same && !IsNull(e, context) &&
           (whole == nullptr || ContainedPointer(whole, f, offset) == nullptr);
  }
  int64_t offset = 0;
  const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(e);
  if (unary != nullptr && unary->getOpcode() == clang::UO_AddrOf) {
    return !TakenPart(unary->getSubExpr()) && !NameOfPointer(e, NamesOf(f));
  }
  return !llvm::isa<clang::ParenExpr, clang::ConditionalOperator,
                    clang::StmtExpr, clang::ImplicitValueInitExpr>(e) ||
         ContainedPointer(e, f, offset) != nullptr;
}

// Adds what the pointer `e`, a handle of `f` (IsHandle), is made to point to,
// when that is new: zeroed memory, or what a function makes. A load, what is
// assigned, or what a function that keeps its object returns, is to one that is
// there already.
void Engine::MakeUnfollowed(const Expr *absl_nonnull e, const KeptRecord &kept,
                            const FunctionDecl *absl_nonnull f) {
  int64_t offset = 0;
  const auto *cast = llvm::dyn_cast<clang::CastExpr>(e);
  if (ContainedPointer(e, f, offset) != nullptr || Assignment(e) != nullptr ||
      (cast != nullptr && cast->getCastKind() == clang::CK_LValueToRValue)) {
    return;
  }
  if (cast != nullptr && IsZeroed(e, e->getType()->getPointeeType(), f)) {
    Fields zero = Fields(Const(0, "{}"));
    for (int slot : {kStage, kSync, kAlone, kSent}) {
      zero.Set(static_cast<size_t>(slot), Const(0, ""));
    }
    zero.Set(kResult, Top(""));
    Keep(KeptFor({{zero, {}}}, {kept.name}), f);
    return;
  }
  const auto *call = llvm::dyn_cast<clang::CallExpr>(e);
  const FunctionDecl *callee =
      call == nullptr ? nullptr : call->getDirectCallee();
  const FunctionDecl *body = callee == nullptr ? nullptr : Definition(callee);
  if (body == nullptr || !body->doesThisDeclarationHaveABody()) {
    Saturate(kept.name,
             absl::StrCat("one is what `", Text(e, f->getASTContext()), "` in ",
                          Where(f, root_), " gives"));
  } else if (MadeIn(body) != nullptr) {
    KeepMade(body, kept.name);
  }
}

// Adds what the maker `body` returns to the kept objects of `record`.
void Engine::KeepMade(const FunctionDecl *absl_nonnull body,
                      const std::string &record) {
  Key key(body, -1);
  const Summary &summary = SummaryFor(key);
  if (!summary.ok) {
    Saturate(record, summary.why);
    return;
  }
  Plan plan = summary.plan;  // a run may summarise more
  FlowResult flow = Evaluate(body, SubjectOf(key), plan, {});
  Keep(flow.kept, body);
  Keep(KeptFor(flow.exit, {record}), body);
}

// The expressions whose value is the new object that a followed pointer of `f`
// is given: those are the plan's (Making). Of a call it is the call, and not
// its arguments.
absl::flat_hash_set<const Stmt *> Engine::GivenNew(
    const FunctionDecl *absl_nonnull f) {
  absl::flat_hash_set<const Stmt *> given;
  std::vector<const Expr *> values;
  for (const auto &[var, name] : NamesOf(f)) {
    if (name.subject != var || !OnHeap(var)) {
      continue;
    }
    for (const Expr *value : StoresTo(var, f)) {
      if (IsNew(MadeBy(value, var->getType()->getPointeeType(), f))) {
        values.push_back(value);
      }
    }
  }
  while (!values.empty()) {
    const Expr *value = values.back();
    values.pop_back();
    given.insert(value);
    if (const auto *cast = llvm::dyn_cast<clang::CastExpr>(value)) {
      values.push_back(cast->getSubExpr());
    } else if (const auto *block = llvm::dyn_cast<clang::StmtExpr>(value)) {
      // Of a pointer, so it ends with an expression.
      values.push_back(llvm::cast<Expr>(block->getSubStmt()->body_back()));
    }
  }
  return given;
}

// Where `f` has a pointer to a kept object that it does not follow (IsHandle).
// What it does by each, it may do to any kept object of that type, in any
// order.
std::vector<Handle> Engine::HandlesOf(const FunctionDecl *absl_nonnull f) {
  std::vector<Handle> handles;
  const Nodes &nodes = FactsOf(f).nodes;
  absl::flat_hash_set<const Stmt *> followed = GivenNew(f);
  for (const Stmt *s : nodes.stmts) {
    const auto *e = llvm::dyn_cast<Expr>(s);
    if (e == nullptr || e->isLValue() || nodes.inert.contains(e) ||
        followed.contains(e)) {
      continue;
    }
    std::optional<KeptRecord> kept = KeptIn(e->getType());
    if (kept && IsHandle(e, f)) {
      handles.push_back({.f = f, .e = e, .kept = *kept});
    }
  }
  return handles;
}

// The last expression that has the value of the pointer `e`, by what passes one
// on and does nothing else: a conversion to the same type, an arm of a
// conditional, the end of a statement expression.
const Expr *absl_nonnull PassedOn(const Expr *absl_nonnull e,
                                  ASTContext &context) {
  for (const Expr *next = e; next != nullptr;) {
    e = next;
    const Stmt *user = ParentStmt(e, context);
    const auto *cast = llvm::dyn_cast_or_null<clang::CastExpr>(user);
    const auto *chosen =
        llvm::dyn_cast_or_null<clang::ConditionalOperator>(user);
    next = nullptr;
    if (cast != nullptr && cast->getType()->isPointerType() &&
        ASTContext::hasSameUnqualifiedType(cast->getType()->getPointeeType(),
                                           e->getType()->getPointeeType())) {
      next = cast;
    } else if (chosen != nullptr && chosen->getCond()->IgnoreParens() != e) {
      next = chosen;
    } else if (llvm::isa_and_nonnull<clang::CompoundStmt>(user) &&
               !ValueUnused(e, context)) {
      next = llvm::dyn_cast_or_null<clang::StmtExpr>(ParentStmt(user, context));
    }
  }
  return e;
}

// Whether `user`, the parent of the pointer value `at`, does nothing with it
// but look: compares it, tests it, or drops it.
bool OnlyLooks(const Stmt *absl_nullable user, const Expr *absl_nonnull at) {
  const auto *cast = llvm::dyn_cast_or_null<clang::CastExpr>(user);
  return OnlyTested(user, at) ||
         (cast != nullptr &&
          (cast->getCastKind() == clang::CK_PointerToBoolean ||
           cast->getCastKind() == clang::CK_ToVoid)) ||
         // By itself: a statement expression's last is passed on (PassedOn).
         llvm::isa_and_nonnull<clang::CompoundStmt>(user);
}

// Whether `user`, the parent of a pointer value, copies it as what it is: a
// store, a declaration, a return, or an initialiser's element.
bool Copies(const clang::DynTypedNode &user) {
  const clang::BinaryOperator *assign = Assignment(user.get<Stmt>());
  return user.get<VarDecl>() != nullptr ||
         user.get<clang::ReturnStmt>() != nullptr ||
         user.get<clang::InitListExpr>() != nullptr ||
         (assign != nullptr && assign->getOpcode() == clang::BO_Assign);
}

// What becomes of the pointer value `e`, to a kept object that is not followed,
// to the union one is in, or, with `part`, to a part of it on the way to the
// object. This is the one list: what is not on it may do anything to one. A
// copy of the whole's pointer is on it, as whoever loads that has a pointer of
// a type that brings it here again (HandlesOf); a part's is not.
Handled Engine::UseOfPointer(const Expr *absl_nonnull e, bool part,
                             const FunctionDecl *absl_nonnull f) {
  ASTContext &context = f->getASTContext();
  const Expr *at = PassedOn(e, context);
  clang::DynTypedNode node = Parent(at, context);
  const Stmt *user = node.get<Stmt>();
  // A followed name's plan has what is done by it (SubjectGiven), or, of the
  // whole, a memset (AddClears).
  if (SubjectGiven(node, f) != nullptr || OnlyLooks(user, at) ||
      (!part && (Copies(node) || Frees(user, context) != nullptr ||
                 cleared_.contains(ParentStmt(user, context))))) {
    return {.kind = Handled::Kind::kNothing};
  }
  const auto *member = llvm::dyn_cast_or_null<clang::MemberExpr>(user);
  if (member != nullptr && !part) {
    return {.kind = Handled::Kind::kMember, .member = member};
  }
  const auto *call = llvm::dyn_cast_or_null<clang::CallExpr>(user);
  if (call != nullptr && call->getDirectCallee() != nullptr &&
      ArgumentIndex(call, at) < call->getDirectCallee()->getNumParams()) {
    return {.kind = Handled::Kind::kGiven,
            .call = call,
            .index = ArgumentIndex(call, at)};
  }
  return {.by = part ? e : Shown(user, e),
          .why = part ? "takes its address" : "uses its pointer"};
}

// `member` and each member expression whose base the one before is.
std::vector<const clang::MemberExpr *> MembersOf(
    const clang::MemberExpr *absl_nullable member, ASTContext &context) {
  std::vector<const clang::MemberExpr *> chain;
  while (member != nullptr) {
    chain.push_back(member);
    member =
        llvm::dyn_cast_or_null<clang::MemberExpr>(ParentStmt(member, context));
  }
  return chain;
}

// What the chain of members that starts with `member`, a field of what a
// pointer to a kept struct, or to the union one is in, leads to, reaches.
Reached Engine::ReachedBy(const clang::MemberExpr *absl_nonnull member,
                          const KeptRecord &kept, ASTContext &context) {
  Reached reached = {.chain = MembersOf(member, context)};
  if (kept.member != nullptr && member->getMemberDecl() != kept.member) {
    reached.elsewhere = true;
    return reached;
  }
  reached.holder = kept.member != nullptr
                       ? kept.member->getType()
                       : member->getBase()->getType()->getPointeeType();
  reached.name = {.way = WayFrom(reached.holder).value_or(Way{})};
  auto next = reached.chain.begin() + (kept.member != nullptr ? 1 : 0);
  for (; next != reached.chain.end() && !reached.name.IsObject(); ++next) {
    reached.name =
        FieldOf(std::move(reached.name),
                llvm::cast<clang::FieldDecl>((*next)->getMemberDecl()));
  }
  reached.field = next == reached.chain.end() ? nullptr : *next;
  return reached;
}

// What becomes of `field`, one of the object itself.
Handled UseOfField(const clang::MemberExpr *absl_nonnull field,
                   const FunctionDecl *absl_nonnull f) {
  const Stmt *key = field;
  Action use = FieldUse(field, f, key);
  if (use.kind != Action::Kind::kRead) {
    return {.by = key, .why = "may store in it"};
  }
  return {.kind = use.group == kInValues ? Handled::Kind::kValue
                                         : Handled::Kind::kNothing};
}

// What becomes of `member`, a field of what an unfollowed pointer leads to: the
// other half of the list, of lvalues. What is no load of the object's fields,
// nor of what is beside it, stores there or gives its address.
Handled Engine::UseOfMember(const clang::MemberExpr *absl_nonnull member,
                            const KeptRecord &kept,
                            const FunctionDecl *absl_nonnull f) {
  ASTContext &context = f->getASTContext();
  Reached reached = ReachedBy(member, kept, context);
  const Expr *last = reached.chain.back();
  const Stmt *parent = ParentStmt(last, context);
  const Stmt *key = nullptr;
  if (reached.elsewhere) {
    return {.kind = IsLoad(parent) ? Handled::Kind::kNothing
                                   : Handled::Kind::kOverlaid,
            .member = member};
  }
  if (const clang::MemberExpr *field = reached.field; field != nullptr) {
    return UseOfField(field, f);
  }
  bool whole = reached.name.place.empty();  // of the object, or more
  if (IsLoad(parent)) {
    return {.kind = whole ? Handled::Kind::kValue : Handled::Kind::kNothing};
  }
  if (!whole) {
    bool access =
        NeighbourAccess(last, parent, reached.name.place, key).has_value();
    return {.kind = access ? Handled::Kind::kBeside : Handled::Kind::kLeaked,
            .holder = reached.holder,
            .name = std::move(reached.name)};
  }
  const auto *address = llvm::dyn_cast_or_null<clang::UnaryOperator>(parent);
  if (address != nullptr && address->getOpcode() == clang::UO_AddrOf) {
    return UseOfPointer(address, /*part=*/true, f);
  }
  return {.by = Shown(parent, last), .why = "may store in it"};
}

// What `handle` is used for, by that list.
Handled Engine::UseOf(const Handle &handle) {
  Handled use = UseOfPointer(handle.e, /*part=*/false, handle.f);
  if (const clang::MemberExpr *member = use.member; member != nullptr) {
    return UseOfMember(member, handle.kept, handle.f);
  }
  // A pointer to a union is the callee's own to look at, where it has a body.
  if (const clang::CallExpr *call = use.call;
      call != nullptr && handle.kept.member != nullptr &&
      !Definition(call->getDirectCallee())->doesThisDeclarationHaveABody()) {
    return {.by = call, .why = "uses its pointer"};
  }
  return use;
}

// Does to the kept shapes what `handle` is used for.
void Engine::ApplyHandle(const Handle &handle) {
  const std::string &record = handle.kept.name;
  Handled use = UseOf(handle);
  const Stmt *by = use.by;                       // of kUnknown
  const clang::MemberExpr *member = use.member;  // of kOverlaid
  const clang::CallExpr *call = use.call;        // of kGiven
  if (use.kind == Handled::Kind::kUnknown) {
    Saturate(record,
             absl::StrCat("`", Text(by, handle.f->getASTContext()), "` in ",
                          Where(handle.f, root_), " ", use.why));
  } else if (use.kind == Handled::Kind::kValue) {
    LoadsValue(record, handle.f);
  } else if (use.kind == Handled::Kind::kOverlaid) {
    StoreOverlaid(record,
                  llvm::cast<clang::FieldDecl>(member->getMemberDecl()));
  } else if (use.kind == Handled::Kind::kBeside) {
    Join(ApplyNeighbour(
        {.kind = Action::Kind::kNeighbour, .place = use.name.place}, handle.f,
        kept_[record]));
  } else if (use.kind == Handled::Kind::kLeaked) {
    Leak(record, use.holder, use.name);
  } else if (use.kind == Handled::Kind::kGiven &&
             handle.kept.member == nullptr) {
    RunOnKept(call, use.index, record, handle.f);
  }
}

// Whether a pointer to an `a` and one to a `b` may be to one object: one is in
// the other on the way to it, or they are the same.
bool Engine::MayShare(clang::QualType a, clang::QualType b) {
  auto holds = [&engine = *this](clang::QualType outer, clang::QualType inner) {
    auto same = [&](clang::QualType type) {
      return ASTContext::hasSameUnqualifiedType(type, inner);
    };
    Way way = engine.WayFrom(outer).value_or(Way{});
    return same(outer) ||
           absl::c_any_of(way, [&](const auto *absl_nonnull step) {
             return same(step->getType());
           });
  };
  return holds(a, b) || holds(b, a);
}

// The struct an unfollowed pointer to a kept object leads to.
clang::QualType TypeOf(const Handle &handle) {
  return handle.kept.member != nullptr ? handle.kept.member->getType()
                                       : handle.e->getType()->getPointeeType();
}

// The pointer of a function, one of `used` or `handles`, that may be to the
// object of `one`, another of `used`, and by which the function stores in that,
// sends it, stores beside it what may count a size, or gives it to a function;
// as a row names it. Nothing when there is none.
std::optional<std::string> Engine::OtherPointer(
    const Used &one, const std::vector<Used> &used,
    const std::vector<Handle> &handles) {
  auto followed =
      absl::c_find_if(used, [&, &engine = *this](const Used &other) {
        return other.acts && other.plan.subject != one.plan.subject &&
               engine.MayShare(other.type, one.type);
      });
  if (followed != used.end()) {
    return followed->plan.subject->getName().str();
  }
  auto handle =
      absl::c_find_if(handles, [&, &engine = *this](const Handle &each) {
        return engine.MayShare(TypeOf(each), one.type) && engine.Acts(each);
      });
  if (handle == handles.end()) {
    return std::nullopt;
  }
  ASTContext &context = handle->f->getASTContext();
  const Expr *at = PassedOn(handle->e, context);
  return Text(Shown(ParentStmt(at, context), at), context);
}

// Puts in mixed_ each of `functions` with a followed pointer by which it stores
// in an object or sends it, or whose object is a caller's too, and another
// pointer, followed or not, that may be to that object and by which it does as
// much, or stores beside it what may count a size: the plan of each sees its
// own uses alone.
void Engine::FindMixed(const std::vector<const FunctionDecl *> &functions) {
  for (const FunctionDecl *f : functions) {
    std::vector<Used> used = PointersUsed(f);
    std::vector<Handle> handles = HandlesOf(f);
    for (const Used &one : used) {
      std::optional<std::string> other =
          one.cares ? OtherPointer(one, used, handles) : std::nullopt;
      if (other) {
        mixed_.try_emplace(
            f,
            absl::StrCat("`", *other, "` to that of `",
                         std::string_view(one.plan.subject->getName()), "`"));
      }
    }
  }
}

// Whether `f` may leave the object of `subject`, which `plan` is of, to a
// caller: it was given it, or gives it back, and does not free it on every
// path.
bool Engine::Leaves(const FunctionDecl *absl_nonnull f,
                    const VarDecl *absl_nonnull subject, const Plan &plan) {
  if (!llvm::isa<clang::ParmVarDecl>(subject)) {
    return MadeIn(f) == subject;
  }
  if (!plan.Escapes().empty()) {
    return true;
  }
  Fields fields = Unsent(Fields(Top("a caller's")), subject);
  return !Evaluate(f, subject, plan, {{fields, {}}}).exit.empty();
}

// The followed pointers of `f`, and what it, or what it gives them to, does by
// each.
std::vector<Used> Engine::PointersUsed(const FunctionDecl *absl_nonnull f) {
  std::vector<Used> used;
  absl::flat_hash_set<const VarDecl *> seen;
  for (const auto &[var, name] : NamesOf(f)) {
    const VarDecl *subject = name.subject;
    if (!subject->getType()->isPointerType() || !seen.insert(subject).second) {
      continue;
    }
    Used one = {.type = HolderOf(subject), .plan = RootPlan(f, subject)};
    one.acts = !one.plan.Escapes().empty();  // and may do anything
    for (const auto &[key, action] : one.plan.actions) {
      Summary callee;  // of one that is not derived the plan has an escape
      if (action.kind == Action::Kind::kCall) {
        callee = SummaryFor(Key(Definition(CalleeOf(action)), action.param));
      }
      one.cares =
          one.cares || StoresInObject(action) || Sends(action) || callee.stores;
      one.acts = one.acts || one.cares || CountsSize(action) || callee.counts;
    }
    one.cares = one.cares || Leaves(f, subject, one.plan);
    used.push_back(std::move(one));
  }
  // The names are in a hash map: a row must be the same in each run.
  absl::c_sort(used, [](const Used &a, const Used &b) {
    return a.plan.subject->getLocation() < b.plan.subject->getLocation();
  });
  return used;
}

// Whether what a function does by the unfollowed pointer `handle` is as much.
// One whose address is taken is no size's count any more (Leak).
bool Engine::Acts(const Handle &handle) {
  Handled use = UseOf(handle);
  return use.kind == Handled::Kind::kBeside
             ? CountsSize(
                   {.kind = Action::Kind::kNeighbour, .place = use.name.place})
             : use.kind != Handled::Kind::kNothing &&
                   use.kind != Handled::Kind::kLeaked;
}

// The integer field of the record `type` that lies in the bits from `offset` on
// that a u32 there would; empty when it has none, or is no record.
std::string FieldAt(clang::QualType type, uint64_t offset,
                    const ASTContext &context) {
  const clang::RecordDecl *record = type->getAsRecordDecl();
  if (record == nullptr) {
    return "";
  }
  for (const clang::FieldDecl *field :
       record->getDefinitionOrSelf()->fields()) {
    if (context.getFieldOffset(field) == offset &&
        field->getType()->isIntegerType() &&
        FieldBits(field, context) ==
            context.getIntWidth(context.UnsignedIntTy)) {
      return absl::StrCat(TagOf(type), ".", std::string_view(field->getName()));
    }
  }
  return "";
}

// Puts in `fields` what is known of the field `field` of the object, or of each
// slot of it, once other bytes may be there: nothing, but that the opcode is
// what `other`, a field of what those bytes are, holds, unless that is empty.
void Overlie(const clang::FieldDecl *absl_nonnull field,
             const std::string &other, Fields &fields) {
  Value value = Top("another member of its union may hold other bytes there");
  if (field->getName() == "opcode" && !other.empty()) {
    value = {.kind = Value::Kind::kOverlaid, .text = other};
  }
  for (int slot : SlotsOfField(field)) {
    fields.Set(static_cast<size_t>(slot), value);
  }
}

// The bytes that the member `member` of a union has in common with the object
// of a kept `record`, the union's other member, may be stored in: nothing is
// known of the slots there, but that the opcode is `member`'s field in the very
// same bytes, where there is one. Who stores there may not go past the member's
// end (design: "Ways this could still lose a path").
void Engine::StoreOverlaid(const std::string &record,
                           const clang::FieldDecl *absl_nonnull member) {
  const ASTContext &context = member->getASTContext();
  // A member of the union with the record's tag: KeptIn found it there.
  clang::QualType holder;
  for (const clang::FieldDecl *other : member->getParent()->fields()) {
    holder = TagOf(other->getType()) == record ? other->getType() : holder;
  }
  uint64_t from = 0;
  Way way = WayFrom(holder).value_or(Way{});
  for (const clang::FieldDecl *step : way) {
    from += context.getFieldOffset(step);
  }
  uint64_t end = context.getTypeSize(member->getType());
  std::vector<std::pair<const clang::FieldDecl *, std::string>> covered;
  for (const clang::FieldDecl *field : way.back()
                                           ->getType()
                                           ->getAsRecordDecl()
                                           ->getDefinitionOrSelf()
                                           ->fields()) {
    uint64_t offset = from + context.getFieldOffset(field);
    if (offset < end) {
      covered.emplace_back(field, FieldAt(member->getType(), offset, context));
    }
  }
  Join(EachShape(kept_[record], [&](const Fields &fields) {
    Fields next = fields;
    for (const auto &[field, other] : covered) {
      Overlie(field, other, next);
    }
    return next;
  }));
}

// The address of what `name` places beside the object of a kept `record` is
// used: others may store there, and find the object from it as one of each
// record around it.
void Engine::Leak(const std::string &record, clang::QualType holder,
                  const Name &name) {
  if (leaked_.insert(name.place).second) {
    kept_changed_ = true;
  }
  std::vector<std::string> around = RecordsDown(holder, name.way.size());
  Join(KeptFor(kept_[record], around));
}

// What the call `call` in `f`, whose argument `index` is a pointer to a kept
// `record`, or to a part of it, does, from every shape such an object may have.
FlowResult Engine::RunOnKept(const clang::CallExpr *absl_nonnull call,
                             unsigned index, const std::string &record,
                             const FunctionDecl *absl_nonnull f) {
  const FunctionDecl *callee = call->getDirectCallee();
  FlowResult result;
  Key key(Definition(callee), static_cast<int>(index));
  const Summary &summary = SummaryFor(key);
  if (!summary.ok) {
    Saturate(record, absl::StrCat("`", Text(call, f->getASTContext()), "` in ",
                                  Where(f, root_), " passes it to ",
                                  std::string_view(callee->getName()), ": ",
                                  summary.why));
    return result;
  }
  if (summary.values.loads) {
    LoadsValue(record, callee);
  }
  Action action = {.kind = Action::Kind::kCall,
                   .call = call,
                   .callee = callee,
                   .param = static_cast<int>(index)};
  clang::QualType holder =
      callee->getParamDecl(index)->getType()->getPointeeType();
  for (;;) {
    missing_.clear();
    result = {};
    Shapes state = kept_[record];
    ApplyCall(action, call, f, holder, state, result);
    if (missing_.empty()) {
      result.exit = std::move(state);
      break;
    }
    RunMissing();
  }
  Keep(result.exit, f);
  Keep(result.kept, f);
  NoteCompleted(result.sends, f);
  return result;
}

// Every function with a body, of every unit.
std::vector<const FunctionDecl *> Engine::Bodies() const {
  std::vector<const FunctionDecl *> bodies;
  for (ASTContext *context : units_) {
    for (const clang::Decl *decl : context->getTranslationUnitDecl()->decls()) {
      const auto *f = llvm::dyn_cast<FunctionDecl>(decl);
      if (f != nullptr && f->doesThisDeclarationHaveABody()) {
        bodies.push_back(f);
      }
    }
  }
  return bodies;
}

// `fields` after a statement that may have sent the object: what a size was
// read from is asked for at that send alone (HoldsSince).
Fields WithoutLoads(Fields fields) {
  for (size_t slot = 0; slot < kSlots; ++slot) {
    if (fields[slot].load != nullptr) {
      Value v = fields[slot];
      v.load = nullptr;
      v.var = nullptr;
      v.fields.clear();
      fields.Set(slot, std::move(v));
    }
  }
  return fields;
}

// `fields` when the request that had the object is finished: as it was, but for
// what others may have stored in it, or beside it, meanwhile (O21).
Fields Engine::GivenBack(Fields fields) {
  Whereabouts where = IsConst(fields[kAlone], 1) ? Whereabouts::kOnItsOwn
                                                 : Whereabouts::kInAStruct;
  for (const auto &[slot, who] : OthersSlots(where)) {
    fields.Set(
        static_cast<size_t>(slot),
        Top(absl::StrCat("a request had the object, and others may store in "
                         "it, in ",
                         who)));
  }
  fields.Set(kHeld, Top(""));
  for (int slot = kInSize1; slot < kInValue0; ++slot) {
    if (fields[static_cast<size_t>(slot)].kind == Value::Kind::kCounted) {
      fields.Set(static_cast<size_t>(slot),
                 Top("a request had what counts it"));
    }
  }
  return fields;
}

// `fields` once the request that had the object is finished, and the funnel
// member that waited for it returns: the object is the function's again, each
// slot as it was before the send, but those others may have stored in meanwhile
// (O21). What is beside the object may have changed too.
Fields Engine::Finished(const Fields &fields) {
  Fields next = GivenBack(fields);
  next.Set(kSent, Const(0, ""));
  return next;
}
// The rows of one shape of a send in `f` whose op is a parameter of `f`: one
// for each call of `f` in any unit and each value it gives (O15).
void Engine::ExpandedRows(const std::string &head, const SendSite &send,
                          const Fields &fields, const Guards &guards,
                          const FunctionDecl *absl_nonnull f,
                          absl::btree_set<std::string> &rows) {
  auto refuse = [&](std::string_view why) {
    rows.insert(absl::StrCat(head, " not derived: opcode: `",
                             fields[kOpcode].text, "` is a parameter, and ",
                             why));
  };
  const Uses &uses = UsesOf(f);
  if (absl::c_any_of(uses.taken,
                     [&](const FunctionDecl *absl_nonnull declared) {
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
      if (given[kOpcode].kind != Value::Kind::kConst) {
        refuse(absl::StrCat("`", Text(call, caller->getASTContext()), "` in ",
                            place, " gives no constant for it"));
        continue;
      }
      conditions.insert(guards.begin(), guards.end());
      rows.insert(RowOf(given, WithoutConditions(conditions), head, via));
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
bool Engine::MaySend(const FunctionDecl *absl_nonnull fn) {
  for (unsigned i = 0; i < fn->getNumParams(); ++i) {
    if (!IsCarrierPointer(fn->getParamDecl(i)->getType())) {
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
void Engine::RowsOfFunction(const std::string &where,
                            const FunctionDecl *absl_nonnull f,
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
void Engine::RowsOfDeclaration(const std::string &where,
                               const clang::Decl *absl_nonnull decl,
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
  FindMakers();
  FindKeepable();
  FindSent();
  SettleKept();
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
    return absl::c_any_of(units, [&](const ASTContext *absl_nonnull context) {
      return absl::c_any_of(
          context->getTranslationUnitDecl()->decls(),
          [&](const clang::Decl *absl_nonnull decl) {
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
