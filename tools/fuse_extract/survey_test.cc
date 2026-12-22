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
struct fuse_args {
  unsigned opcode; unsigned char in_numargs; unsigned char out_numargs;
  struct fuse_in_arg in_args[4];
};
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
