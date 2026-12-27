// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/kinds.h"

#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/OperationKinds.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/Type.h"
#include "clang/AST/TypeLoc.h"
#include "clang/Analysis/CFG.h"
#include "clang/Basic/AttrKinds.h"
#include "clang/Basic/Builtins.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticIDs.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Basic/TargetInfo.h"
#include "clang/Basic/TypeTraits.h"
#include "clang/Frontend/CompilerInvocation.h"
#include "clang/Lex/Lexer.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/raw_ostream.h"

namespace dcfs {

WholeTreeVisitor::~WholeTreeVisitor() = default;
namespace {

using clang::BuiltinType;
using clang::Decl;
using clang::Expr;
using clang::Stmt;
using clang::Type;
using clang::Builtin::ID;

// A kind the analysis has been written for, and the place that handles it or
// why it does nothing to a request. The names are analysis.cc's unless said
// otherwise. A line is added only with that place written: a kind the
// analysis treats by its default (an escape, Top, a refusal) says so, and the
// default is then the handling.
using Line = std::pair<unsigned, std::string_view>;

constexpr auto kDeclarations = std::to_array<Line>({
    {Decl::Function, "analysed when it has a body; else a callee with none"},
    {Decl::Var, "IsRoot, Invariant, InitialFields; at file scope RequestRows"},
    {Decl::ParmVar, "IsSubject, ParamIndex, Invariant"},
    {Decl::Record, "types only: IsRecord, MayHold, Overlay"},
    {Decl::Field, "FieldUse, FieldBits, FieldUnchanged"},
    {Decl::IndirectField,
     "names an anonymous record's member, whose use is "
     "a MemberExpr of each field on the way"},
    {Decl::Enum, "types only"},
    {Decl::EnumConstant, "a constant: Int"},
    {Decl::Typedef, "types only, looked through"},
    {Decl::Label,
     "a name in scope, which wait_event's __label__ declares; a "
     "jump to it is an edge of the CFG (CFG.cpp, VisitDeclStmt)"},
    {Decl::StaticAssert, "not evaluated"},
    {Decl::Empty, "nothing"},
    {Decl::FileScopeAsm,
     "assembly outside every function, which can name no local object: a "
     "row in a file of fs/fuse (RowsOfDeclaration); a function it defines "
     "has no body (design: ways to lose a path, 1)"},
});

constexpr auto kStatements = std::to_array<Line>({
    {Stmt::NullStmtClass, "nothing"},
    {Stmt::CompoundStmtClass, "ValueUnused, Carried; the CFG's order"},
    {Stmt::IfStmtClass, "Edges, ConsumesHarmlessly"},
    {Stmt::SwitchStmtClass, "Edges, with no guard"},
    {Stmt::CaseStmtClass, "the CFG's edges; a constant"},
    {Stmt::DefaultStmtClass, "the CFG's edges"},
    {Stmt::WhileStmtClass, "Edges, ConsumesHarmlessly"},
    {Stmt::DoStmtClass, "Edges, ConsumesHarmlessly"},
    {Stmt::ForStmtClass, "Edges, ConsumesHarmlessly"},
    {Stmt::GotoStmtClass, "the CFG's edges"},
    {Stmt::ContinueStmtClass, "the CFG's edges"},
    {Stmt::BreakStmtClass, "the CFG's edges"},
    {Stmt::LabelStmtClass, "the CFG's edges"},
    {Stmt::ReturnStmtClass, "the CFG's edges, ConsumesHarmlessly"},
    {Stmt::DeclStmtClass, "Transfer, one variable each in the CFG"},
    {Stmt::AttributedStmtClass,
     "its attribute is listed, its statement is "
     "visited (CFG.cpp, VisitAttributedStmt)"},
    {Stmt::GCCAsmStmtClass,
     "an operand is a use that is no load: an escape; "
     "one that is a request, IsAssemblyGiven; an asm "
     "goto is no terminator listed below, which refuses "
     "the function's objects"},
    {Stmt::DeclRefExprClass, "RefsTo, UseOf"},
    {Stmt::IntegerLiteralClass, "Int"},
    {Stmt::CharacterLiteralClass, "Int"},
    {Stmt::StringLiteralClass, "an object of its own; StringOf"},
    {Stmt::PredefinedExprClass, "__func__: a string literal"},
    {Stmt::ParenExprClass, "Parent, IgnoreParens"},
    {Stmt::UnaryOperatorClass, "by operator, below"},
    {Stmt::BinaryOperatorClass, "by operator, below"},
    {Stmt::CompoundAssignOperatorClass, "by operator, below"},
    {Stmt::ConditionalOperatorClass, "Alternatives, Carried"},
    {Stmt::BinaryConditionalOperatorClass,
     "no Alternatives, no Carried: Top, "
     "or not only read; the CFG's edges "
     "with no guard"},
    {Stmt::OpaqueValueExprClass,
     "the first operand of ?: named again, which "
     "is visited where it is written"},
    {Stmt::OffsetOfExprClass,
     "a number; an index in it is visited, and in "
     "the CFG or an escape (Checked)"},
    {Stmt::UnaryExprOrTypeTraitExprClass, "by trait, below"},
    {Stmt::TypeTraitExprClass, "by trait, below"},
    {Stmt::ArraySubscriptExprClass, "FieldUse, ElementUse, Dereferences"},
    {Stmt::MemberExprClass, "FieldUse, PathOf, IsRequestArgs, UnionUse"},
    {Stmt::CallExprClass, "CallUse, CallClosureRows, Unmatched"},
    {Stmt::ImplicitCastExprClass, "by cast, below"},
    {Stmt::CStyleCastExprClass, "by cast, below"},
    {Stmt::CompoundLiteralExprClass,
     "an object that is no root: a use of it "
     "is kNotFollowed; its list, below"},
    {Stmt::InitListExprClass,
     "InitialFields, ArgsInitialised, UnionUse; both of its forms are "
     "visited (WholeTreeVisitor)"},
    {Stmt::DesignatedInitExprClass,
     "the syntactic form of a list's element, whose semantic form the rules "
     "read"},
    {Stmt::ImplicitValueInitExprClass, "InitialFields, ArgsInitialised"},
    {Stmt::GenericSelectionExprClass,
     "the arm not selected is no element of "
     "the CFG: Checked"},
    {Stmt::ChooseExprClass,
     "the arm not chosen is no element of the CFG: "
     "Checked"},
    {Stmt::ConstantExprClass, "a constant: Int"},
    {Stmt::StmtExprClass, "ValueUnused, Carried; the CFG's order"},
});

constexpr auto kCasts = std::to_array<Line>({
    {clang::CK_LValueToRValue, "IsLoad, RequestCast"},
    {clang::CK_ArrayToPointerDecay, "FieldUse, OnlyRead"},
    {clang::CK_FunctionToPointerDecay, "IsCallee, CalledIndirectly"},
    {clang::CK_BuiltinFnToFnPtr, "a builtin's callee: by builtin, below"},
    {clang::CK_NoOp,
     "CarriesValue; keeps the value and its type but for "
     "qualifiers"},
    {clang::CK_BitCast, "RequestCast, CarriesValue"},
    {clang::CK_NullToPointer, "IsNull"},
    {clang::CK_IntegralToPointer,
     "CarriesValue; a request made of an "
     "integer: design, ways to lose a path, 13"},
    {clang::CK_PointerToIntegral, "RequestCast, CarriesValue"},
    {clang::CK_PointerToBoolean, "whether it is null: no address is kept"},
    {clang::CK_ToVoid, "the value is dropped"},
    {clang::CK_IntegralCast, "Int, Fit, Literal (Preserves)"},
    {clang::CK_IntegralToBoolean, "Int, Literal"},
});

constexpr auto kUnaryOperators = std::to_array<Line>({
    {clang::UO_PostInc, "SlotUse; no load, so not only read"},
    {clang::UO_PostDec, "SlotUse; no load, so not only read"},
    {clang::UO_PreInc, "SlotUse; no load, so not only read"},
    {clang::UO_PreDec, "SlotUse; no load, so not only read"},
    {clang::UO_AddrOf, "AddressUse, RequestUse; no load, so not only read"},
    {clang::UO_Deref, "Dereferences"},
    {clang::UO_Plus, "CarriesValue"},
    {clang::UO_Minus, "CarriesValue"},
    {clang::UO_Not, "CarriesValue"},
    {clang::UO_LNot, "Literal, ConsumesHarmlessly"},
});

constexpr auto kBinaryOperators = std::to_array<Line>({
    {clang::BO_Mul, "CarriesValue"},
    {clang::BO_Div, "CarriesValue"},
    {clang::BO_Rem, "CarriesValue"},
    {clang::BO_Add, "StringSize, CarriesValue"},
    {clang::BO_Sub, "CarriesValue"},
    {clang::BO_Shl, "CarriesValue"},
    {clang::BO_Shr, "CarriesValue"},
    {clang::BO_And, "CarriesValue"},
    {clang::BO_Xor, "CarriesValue"},
    {clang::BO_Or, "CarriesValue"},
    {clang::BO_LT, "Literal, ConsumesHarmlessly"},
    {clang::BO_GT, "Literal, ConsumesHarmlessly"},
    {clang::BO_LE, "Literal, ConsumesHarmlessly"},
    {clang::BO_GE, "Literal, ConsumesHarmlessly"},
    {clang::BO_EQ, "Literal, ConsumesHarmlessly"},
    {clang::BO_NE, "Literal, ConsumesHarmlessly"},
    {clang::BO_LAnd, "ConsumesHarmlessly; the CFG's edges, with no guard"},
    {clang::BO_LOr, "ConsumesHarmlessly; the CFG's edges, with no guard"},
    {clang::BO_Assign, "Assignment, OpOf, RequestArgsStore"},
    {clang::BO_AddAssign, "Assignment, OpOf, Delta"},
    {clang::BO_SubAssign, "Assignment, OpOf, Delta"},
    {clang::BO_MulAssign, "Assignment, OpOf: not interpreted, Top"},
    {clang::BO_DivAssign, "Assignment, OpOf: not interpreted, Top"},
    {clang::BO_RemAssign, "Assignment, OpOf: not interpreted, Top"},
    {clang::BO_ShlAssign, "Assignment, OpOf: not interpreted, Top"},
    {clang::BO_ShrAssign, "Assignment, OpOf: not interpreted, Top"},
    {clang::BO_AndAssign, "Assignment, OpOf: not interpreted, Top"},
    {clang::BO_XorAssign, "Assignment, OpOf: not interpreted, Top"},
    {clang::BO_OrAssign, "Assignment, OpOf: not interpreted, Top"},
    {clang::BO_Comma, "ConsumesHarmlessly, CarriesValue"},
});

// Of these no operand is evaluated: one of a variably modified type, the
// exception (C11 6.5.3.4p2), has a kind that is not listed.
constexpr auto kOperandTraits = std::to_array<Line>({
    {clang::UETT_SizeOf, "Int; Census, RefsTo; ConsumesHarmlessly"},
    {clang::UETT_AlignOf, "Int; Census, RefsTo; ConsumesHarmlessly"},
    {clang::UETT_PreferredAlignOf, "Int; Census, RefsTo; ConsumesHarmlessly"},
});

constexpr auto kTypeTraits = std::to_array<Line>({
    {clang::BTT_TypeCompatible, "a constant; its types are visited"},
});

constexpr auto kTypes = std::to_array<Line>({
    {Type::Builtin, "by type, below"},
    {Type::Pointer, "IsArgsPointer, RequestCast"},
    {Type::ConstantArray, "FieldUse; MayHold"},
    {Type::IncompleteArray, "FieldUse: no bound, an escape; MayHold"},
    {Type::FunctionProto, "CallUse, Unmatched"},
    {Type::Record, "IsRecord, MayHold"},
    {Type::Enum, "IsSigned, FieldBits: its integer type"},
    {Type::Paren, "sugar, looked through"},
    {Type::Typedef, "sugar, looked through"},
    {Type::Decayed, "sugar of the pointer; the array it was is visited"},
    {Type::TypeOfExpr,
     "sugar; its operand is not evaluated, so a variable in it is not used "
     "(Census, RefsTo), and a field in it, whose parent is a type, is not only "
     "read (Parent)"},
    {Type::TypeOf, "sugar, looked through"},
    {Type::Auto, "sugar of the type deduced"},
    {Type::PredefinedSugar, "sugar of size_t and the like"},
    {Type::BTFTagAttributed, "sugar: a tag for debug information"},
});

constexpr auto kBuiltinTypes = std::to_array<Line>({
    {BuiltinType::Void, "nothing to store"},
    {BuiltinType::Bool, "FieldBits: one bit"},
    {BuiltinType::Char_S, "FieldBits, IsSigned"},
    {BuiltinType::Char_U, "FieldBits, IsSigned"},
    {BuiltinType::SChar, "FieldBits, IsSigned"},
    {BuiltinType::UChar, "FieldBits, IsSigned"},
    {BuiltinType::Short, "FieldBits, IsSigned"},
    {BuiltinType::UShort, "FieldBits, IsSigned"},
    {BuiltinType::Int, "FieldBits, IsSigned"},
    {BuiltinType::UInt, "FieldBits, IsSigned"},
    {BuiltinType::Long, "FieldBits, IsSigned"},
    {BuiltinType::ULong, "FieldBits, IsSigned"},
    {BuiltinType::LongLong, "FieldBits, IsSigned"},
    {BuiltinType::ULongLong, "FieldBits, IsSigned"},
    {BuiltinType::Int128, "FieldBits, IsSigned (Preserves)"},
    {BuiltinType::UInt128, "FieldBits, IsSigned (Preserves)"},
    {BuiltinType::BuiltinFn, "a builtin's name: by builtin, below"},
});

constexpr auto kAttributes = std::to_array<Line>({
    {clang::attr::Cleanup,
     "Census, CalledIndirectly; the CFG's element for "
     "it is not listed, which refuses the function's "
     "objects"},
    {clang::attr::TransparentUnion,
     "its argument is a list and a use of its parameter a member, which "
     "UnionUse takes by the union's type: one that holds a request or a "
     "pointer to one"},
    {clang::attr::AsmLabel,
     "Symbol, by which Definition finds a function; Invariant: a variable's "
     "register"},
    {clang::attr::FallThrough, "nothing: a warning's"},
    {clang::attr::Aligned, "layout, which Clang computes; no offset is used"},
    {clang::attr::Packed, "layout, which Clang computes; no offset is used"},
    {clang::attr::GNUInline,
     "where a body is emitted, not what it does; "
     "another body for an extern inline: design, ways "
     "to lose a path, 3"},
    {clang::attr::AlwaysInline, "where a body is emitted, not what it does"},
    {clang::attr::Section, "where a symbol is placed"},
    {clang::attr::Used, "whether a symbol is kept"},
    {clang::attr::TypeVisibility, "a symbol's visibility"},
    {clang::attr::NoInstrumentFunction, "no call of the tracer"},
    {clang::attr::Const, "a promise to the optimiser, true of the body"},
    {clang::attr::Pure, "a promise to the optimiser, true of the body"},
    {clang::attr::NoThrow, "a promise to the optimiser, true of the body"},
    {clang::attr::Cold, "a promise to the optimiser, true of the body"},
    {clang::attr::NonNull, "a promise to the optimiser, true of the body"},
    {clang::attr::AssumeAligned, "a promise about the pointer returned"},
    {clang::attr::AllocSize, "a promise about the pointer returned"},
    {clang::attr::Restrict, "a promise about the pointer returned: malloc's"},
    {clang::attr::Builtin, "a declaration of a builtin: by builtin, below"},
    {clang::attr::Error, "a diagnostic's"},
    {clang::attr::Format, "a warning's"},
    {clang::attr::Unused, "a warning's"},
    {clang::attr::WarnUnusedResult, "a warning's"},
});

// A builtin that is a call may write only through a pointer it is given. A
// subject's address is an escape in it (CallUse) and a request's a row
// (RequestCast), as in any function whose body is not given. What the code
// Clang makes of a call evaluates was read for each line in CGBuiltin.cpp,
// EmitBuiltinExpr: a call that folds to a constant is not emitted, but only
// one with no side effect folds; none evaluates an argument twice.

// Its case there emits each argument once.
constexpr std::string_view kEmitsEach =
    "CallUse, as a callee with no body; each argument is evaluated once, by "
    "its case of EmitBuiltinExpr";
// It has no case there: emitLibraryCall, an ordinary call.
constexpr std::string_view kLibraryCall =
    "CallUse, as a callee with no body; each argument is evaluated once, as "
    "an ordinary call's (emitLibraryCall)";

constexpr auto kBuiltinFunctions = std::to_array<Line>({
    {ID::BI__builtin_constant_p,
     "FirstUnevaluated: its argument is not evaluated (emitted only when it "
     "has no side effect)"},
    {ID::BI__builtin_object_size,
     "its first argument is not evaluated and no element of the CFG "
     "(CFG.cpp, VisitCallExpr): Checked; its second is a constant "
     "(SemaChecking.cpp)"},
    {ID::BI__builtin_unreachable,
     "no argument; the path ends (CFG.cpp): design, ways to "
     "lose a path, 6"},
    {ID::BI__builtin_expect, kEmitsEach},
    {ID::BI__builtin_prefetch, kEmitsEach},
    {ID::BI__builtin_return_address,
     "its argument is a constant (SemaChecking.cpp), which has no side "
     "effect to lose"},
    {ID::BI__builtin_va_start,
     "CallUse: the va_list is an argument, evaluated once; "
     "FirstUnevaluated: the second is not (EmitVAStartEnd)"},
    {ID::BI__builtin_va_end,
     "CallUse: the va_list is an argument, evaluated once (EmitVAStartEnd)"},
    {ID::BI__builtin_bswap16, kEmitsEach},
    {ID::BI__builtin_bswap32, kEmitsEach},
    {ID::BI__builtin_bswap64, kEmitsEach},
    {ID::BI__builtin_clz, kEmitsEach},
    {ID::BI__builtin_clzl, kEmitsEach},
    {ID::BI__builtin_clzll, kEmitsEach},
    {ID::BI__builtin_ctzl, kEmitsEach},
    {ID::BI__builtin_add_overflow, kEmitsEach},
    {ID::BI__builtin_sub_overflow, kEmitsEach},
    {ID::BI__builtin_mul_overflow, kEmitsEach},
    {ID::BI__builtin_memcmp, kLibraryCall},
    {ID::BI__builtin_strlen, kLibraryCall},
    {ID::BImemchr, kLibraryCall},
    {ID::BImemcmp, kLibraryCall},
    {ID::BImemcpy, kEmitsEach},
    {ID::BImemset, kEmitsEach},
    {ID::BIsprintf, kLibraryCall},
    {ID::BIsnprintf, kLibraryCall},
    {ID::BIvsnprintf, kLibraryCall},
    {ID::BIstrcmp, kLibraryCall},
    {ID::BIstrncmp, kLibraryCall},
    {ID::BIstrcpy, kLibraryCall},
    {ID::BIstrrchr, kLibraryCall},
    {ID::BIstrstr, kLibraryCall},
    {ID::BIstrlen,
     "StringSize, by its symbol; else CallUse, as a callee with no body; "
     "its argument is evaluated once (emitLibraryCall)"},
});

constexpr auto kCfgElements = std::to_array<Line>({
    {clang::CFGElement::Statement, "AddElement, Transfer"},
});

// Edges: the condition's literal on the first edge and its negation on the
// second for an if and a loop, no literal for the others.
constexpr auto kCfgTerminators = std::to_array<Line>({
    {Stmt::IfStmtClass, "Edges"},
    {Stmt::WhileStmtClass, "Edges"},
    {Stmt::DoStmtClass, "Edges"},
    {Stmt::ForStmtClass, "Edges"},
    {Stmt::SwitchStmtClass, "Edges, with no guard"},
    {Stmt::GotoStmtClass, "Edges, with no guard"},
    {Stmt::BreakStmtClass, "Edges, with no guard"},
    {Stmt::ContinueStmtClass, "Edges, with no guard"},
    {Stmt::BinaryOperatorClass, "Edges, with no guard: && and ||"},
    {Stmt::ConditionalOperatorClass, "Edges, with no guard"},
    {Stmt::BinaryConditionalOperatorClass, "Edges, with no guard"},
});

// The options that may differ from GNU C11's, by the flag of Clang's own
// frontend that says so (OptionsOf): those the kernel's command lines and
// Clang's driver set, with why no rule of the analysis depends on them. An
// extension of C is a kind of node, listed or not.
using OptionLine = std::pair<std::string_view, std::string_view>;
constexpr auto kLanguageOptions = std::to_array<OptionLine>({
    {"-fno-signed-char", "IsSigned asks the type: Char_S or Char_U"},
    {"-fno-signed-wchar", "wchar_t is a typedef of an integer in C"},
    {"-fwchar-type", "wchar_t is a typedef of an integer in C"},
    {"-fwrapv", "Fit takes no value past the field's"},
    {"-fwrapv-pointer", "no pointer's value is derived"},
    {"-fstrict-flex-arrays", "FieldUse takes the bound declared"},
    {"-ftrivial-auto-var-init", "InitialFields: no initialiser is Top"},
    {"-fno-builtin-wcslen", "a call of it is one of a function with no body"},
    {"-fmacro-prefix-map", "the preprocessor's __FILE__"},
    {"-ffile-reproducible", "the preprocessor's __FILE__"},
    {"-fno-file-reproducible", "the preprocessor's __FILE__"},
    {"-fgnuc-version", "the preprocessor's __GNUC__"},
    {"-fms-extensions",
     "anonymous tagged members, and nodes and attributes, "
     "listed or not"},
    {"-fms-anonymous-structs", "anonymous tagged members, listed or not"},
    {"-fexperimental-late-parse-attributes", "an attribute, listed or not"},
    {"-fdefer-ts", "DeferStmt is not listed"},
    {"-ffp-contract", "no floating type is listed"},
    {"-fmath-errno", "the errno of the math library"},
    {"-function-alignment", "where code is placed"},
    {"-pic-level", "where code is placed"},
    {"-pic-is-pie", "where code is placed"},
    {"-fdirect-access-external-data", "how an address is loaded"},
    {"-fskip-odr-check-in-gmf", "C++ modules': not C"},
});

template <size_t kSize>
void Add(ListedKinds &kinds, KindTable table,
         const std::array<Line, kSize> &lines) {
  for (const auto &[kind, handled] : lines) {
    kinds.kinds[static_cast<size_t>(table)].insert(kind);
  }
}

bool IsListed(const ListedKinds &listed, KindTable table, unsigned kind) {
  return listed.kinds[static_cast<size_t>(table)].contains(kind);
}

std::string NotListed(std::string_view text, std::string_view kind) {
  return absl::StrCat("`", text,
                      "` is of a kind the analysis does not list: ", kind);
}

// The flags of Clang's frontend that start `invocation`, each with its value,
// sorted. Clang writes them itself, every option of a compilation: its module
// cache starts compilations from what it writes (CompilerInvocation.h,
// generateCC1CommandLine).
std::vector<std::string> FlagsOf(const clang::CompilerInvocation &invocation) {
  std::vector<std::string> flags;
  for (std::string &argument : invocation.getCC1CommandLine()) {
    if (absl::StartsWith(argument, "-")) {
      flags.push_back(std::move(argument));
    } else {
      absl::StrAppend(&flags.back(), " ", argument);
    }
  }
  absl::c_sort(flags);
  return flags;
}

// The walk of UnlistedKind, by Clang's own visitor over the whole
// declaration with the code Clang adds (an initialiser's semantic form). A
// node is looked up before anything in it is visited, so what the visitor
// makes of a kind that is not listed does not matter. What the visitor does
// not visit is looked up from its user: an expression's type, a type's own
// parts (Types), the attributes of a statement, of a type's declaration and
// of a name's. Each Visit returns whether to go on.
class Walk final : public WholeTreeVisitor {
 public:
  Walk(const clang::ASTContext &context, const ListedKinds &listed)
      : context_(context), listed_(listed) {}

  std::optional<std::string> found() const { return found_; }

  bool CheckKind(const Decl *decl) {
    const auto *named = llvm::dyn_cast<clang::NamedDecl>(decl);
    place_ = named == nullptr ? "" : named->getNameAsString();
    return Check(KindTable::kDeclaration, decl->getKind(), "declaration ",
                 decl->getDeclKindName());
  }

  bool VisitDecl(const Decl *decl) override {
    const auto *value = llvm::dyn_cast<clang::ValueDecl>(decl);
    return CheckKind(decl) && Attributes(decl) &&
           (value == nullptr || Types(value->getType()));
  }

  bool VisitAttr(const clang::Attr *attr) override {
    // One Clang adds itself has no spelling.
    std::string name = attr->isImplicit()
                           ? absl::StrCat("implicit ", attr->getKind())
                           : attr->getSpelling();
    return Check(KindTable::kAttribute, attr->getKind(), "attribute ", name);
  }

  bool VisitTypeLoc(clang::TypeLoc loc) override {
    return Types(loc.getType());
  }

  // A node Clang adds (an initialiser left out) has no text: its place is the
  // one before it.
  bool VisitStmt(const Stmt *s) override {
    if (std::string text = SourceText(*s, context_); !text.empty()) {
      place_ = std::move(text);
    }
    return Check(KindTable::kStatement, s->getStmtClass(), "statement ",
                 s->getStmtClassName());
  }

  // A static_assert's message literal has no type. The type of a builtin's
  // callee is one Clang makes, `int ()` for one that checks its arguments
  // itself, and is not looked up: the builtin is.
  bool VisitExpr(const Expr *e) override {
    const auto *cast = llvm::dyn_cast<clang::CastExpr>(e);
    return e->getType().isNull() ||
           (cast != nullptr &&
            cast->getCastKind() == clang::CK_BuiltinFnToFnPtr) ||
           Types(e->getType());
  }

  bool VisitAttributedStmt(const clang::AttributedStmt *s) override {
    return absl::c_all_of(s->getAttrs(), [this](const clang::Attr *attr) {
      return VisitAttr(attr);
    });
  }

  bool VisitCastExpr(const clang::CastExpr *cast) override {
    return Check(KindTable::kCast, cast->getCastKind(), "cast ",
                 cast->getCastKindName());
  }

  bool VisitUnaryOperator(const clang::UnaryOperator *unary) override {
    return Check(KindTable::kUnary, unary->getOpcode(), "unary operator ",
                 clang::UnaryOperator::getOpcodeStr(unary->getOpcode()));
  }

  bool VisitBinaryOperator(const clang::BinaryOperator *binary) override {
    return Check(KindTable::kBinary, binary->getOpcode(), "binary operator ",
                 binary->getOpcodeStr());
  }

  bool VisitUnaryExprOrTypeTraitExpr(
      const clang::UnaryExprOrTypeTraitExpr *trait) override {
    return Check(KindTable::kOperandTrait, trait->getKind(), "operand trait ",
                 clang::getTraitSpelling(trait->getKind()));
  }

  bool VisitTypeTraitExpr(const clang::TypeTraitExpr *trait) override {
    return Check(KindTable::kTypeTrait, trait->getTrait(), "type trait ",
                 clang::getTraitSpelling(trait->getTrait()));
  }

  bool VisitDeclRefExpr(const clang::DeclRefExpr *ref) override {
    const auto *f = llvm::dyn_cast<clang::FunctionDecl>(ref->getDecl());
    unsigned id = f == nullptr ? 0 : f->getBuiltinID();
    return Attributes(ref->getDecl()) &&
           (id == 0 || Check(KindTable::kBuiltinFunction, id,
                             "builtin function ", f->getName()));
  }

  bool VisitMemberExpr(const clang::MemberExpr *member) override {
    return Attributes(member->getMemberDecl());
  }

 private:
  bool Refuse(std::string_view kind) {
    found_ = NotListed(place_, kind);
    return false;
  }

  bool Check(KindTable table, unsigned kind, std::string_view noun,
             llvm::StringRef name) {
    if (IsListed(listed_, table, kind)) {
      return true;
    }
    return Refuse(absl::StrCat(noun, std::string_view(name)));
  }

  // The attributes of `named` on every declaration of it: one is the
  // function's, the variable's or the type's though it is written after the
  // body or the use (`#pragma weak`, a prototype's returns_twice), and only
  // the declarations after it inherit it.
  bool Attributes(const Decl *named) {
    return absl::c_all_of(named->redecls(), [this](const Decl *decl) {
      return absl::c_all_of(decl->attrs(), [this](const clang::Attr *attr) {
        return VisitAttr(attr);
      });
    });
  }

  // The type `written` and every type it is made of but a record's fields,
  // each step of its sugar looked up. A field used is an expression, whose
  // type is looked up; one that is not, but holds a request, is MayHold's.
  bool Types(clang::QualType written) {
    std::vector<clang::QualType> work = {written};
    while (!work.empty()) {
      clang::QualType type = work.back();
      work.pop_back();
      if (types_.insert(type.getAsOpaquePtr()).second &&
          !TypeStep(type, work)) {
        return false;
      }
    }
    return true;
  }

  // Looks up `type` itself and adds what it is made of to `work`.
  bool TypeStep(clang::QualType type, std::vector<clang::QualType> &work) {
    // Past const, volatile and restrict: an address space and the like.
    if (type.hasLocalNonFastQualifiers()) {
      return Refuse(
          absl::StrCat("type qualifier ", type.getQualifiers().getAsString()));
    }
    const Type *t = type.getTypePtr();
    if (!Check(KindTable::kType, t->getTypeClass(), "type ",
               t->getTypeClassName())) {
      return false;
    }
    if (clang::QualType next =
            t->getLocallyUnqualifiedSingleStepDesugaredType();
        next.getTypePtr() != t) {
      work.push_back(next);
    }
    if (const auto *builtin = llvm::dyn_cast<BuiltinType>(t)) {
      return Check(KindTable::kBuiltinType, builtin->getKind(), "builtin type ",
                   builtin->getName(context_.getPrintingPolicy()));
    }
    if (const auto *sugar = llvm::dyn_cast<clang::TypedefType>(t)) {
      return Attributes(sugar->getDecl());
    }
    if (const auto *tag = llvm::dyn_cast<clang::TagType>(t)) {
      return Attributes(tag->getDecl());
    }
    if (const auto *pointer = llvm::dyn_cast<clang::PointerType>(t)) {
      work.push_back(pointer->getPointeeType());
    } else if (const auto *array = llvm::dyn_cast<clang::ArrayType>(t)) {
      work.push_back(array->getElementType());
    } else if (const auto *f = llvm::dyn_cast<clang::FunctionProtoType>(t)) {
      work.push_back(f->getReturnType());
      work.insert(work.end(), f->param_type_begin(), f->param_type_end());
    } else if (const auto *decayed = llvm::dyn_cast<clang::DecayedType>(t)) {
      work.push_back(decayed->getOriginalType());
    }
    return true;
  }

  const clang::ASTContext &context_;
  const ListedKinds &listed_;
  std::optional<std::string> found_;
  // The text of the statement or the name of the declaration being visited.
  std::string place_;
  absl::flat_hash_set<const void *> types_;
};

}  // namespace

std::string SourceText(const Stmt &s, const clang::ASTContext &context) {
  const clang::SourceManager &sm = context.getSourceManager();
  std::string text =
      clang::Lexer::getSourceText(sm.getExpansionRange(s.getSourceRange()), sm,
                                  context.getLangOpts())
          .str();
  return absl::StrJoin(
      absl::StrSplit(text, absl::ByAnyChar(" \t\n"), absl::SkipEmpty()), " ");
}

const ListedKinds &EngineKinds() {
  static const absl::NoDestructor<ListedKinds> kKinds([] {
    ListedKinds kinds;
    Add(kinds, KindTable::kDeclaration, kDeclarations);
    Add(kinds, KindTable::kStatement, kStatements);
    Add(kinds, KindTable::kCast, kCasts);
    Add(kinds, KindTable::kUnary, kUnaryOperators);
    Add(kinds, KindTable::kBinary, kBinaryOperators);
    Add(kinds, KindTable::kOperandTrait, kOperandTraits);
    Add(kinds, KindTable::kTypeTrait, kTypeTraits);
    Add(kinds, KindTable::kType, kTypes);
    Add(kinds, KindTable::kBuiltinType, kBuiltinTypes);
    Add(kinds, KindTable::kAttribute, kAttributes);
    Add(kinds, KindTable::kBuiltinFunction, kBuiltinFunctions);
    Add(kinds, KindTable::kCfgElement, kCfgElements);
    Add(kinds, KindTable::kCfgTerminator, kCfgTerminators);
    for (const auto &[flag, handled] : kLanguageOptions) {
      kinds.options.emplace(flag);
    }
    return kinds;
  }());
  return *kKinds;
}

std::optional<std::string> UnlistedKind(const Decl *decl,
                                        const ListedKinds &listed) {
  Walk walk(decl->getASTContext(), listed);
  const auto *f = llvm::dyn_cast<clang::FunctionDecl>(decl);
  if (llvm::isa<clang::VarDecl>(decl) ||
      (f != nullptr && f->doesThisDeclarationHaveABody())) {
    walk.TraverseDecl(decl);
  } else {
    walk.CheckKind(decl);
  }
  return walk.found();
}

std::optional<std::string> UnlistedInCfg(const clang::CFG *cfg,
                                         const clang::ASTContext &context,
                                         const ListedKinds &listed) {
  if (cfg == nullptr) {
    return "Clang builds no CFG of it";
  }
  for (const clang::CFGBlock *block : *cfg) {
    for (const clang::CFGElement &element : *block) {
      if (!IsListed(listed, KindTable::kCfgElement, element.getKind())) {
        std::string text;
        llvm::raw_string_ostream stream(text);
        element.dumpToStream(stream);
        return NotListed(absl::StripAsciiWhitespace(text),
                         absl::StrCat("CFG element ", element.getKind()));
      }
    }
    // A branch of a kind other than a statement's, C++'s of a destructor or a
    // virtual base, is no statement class.
    const Stmt *s = block->getTerminatorStmt();
    unsigned branch = static_cast<unsigned>(block->getTerminator().getKind()) *
                      Stmt::lastStmtConstant;
    if (s != nullptr && !IsListed(listed, KindTable::kCfgTerminator,
                                  s->getStmtClass() + branch)) {
      return NotListed(SourceText(*s, context),
                       absl::StrCat("CFG terminator ", s->getStmtClassName()));
    }
  }
  return std::nullopt;
}

std::optional<std::string> UnlistedOption(const clang::ASTContext &context,
                                          const ListedKinds &listed) {
  // A compilation of GNU C11 for the same target, which gives its options,
  // and then those of the unit in the place of its own.
  clang::DiagnosticOptions reporting;
  clang::IgnoringDiagConsumer remarks;  // an asserting Clang's, of what it does
  clang::DiagnosticsEngine diagnostics(clang::DiagnosticIDs::create(),
                                       reporting, &remarks,
                                       /*ShouldOwnClient=*/false);
  std::string triple = context.getTargetInfo().getTriple().str();
  clang::CompilerInvocation invocation;
  clang::CompilerInvocation::CreateFromArgs(
      invocation, {"-triple", triple.c_str(), "-x", "c", "-std=gnu11"},
      diagnostics);
  std::vector<std::string> expected = FlagsOf(invocation);
  invocation.getLangOpts() = context.getLangOpts();
  std::vector<std::string> given = FlagsOf(invocation);
  // What one has and the other lacks: a flag given, or a default turned off.
  std::vector<std::string> different;
  absl::c_set_symmetric_difference(given, expected,
                                   std::back_inserter(different));
  std::erase_if(different, [&](std::string_view option) {
    return listed.options.contains(
        option.substr(0, option.find_first_of("= ")));
  });
  if (different.empty()) {
    return std::nullopt;
  }
  return NotListed(absl::StrJoin(different, "`, `"), "language option");
}

namespace {

// Whether `is` holds of `type` or of a type it is made of by value: an
// array's elements, a record's fields, an _Atomic's value.
bool AnyHeld(clang::QualType type, absl::FunctionRef<bool(const Type *)> is) {
  std::vector<const Type *> work = {type->getUnqualifiedDesugaredType()};
  while (!work.empty()) {
    const Type *t = work.back();
    work.pop_back();
    if (is(t)) {
      return true;
    }
    const clang::RecordDecl *record = t->getAsRecordDecl();
    if (const auto *atomic = llvm::dyn_cast<clang::AtomicType>(t)) {
      work.push_back(atomic->getValueType()->getUnqualifiedDesugaredType());
    } else if (const clang::ArrayType *array = t->getAsArrayTypeUnsafe()) {
      work.push_back(array->getElementType()->getUnqualifiedDesugaredType());
    } else if (record != nullptr) {
      for (const clang::FieldDecl *field :
           record->getDefinitionOrSelf()->fields()) {
        work.push_back(field->getType()->getUnqualifiedDesugaredType());
      }
    }
  }
  return false;
}

}  // namespace

bool MayHold(clang::QualType type, std::string_view name) {
  return AnyHeld(type, [&](const Type *t) {
    const clang::RecordDecl *record = t->getAsRecordDecl();
    // A scalar is a number or an address, whatever its kind.
    bool unknown =
        !t->isScalarType() && !llvm::isa<clang::AtomicType>(t) &&
        !IsListed(EngineKinds(), KindTable::kType, t->getTypeClass());
    return unknown ||
           (record != nullptr && std::string_view(record->getName()) == name);
  });
}

bool MayPointTo(clang::QualType type, std::string_view name) {
  return AnyHeld(type, [&](const Type *t) {
    const Type *at = t;
    while (at->isPointerType() || (at != t && at->isArrayType())) {
      at = at->getPointeeOrArrayElementType()->getUnqualifiedDesugaredType();
    }
    return at != t && MayHold(clang::QualType(at, 0), name);
  });
}

bool IsAssemblyGiven(const Stmt *s, std::string_view name) {
  // The children of an assembly statement are its operands.
  return llvm::isa<clang::GCCAsmStmt>(s) &&
         absl::c_any_of(s->children(), [&](const Stmt *operand) {
           clang::QualType type = llvm::cast<Expr>(operand)->getType();
           return MayHold(type->isPointerType() ? type->getPointeeType() : type,
                          name);
         });
}

}  // namespace dcfs
