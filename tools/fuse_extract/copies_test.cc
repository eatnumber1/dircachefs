// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Every copy out of fs/fuse and what it hands over (copies.h), on the kernel's
// own patterns (dev.c, dev_uring.c, ioctl.c), and near misses that must refuse.
#include "tools/fuse_extract/copies.h"

#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/read_functions.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::UnorderedElementsAreArray;

// dev.c of v6.18, the parts that copy.
constexpr std::string_view kDevice = R"(
void *memset(void *, int, unsigned long);
typedef unsigned long size_t;
typedef _Bool bool;
struct list_head { struct list_head *next, *prev; };
struct iov_iter { int n; };
struct pipe_inode_info { int n; };
struct pipe_buffer { int n; };
struct page;
struct kiocb;
struct io_uring_cmd { int n; };
struct fuse_in_header { unsigned len, opcode; };
struct fuse_arg { unsigned size; void *value; };
struct fuse_args { unsigned in_numargs, out_numargs;
  struct fuse_arg in_args[4], out_args[2]; };
struct fuse_req { struct list_head list; struct fuse_args *args;
  struct { struct fuse_in_header h; } in; int left; };
struct fuse_iqueue { struct list_head pending, interrupts; };
struct fuse_copy_state { struct fuse_req *req; struct iov_iter *iter;
  struct pipe_buffer *pipebufs; void *pg; unsigned len, offset; bool write:1; };
struct file_operations {
  long (*read)(char __user *, size_t);
  long (*read_iter)(struct kiocb *, struct iov_iter *);
  long (*write_iter)(struct kiocb *, struct iov_iter *);
  long (*splice_read)(struct pipe_inode_info *, size_t);
  int (*uring_cmd)(struct io_uring_cmd *, unsigned);
  long (*unlocked_ioctl)(unsigned, unsigned long);
};
struct miscdevice { int minor; int : 4; const char *name;
  const struct file_operations *fops; };
void *memcpy(void *, const void *, size_t);
int list_empty(const struct list_head *);
void list_add_tail(struct list_head *, struct list_head *);
int add_to_pipe(struct pipe_inode_info *pipe, struct pipe_buffer *buf);
unsigned long copy_to_user(void __user *to, const void *from, unsigned long n);
unsigned long copy_from_user(void *to, const void __user *from,
                             unsigned long n);
size_t copy_folio_to_iter(void *folio, size_t offset, size_t bytes,
                          struct iov_iter *i);
struct fuse_iqueue *queue_of(struct kiocb *iocb);

void fuse_copy_init(struct fuse_copy_state *cs, bool write,
                    struct iov_iter *iter) {
  memset(cs, 0, sizeof(*cs));
  cs->write = write;
  cs->iter = iter;
}
static int fuse_copy_do(struct fuse_copy_state *cs, void **val,
                        unsigned *size) {
  if (cs->write) memcpy(cs->pg, *val, *size);
  else memcpy(*val, cs->pg, *size);
  return 0;
}
static int fuse_copy_one(struct fuse_copy_state *cs, void *val, unsigned size) {
  return fuse_copy_do(cs, &val, &size);
}
static int fuse_copy_args(struct fuse_copy_state *cs, unsigned numargs,
                          struct fuse_arg *args) {
  int err = 0;
  for (unsigned i = 0; !err && i < numargs; i++) {
    struct fuse_arg *arg = &args[i];
    err = fuse_copy_one(cs, arg->value, arg->size);
  }
  return err;
}
void fuse_dev_queue_req(struct fuse_iqueue *fiq, struct fuse_req *req) {
  list_add_tail(&req->list, &fiq->pending);
}
static long fuse_dev_do_read(struct fuse_iqueue *fiq,
                             struct fuse_copy_state *cs) {
  struct fuse_req *req;
  struct fuse_args *args;
  int err;
  req = ({ void *__mptr = (void *)(fiq->pending.next);
           (struct fuse_req *)(__mptr -
                               __builtin_offsetof(struct fuse_req, list)); });
  args = req->args;
  cs->req = req;
  $BEFORE
  err = fuse_copy_one(cs, &req->in.h, sizeof(req->in.h));
  if (!err)
    err = fuse_copy_args(cs, args->in_numargs, args->in_args);
  return err;
}
static long fuse_dev_read(struct kiocb *iocb, struct iov_iter *to) {
  struct fuse_copy_state cs;
  fuse_copy_init(&cs, 1, to);
  return fuse_dev_do_read(queue_of(iocb), &cs);
}
static long fuse_dev_do_write(struct fuse_req *req,
                              struct fuse_copy_state *cs) {
  struct fuse_in_header oh;
  int err = fuse_copy_one(cs, &oh, sizeof(oh));
  if (!err)
    err = fuse_copy_args(cs, req->args->out_numargs, req->args->out_args);
  return err;
}
static long fuse_dev_write(struct kiocb *iocb, struct iov_iter *from) {
  struct fuse_copy_state cs;
  fuse_copy_init(&cs, $WRITE, from);
  return fuse_dev_do_write((struct fuse_req *)queue_of(iocb), &cs);
}
$OTHERS
const struct file_operations fuse_dev_operations = {
  .read_iter = fuse_dev_read,
  .write_iter = fuse_dev_write,
  $OPERATIONS
};
static struct miscdevice fuse_miscdevice = {
  .minor = 229, .name = "fuse", .fops = &fuse_dev_operations,
};
)";

struct Parts {
  std::string_view before = {};
  std::string_view write = "0";
  std::string_view others = {};
  std::string_view operations = {};
};

ReadFunctions WhatIsRead() {
  using Does = ReadFunction::Does;
  return {{"copy_to_user", {.does = Does::kOut, .bytes = 1}},
          {"copy_from_user", {.does = Does::kIn}},
          {"iov_iter_get_pages2", {.does = Does::kPages}},
          {"add_to_pipe", {.does = Does::kOut, .bytes = 1}},
          {"copy_folio_to_iter", {.does = Does::kOut, .bytes = 0}},
          {"fuse_copy_do", {.does = Does::kCopier, .bytes = 1}},
          {"fuse_copy_init", {.does = Does::kInside}},
          {"fuse_copy_one", {.does = Does::kInside}},
          {"fuse_dev_splice_read", {.does = Does::kInside}}};
}

struct Unit {
  std::string name;
  std::string code;
};

absl::StatusOr<std::vector<std::string>> RowsOfUnits(
    const std::vector<Unit> &sources, std::string_view root = "",
    const ReadFunctions &read = WhatIsRead()) {
  std::vector<std::unique_ptr<clang::ASTUnit>> units;
  std::vector<clang::ASTContext *> contexts;
  for (const Unit &source : sources) {
    absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit =
        ParseUnit(source.code, {"-std=gnu11"}, source.name);
    EXPECT_THAT(unit, IsOk());
    contexts.push_back(&(*unit)->getASTContext());
    units.push_back(*std::move(unit));
  }
  return CopyRows("k", contexts, root, {"fs/fuse/dev.c:fuse_read_interrupt"},
                  read);
}

// `__user` as the kernel defines it for kUserTags.
std::string WithUserTags(std::string_view code) {
  return absl::StrReplaceAll(
      code, {{"__user", R"(__attribute__((btf_type_tag("user"))))"}});
}

std::string DeviceWith(const Parts &parts) {
  return WithUserTags(
      absl::StrReplaceAll(kDevice, {{"$BEFORE", parts.before},
                                    {"$WRITE", parts.write},
                                    {"$OTHERS", parts.others},
                                    {"$OPERATIONS", parts.operations}}));
}

absl::StatusOr<std::vector<std::string>> RowsWith(const Parts &parts) {
  return RowsOfUnits({{.name = "fs/fuse/dev.c", .code = DeviceWith(parts)}});
}

std::string Row(std::string_view function, std::string_view rest) {
  return absl::StrCat("k fs/fuse/dev.c:", function, " copy#", rest);
}

// The rows of the read of a queued request, the Nth and the next copy.
std::vector<std::string> QueuedRows() {
  constexpr std::string_view kEnds =
      " | request=fuse_iqueue.pending | put there by="
      "fs/fuse/dev.c:fuse_dev_queue_req";
  return {
      Row("fuse_dev_do_read", absl::StrCat("1 out: a queued request's header | "
                                           "from=fuse_req.in",
                                           kEnds)),
      Row("fuse_dev_do_read",
          absl::StrCat("2 out: a queued request's arguments | "
                       "from=fuse_req.args",
                       kEnds))};
}

// The reply's copies go in, by the same functions, and have no row.
TEST(CopiesTest, AQueuedRequestIsTwoCopies) {
  EXPECT_THAT(RowsWith({}), IsOkAndHolds(ElementsAreArray(QueuedRows())));
}

// What the read path hands over in no way that is known may be any request.
TEST(CopiesTest, AHandOverNobodyKnowsIsRefused) {
  for (std::string_view copy : {
           // Bytes with no type, by a sum, in a block, or by two of its values;
           // requests of the function's own; and what memory has.
           "extern char raw[]; fuse_copy_one(cs, raw, 64);",
           "extern char raw[]; char *p = raw; p = p + 4;"
           " fuse_copy_one(cs, p, 64);",
           "extern char raw[]; fuse_copy_one(cs, ({ int n = 1; raw + n; }), "
           "8);",
           "extern char raw[]; fuse_copy_one(cs, ({ in: raw; }), 8);",
           "extern char raw[]; fuse_copy_one(cs, (err++, raw), 8);",
           "extern char raw[]; fuse_copy_one(cs, &raw[2], 8);",
           "extern char raw[]; void *p = &req->in.h; if (err) p = raw;"
           " fuse_copy_one(cs, p, 8);",
           "fuse_copy_one(cs, (void *)-1L, 8);",
           "void *p; fuse_copy_one(cs, p, 8);",
           "static void *p = 0; p = &req->in.h; fuse_copy_one(cs, p, 8);",
           "struct { struct fuse_in_header h; } own; own.h.opcode = 3;"
           " fuse_copy_one(cs, &own, sizeof(own));",
           "struct fuse_in_header own = {}; fuse_copy_one(cs, &own, 8);",
           "fuse_copy_one(cs, cs->iter, 8);",
           // A pointer that something else may change.
           "void *p = &req->in.h; memset(&p, 0, 8); fuse_copy_one(cs, p, 8);",
           R"(void *p = &req->in.h; asm("" : "=r"(p));
              fuse_copy_one(cs, p, 8);)",
           // A request from where nobody puts one, or nobody can say where.
           "struct fuse_req *lost = (struct fuse_req *)fiq->interrupts.next;"
           " fuse_copy_one(cs, &lost->in.h, 8);",
           "struct list_head *l = &fiq->pending;"
           " fuse_copy_one(cs, &((struct fuse_req *)l->next)->in.h, 8);",
           "struct fuse_req *made(void); fuse_copy_one(cs, &made()->in.h, 8);",
           "struct fuse_req *lost; fuse_copy_one(cs, &lost->in.h, 8);",
           "struct fuse_req *r = req; memset(&r, 0, 8);"
           " fuse_copy_one(cs, &r->in.h, 8);",
           "struct list_head *l = &fiq->pending; l->next = &req->list;"
           " fuse_copy_one(cs, &((struct fuse_req *)l->next)->in.h, 8);",
           // A field of a request that is neither.
           "fuse_copy_one(cs, &req->left, 4);",
           // Past the state, or by its pages.
           "copy_to_user((void __user *)8, &err, 4);",
           "memcpy(cs->pg, &err, 4);",
       }) {
    EXPECT_THAT(RowsWith({.before = copy}),
                IsOkAndHolds(Contains(AllOf(HasSubstr("fuse_dev_do_read copy#"),
                                            HasSubstr(" not derived: ")))))
        << copy;
  }
}

// The same, by a parameter: a caller's bytes and no others, or not.
TEST(CopiesTest, AParameterIsWhatItsCallersGive) {
  auto rows = [](std::string_view give) {
    return RowsWith({.before = "",
                     .others = absl::StrCat(
                         "extern char raw[];", give,
                         "static long plain_read(char __user *to, size_t n) {"
                         " struct fuse_copy_state cs; struct fuse_req *req = 0;"
                         " fuse_copy_init(&cs, 1, 0); cs.req = req;"
                         " give(&cs, &cs.req->in.h, cs.req); return 0; }"),
                     .operations = ".read = plain_read,"});
  };
  constexpr std::string_view kGive =
      "static void give(struct fuse_copy_state *cs, void *p,"
      " struct fuse_req *r) {";
  EXPECT_THAT(rows(absl::StrCat(kGive, "fuse_copy_one(cs, p, 8); }")),
              IsOkAndHolds(Contains(
                  Row("plain_read",
                      "1 out: a queued request's header | from=fuse_req.in"
                      " | request=fuse_copy_state.req | put there by="
                      "fs/fuse/dev.c:fuse_dev_do_read, "
                      "fs/fuse/dev.c:plain_read"))));
  for (std::string_view body :
       {"p = raw; fuse_copy_one(cs, p, 8); }",
        "memset(&p, 0, 8); fuse_copy_one(cs, p, 8); }",
        "fuse_copy_one(cs, &r->in.h, 8); }",
        "r = cs->req; fuse_copy_one(cs, &r->in.h, 8); }"}) {
    EXPECT_THAT(rows(absl::StrCat(kGive, body)),
                IsOkAndHolds(Contains(AllOf(HasSubstr("give copy#1"),
                                            HasSubstr(" not derived: ")))))
        << body;
  }
}

// A request may be of more than one list, and each has who puts one there: by
// a store, or by a call that has the list's address.
TEST(CopiesTest, EveryListOfARequestIsNamed) {
  EXPECT_THAT(
      RowsWith({.before = "if (err) {"
                          "  req = (struct fuse_req *)fiq->interrupts.next; }",
                .others = "void list_splice(struct list_head *,"
                          " struct list_head *);"
                          "void again(struct fuse_iqueue *fiq,"
                          " struct list_head *some) {"
                          " list_splice(some, &fiq->interrupts); }"
                          "void by_store(struct fuse_iqueue *fiq,"
                          " struct list_head *some) {"
                          " fiq->interrupts.next = some; }"
                          // These put nothing there.
                          "extern void (*hook)(int);"
                          "void look(struct fuse_iqueue *fiq, int n) {"
                          " hook(list_empty(&fiq->interrupts));"
                          " hook(!fiq->interrupts.next); hook(-n); n = 1; }"}),
      IsOkAndHolds(Contains(
          Row("fuse_dev_do_read",
              "1 out: a queued request's header | from=fuse_req.in"
              " | request=fuse_iqueue.interrupts"
              " | put there by=fs/fuse/dev.c:again, fs/fuse/dev.c:by_store"
              " | request=fuse_iqueue.pending"
              " | put there by=fs/fuse/dev.c:fuse_dev_queue_req"))));
}

// dev.c's fuse_copy_pages (v6.12): the copier has the address of a local
// pointer to the page. Anyone else that has it may put another there.
TEST(CopiesTest, APageByALocalPointerIsFollowed) {
  constexpr std::string_view kCopy =
      "void *orig, *pagep; orig = pagep = args->in_args[0].value;"
      " unsigned n = 8; $0 fuse_copy_do(cs, &pagep, &n);";
  auto rows = [&](std::string_view other) {
    std::string code = absl::StrReplaceAll(kCopy, {{"$0", other}});
    return RowsWith({.before = code});
  };
  EXPECT_THAT(rows(""), IsOkAndHolds(Not(Contains(HasSubstr("not derived")))));
  EXPECT_THAT(rows("memset(&pagep, 0, 8);"),
              IsOkAndHolds(Contains(HasSubstr("not derived"))));
  // One that is counted is in what it was in.
  EXPECT_THAT(RowsWith({.before = "struct fuse_arg *arg = args->in_args;"
                                  " arg++; fuse_copy_one(cs, arg->value, 8);"}),
              IsOkAndHolds(Not(Contains(HasSubstr("not derived")))));
}

// A function of another unit is reached by its name, and its rows say its own
// source, under the root; one outside fs/fuse has none.
TEST(CopiesTest, EveryUnitIsLookedAt) {
  std::string device = DeviceWith(
      {.others = "long fuse_other(struct kiocb *iocb, struct iov_iter *to);",
       .operations = ".splice_read = (void *)fuse_other,"});
  std::string other = DeviceWith(
      {.others = "long fuse_other(struct kiocb *iocb, struct iov_iter *to) {"
                 " struct fuse_copy_state cs; char mine[4];"
                 " fuse_copy_init(&cs, 1, to);"
                 " return fuse_copy_one(&cs, mine, sizeof(mine)); }"});
  // The rest of the second file is the first's again, but the device's names
  // are other things there.
  other = absl::StrReplaceAll(
      other, {{"\nvoid fuse_", "\nstatic void fuse_"},
              {"const struct file_operations fuse_dev_operations",
               "static int fuse_dev_operations = 1;"
               "static const struct file_operations own_operations"},
              {"&fuse_dev_operations", "&own_operations"},
              {R"("fuse")", R"("none")"}});
  EXPECT_THAT(
      RowsOfUnits({{.name = "/src/fs/fuse/other.c", .code = other},
                   {.name = "/src/fs/fuse/dev.c", .code = device},
                   {.name = "/src/lib/other.c",
                    .code = WithUserTags("struct iov_iter { int n; };"
                                         "int walk(struct iov_iter *i);"
                                         "int all(struct iov_iter *i) {"
                                         " return walk(i); }")}},
                  "/src"),
      IsOkAndHolds(
          AllOf(Contains(AllOf(
                    HasSubstr("fs/fuse/other.c:fuse_other copy#1 not derived"),
                    HasSubstr("`mine`"))),
                Contains(HasSubstr("k fs/fuse/dev.c:fuse_dev_do_read")),
                Not(Contains(HasSubstr("lib/"))))));
}

// A state that is not shown to be read into may be one that is copied out.
TEST(CopiesTest, AStateOfAnyWayIsTakenForOut) {
  constexpr std::string_view kWriter = "fuse_dev_do_write copy#";
  EXPECT_THAT(RowsWith({.write = "0"}),
              IsOkAndHolds(Not(Contains(HasSubstr(std::string(kWriter))))));
  for (std::string_view write : {"1", "iocb != 0"}) {
    EXPECT_THAT(RowsWith({.write = write}),
                IsOkAndHolds(Contains(AllOf(HasSubstr(std::string(kWriter)),
                                            HasSubstr(" not derived: ")))))
        << write;
  }
}

// The rows of a function that sets a state up by `set_up`, code that has `cs`
// and `oh`, and copies `oh`.
absl::StatusOr<std::vector<std::string>> RowsOfState(std::string_view others,
                                                     std::string_view set_up) {
  return RowsWith(
      {.others = absl::StrCat(
           others,
           "static long from_ring(struct kiocb *iocb, struct iov_iter *iter) {"
           " struct fuse_in_header oh; ",
           set_up, " return fuse_copy_one(&cs, &oh, sizeof(oh)); }"),
       .operations = ".splice_read = (void *)from_ring,"});
}

// dev_uring.c's setup_fuse_copy_state (v7.3): the way is a caller's constant.
TEST(CopiesTest, AWayACallerGivesIsFollowed) {
  constexpr std::string_view kSetUp =
      "static void set_up(struct fuse_copy_state *cs, int dir, int other) {"
      " $0; }";
  auto rows = [&](std::string_view init, std::string_view call) {
    return RowsOfState(absl::StrReplaceAll(kSetUp, {{"$0", init}}),
                       absl::StrCat("struct fuse_copy_state cs; ", call));
  };
  constexpr std::string_view kIsOne = "fuse_copy_init(cs, dir == 1, 0)";
  auto out =
      AllOf(HasSubstr("from_ring copy#1 not derived: "), HasSubstr("`oh`"));
  EXPECT_THAT(rows(kIsOne, "set_up(&cs, 0, 0);"),
              IsOkAndHolds(ElementsAreArray(QueuedRows())));
  EXPECT_THAT(rows("fuse_copy_init(cs, dir != other, 0)", "set_up(&cs, 2, 2);"),
              IsOkAndHolds(ElementsAreArray(QueuedRows())));
  EXPECT_THAT(rows(kIsOne, "set_up(&cs, 1, 0);"), IsOkAndHolds(Contains(out)));
  // A value that no call says.
  for (std::string_view init :
       {"fuse_copy_init(cs, dir & 1, 0)", "fuse_copy_init(cs, dir == raw(), 0)",
        "fuse_copy_init(cs, raw() == dir, 0)",
        "dir = raw(); fuse_copy_init(cs, dir, 0)",
        "dir++; fuse_copy_init(cs, dir, 0)",
        "memset(&dir, 1, 4); fuse_copy_init(cs, dir, 0)",
        "fuse_copy_init(cs, 0, 0); cs->write |= dir"}) {
    std::string code = absl::StrCat(
        "int raw(void);", absl::StrReplaceAll(kSetUp, {{"$0", init}}));
    EXPECT_THAT(
        RowsOfState(code, "struct fuse_copy_state cs; set_up(&cs, 0, 0);"),
        IsOkAndHolds(Contains(out)))
        << init;
  }
}

// A state goes in when every store of its way is known, and says so.
TEST(CopiesTest, AStateNobodyIsSeenToSetIsTakenForOut) {
  constexpr std::string_view kOthers =
      "static void again(struct fuse_copy_state *cs) { cs->req = 0;"
      " again(cs); }"
      "extern void (*set)(struct fuse_copy_state *);"
      "static void any(int n, ...) { n = 0; }"
      "struct fuse_copy_state *state_of(void); extern char bytes[];";
  auto rows = [&](std::string_view set_up) {
    return RowsOfState(kOthers, set_up);
  };
  constexpr std::string_view kZeroed =
      "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs)); ";
  EXPECT_THAT(rows(kZeroed), IsOkAndHolds(ElementsAreArray(QueuedRows())));
  EXPECT_THAT(rows("struct fuse_copy_state cs;"
                   " memset(&cs, 0, sizeof(struct fuse_copy_state));"),
              IsOkAndHolds(ElementsAreArray(QueuedRows())));
  EXPECT_THAT(rows(absl::StrCat(kZeroed, "cs.req = 0; oh.len = 1;")),
              IsOkAndHolds(ElementsAreArray(QueuedRows())));
  for (std::string_view set_up :
       {"struct fuse_copy_state cs;", "struct fuse_copy_state cs = {};",
        // Not all of it, or not to zero.
        "struct fuse_copy_state cs; memset(&cs, 255, sizeof(cs));",
        "struct fuse_copy_state cs; memset(&cs, 0, 8);",
        // By another function, or by another name.
        "struct fuse_copy_state cs; memcpy(&cs, state_of(), sizeof(cs));",
        "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs));"
        " struct fuse_copy_state *p = &cs; p->write = 1;",
        "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs)); set(&cs);",
        "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs)); any(0, &cs);",
        "struct fuse_copy_state cs = {}; memset(&cs, 0, sizeof(cs));",
        "static struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs));",
        "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs));"
        " cs = *state_of();",
        "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs)); again(&cs);",
        "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs));"
        " fuse_copy_one(state_of(), &oh, 8);",
        "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs));"
        " fuse_copy_one((struct fuse_copy_state *)bytes, &oh, 8);",
        "struct fuse_copy_state cs, *p; memset(&cs, 0, sizeof(cs)); p = &cs;"
        " fuse_copy_one(p, &oh, 8);"}) {
    EXPECT_THAT(rows(set_up),
                IsOkAndHolds(Contains(AllOf(HasSubstr("from_ring copy#1"),
                                            HasSubstr(" not derived: ")))))
        << set_up;
  }
}

// A state that is a parameter goes the ways its callers give it; one with
// callers that are not seen may go either.
TEST(CopiesTest, AStateOfNoSeenCallerMayGoOut) {
  constexpr std::string_view kGet =
      "static int get(struct fuse_copy_state *cs) { struct fuse_in_header oh;"
      " return fuse_copy_one(cs, &oh, 8); }";
  constexpr std::string_view kZeroed =
      "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs)); ";
  auto rows = [&](std::string_view use) {
    return RowsOfState(kGet, absl::StrCat(kZeroed, use));
  };
  auto out = AllOf(HasSubstr("get copy#1 not derived: "), HasSubstr("`oh`"));
  EXPECT_THAT(rows("get(&cs);"), IsOkAndHolds(ElementsAreArray(QueuedRows())));
  EXPECT_THAT(rows(""), IsOkAndHolds(Contains(out)));
  EXPECT_THAT(rows("int (*by)(struct fuse_copy_state *) = get; by(&cs);"
                   " get(&cs);"),
              IsOkAndHolds(Contains(out)));
  // What has the state in something else may be given any.
  constexpr std::string_view kWrapped =
      "struct wrap { struct fuse_copy_state *cs; };"
      "static int in(struct wrap *w, void *p) {"
      " return fuse_copy_one(w->cs, p, 8); }";
  EXPECT_THAT(
      RowsOfState(kWrapped,
                  absl::StrCat(kZeroed, "struct wrap w; in(&w, &oh);")),
      IsOkAndHolds(Contains(HasSubstr("from_ring copy#1 not derived: "))));
}

// A parameter that is copied by a state, which one caller has go in and another
// out, and by itself too.
TEST(CopiesTest, AParameterCopiedTwoWaysIsOut) {
  for (std::string_view body :
       {"fuse_copy_one(cs, p, 8); return copy_to_user(to, p, 8);",
        "copy_to_user(to, p, 8); return fuse_copy_one(cs, p, 8);"}) {
    EXPECT_THAT(
        RowsOfState(absl::StrCat("static int both(struct fuse_copy_state *cs,"
                                 " void *p, char __user *to) {",
                                 body,
                                 "}"
                                 "static void sends(void) {"
                                 " struct fuse_copy_state cs;"
                                 " fuse_copy_init(&cs, 1, 0);"
                                 " both(&cs, &cs.req->in.h, 0); }"),
                    "struct fuse_copy_state cs; memset(&cs, 0, sizeof(cs));"
                    " both(&cs, &oh, 0);"),
        IsOkAndHolds(Contains(HasSubstr("from_ring copy#1 not derived: "))))
        << body;
  }
}

// Who has the pages of user memory may store in them by any means.
TEST(CopiesTest, PagesOfUserMemoryAreRefused) {
  EXPECT_THAT(
      RowsWith({.others = "long iov_iter_get_pages2(struct iov_iter *i,"
                          " struct page **pages);"
                          "static long take(struct kiocb *iocb,"
                          " struct iov_iter *to) { struct page *page;"
                          " return iov_iter_get_pages2(to, &page); }",
                .operations = ".splice_read = (void *)take,"}),
      IsOkAndHolds(Contains(HasSubstr("take copy#1 not derived: it takes"))));
}

// The other ways out: a request built by hand, the ring's, and a copy to a
// program that has another file of the file system open (ioctl.c).
TEST(CopiesTest, TheOtherWaysOutHaveTheirClasses) {
  constexpr std::string_view kOthers = R"(
static int fuse_read_interrupt(struct fuse_copy_state *cs) {
  struct fuse_in_header ih;
  memset(&ih, 0, sizeof(ih));
  return fuse_copy_one(cs, &ih, sizeof(ih));
}
static long read_other(struct kiocb *iocb, struct iov_iter *to) {
  struct fuse_copy_state cs;
  fuse_copy_init(&cs, 1, to);
  return fuse_read_interrupt(&cs);
}
struct fuse_ring_ent { struct fuse_req *req; void __user *headers; };
static int copy_header(struct fuse_ring_ent *ent, const void *header) {
  return copy_to_user(ent->headers, header, 8);
}
static void send_in_task(struct fuse_ring_ent *ent) {
  copy_header(ent, &ent->req->in.h);
}
struct fuse_ring_ent *ent_of(int n);
static void cancel(struct io_uring_cmd *cmd) {
  struct fuse_ring_ent *ent = ent_of(cmd->n);
  if (ent) copy_to_user(ent->headers, "", 1);
}
void in_task(void (*later)(struct fuse_ring_ent *));
static int fuse_uring_cmd(struct io_uring_cmd *cmd, unsigned flags) {
  read_other(0, 0);
  cancel(cmd);
  in_task(send_in_task);
  return 0;
}
long fuse_do_ioctl(void *folio, struct iov_iter *ii) {
  return copy_folio_to_iter(folio, 0, 8, ii);
}
)";
  absl::StatusOr<std::vector<std::string>> rows = RowsWith(
      {.others = kOthers, .operations = ".uring_cmd = fuse_uring_cmd,"});
  std::vector<std::string> expected = QueuedRows();
  expected.emplace_back(
      "k fs/fuse/dev.c:fuse_do_ioctl copy: not the daemon's memory, "
      "given to copy_folio_to_iter");
  expected.push_back(
      Row("fuse_read_interrupt", "1 out: a request built by hand"));
  expected.push_back(Row("cancel", "1 out: to the ring, not modelled"));
  expected.push_back(Row("send_in_task", "1 out: to the ring, not modelled"));
  EXPECT_THAT(rows, IsOkAndHolds(UnorderedElementsAreArray(expected)));
  // The same copy where /dev/fuse's operations reach it, by a pointer too.
  for (std::string_view reach :
       {"static long control(unsigned cmd, unsigned long arg) {"
        " return fuse_do_ioctl(0, 0); }",
        "int (*other)(int);"
        "long (*hook)(void *, struct iov_iter *) = fuse_do_ioctl;"
        "static long control(unsigned cmd, unsigned long arg) {"
        " long (*to_run)(void *, struct iov_iter *) = hook;"
        " return to_run(0, 0) + to_run(0, 0) + other(1); }"}) {
    EXPECT_THAT(
        RowsWith({.others = absl::StrCat(kOthers, reach),
                  .operations = ".unlocked_ioctl = control,"}),
        IsOkAndHolds(AllOf(Contains(HasSubstr(" not derived: ")),
                           Not(Contains(HasSubstr("not the daemon's"))))))
        << reach;
  }
}

// splice_read hands the daemon the pages that the copies filled.
TEST(CopiesTest, ThePagesOfAPipeAreWhatWasCopied) {
  EXPECT_THAT(RowsWith({.others = R"(
static long fuse_dev_splice_read(struct pipe_inode_info *pipe, size_t len) {
  struct pipe_buffer bufs[4];
  struct fuse_copy_state cs;
  fuse_copy_init(&cs, 1, 0);
  cs.pipebufs = bufs;
  fuse_dev_do_read(0, &cs);
  return add_to_pipe(pipe, &bufs[0]);
}
)",
                        .operations = ".splice_read = fuse_dev_splice_read,"}),
              IsOkAndHolds(Contains(
                  Row("fuse_dev_splice_read",
                      "1 out: what was copied before, by its pages"))));
}

// A function that may be given the daemon's memory was read, or only reads by
// its own body; or there are no rows at all.
TEST(CopiesTest, AFunctionNobodyReadFails) {
  constexpr std::string_view kControl =
      "static long control(unsigned cmd, unsigned long arg) {"
      " void __user *p = (void __user *)arg; ";
  auto with = [&](std::string_view others, std::string_view use) {
    return RowsWith(
        {.others = absl::StrCat(others, kControl, use, " return 0; }"),
         .operations = ".unlocked_ioctl = control,"});
  };
  for (std::string_view others : {
           "int put_there(int n, const char __user *to);",
           "int put_there(int n, void *to);",
           "static int put_there(int n, char __user *to);",
       }) {
    EXPECT_THAT(with(others, "put_there(1, p);"),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("put_there (fs/fuse/dev.c:control)")))
        << others;
  }
  EXPECT_THAT(
      RowsWith({.others = "int walk(struct iov_iter *i);"
                          "static long other(struct kiocb *iocb,"
                          " struct iov_iter *to) { return walk(to); }",
                .operations = ".splice_read = (void *)other,"}),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("walk (")));
  // One that only reads what it is given, as iov_iter_count, and near misses.
  // Those are in a header, whose functions are not fs/fuse's.
  constexpr std::string_view kHeader = R"(
# 1 "include/linux/uio.h"
int far(int n);
extern int (*by)(int);
static int near(int n) { return -n + (n ? near(n) : 1); }
static int see(const int __user *to, int n) { $0 }
# 1 "fs/fuse/dev.c"
)";
  auto sees = [&](std::string_view body) {
    return with(absl::StrReplaceAll(kHeader, {{"$0", body}}),
                "see((int __user *)p, 1);");
  };
  EXPECT_THAT(sees("return near(n) + near(1);"),
              IsOkAndHolds(ElementsAreArray(QueuedRows())));
  for (std::string_view body :
       {"n++; return 1;", "n = 1; return n;", "return far(n);",
        "int (*run)(int) = far; return 1;", "return by(1);",
        "for (;;) return 1;"}) {
    EXPECT_THAT(sees(body), StatusIs(absl::StatusCode::kFailedPrecondition,
                                     HasSubstr("see (")))
        << body;
  }
  // A pointer of another tag is no user's.
  EXPECT_THAT(with(R"(int put(int n,
                      int __attribute__((btf_type_tag("rcu"))) *to);)",
                   "put(1, 0);"),
              IsOkAndHolds(ElementsAreArray(QueuedRows())));
  // Of who has no such memory nobody asks, but where it left some.
  auto others = [](std::string_view function) {
    return RowsWith(
        {.others = absl::StrCat("struct iovec { void __user *iov_base; };"
                                "struct left { void __user *there; };"
                                "int walk(struct iov_iter *i, void *p);",
                                function)});
  };
  EXPECT_THAT(others("int f(struct iov_iter *i, struct iovec *v) {"
                     " return walk(i, v->iov_base); }"),
              IsOkAndHolds(Contains("k fs/fuse/dev.c:f copy: not the daemon's "
                                    "memory, given to walk")));
  EXPECT_THAT(others("int f(struct left *l) { return walk(0, l->there); }"),
              IsOkAndHolds(Contains(HasSubstr("f copy not derived: "))));
  EXPECT_THAT(others("void f(struct left *l) { *(int __user *)l->there = 1; }"),
              IsOkAndHolds(Contains(HasSubstr("f copy not derived: "))));
  // Such a function's own stores are nobody's to hand over.
  EXPECT_THAT(others("int f(struct iov_iter *i, int __user *p) { *p = i->n;"
                     " return walk(i, 0); }"),
              IsOkAndHolds(Contains("k fs/fuse/dev.c:f copy: not the daemon's "
                                    "memory, given to walk")));
}

// What may be the daemon's memory and is written by no call a person read.
TEST(CopiesTest, AStoreThatIsNoCallIsRefused) {
  auto control = [](std::string_view use) {
    return RowsWith(
        {.others = absl::StrCat(
             "struct pair { int a, b; };"
             "static long control(unsigned cmd, unsigned long arg) {"
             " int __user *p = (int __user *)arg;"
             " struct pair __user *q = (struct pair __user *)arg; int n = 0; ",
             use, " return n; }"),
         .operations = ".unlocked_ioctl = control,"});
  };
  for (std::string_view use :
       {R"(asm("call __get_user_%c1" : "=r"(n) : "i"(4), "0"(p));)",
        R"(asm("" : : "r"(n));)", "bool there = p; n = there;",
        "p = (int __user *)(const int __user *)p;",
        "extern void (*hook)(int); hook(n);", "struct pair own; own.b = 1;"}) {
    EXPECT_THAT(control(use), IsOkAndHolds(ElementsAreArray(QueuedRows())))
        << use;
  }
  for (std::string_view use :
       {R"(asm("call __put_user_4" : : "a"(n), "c"(p));)",
        R"(asm("" : "=m"(*p));)", "*p = 1;", "p[1] = 1;", "q->b = 1;",
        "q[1].b = 1;", "void *same = (void *)p;",
        "extern void (*hook)(int __user *); hook(p);"}) {
    EXPECT_THAT(control(use),
                IsOkAndHolds(Contains(AllOf(HasSubstr("control copy#1"),
                                            HasSubstr(" not derived: ")))))
        << use;
  }
}

// With no `__user` in the types nothing would be seen.
TEST(CopiesTest, AKernelWithNoUserPointerFails) {
  std::string code =
      absl::StrReplaceAll(DeviceWith({}), {{WithUserTags("__user"), ""}});
  EXPECT_THAT(RowsOfUnits({{.name = "fs/fuse/dev.c", .code = code}}),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("no function takes a user pointer")));
}

// What a person wrote that does not fit the function.
TEST(CopiesTest, AnArgumentThatIsNotThereIsRefused) {
  ReadFunctions read = WhatIsRead();
  constexpr unsigned kNone = 7;
  read["copy_to_user"].bytes = kNone;
  EXPECT_THAT(
      RowsOfUnits(
          {{.name = "fs/fuse/dev.c",
            .code = DeviceWith(
                {.before = "copy_to_user((void __user *)8, &err, 4);"})}},
          "", read),
      IsOkAndHolds(Contains(HasSubstr("an argument it does not have"))));
}

// Without the device there is nobody to hand a request to.
TEST(CopiesTest, AKernelWithNoDeviceFails) {
  for (const auto &[from, to] :
       std::to_array<std::pair<std::string_view, std::string_view>>(
           {{R"("fuse")", R"("cuse")"},
            {R"(.name = "fuse", )", ""},
            {".fops = &fuse_dev_operations,", ""},
            {".fops = &fuse_dev_operations,", ".fops = &elsewhere,"},
            {"static struct miscdevice fuse_miscdevice = {",
             "extern struct miscdevice fuse_miscdevice; struct miscdevice"
             " unnamed = {"},
            {".read_iter = fuse_dev_read,", ""}})) {
    std::string code = absl::StrReplaceAll(
        DeviceWith(
            {.others = "extern const struct file_operations elsewhere;"}),
        {{from, to}});
    bool renamed = from.starts_with("static struct");
    absl::StatusOr<std::vector<std::string>> rows =
        RowsOfUnits({{.name = "fs/fuse/dev.c", .code = code}});
    if (renamed) {
      EXPECT_THAT(rows, IsOk());
    } else {
      EXPECT_THAT(rows, StatusIs(absl::StatusCode::kNotFound)) << from;
    }
  }
}

}  // namespace
}  // namespace dcfs
