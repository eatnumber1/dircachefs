// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The analysis on small C sources made of the kernel's own patterns: each
// test names the pattern's origin and asserts the exact rows or the exact
// refusal. The obligations O1 to O8 are those of the design note; the test
// of each is named in the comment above it.
#include "tools/fuse_extract/analysis.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::UnorderedElementsAre;
using ::testing::UnorderedElementsAreArray;

// fs/fuse/args.h and the pieces of fuse_i.h, dev.c and req.c the rows depend
// on, with the names and shapes the kernel has (v7.3-rc7), without macros:
// a fixture's local is FUSE_ARGS's expansion, `struct fuse_args args = {}`.
constexpr char kPrelude[] = R"(
typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned char u8;
typedef unsigned long size_t;
typedef _Bool bool;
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
enum { FUSE_LOOKUP = 1, FUSE_GETATTR = 3, FUSE_SETATTR = 4, FUSE_UNLINK = 10,
       FUSE_OPEN = 14, FUSE_SETXATTR = 21, FUSE_OPENDIR = 27, FUSE_CREATE = 35,
       FUSE_IOCTL = 39, FUSE_COPY_FILE_RANGE = 47,
       FUSE_COPY_FILE_RANGE_64 = 48 };
enum { FUSE_COMPAT_SETXATTR_IN_SIZE = 8 };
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
                    std::string_view compat = "adjusted") {
  return absl::StrCat("k fs/fuse/fixture.c:", site, " derived | via=", via,
                      " | op=", op, " | in=", in, " | out=", out, " | ", flags,
                      " | compat=", compat, " | guard=", guard);
}

std::string Refused(std::string_view site, std::string_view why,
                    std::string_view op = "") {
  return absl::StrCat("k fs/fuse/fixture.c:", site, " not derived: ", why,
                      op.empty() ? "" : absl::StrCat(" | op=", op));
}

// The kernel's one post-funnel stage (fs/fuse/dev.c).
SliceOptions KernelStages() { return {.stages = {"fuse_adjust_compat"}}; }

// The rows of the files, each after the prelude.
std::vector<std::string> RowsOfFiles(std::vector<SourceFile> files) {
  for (SourceFile &file : files) {
    file.code = absl::StrCat(kPrelude, file.code);
  }
  absl::StatusOr<std::vector<std::string>> rows =
      RowsOfSources(files, KernelStages());
  EXPECT_THAT(rows, IsOk());
  return rows.ok() ? *rows : std::vector<std::string>();
}

// The rows of `code` after the prelude, which has no row of its own: it has
// no local struct fuse_args and sends nothing from a non-parameter.
std::vector<std::string> RowsOf(std::string_view code) {
  return RowsOfFiles(
      {{.name = "fs/fuse/fixture.c", .code = std::string(code)}});
}

// A local struct fuse_args with direct stores, as dir.c's fuse_do_getattr.
TEST(AnalysisTest, ASimpleSiteGivesItsRequestAndItsReply) {
  EXPECT_THAT(RowsOf(R"(
long getattr(struct fuse_mount *fm) {
  struct fuse_args args = {};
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
})"),
              UnorderedElementsAre(
                  Derived("getattr#1", "fuse_simple_request", "3[FUSE_GETATTR]",
                          "16[sizeof(inarg)]", "104[sizeof(outarg)]")));
}

// xattr.c's fuse_setxattr: a size by a guard, a name, a size from a
// parameter that the function never changes.
TEST(AnalysisTest, ATernarySizeGivesOneShapePerGuard) {
  std::string tail = ";cstr[name];eq[size]";
  EXPECT_THAT(
      RowsOf(R"(
long setxattr(struct fuse_mount *fm, const char *name, unsigned size) {
  struct fuse_args args = {};
  struct fuse_getattr_in inarg;
  args.opcode = FUSE_SETXATTR;
  args.in_numargs = 3;
  args.in_args[0].size = fm->setxattr_ext ?
      sizeof(inarg) : FUSE_COMPAT_SETXATTR_IN_SIZE;
  args.in_args[1].size = strlen(name) + 1;
  args.in_args[2].size = size;
  return fuse_simple_request(fm, &args);
})"),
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
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = 4;
  if (fm->flag)
    args.in_numargs = 2;
  if (0)
    args.in_numargs = 3;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(
                  Derived("branch#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                          "4", "-", "!(0) && !(fm->flag)"),
                  Derived("branch#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                          "4;0[{}]", "-", "!(0) && fm->flag"),
                  Derived("branch#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                          "4;0[{}];0[{}]", "-", "0")));
}

// The escape row of `function`'s object `args`, and the row of its first
// send after the escape, which the escape made Top.
std::vector<std::string> Escaped(std::string_view function,
                                 std::string_view why) {
  return {Refused(function, absl::StrCat("the object `args` escapes: ", why)),
          Refused(absl::StrCat(function, "#1"),
                  absl::StrCat("opcode: the object escapes: ", why))};
}

// dir.c's fuse_unlink: a helper in a header (fuse_i.h's fuse_set_zero_arg0)
// stores in_args[0]; its effect, computed by the same analysis, is applied
// at the call (O1: the helper is one of the object's writers).
TEST(AnalysisTest, AHelperThatStoresAFieldIsApplied) {
  EXPECT_THAT(RowsOf(R"(
long unlink(struct fuse_mount *fm, const char *name) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(name) + 1;
  args.in_args[1].value = name;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(Derived(
                  "unlink#1", "fuse_simple_request", "10[FUSE_UNLINK]",
                  "0[sizeof(struct fuse_zero_header)];cstr[name]", "-")));
}

// The object handed to a function with no body in the units given: nothing
// is known of it after, and the escape is a row of its own (O2, O6).
TEST(AnalysisTest, ACalleeWithNoBodyIsAnEscape) {
  EXPECT_THAT(RowsOf(R"(
long unknown(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  unknown_fill(&args);
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(
                  Escaped("unknown",
                          "`unknown_fill(&args)` passes it to unknown_fill: "
                          "unknown_fill has no body in the units given")));
}

// dev.c's fuse_copy_out_args: `lastarg->size -= diffsize` through a pointer
// to an element. The element's address is an escape of the object (O1).
TEST(AnalysisTest, AStoreThroughAPointerToAnElementIsAnEscape) {
  EXPECT_THAT(RowsOf(R"(
static void copy_out(struct fuse_args *args, unsigned diffsize) {
  struct fuse_arg *lastarg = &args->out_args[args->out_numargs - 1];
  lastarg->size -= diffsize;
}
long reply(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  args.out_args[0].size = 104;
  copy_out(&args, 8);
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(
                  Escaped("reply",
                          "`copy_out(&args, 8)` passes it to copy_out: "
                          "`&args->out_args[args->out_numargs - 1]` takes the "
                          "address of an element")));
}

// dir.c's get_create_ext: `args->in_args[args->ext_idx] = ext` copies a whole
// element at an index the analysis cannot evaluate, after an increment of a
// count the helper does not know (O1, O5).
TEST(AnalysisTest, AWholeElementCopyAndAnUnknownCountAreTop) {
  EXPECT_THAT(
      RowsOf(R"(
static int get_create_ext(struct fuse_args *args, struct fuse_in_arg ext) {
  if (ext.size) {
    args->is_ext = 1;
    args->ext_idx = args->in_numargs++;
    args->in_args[args->ext_idx] = ext;
  }
  return 0;
}
long create(struct fuse_mount *fm, struct fuse_in_arg ext) {
  struct fuse_args args = {};
  args.opcode = FUSE_CREATE;
  args.in_numargs = 2;
  args.in_args[0].size = 16;
  args.in_args[1].size = 4;
  get_create_ext(&args, ext);
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Derived("create#1", "fuse_simple_request", "35[FUSE_CREATE]", "16;4",
                  "-", "!(ext.size)"),
          Refused("create#1",
                  "in_numargs: `args->in_numargs++` changes a value that is "
                  "not a constant",
                  "35[FUSE_CREATE]")));
}

// file.c's __fuse_copy_file_range: a backward goto re-stores the opcode and
// the reply's size after the send, and the send runs again (O4: a fixpoint
// over the loop). The fields the fallback does not store again are Top
// after the first send (O7).
TEST(AnalysisTest, AGotoBackAfterASendIsAFixpoint) {
  EXPECT_THAT(
      RowsOf(R"(
long copy(struct fuse_mount *fm, int no64) {
  struct fuse_args args = {};
  long err;
  args.opcode = FUSE_COPY_FILE_RANGE_64;
  args.in_numargs = 1;
  args.in_args[0].size = 40;
  args.out_numargs = 1;
  args.out_args[0].size = 8;
  if (no64) {
fallback:
    args.opcode = FUSE_COPY_FILE_RANGE;
    args.out_args[0].size = 24;
  }
  err = fuse_simple_request(fm, &args);
  if (err == -38 && !no64)
    goto fallback;
  return err;
})"),
      UnorderedElementsAre(
          Derived("copy#1", "fuse_simple_request",
                  "48[FUSE_COPY_FILE_RANGE_64]", "40", "8", "!(no64)"),
          Derived("copy#1", "fuse_simple_request", "47[FUSE_COPY_FILE_RANGE]",
                  "40", "24", "no64"),
          Refused("copy#1",
                  "in_numargs: a send hands the object to the request, which "
                  "may change it",
                  "47[FUSE_COPY_FILE_RANGE]")));
}

// A store after a send and a second send: the second sees only what was
// stored after the first (O7).
TEST(AnalysisTest, ASecondSendSeesOnlyTheStoresAfterTheFirst) {
  EXPECT_THAT(
      RowsOf(R"(
long twice(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  fuse_simple_request(fm, &args);
  args.opcode = FUSE_GETATTR;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Derived("twice#1", "fuse_simple_request", "1[FUSE_LOOKUP]", "-", "-"),
          Refused("twice#2",
                  "in_numargs: a send hands the object to the request, which "
                  "may change it",
                  "3[FUSE_GETATTR]")));
}

constexpr char kSendIoctl[] = R"(
static long fuse_send_ioctl(struct fuse_mount *fm, struct fuse_args *args) {
  args->out_args[0].size = 32;
  return fuse_simple_request(fm, args);
}
)";

// ioctl.c's fuse_do_ioctl: a retry loop around the send with
// `in_numargs++` under a branch (counted for a constant count), and the
// send inside fuse_send_ioctl, which stores the reply's first size before
// it sends (the funnel's own stores are part of its summary, O3). On a
// retry the flags it does not store again are Top (O7).
TEST(AnalysisTest, ARetryLoopWithAnIncrementAndASendInACallee) {
  std::string flags =
      "flags=in_pages:0,out_pages:1,out_argvar:1,is_ext:0,ext_idx:0,"
      "noreply:0,page_zeroing:0,page_replace:0";
  std::string paged =
      "flags=in_pages:1,out_pages:1,out_argvar:1,is_ext:0,ext_idx:0,"
      "noreply:0,page_zeroing:0,page_replace:0";
  std::string again =
      "a send hands the object to the request, which may change it";
  EXPECT_THAT(RowsOf(absl::StrCat(kSendIoctl, R"(
long ioctl(struct fuse_mount *fm, unsigned in_size) {
  struct fuse_args args = {};
  long err;
retry:
  args.opcode = FUSE_IOCTL;
  args.in_numargs = 1;
  args.in_args[0].size = 32;
  if (in_size) {
    args.in_numargs++;
    args.in_args[1].size = in_size;
    args.in_pages = 1;
  }
  args.out_numargs = 2;
  args.out_args[1].size = 16;
  args.out_pages = 1;
  args.out_argvar = 1;
  err = fuse_send_ioctl(fm, &args);
  if (err == 1)
    goto retry;
  return err;
})")),
              UnorderedElementsAre(
                  Derived("ioctl#1", "fuse_send_ioctl", "39[FUSE_IOCTL]", "32",
                          "32;16", "!(in_size)", flags),
                  Derived("ioctl#1", "fuse_send_ioctl", "39[FUSE_IOCTL]",
                          "32;eq[in_size]", "32;16", "in_size", paged),
                  Refused("ioctl#1", absl::StrCat("in_pages: ", again),
                          "39[FUSE_IOCTL]"),
                  Refused("ioctl#1", absl::StrCat("is_ext: ", again),
                          "39[FUSE_IOCTL]")));
}

// ioctl.c's fuse_do_ioctl sends `&ap.args`, a member of a local struct, not
// a local struct fuse_args: a send of an object the analysis does not
// follow is a row that says so (O3, the funnel closure).
TEST(AnalysisTest, ASendOfAnObjectThatIsNotARootIsARow) {
  EXPECT_THAT(
      RowsOf(absl::StrCat(kSendIoctl, R"(
struct fuse_args_pages { struct fuse_args args; unsigned num_folios; };
long ioctl_pages(struct fuse_mount *fm) {
  struct fuse_args_pages ap = {};
  ap.args.opcode = FUSE_IOCTL;
  return fuse_send_ioctl(fm, &ap.args);
})")),
      UnorderedElementsAre(Refused(
          "ioctl_pages#1",
          "`fuse_send_ioctl(fm, &ap.args)` sends `&ap.args`, which is not a "
          "local struct fuse_args or a parameter")));
}

// A function that sends and whose address is taken: a call through the
// pointer is a send the analysis cannot see (O3).
TEST(AnalysisTest, ASenderWhoseAddressIsTakenIsARow) {
  EXPECT_THAT(RowsOf(R"(
long (*const sender)(struct fuse_mount *, struct fuse_args *) =
    __fuse_simple_request;
)"),
              UnorderedElementsAre(Refused(
                  "__fuse_simple_request",
                  "its address is taken, and it sends the object or its "
                  "effect is not derived: a send through the pointer is not "
                  "derived")));
}

// A request's `args` set from an object that is not a parameter or a local
// struct fuse_args (O3).
TEST(AnalysisTest, ARequestGivenAnotherObjectIsARow) {
  EXPECT_THAT(RowsOf(R"(
void resend(struct fuse_req *req, struct fuse_req *old) {
  req->args = old->args;
})"),
              UnorderedElementsAre(Refused(
                  "resend#1",
                  "`req->args = old->args` sends `old->args`, which is not a "
                  "local struct fuse_args or a parameter")));
}

// Two objects in one function, one in a nested scope with the same name:
// each is followed alone, and the sends are numbered in the function.
TEST(AnalysisTest, TwoRootsInOneFunctionAreNumberedInIt) {
  EXPECT_THAT(RowsOf(R"(
long tworoots(struct fuse_mount *fm) {
  struct fuse_args a = {};
  a.opcode = FUSE_LOOKUP;
  fuse_simple_request(fm, &a);
  {
    struct fuse_args a = {};
    a.opcode = FUSE_GETATTR;
    return fuse_simple_request(fm, &a);
  }
})"),
              UnorderedElementsAre(Derived("tworoots#1", "fuse_simple_request",
                                           "1[FUSE_LOOKUP]", "-", "-"),
                                   Derived("tworoots#2", "fuse_simple_request",
                                           "3[FUSE_GETATTR]", "-", "-")));
}

// An indirect call with the object is an escape; a statement expression is
// a value the analysis does not interpret (O5).
TEST(AnalysisTest, AnIndirectCallAndAStatementExpressionAreTop) {
  EXPECT_THAT(
      RowsOf(R"(
long constructs(struct fuse_mount *fm, void (*fill)(struct fuse_args *)) {
  struct fuse_args args = {};
  args.opcode = ({ FUSE_LOOKUP; });
  fill(&args);
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAreArray(Escaped(
          "constructs", "`fill(&args)` passes it to an indirect call")));
}

// Inline assembly that names the object is an escape (O5).
TEST(AnalysisTest, AsmThatNamesTheObjectIsAnEscape) {
  EXPECT_THAT(
      RowsOf(R"(
long assembly(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  asm volatile("" : "+m"(args));
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAreArray(Escaped(
          "assembly", "`asm volatile(\"\" : \"+m\"(args))` uses the object")));
}

// A pointer to the object held in a local is not followed yet: it is an
// escape, not a lost store.
TEST(AnalysisTest, APointerLocalToTheObjectIsAnEscape) {
  EXPECT_THAT(
      RowsOf(R"(
long alias(struct fuse_mount *fm) {
  struct fuse_args args = {};
  struct fuse_args *p = &args;
  p->opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAreArray(Escaped("alias", "`&args` takes its address")));
}

// A switch on an enum whose cases cover every enumerator: Clang marks the
// edge past all cases unreachable (clang/lib/Analysis/CFG.cpp,
// isAllEnumCasesCovered), but a C enum may hold any value of its type, so
// that path is a shape too (O4).
TEST(AnalysisTest, ACoveredEnumSwitchKeepsThePathPastItsCases) {
  EXPECT_THAT(RowsOf(R"(
enum kind { K_A, K_B };
long covered(struct fuse_mount *fm, enum kind k) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  switch (k) {
  case K_A:
    args.in_numargs = 1;
    args.in_args[0].size = 4;
    break;
  case K_B:
    args.in_numargs = 1;
    args.in_args[0].size = 8;
    break;
  }
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(Derived("covered#1", "fuse_simple_request",
                                           "1[FUSE_LOOKUP]", "4", "-"),
                                   Derived("covered#1", "fuse_simple_request",
                                           "1[FUSE_LOOKUP]", "8", "-"),
                                   Derived("covered#1", "fuse_simple_request",
                                           "1[FUSE_LOOKUP]", "-", "-")));
}

// A store inside a statement expression is on the CFG's path like any other.
TEST(AnalysisTest, AStoreInAStatementExpressionIsFollowed) {
  EXPECT_THAT(RowsOf(R"(
long stmtexpr(struct fuse_mount *fm) {
  struct fuse_args args = {};
  ({ args.opcode = FUSE_LOOKUP; 0; });
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(Derived("stmtexpr#1", "fuse_simple_request",
                                           "1[FUSE_LOOKUP]", "-", "-")));
}

// A count stored in a loop grows past the bound of shapes: the point
// saturates, and the loop's fixpoint is reached (O4).
TEST(AnalysisTest, ALoopPastTheBoundSaturates) {
  EXPECT_THAT(RowsOf(R"(
long many(struct fuse_mount *fm, int c) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  while (c--)
    args.in_args[0].size++;
  args.in_numargs = 1;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(Refused(
                  "many#1", "opcode: more than 32 shapes reach this point")));
}

// An object with no initialiser has no known field.
TEST(AnalysisTest, AnObjectWithNoInitialiserIsTop) {
  EXPECT_THAT(RowsOf(R"(
long uninit(struct fuse_mount *fm) {
  struct fuse_args args;
  args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(Refused(
                  "uninit#1", "in_numargs: the object has no initialiser",
                  "1[FUSE_LOOKUP]")));
}

// A helper that calls itself with the object has no summary (O2).
TEST(AnalysisTest, AHelperThatCallsItselfIsAnEscape) {
  EXPECT_THAT(RowsOf(R"(
static void again(struct fuse_args *args, int n) {
  if (n)
    again(args, n - 1);
  args->opcode = FUSE_LOOKUP;
}
long recurse(struct fuse_mount *fm) {
  struct fuse_args args = {};
  again(&args, 2);
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(Escaped(
                  "recurse",
                  "`again(&args, 2)` passes it to again: `again(args, n - 1)` "
                  "passes it to again: again calls itself with the object")));
}

// file.c's fuse_send_open: the opcode is a parameter, which its callers
// give (file.c's fuse_do_open: `isdir ? FUSE_OPENDIR : FUSE_OPEN`); a row
// per caller is not derived, and the refusal says why.
TEST(AnalysisTest, AnOpcodeFromAParameterIsRefused) {
  EXPECT_THAT(RowsOf(R"(
static long send_open(struct fuse_mount *fm, int opcode) {
  struct fuse_args args = {};
  args.opcode = opcode;
  args.in_numargs = 1;
  args.in_args[0].size = 8;
  return fuse_simple_request(fm, &args);
}
long open_file(struct fuse_mount *fm, int isdir) {
  return send_open(fm, isdir ? FUSE_OPENDIR : FUSE_OPEN);
})"),
              UnorderedElementsAre(Refused(
                  "send_open#1",
                  "opcode: `opcode` is a parameter: the values its callers "
                  "give are not derived")));
}

constexpr char kSender[] = R"(
long send_lookup(struct fuse_mount *fm, struct fuse_args *args) {
  args->in_numargs = 1;
  args->in_args[0].size = 8;
  return fuse_simple_request(fm, args);
}
)";

constexpr char kCaller[] = R"(
long send_lookup(struct fuse_mount *fm, struct fuse_args *args);
long lookup(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  return send_lookup(fm, &args);
}
)";

// A callee defined in another unit is found there (O6: all the units).
TEST(AnalysisTest, ACalleeInAnotherUnitIsFound) {
  EXPECT_THAT(RowsOfFiles({{.name = "fs/fuse/fixture.c", .code = kCaller},
                           {.name = "fs/fuse/other.c", .code = kSender}}),
              UnorderedElementsAre(Derived("lookup#1", "send_lookup",
                                           "1[FUSE_LOOKUP]", "8", "-")));
}

}  // namespace
}  // namespace dcfs
