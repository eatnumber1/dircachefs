// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The consumers of a request's arguments and the compat stage's tests of the
// protocol minor, on small C sources made of the kernel's own patterns.
#include "tools/fuse_extract/survey.h"

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;

constexpr char kPrelude[] = R"(
struct fuse_in_arg { unsigned size; const void *value; };
struct fuse_arg { unsigned size; void *value; };
struct fuse_args {
  unsigned opcode; unsigned char in_numargs; unsigned char out_numargs;
  struct fuse_in_arg in_args[4]; struct fuse_arg out_args[2];
};
void *memset(void *, int, unsigned long);
void *memcpy(void *, const void *, unsigned long);
struct fuse_conn { unsigned minor; };
struct fuse_req { struct fuse_args *args; };
)";

// What the units of `files` (each after the prelude) give `survey`.
template <typename Survey>
std::vector<std::string> Surveyed(const std::vector<SourceFile> &files,
                                  Survey survey) {
  std::vector<std::unique_ptr<clang::ASTUnit>> units;
  std::vector<clang::ASTContext *> contexts;
  for (const SourceFile &file : files) {
    absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit =
        ParseUnit(absl::StrCat(kPrelude, file.code), {"-std=gnu11"}, file.name);
    if (!unit.ok()) {
      ADD_FAILURE() << unit.status();
      return {};
    }
    contexts.push_back(&(*unit)->getASTContext());
    units.push_back(*std::move(unit));
  }
  return survey(contexts);
}

std::vector<std::string> Consumers(std::string_view code) {
  return Surveyed({{.name = "fs/fuse/dev.c", .code = std::string(code)}},
                  [](const std::vector<clang::ASTContext *> &units) {
                    return ConsumerRows("k", units, "",
                                        {{"fuse_dev_do_read", "wire:dev"}});
                  });
}

std::vector<std::string> Compat(std::string_view code) {
  return Surveyed({{.name = "fs/fuse/dev.c", .code = std::string(code)}},
                  [](const std::vector<clang::ASTContext *> &units) {
                    return CompatRows("k", units, "", "fuse_adjust_compat");
                  });
}

// dev.c's fuse_dev_do_read and virtio_fs.c's copy: reads of the request's
// argument counts and arrays. A function that only fills them is not one.
TEST(SurveyTest, AFunctionThatReadsInArgsIsAConsumerAndOneThatFillsIsNot) {
  EXPECT_THAT(Consumers(R"(
long copy(void *, int, struct fuse_in_arg *);
long fuse_dev_do_read(struct fuse_req *req) {
  struct fuse_args *args = req->args;
  return copy(0, args->in_numargs, (struct fuse_in_arg *)args->in_args);
}
unsigned virtio_copy(struct fuse_args *args) {
  return args->in_args[args->in_numargs - 1].size;
}
void fill(struct fuse_args *args) {
  args->in_numargs = 1;
  args->in_args[0].size = 4;
  args->in_numargs++;
  args->in_args[0].size += 2;
}
)"),
              ElementsAre("k fs/fuse/dev.c:fuse_dev_do_read consumer modelled: "
                          "wire:dev",
                          "k fs/fuse/dev.c:virtio_copy consumer not modelled"));
}

// dev.c's fuse_adjust_compat: the minors below which a request is rewritten.
TEST(SurveyTest, TheCompatStageGivesTheMinorsItTests) {
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) args->opcode = 1;
  if (fc->minor < 12) args->opcode = 2;
  if (fc->minor < 4) args->opcode = 3;
}
)"),
              ElementsAre("k fs/fuse/dev.c:fuse_adjust_compat compat minor < "
                          "4;9;12"));
}

// v6.12's fuse_adjust_compat guards one store by `minor < 4 && opcode ==
// FUSE_STATFS`: a conjunction with a `minor < N` side is such a test.
TEST(SurveyTest, AConjunctionWithAMinorTestGuardsItsStores) {
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 4 && args->opcode == 17)
    args->in_args[0].size = 48;
  if (fc->minor < 9) {
    switch (args->opcode) {
      case 1: args->in_args[0].size = 56; break;
    }
  }
}
)"),
              ElementsAre("k fs/fuse/dev.c:fuse_adjust_compat compat minor < "
                          "4;9"));
}

// The row says the stage rewrites only below the minors it lists, which
// holds only if every store it makes to a request's fields is inside a
// `minor < N` branch: a store outside one, a call handed the object outside
// one, or a store a goto or a case label may reach past the test, makes
// the stage unconditional (the cross-check then compares no adjusted row).
TEST(SurveyTest, AStoreOutsideAMinorTestIsUnconditional) {
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) args->opcode = 1;
  args->in_numargs = 2;
}
)"),
              ElementsAre("k fs/fuse/dev.c:fuse_adjust_compat compat "
                          "unconditional: `args->in_numargs = 2` is not inside "
                          "a `minor < N` branch"));
  EXPECT_THAT(Compat(R"(
void helper(struct fuse_args *args);
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) args->opcode = 1;
  helper(args);
}
)"),
              ElementsAre("k fs/fuse/dev.c:fuse_adjust_compat compat "
                          "unconditional: `helper(args)` is not inside a "
                          "`minor < N` branch"));
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) args->opcode = 1;
  if (args->in_numargs) goto in;
  if (fc->minor < 12) {
in:
    args->opcode = 2;
  }
}
)"),
              ElementsAre("k fs/fuse/dev.c:fuse_adjust_compat compat "
                          "unconditional: `args->opcode = 2` is not inside a "
                          "`minor < N` branch"));
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  switch (args->opcode) {
    case 1:
      if (fc->minor < 9) {
    case 2:
        args->in_numargs = 1;
      }
  }
}
)"),
              ElementsAre("k fs/fuse/dev.c:fuse_adjust_compat compat "
                          "unconditional: `args->in_numargs = 1` is not inside "
                          "a `minor < N` branch"));
}

// A store need not name a field: the object cleared through a conversion
// to `void *`, an array of it copied into through its decay, the whole
// object assigned, and an element stored through a pointer the array
// decayed into (the fourth reader's finding 1). Any use of a struct
// fuse_args, or of a pointer to one, other than a load for a read is a
// store; one in an else branch, or in the guard's own condition, is not
// guarded by it.
TEST(SurveyTest, AStoreThatNamesNoFieldIsAStoreToo) {
  auto unconditional = [](std::string_view store) {
    return ElementsAre(absl::StrCat(
        "k fs/fuse/dev.c:fuse_adjust_compat compat unconditional: `", store,
        "` is not inside a `minor < N` branch"));
  };
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  memset(args, 0, sizeof(*args));
  if (fc->minor < 4) args->out_args[0].size = 1;
}
)"),
              unconditional("memset(args, 0, sizeof(*args))"));
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) args->opcode = 1;
  memcpy(args->out_args, fc, 4);
}
)"),
              unconditional("memcpy(args->out_args, fc, 4)"));
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) args->opcode = 1;
  *args = (struct fuse_args){0};
}
)"),
              unconditional("*args = (struct fuse_args){0}"));
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) args->opcode = 1;
  struct fuse_arg *a = args->out_args;
  a[0].size = 1;
}
)"),
              unconditional("args->out_args"));
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 4) args->opcode = 1;
  else args->opcode = 2;
}
)"),
              unconditional("args->opcode = 2"));
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 4 && (args->opcode = 1)) args->in_numargs = 1;
}
)"),
              unconditional("args->opcode = 1"));
}

// A call given the object may store to it whatever it returns, a pointer to
// a struct fuse_args included, and so may a pointer kept by an assignment
// whose value is then read through. A field read through a dereference, a
// subscript, parentheses or pointer arithmetic is only a read (StoreFrom).
TEST(SurveyTest, AUseThatYieldsAPointerToTheObjectIsNoRead) {
  auto stage = [](std::string_view read) {
    return absl::StrCat(R"(
static struct fuse_args *fix(struct fuse_args *a) {
  a->out_args[0].size = 1;
  return a;
}
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args,
                               struct fuse_args *p) {
  unsigned x = )",
                        read, R"(;
  if (fc->minor < 9) args->opcode = x;
}
)");
  };
  auto unconditional = [](std::string_view store) {
    return ElementsAre(absl::StrCat(
        "k fs/fuse/dev.c:fuse_adjust_compat compat unconditional: `", store,
        "` is not inside a `minor < N` branch"));
  };
  EXPECT_THAT(Compat(stage("fix(args)->opcode")), unconditional("fix(args)"));
  EXPECT_THAT(Compat(stage("(p = args)->opcode")), unconditional("p = args"));
  EXPECT_THAT(Compat(stage("(&*args)->opcode")), unconditional("&*args"));
  for (std::string_view read : {"(*args).opcode", "args[0].opcode",
                                "(args)->opcode", "(args + 0)->opcode"}) {
    EXPECT_THAT(
        Compat(stage(read)),
        ElementsAre("k fs/fuse/dev.c:fuse_adjust_compat compat minor < 9"))
        << read;
  }
}

// dev.c's fuse_read_interrupt (v6.12: `ih.opcode = FUSE_INTERRUPT`),
// fuse_read_single_forget (`struct fuse_in_header ih = { .opcode = ... }`)
// and virtio_fs.c's compound literal: each stores a request header's opcode
// itself, outside struct fuse_args, so its request is in no row of the
// engine. A header filled from a struct fuse_args's opcode is the funnel's
// (fuse_args_to_req), and a read of the field is no store.
TEST(SurveyTest, AFunctionThatBuildsARequestHeaderIsAHandBuiltRequest) {
  EXPECT_THAT(
      Surveyed({{.name = "fs/fuse/dev.c", .code = R"(
struct fuse_in_header { unsigned len; unsigned opcode; unsigned long long id; };
enum { FUSE_FORGET = 2, FUSE_INTERRUPT = 36, FUSE_BATCH_FORGET = 42 };
struct holder { struct fuse_in_header ih; };
struct request { struct fuse_in_header h; };
int copy_one(void *, unsigned);
int read_interrupt(void) {
  struct fuse_in_header ih;
  ih.opcode = FUSE_INTERRUPT;
  return copy_one(&ih, sizeof(ih));
}
int read_forget(void) {
  struct fuse_in_header ih = { .len = 48, .opcode = FUSE_FORGET };
  return copy_one(&ih, sizeof(ih));
}
int read_batch(void) {
  struct holder h = { 48, FUSE_BATCH_FORGET };
  return copy_one(&h, sizeof(h));
}
void literal(struct fuse_in_header *p) {
  *p = (struct fuse_in_header){ .opcode = 2 };
}
void other(struct fuse_in_header *p, unsigned op) { p->opcode = op; }
void to_req(struct request *r, struct fuse_args *args) {
  r->h.opcode = args->opcode;
}
int peek(const struct fuse_in_header *p) { return p->opcode == 2; }
)"}},
               [](const std::vector<clang::ASTContext *> &units) {
                 return HandBuiltRows("k", units, "");
               }),
      ElementsAre("k fs/fuse/dev.c:literal not modelled: hand-built request | "
                  "op=2",
                  "k fs/fuse/dev.c:other not modelled: hand-built request | "
                  "opcode not derived: `op`",
                  "k fs/fuse/dev.c:read_batch not modelled: hand-built "
                  "request | op=42[FUSE_BATCH_FORGET]",
                  "k fs/fuse/dev.c:read_forget not modelled: hand-built "
                  "request | op=2[FUSE_FORGET]",
                  "k fs/fuse/dev.c:read_interrupt not modelled: hand-built "
                  "request | op=36[FUSE_INTERRUPT]"));
}

// A header's opcode changed by ++, --, `|=` or through a pointer to it, or
// copied from another header's field, is not derived (the fourth reader's
// finding 2), and so is a union named fuse_in_header's (its list holds
// only the member it sets); a read under __extension__, another field's
// address, a struct fuse_args's opcode, a declaration that names nothing
// and a for loop with no clauses in an initialiser give no row. After an
// unnamed bit-field the opcode's initialiser is the list's element before
// its field index (SemaInit.cpp, FillInEmptyInitializations).
TEST(SurveyTest, EveryStoreToAHeadersOpcodeIsAHandBuiltRequest) {
  EXPECT_THAT(
      Surveyed({{.name = "fs/fuse/dev.c", .code = R"(
_Static_assert(1, "a declaration that names nothing");
struct fuse_in_header { unsigned len; unsigned opcode; unsigned long long id; };
enum { FUSE_FORGET = 2 };
int copy_one(void *, unsigned);
int bumped(void) {
  struct fuse_in_header ih = {};
  unsigned *len = &ih.len;
  (void)len;
  ih.opcode++;
  return copy_one(&ih, sizeof(ih));
}
void set_args(struct fuse_args *a) { a->opcode = 3; }
int copied(const struct fuse_in_header *other) {
  struct fuse_in_header ih;
  ih.opcode = other->opcode;
  return copy_one(&ih, sizeof(ih));
}
int from_len(const struct fuse_in_header *other) {
  struct fuse_in_header ih;
  ih.opcode = other->len;
  return copy_one(&ih, sizeof(ih));
}
int ored(void) {
  struct fuse_in_header ih = {};
  ih.opcode |= 1;
  return copy_one(&ih, sizeof(ih));
}
int looped(void) {
  int v[1] = { ({ for (;;) break; 0; }) };
  return v[0];
}
int lowered(void) {
  struct fuse_in_header ih = {};
  --ih.opcode;
  return copy_one(&ih, sizeof(ih));
}
int through_pointer(void) {
  struct fuse_in_header ih;
  unsigned *op = &ih.opcode;
  *op = FUSE_FORGET;
  return copy_one(&ih, sizeof(ih));
}
int extension(const struct fuse_in_header *ih) {
  return __extension__ ih->opcode;
}
)"},
                {.name = "fs/fuse/padded.c", .code = R"(
struct fuse_in_header { unsigned len; int : 4; unsigned opcode; };
int copy_one(void *, unsigned);
int padded(void) {
  struct fuse_in_header ih = { 48, 36 };
  return copy_one(&ih, sizeof(ih));
}
)"},
                {.name = "fs/fuse/union.c", .code = R"(
union fuse_in_header { unsigned len; unsigned opcode; };
int copy_one(void *, unsigned);
int as_union(void) {
  union fuse_in_header ih = { .opcode = 36 };
  return copy_one(&ih, sizeof(ih));
}
)"}},
               [](const std::vector<clang::ASTContext *> &units) {
                 return HandBuiltRows("k", units, "");
               }),
      ElementsAre("k fs/fuse/dev.c:bumped not modelled: hand-built request | "
                  "opcode not derived: `ih.opcode++`",
                  "k fs/fuse/dev.c:copied not modelled: hand-built request | "
                  "opcode not derived: `other->opcode`",
                  "k fs/fuse/dev.c:from_len not modelled: hand-built request "
                  "| opcode not derived: `other->len`",
                  "k fs/fuse/dev.c:lowered not modelled: hand-built request | "
                  "opcode not derived: `--ih.opcode`",
                  "k fs/fuse/dev.c:ored not modelled: hand-built request | "
                  "opcode not derived: `ih.opcode |= 1`",
                  "k fs/fuse/dev.c:through_pointer not modelled: hand-built "
                  "request | opcode not derived: `&ih.opcode`",
                  "k fs/fuse/padded.c:padded not modelled: hand-built request "
                  "| op=36",
                  "k fs/fuse/union.c:as_union not modelled: hand-built request "
                  "| opcode not derived: `{ .opcode = 36 }`"));
}

// Every use of a header's opcode that is not a plain read is a hand-built
// request: an asm output, a typeof, an array of it decayed. A store through
// parentheses,
// __extension__ or __builtin_choose_expr gives the opcode it stores, and a
// load, or an operand of sizeof, gives no row.
TEST(SurveyTest, AUseOfAHeadersOpcodeThatIsNoReadIsAHandBuiltRequest) {
  EXPECT_THAT(
      Surveyed({{.name = "fs/fuse/dev.c", .code = R"(
struct fuse_in_header { unsigned len; unsigned opcode; unsigned long long id; };
void assembled(struct fuse_in_header *ih) { asm("" : "=m"(ih->opcode)); }
void chosen(struct fuse_in_header *ih) {
  __builtin_choose_expr(1, ih->opcode, 0) = 2;
}
void extension(struct fuse_in_header *ih) { __extension__ ih->opcode = 2; }
void parenthesised(struct fuse_in_header *ih) { (ih->opcode) = 36; }
unsigned long read(const struct fuse_in_header *ih) {
  return sizeof(ih->opcode) + (ih->opcode);
}
void typed(struct fuse_in_header *ih) { typeof(ih->opcode) op = 1; (void)op; }
)"},
                {.name = "fs/fuse/array.c", .code = R"(
struct fuse_in_header { unsigned opcode[1]; };
void decayed(struct fuse_in_header *ih) { ih->opcode[0] = 2; }
)"}},
               [](const std::vector<clang::ASTContext *> &units) {
                 return HandBuiltRows("k", units, "");
               }),
      ElementsAre("k fs/fuse/array.c:decayed not modelled: hand-built request "
                  "| opcode not derived: `ih->opcode`",
                  "k fs/fuse/dev.c:assembled not modelled: hand-built request "
                  "| opcode not derived: `asm(\"\" : \"=m\"(ih->opcode))`",
                  "k fs/fuse/dev.c:chosen not modelled: hand-built request | "
                  "op=2",
                  "k fs/fuse/dev.c:extension not modelled: hand-built request "
                  "| op=2",
                  "k fs/fuse/dev.c:parenthesised not modelled: hand-built "
                  "request | op=36",
                  "k fs/fuse/dev.c:typed not modelled: hand-built request | "
                  "opcode not derived: `ih->opcode`"));
}

// Assembly given a whole header, a record that holds one, or the address of
// either, may store its opcode; given another field of it, it may not.
TEST(SurveyTest, AssemblyGivenAHeaderIsAHandBuiltRequest) {
  EXPECT_THAT(
      Surveyed({{.name = "fs/fuse/dev.c", .code = R"(
struct fuse_in_header { unsigned len; unsigned opcode; unsigned long long id; };
struct holder { int n; struct fuse_in_header ih[1]; };
void address(struct fuse_in_header *ih) { asm("" : : "r"(ih) : "memory"); }
void held(struct holder *h) { asm("" : "=m"(*h)); }
void length(struct fuse_in_header *ih) { asm("" : "=m"(ih->len)); }
void whole(struct fuse_in_header *ih) { asm("" : "=m"(*ih)); }
)"}},
               [](const std::vector<clang::ASTContext *> &units) {
                 return HandBuiltRows("k", units, "");
               }),
      ElementsAre("k fs/fuse/dev.c:address not modelled: hand-built request | "
                  "opcode not derived: `asm(\"\" : : \"r\"(ih) : \"memory\")`",
                  "k fs/fuse/dev.c:held not modelled: hand-built request | "
                  "opcode not derived: `asm(\"\" : \"=m\"(*h))`",
                  "k fs/fuse/dev.c:whole not modelled: hand-built request | "
                  "opcode not derived: `asm(\"\" : \"=m\"(*ih))`"));
}

// A stage with a kind of C the analysis does not list may rewrite a request
// where no walk of it says.
TEST(SurveyTest, ACompatStageOfAnUnlistedKindIsNotDerived) {
  EXPECT_THAT(
      Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) args->opcode = 1;
  _Complex double z = 0;
}
)"),
      ElementsAre("k fs/fuse/dev.c:fuse_adjust_compat compat not derived: `z` "
                  "is of a kind the analysis does not list: type Complex"));
}

// The root given is stripped from each file name with the `/` after it; a
// name it does not begin is printed whole (extract_main's --root).
TEST(SurveyTest, TheRootIsStrippedFromTheFileNames) {
  auto consumers = [](std::string_view root) {
    return Surveyed({{.name = "fs/fuse/dev.c", .code = R"(
unsigned copy(struct fuse_args *args) { return args->in_numargs; }
)"}},
                    [&](const std::vector<clang::ASTContext *> &units) {
                      return ConsumerRows("k", units, root, {});
                    });
  };
  EXPECT_THAT(consumers("fs"),
              ElementsAre("k fuse/dev.c:copy consumer not modelled"));
  EXPECT_THAT(consumers("elsewhere"),
              ElementsAre("k fs/fuse/dev.c:copy consumer not modelled"));
}

// A use of in_args or in_numargs that is not a store's target reads it: in
// a typeof, kept in a designated initialiser (two parents), an address
// computed from the array, the array's address stored elsewhere, and the
// array decayed to a pointer to const kept in a variable. A field of that
// name in another struct is no request's, and a store through
// parentheses is a store (IsStoreTarget).
TEST(SurveyTest, EveryUseOfTheArgumentsButAStoreIsARead) {
  EXPECT_THAT(Consumers(R"(
struct other { int in_numargs; };
int other_field(struct other *o) { return o->in_numargs; }
void sized(struct fuse_args *args) {
  typeof(args->in_numargs) n = 0;
  (void)n;
}
struct holder { struct fuse_in_arg *p; };
void held(struct fuse_args *args) {
  struct holder h = { .p = args->in_args };
  (void)h;
}
struct fuse_in_arg *next(struct fuse_args *args) { return args->in_args + 1; }
void kept(struct fuse_args *args, struct fuse_in_arg **p) {
  *p = args->in_args;
}
void parenthesised(struct fuse_args *args) { (args->in_args)[0].size = 4; }
const struct fuse_in_arg *constant(struct fuse_args *args) {
  const struct fuse_in_arg *c = args->in_args;
  return c;
}
)"),
              ElementsAre("k fs/fuse/dev.c:constant consumer not modelled",
                          "k fs/fuse/dev.c:held consumer not modelled",
                          "k fs/fuse/dev.c:kept consumer not modelled",
                          "k fs/fuse/dev.c:next consumer not modelled",
                          "k fs/fuse/dev.c:sized consumer not modelled"));
}

// Other stores and guards of a compat stage: the array decayed to a
// pointer to const kept, the pointer as a loop's condition and in a
// designated initialiser (as itself and converted to `void *`), the
// conditions that are no minor test (a field, another field compared, a
// field tested for equality, a parameter), a bound that is no constant,
// and a stage that tests no minor at all.
TEST(SurveyTest, CompatStoresAndGuardsOfOtherForms) {
  auto unconditional = [](std::string_view store) {
    return ElementsAre(absl::StrCat(
        "k fs/fuse/dev.c:fuse_adjust_compat compat unconditional: `", store,
        "` is not inside a `minor < N` branch"));
  };
  auto stage = [](std::string_view params, std::string_view body) {
    return absl::StrCat(
        "struct aholder { struct fuse_args *p; };\n"
        "struct vholder { void *p; };\n"
        "static void fuse_adjust_compat(struct fuse_conn *fc, "
        "struct fuse_args *args",
        params, ") {\n", body, "\n}\n");
  };
  std::string guarded = "  if (fc->minor < 9) args->opcode = 1;\n";
  EXPECT_THAT(Compat(stage("", absl::StrCat(guarded,
                                            "  const struct fuse_arg *c = "
                                            "args->out_args;\n  (void)c;"))),
              unconditional("args->out_args"));
  EXPECT_THAT(Compat(stage("", absl::StrCat(guarded, "  while (args) break;"))),
              unconditional("while (args) break"));
  EXPECT_THAT(Compat(stage("", absl::StrCat(guarded,
                                            "  struct aholder h = { .p = args "
                                            "};\n  (void)h;"))),
              unconditional("args"));
  EXPECT_THAT(Compat(stage("", absl::StrCat(guarded,
                                            "  struct vholder h = { .p = args "
                                            "};\n  (void)h;"))),
              unconditional("args"));
  for (std::string_view cond : {"args->in_numargs", "args->in_numargs < 2",
                                "args->in_numargs == 2", "v == 3"}) {
    EXPECT_THAT(
        Compat(stage(", unsigned v", absl::StrCat(guarded, "  if (", cond,
                                                  ") args->opcode = 2;"))),
        unconditional("args->opcode = 2"))
        << cond;
  }
  std::string not_derived =
      "k fs/fuse/dev.c:fuse_adjust_compat compat not derived: minor is used "
      "other than as `minor < N`";
  EXPECT_THAT(
      Compat(stage(", unsigned v", "  if (fc->minor < v) args->opcode = 1;")),
      ElementsAre(not_derived));
  EXPECT_THAT(Compat(stage("", "  args->opcode = 1;")),
              ElementsAre(not_derived));
}

TEST(SurveyTest, AnyOtherUseOfTheMinorIsNotDerived) {
  EXPECT_THAT(Compat(R"(
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor == 9) args->opcode = 1;
}
)"),
              ElementsAre("k fs/fuse/dev.c:fuse_adjust_compat compat not "
                          "derived: minor is used other than as `minor < N`"));
}

TEST(SurveyTest, ACompatStageThatIsMissingIsNotDerived) {
  EXPECT_THAT(Compat("void other(void) {}"),
              ElementsAre("k compat not derived: fuse_adjust_compat has no "
                          "body in the units"));
}

}  // namespace
}  // namespace dcfs
