// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The tables of the kinds of C the analysis has been written for: what no
// table lists refuses, in each table, and so does each kind a table lists
// once its line is gone. What the engine makes of a refusal: analysis_test.
#include "tools/fuse_extract/kinds.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Type.h"
#include "clang/Analysis/CFG.h"
#include "clang/Frontend/ASTUnit.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "llvm/Support/Casting.h"
#include "tools/fuse_extract/analysis.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;

std::unique_ptr<clang::ASTUnit> Parse(
    std::string_view code, const std::vector<std::string> &arguments) {
  absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit =
      ParseUnit(code, arguments, "fs/fuse/kinds.c");
  if (!unit.ok()) {
    ADD_FAILURE() << unit.status() << "\n" << code;
    return nullptr;
  }
  return *std::move(unit);
}

// The CFG the analysis builds of `f`, and with the elements `build` adds.
std::unique_ptr<clang::CFG> CfgOf(const clang::FunctionDecl *f,
                                  clang::CFG::BuildOptions build = {}) {
  build.PruneTriviallyFalseEdges = false;
  return clang::CFG::buildCFG(f, f->getBody(), &f->getASTContext(), build);
}

// The first kind in a declaration of `unit`, or in a function's CFG, that
// `listed` lacks.
std::optional<std::string> UnlistedInDeclarations(clang::ASTUnit &unit,
                                                  const ListedKinds &listed) {
  clang::ASTContext &context = unit.getASTContext();
  for (const clang::Decl *decl : context.getTranslationUnitDecl()->decls()) {
    if (auto kind = UnlistedKind(decl, listed)) {
      return kind;
    }
    const auto *f = llvm::dyn_cast<clang::FunctionDecl>(decl);
    if (f != nullptr && f->doesThisDeclarationHaveABody()) {
      if (auto kind = UnlistedInCfg(CfgOf(f).get(), context, listed)) {
        return kind;
      }
    }
  }
  return std::nullopt;
}

// The same, or the first option of `unit`.
std::optional<std::string> UnlistedIn(clang::ASTUnit &unit,
                                      const ListedKinds &listed) {
  std::optional<std::string> option =
      UnlistedOption(unit.getASTContext(), listed);
  return option ? option : UnlistedInDeclarations(unit, listed);
}

// A form no line of its table names, for each table that a unit's code
// reaches: real C where C has one, C++'s where every kind of C's is listed.
// The type of an expression, a type a typedef or a pointer hides, the
// operand of a sizeof and an attribute of a name are reached too.
TEST(KindsTest, AKindInNoTableIsRefused) {
  using Form = std::pair<std::string_view, std::string_view>;
  for (const auto &[code, kind] : std::vector<Form>{
           {"#pragma comment(lib, \"m\")", "declaration PragmaComment"},
           {"void f(int *p) { _Defer *p = 1; }", "statement DeferStmt"},
           {"void f(void *p) { goto *p; l: p = &&l; }",
            "statement IndirectGotoStmt"},
           {"void *f(void) { l: return &&l; }", "statement AddrLabelExpr"},
           {"union u { int *p; }; union u f(int *p) { return (union u)p; }",
            "cast ToUnion"},
           {"int f(void) { return __extension__ 1; }",
            "unary operator __extension__"},
           {"int f(void) { return sizeof(__real__ 1); }",
            "unary operator __real"},
           {"int f(int (*a)[3]) { return _Countof(*a); }",
            "operand trait _Countof"},
           {"void f(_Complex int *p) {}", "type Complex"},
           {"_Atomic int a; int f(void) { return sizeof(a); }", "type Atomic"},
           {"typedef unsigned _BitInt(9) narrow; void f(narrow **p) {}",
            "type BitInt"},
           {"typedef int matrix __attribute__((matrix_type(2, 2)));\n"
            "void f(matrix *p) {}",
            "type ConstantMatrix"},
           {"typedef int four __attribute__((vector_size(16)));\n"
            "void f(four *p) {}",
            "type Vector"},
           {"void f(int n, int (*p)[n]) {}", "type VariableArray"},
           {"int g(); int f(void) { return g(); }", "type FunctionNoProto"},
           {"void f(int __attribute__((address_space(3))) *p) {}",
            "type Attributed"},
           {"void f(float *p) {}", "builtin type float"},
           {"__attribute__((weak)) void f(void) {}", "attribute weak"},
           {"__attribute__((returns_twice)) int g(void);\n"
            "int f(void) { return g(); }",
            "attribute returns_twice"},
           {"typedef int pid_t; pid_t vfork(void);\n"
            "int f(void) { return vfork(); }",
            "attribute implicit "},
           {"struct s { int n; } __attribute__((may_alias));\n"
            "void f(struct s **p) {}",
            "attribute may_alias"},
           {"typedef int loose __attribute__((may_alias)); void f(loose *p) {}",
            "attribute may_alias"},
           {"struct s { int n __attribute__((deprecated)); };\n"
            "int f(struct s *p) { return p->n; }",
            "attribute deprecated"},
           {"int f(int n) { __attribute__((nomerge)) f(n); return n; }",
            "attribute nomerge"},
           {"int *f(int *p) { return __builtin_launder(p); }",
            "builtin function __builtin_launder"}}) {
    std::unique_ptr<clang::ASTUnit> unit =
        Parse(code, {"-std=gnu11", "-fms-extensions", "-fenable-matrix",
                     "-Xclang", "-fdefer-ts"});
    ASSERT_NE(unit, nullptr);
    EXPECT_THAT(UnlistedInDeclarations(*unit, EngineKinds()),
                Optional(HasSubstr(absl::StrCat("does not list: ", kind))))
        << code;
  }
}

// Two refusals that another, of the node around them, comes before: a
// qualifier but const, volatile and restrict, which Clang writes with sugar
// of its own, and an operator of C++, C's being listed. With a line for the
// node around it each is refused still. So is a type trait of C++, C having
// one.
TEST(KindsTest, AKindInsideAnotherIsRefusedByItself) {
  ListedKinds listed = EngineKinds();
  listed.kinds[static_cast<size_t>(KindTable::kType)].insert(
      {clang::Type::Attributed, clang::Type::MemberPointer});
  listed.kinds[static_cast<size_t>(KindTable::kDeclaration)].insert(
      clang::Decl::CXXRecord);
  std::unique_ptr<clang::ASTUnit> trait =
      Parse("bool f() { return __is_void(int); }", {"-xc++"});
  ASSERT_NE(trait, nullptr);
  EXPECT_THAT(UnlistedInDeclarations(*trait, listed),
              Optional(HasSubstr("does not list: type trait __is_void")));
  std::unique_ptr<clang::ASTUnit> qualified = Parse(
      "void f(int __attribute__((address_space(3))) *p) {}", {"-std=gnu11"});
  ASSERT_NE(qualified, nullptr);
  EXPECT_THAT(UnlistedInDeclarations(*qualified, listed),
              Optional(HasSubstr("does not list: type qualifier")));
  std::unique_ptr<clang::ASTUnit> pointed =
      Parse("struct s { int n; }; int f(s *p, int s::*n) { return p->*n; }",
            {"-xc++"});
  ASSERT_NE(pointed, nullptr);
  EXPECT_THAT(UnlistedInDeclarations(*pointed, listed),
              Optional(HasSubstr("does not list: binary operator ->*")));
}

// An option no line names is refused with its value, whatever the unit
// holds: later C, another language, an extension of C, and a default of the
// language turned off.
TEST(KindsTest, AnOptionInNoTableIsRefused) {
  for (const auto &[arguments, option] :
       std::vector<std::pair<std::vector<std::string>, std::string_view>>{
           {{"-std=gnu17"}, "-std=gnu11`, `-std=gnu17"},
           {{"-xobjective-c", "-std=gnu11"},
            "-fobjc-encode-cxx-class-template-spec`, `-fobjc-exceptions`, "
            "`-fobjc-runtime=gcc"},
           {{"-std=gnu11", "-fpascal-strings"}, "-fpascal-strings"},
           {{"-std=gnu11", "-fblocks"}, "-fblocks"},
           {{"-std=gnu11", "-fno-gnu-keywords"}, "-fno-gnu-keywords"}}) {
    std::unique_ptr<clang::ASTUnit> unit = Parse("int x;", arguments);
    ASSERT_NE(unit, nullptr);
    EXPECT_THAT(UnlistedOption(unit->getASTContext(), EngineKinds()),
                Optional(absl::StrCat("`", option,
                                      "` is of a kind the analysis does not "
                                      "list: language option")));
  }
}

// The last function `unit` declares.
const clang::FunctionDecl *LastFunction(clang::ASTUnit &unit) {
  const clang::FunctionDecl *last = nullptr;
  for (const clang::Decl *decl :
       unit.getASTContext().getTranslationUnitDecl()->decls()) {
    if (const auto *f = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
      last = f;
    }
  }
  return last;
}

// The kinds a CFG holds only when it is asked for them (a variable's
// lifetime), and a branch that is no statement of the tree looked up.
TEST(KindsTest, ACfgKindInNoTableIsRefused) {
  std::unique_ptr<clang::ASTUnit> unit = Parse(R"(
void f(void *p) { { int n = 1; } goto *p; l: p = &&l; })",
                                               {"-std=gnu11"});
  ASSERT_NE(unit, nullptr);
  const clang::ASTContext &context = unit->getASTContext();
  const clang::FunctionDecl *f = LastFunction(*unit);
  clang::CFG::BuildOptions build;
  build.AddLifetime = true;
  EXPECT_THAT(UnlistedInCfg(CfgOf(f, build).get(), context, EngineKinds()),
              Optional(HasSubstr("does not list: CFG element ")));
  EXPECT_THAT(UnlistedInCfg(CfgOf(f).get(), context, EngineKinds()),
              Optional(HasSubstr("`goto *p` is of a kind the analysis does "
                                 "not list: CFG terminator IndirectGoto")));
}

// Clang's CFG builder gives up on a __finally (CFG.cpp, VisitSEHTryStmt:
// "FIXME: Implement __finally support", NYS), and buildCFG then returns
// null. SEH parses for a Windows target only.
TEST(KindsTest, AFunctionClangBuildsNoCfgOfIsRefused) {
  std::unique_ptr<clang::ASTUnit> unit = Parse(
      "void seh(void) { __try { } __finally { } }",
      {"-std=gnu11", "--target=x86_64-pc-windows-msvc", "-fms-extensions"});
  ASSERT_NE(unit, nullptr);
  std::unique_ptr<clang::CFG> cfg = CfgOf(LastFunction(*unit));
  EXPECT_EQ(cfg, nullptr);
  EXPECT_THAT(UnlistedInCfg(cfg.get(), unit->getASTContext(), EngineKinds()),
              Optional(HasSubstr("Clang builds no CFG of it")));
}

// Every kind the tables list, each used at least once, with the kernel's own
// flags (`make V=1 fs/fuse/` of the pinned kernels) and -fdefer-ts.
constexpr char kEveryKind[] = R"(
;
asm("");
_Static_assert(1, "");
typedef unsigned long size_t;
typedef __builtin_va_list va_list;
typedef int __attribute__((btf_type_tag("user"))) *tagged_pointer;
enum kind { K_A, K_B };
struct list { struct list *next; };
struct packed { char c; int n; } __attribute__((packed));
struct anonymous { union { int a; char b; }; };
union transparent { int *p; char *q; } __attribute__((transparent_union));
extern char flexible[];
void take(union transparent u);
void *allocate(size_t n)
    __attribute__((malloc, alloc_size(1), assume_aligned(8), nothrow));
int pure(int *p) __attribute__((pure, nonnull, warn_unused_result));
int fixed(int n) __attribute__((const, cold));
void failed(void) __attribute__((error("")));
int print(const char *format, ...) __attribute__((format(printf, 1, 2)));
extern inline __attribute__((gnu_inline, always_inline, unused,
                             no_instrument_function)) int inlined(void) {
  return 0;
}
int placed __attribute__((section(".data"), used, aligned(16)));
struct visible { int n; } __attribute__((type_visibility("default")));
struct visible shown;
static void clean(int *p) { *p = 0; }
void *memchr(const void *, int, size_t);
int memcmp(const void *, const void *, size_t);
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
int sprintf(char *, const char *, ...);
int snprintf(char *, size_t, const char *, ...);
int vsnprintf(char *, size_t, const char *, va_list);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);
char *strcpy(char *, const char *);
char *strrchr(const char *, int);
char *strstr(const char *, const char *);
size_t strlen(const char *);
void builtins(char *s, const char *t, unsigned n, ...) {
  va_list ap;
  __builtin_va_start(ap, n);
  vsnprintf(s, 1, t, ap);
  __builtin_va_end(ap);
  memchr(t, 0, 1); memcmp(s, t, 1); memcpy(s, t, 1); memset(s, 0, 1);
  sprintf(s, t); snprintf(s, 1, t); strcmp(s, t); strncmp(s, t, 1);
  strcpy(s, t); strrchr(s, 0); strstr(s, t); strlen(s);
  n = __builtin_constant_p(n) + __builtin_object_size(s, 0);
  n += __builtin_expect(n, 1) + __builtin_bswap16(n) + __builtin_bswap32(n);
  n += __builtin_bswap64(n) + __builtin_clz(n) + __builtin_clzl(n);
  n += __builtin_clzll(n) + __builtin_ctzl(n) + __builtin_strlen(s);
  n += __builtin_memcmp(s, t, 1);
  __builtin_prefetch(__builtin_return_address(0));
  if (__builtin_add_overflow(n, 1, &n) || __builtin_sub_overflow(n, 1, &n) ||
      __builtin_mul_overflow(n, 1, &n))
    __builtin_unreachable();
}
void integers(_Bool b, char c, signed char sc, unsigned char uc, short s,
              unsigned short us, int i, unsigned u, long l, unsigned long ul,
              long long ll, unsigned long long ull, __int128 i128,
              unsigned __int128 u128, enum kind k) {}
void operators(int n, int *p, const int *c) {
  n++; n--; ++n; --n; +n; -n; ~n; !n; &n; *p;
  n * n; n / n; n % n; n + n; n - n; n << n; n >> n; n & n; n ^ n; n | n;
  n < n; n > n; n <= n; n >= n; n == n; n != n; n && n; n || n;
  n = n; n += n; n -= n; n *= n; n /= n; n %= n; n <<= n; n >>= n; n &= n;
  n ^= n; n |= n; n, n;
  c = p; p = 0; p = (int *)(long)n; n = (long)p; (void)n;
  _Bool b = p; b = n; (void)(char *)p; "s"[0]; __func__;
  n ? n : 1; n ?: 1; 'c';
  take(p); flexible[0];
}
int unevaluated(struct anonymous *a, tagged_pointer t, int (decayed)[3],
                int (*function)(void)) {
  __auto_type copy = a->a;
  typeof(copy) again = 1;
  typeof(int) more = copy;
  _Static_assert(__builtin_types_compatible_p(int, int), "");
  return sizeof(copy) + _Alignof(int) + __alignof__(again) +
         __builtin_offsetof(struct packed, n) +
         _Generic(copy, int: 1, default: 2) +
         __builtin_choose_expr(1, more, 2) + (function == inlined) +
         ((struct list){ .next = 0 }.next == 0) + ({ 1; });
}
int statements(int n) {
  __label__ out;
  struct local { int unset; union { int a; char b; }; } l = { .a = 0 };
  enum { K_LOCAL };
  int cleaned __attribute__((cleanup(clean))) = 1;
  register int here asm("rbx") = 1;
  failed(); fixed(1); pure(&n); allocate(1); print("");
  ;
  while (n) { continue; }
  do { break; } while (n);
  for (;;) { goto out; }
  switch (n) {
    case 1:
      n = 2;
      __attribute__((fallthrough));
    default:
      asm("" : "+r"(n));
  }
  if (n) return 1;
out:
  return placed + shown.n + inlined();
}
)";

std::vector<std::string> KernelFlags() {
  return {"-std=gnu11",
          "-funsigned-char",
          "-fshort-wchar",
          "-fno-strict-overflow",
          "-fstrict-flex-arrays=3",
          "-ftrivial-auto-var-init=pattern",
          "-fno-builtin-wcslen",
          "-fmacro-prefix-map=linux/=",
          "-ffile-reproducible",
          "-fms-extensions",
          "-Xclang",
          "-fexperimental-late-parse-attributes",
          "-Xclang",
          "-fdefer-ts",
          "-falign-functions=16",
          "-fbracket-depth=2048"};
}

// Each line of each table is one a function needs: with it gone, a function
// that uses its kind is refused, and a line no function here uses fails.
TEST(KindsTest, AKindWhoseLineIsGoneIsRefused) {
  std::vector<std::unique_ptr<clang::ASTUnit>> units;
  units.push_back(Parse(kEveryKind, KernelFlags()));
  units.push_back(
      Parse("void plain(char c) {}", {"-std=gnu11", "-fms-anonymous-structs"}));
  for (const std::unique_ptr<clang::ASTUnit> &unit : units) {
    ASSERT_NE(unit, nullptr);
    EXPECT_EQ(UnlistedIn(*unit, EngineKinds()), std::nullopt);
  }
  std::vector<std::string> unused;
  for (size_t table = 0; table < kKindTables; ++table) {
    for (unsigned kind : EngineKinds().kinds[table]) {
      ListedKinds listed = EngineKinds();
      listed.kinds[table].erase(kind);
      if (!UnlistedIn(*units[0], listed) && !UnlistedIn(*units[1], listed)) {
        unused.push_back(absl::StrCat("table ", table, " kind ", kind));
      }
    }
  }
  for (const std::string &option : EngineKinds().options) {
    ListedKinds listed = EngineKinds();
    listed.options.erase(option);
    if (!UnlistedIn(*units[0], listed) && !UnlistedIn(*units[1], listed)) {
      unused.push_back(option);
    }
  }
  EXPECT_THAT(unused, IsEmpty());
}

// A record held by value, in a field, an array, a union or an _Atomic, is
// held; one behind a pointer is not; and what a type that is not listed holds
// is not known.
TEST(KindsTest, ATypeMayHoldWhatItIsMadeOf) {
  std::unique_ptr<clang::ASTUnit> unit = Parse(R"(
struct target { int n; };
struct target held_itself;
struct { int n; struct target t[2]; } held_in_a_record;
union { int n; struct { struct target t; } s; } held_in_a_union;
_Atomic(struct target) held_atomic;
struct { int n; int v __attribute__((vector_size(16))); } held_unknown;
struct { int n; _Atomic int a; unsigned _BitInt(4) b; } not_in_scalars;
struct { struct target *p; } not_behind_a_pointer;
struct unfinished; extern struct unfinished not_in_an_incomplete_type;
int not_in_an_integer[2];
)",
                                               {"-std=gnu11"});
  ASSERT_NE(unit, nullptr);
  int variables = 0;
  for (const clang::Decl *decl :
       unit->getASTContext().getTranslationUnitDecl()->decls()) {
    if (const auto *var = llvm::dyn_cast<clang::VarDecl>(decl)) {
      ++variables;
      EXPECT_EQ(MayHold(var->getType(), "target"),
                var->getName().starts_with("held"))
          << var->getName().str();
    }
  }
  EXPECT_EQ(variables, 9);
}

// A pointer to a record, or to one that holds it, is found in what a type
// holds by value, past other pointers and the arrays between them; one in a
// record a pointer leads to is not, nor is the record itself.
TEST(KindsTest, ATypeMayPointToWhatItsPointersLeadTo) {
  std::unique_ptr<clang::ASTUnit> unit = Parse(R"(
struct target { int n; };
struct holder { struct target t; };
struct target *points_itself;
struct { int n; struct holder *h[2]; } points_in_a_record;
union { int n; struct target *(*t)[2]; } points_past_an_array;
struct target ***points_past_pointers;
struct target not_by_value;
struct { struct { struct target *t; } *p; } not_in_a_record_pointed_to;
struct { void *p; int *n; void (*f)(void); } not_to_other_types;
)",
                                               {"-std=gnu11"});
  ASSERT_NE(unit, nullptr);
  int variables = 0;
  for (const clang::Decl *decl :
       unit->getASTContext().getTranslationUnitDecl()->decls()) {
    if (const auto *var = llvm::dyn_cast<clang::VarDecl>(decl)) {
      ++variables;
      EXPECT_EQ(MayPointTo(var->getType(), "target"),
                var->getName().starts_with("points"))
          << var->getName().str();
    }
  }
  EXPECT_EQ(variables, 7);
}

}  // namespace
}  // namespace dcfs
