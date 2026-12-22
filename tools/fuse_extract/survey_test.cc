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

// A header's opcode changed by an increment or a decrement, or through a
// pointer to it, is a store whose value is not derived (the fourth reader's
// finding 2); a read of it under __extension__ is none. After an unnamed
// bit-field the opcode's initialiser is the semantic list's element before
// its field index (SemaInit.cpp, FillInEmptyInitializations skips
// isUnnamedBitField). A union named fuse_in_header, whose list holds only
// the member it sets, is a header whose opcode is not derived.
TEST(SurveyTest, EveryStoreToAHeadersOpcodeIsAHandBuiltRequest) {
  EXPECT_THAT(
      Surveyed({{.name = "fs/fuse/dev.c", .code = R"(
struct fuse_in_header { unsigned len; unsigned opcode; unsigned long long id; };
enum { FUSE_FORGET = 2 };
int copy_one(void *, unsigned);
int bumped(void) {
  struct fuse_in_header ih = {};
  ih.opcode++;
  return copy_one(&ih, sizeof(ih));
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
                  "k fs/fuse/dev.c:lowered not modelled: hand-built request | "
                  "opcode not derived: `--ih.opcode`",
                  "k fs/fuse/dev.c:through_pointer not modelled: hand-built "
                  "request | opcode not derived: `&ih.opcode`",
                  "k fs/fuse/padded.c:padded not modelled: hand-built request "
                  "| op=36",
                  "k fs/fuse/union.c:as_union not modelled: hand-built request "
                  "| opcode not derived: `{ .opcode = 36 }`"));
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
