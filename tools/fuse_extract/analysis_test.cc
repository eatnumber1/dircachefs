// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The analysis on small C sources made of the kernel's own patterns: each
// test names the pattern's origin and asserts the exact rows or the exact
// refusal. The obligations O1 to O6 are those of the design note; the test
// of each is named in the comment above it.
#include "tools/fuse_extract/analysis.h"

#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAre;

// fs/fuse/args.h and the pieces of fuse_i.h, dev.c and req.c the rows depend
// on, with the names and shapes the kernel has (v6.18).
constexpr char kPrelude[] = R"(
typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned char u8;
typedef unsigned long size_t;
#define bool _Bool
struct fuse_in_arg { unsigned size; const void *value; };
struct fuse_arg { unsigned size; void *value; };
struct fuse_args {
  u64 nodeid; u32 opcode; u32 uid; u32 gid; u32 pid;
  u8 in_numargs; u8 out_numargs; u8 ext_idx;
  bool force:1; bool noreply:1; bool nocreds:1; bool in_pages:1;
  bool out_pages:1; bool user_pages:1; bool out_argvar:1;
  bool page_zeroing:1; bool page_replace:1; bool may_block:1;
  bool is_ext:1; bool is_pinned:1; bool invalidate_vmap:1;
  bool abort_on_kill:1; bool zero_copy:1;
  struct fuse_in_arg in_args[4];
  struct fuse_arg out_args[2];
  void (*end)(struct fuse_args *args, int error);
  void *vmap_base;
};
struct fuse_conn { int minor; };
struct fuse_mount { struct fuse_conn *fc; int setxattr_ext; int flag; };
struct fuse_req { struct fuse_args *args; };
#define FUSE_ARGS(args) struct fuse_args args = {}
enum { FUSE_LOOKUP = 1, FUSE_GETATTR = 3, FUSE_SETATTR = 4, FUSE_UNLINK = 10,
       FUSE_SETXATTR = 21, FUSE_CREATE = 35, FUSE_COPY_FILE_RANGE = 47,
       FUSE_COPY_FILE_RANGE_64 = 48 };
#define FUSE_COMPAT_SETXATTR_IN_SIZE 8
struct fuse_zero_header {};
static inline void fuse_set_zero_arg0(struct fuse_args *args) {
  args->in_args[0].size = sizeof(struct fuse_zero_header);
  args->in_args[0].value = 0;
}
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) {
    switch (args->opcode) {
      case FUSE_GETATTR:
      case FUSE_SETATTR: args->out_args[0].size = 56; break;
    }
  }
  if (fc->minor < 12) {
    switch (args->opcode) {
      case FUSE_CREATE: args->in_args[0].size = 16; break;
    }
  }
}
static void fuse_args_to_req(struct fuse_req *req, struct fuse_args *args) {
  req->args = args;
}
long __fuse_simple_request(struct fuse_mount *fm, struct fuse_args *args) {
  struct fuse_req req;
  fuse_adjust_compat(fm->fc, args);
  fuse_args_to_req(&req, args);
  return 0;
}
static inline long fuse_simple_request(struct fuse_mount *fm,
                                       struct fuse_args *args) {
  return __fuse_simple_request(fm, args);
}
void *memset(void *, int, unsigned long);
unsigned long strlen(const char *);
void unknown_fill(struct fuse_args *args);
struct fuse_getattr_in { u64 a; u64 b; };
struct fuse_attr_out { char b[104]; };
)";

constexpr char kDefaultFlags[] =
    "flags=in_pages:0,out_pages:0,out_argvar:0,is_ext:0,ext_idx:0,noreply:0,"
    "page_zeroing:0,page_replace:0";

std::string Derived(std::string_view site, std::string_view via,
                    std::string_view op, std::string_view in,
                    std::string_view out, std::string_view guard = "-",
                    std::string_view flags = kDefaultFlags,
                    std::string_view compat = "none") {
  return absl::StrCat("k fs/fuse/fixture.c:", site, " derived | via=", via,
                      " | op=", op, " | in=", in, " | out=", out, " | ", flags,
                      " | compat=", compat, " | guard=", guard);
}

std::string Refused(std::string_view site, std::string_view why,
                    std::string_view op = "") {
  return absl::StrCat("k fs/fuse/fixture.c:", site, " not derived: ", why,
                      op.empty() ? "" : absl::StrCat(" | op=", op));
}

// The rows of `code` after the prelude, those of the functions named.
std::vector<std::string> RowsOf(std::string_view code,
                                std::string_view function_prefix,
                                SliceOptions options = {{"fuse_set_zero_arg0"},
                                                        {}}) {
  absl::StatusOr<std::vector<std::string>> all =
      RowsOfSource(absl::StrCat(kPrelude, code), options);
  EXPECT_THAT(all, IsOk());
  std::vector<std::string> rows;
  if (!all.ok()) {
    return rows;
  }
  for (const std::string &row : *all) {
    if (absl::StartsWith(
            row, absl::StrCat("k fs/fuse/fixture.c:", function_prefix))) {
      rows.push_back(row);
    }
  }
  return rows;
}

// A local FUSE_ARGS with direct stores, as dir.c's fuse_do_getattr.
TEST(AnalysisTest, ASimpleSiteGivesItsRequestAndItsReply) {
  EXPECT_THAT(RowsOf(R"(
long getattr(struct fuse_mount *fm) {
  FUSE_ARGS(args);
  struct fuse_getattr_in inarg;
  struct fuse_attr_out outarg;
  args.opcode = FUSE_GETATTR;
  args.in_numargs = 1;
  args.in_args[0].size = sizeof(inarg);
  args.in_args[0].value = &inarg;
  args.out_numargs = 1;
  args.out_args[0].size = sizeof(outarg);
  args.out_args[0].value = &outarg;
  return fuse_simple_request(fm, &args);
})",
                     "getattr#"),
              UnorderedElementsAre(Derived(
                  "getattr#1", "fuse_simple_request", "3[FUSE_GETATTR]",
                  "16[sizeof(inarg)]", "104[sizeof(outarg)]", "-",
                  kDefaultFlags, "adjusted")));
}

// xattr.c's fuse_setxattr: a size by a guard, a name, a size from a
// parameter that the function never changes.
TEST(AnalysisTest, ATernarySizeGivesOneShapePerGuard) {
  const std::string tail = ";cstr[name];eq[size]";
  EXPECT_THAT(
      RowsOf(R"(
long setxattr(struct fuse_mount *fm, const char *name, unsigned size) {
  FUSE_ARGS(args);
  struct fuse_getattr_in inarg;
  args.opcode = FUSE_SETXATTR;
  args.in_numargs = 3;
  args.in_args[0].size = fm->setxattr_ext ?
      sizeof(inarg) : FUSE_COMPAT_SETXATTR_IN_SIZE;
  args.in_args[1].size = strlen(name) + 1;
  args.in_args[2].size = size;
  return fuse_simple_request(fm, &args);
})",
             "setxattr#"),
      UnorderedElementsAre(
          Derived("setxattr#1", "fuse_simple_request", "21[FUSE_SETXATTR]",
                  absl::StrCat("16[sizeof(inarg)]", tail), "-",
                  "fm->setxattr_ext"),
          Derived("setxattr#1", "fuse_simple_request", "21[FUSE_SETXATTR]",
                  absl::StrCat("8[FUSE_COMPAT_SETXATTR_IN_SIZE]", tail), "-",
                  "!(fm->setxattr_ext)")));
}

// A branch is a guard on the shapes it makes, and a path no execution takes
// is a path all the same (O4: every CFG path).
TEST(AnalysisTest, ABranchAndAnImpossiblePathAreBothShapes) {
  EXPECT_THAT(RowsOf(R"(
long branch(struct fuse_mount *fm) {
  FUSE_ARGS(args);
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = 4;
  if (fm->flag)
    args.in_numargs = 2;
  if (0)
    args.in_numargs = 3;
  return fuse_simple_request(fm, &args);
})",
                     "branch#"),
              UnorderedElementsAre(
                  Derived("branch#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                          "4", "-", "!(0) && !(fm->flag)"),
                  Derived("branch#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                          "4;0[{}]", "-", "!(0) && fm->flag"),
                  Derived("branch#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                          "4;0[{}];0[{}]", "-", "0")));
}

}  // namespace
}  // namespace dcfs
