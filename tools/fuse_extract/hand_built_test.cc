// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the requests the kernel builds by hand are on the wire (hand_built.h),
// by the rows of survey.h: dev.c's three, as v6.12 and v7.3 write them, and the
// near misses, whose row must say that it is not derived.
#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "clang/Frontend/ASTUnit.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/survey.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;

constexpr std::string_view kPrelude = R"(
typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned char u8;
typedef unsigned long size_t;
enum { FUSE_FORGET = 2, FUSE_INTERRUPT = 36, FUSE_BATCH_FORGET = 42 };
struct fuse_in_header {
  u32 len; u32 opcode; u64 unique; u64 nodeid; u32 uid; u32 gid; u32 pid;
  unsigned short total_extlen; unsigned short padding;
};
struct fuse_interrupt_in { u64 unique; };
struct fuse_forget_in { u64 nlookup; };
struct fuse_forget_one { u64 nodeid; u64 nlookup; };
struct fuse_batch_forget_in { u32 count; u32 dummy; };
struct fuse_forget_link {
  struct fuse_forget_one forget_one; struct fuse_forget_link *next, *other;
};
struct list_head { struct list_head *next, *prev; };
struct fuse_req {
  struct list_head intr_entry; struct { struct fuse_in_header h; } in;
};
struct fuse_iqueue;
struct fuse_copy_state;
void *memset(void *, int, size_t);
void kfree(const void *p);
void spin_unlock(void *lock);
u64 fuse_get_unique_locked(struct fuse_iqueue *fiq);
struct fuse_forget_link *fuse_dequeue_forget(struct fuse_iqueue *fiq,
                                             unsigned max, unsigned *countp);
struct fuse_forget_link *other_dequeue_forget(struct fuse_iqueue *fiq,
                                              unsigned max, unsigned *countp);
int fuse_copy_one(struct fuse_copy_state *cs, void *val, unsigned size);
void fuse_copy_finish(struct fuse_copy_state *cs);
)";

constexpr std::string_view kInterrupt = R"(
int fuse_read_interrupt(struct fuse_iqueue *fiq, struct fuse_copy_state *cs,
                        size_t nbytes, struct fuse_req *req) {
  struct fuse_in_header ih;
  struct fuse_interrupt_in arg;
  unsigned reqsize = sizeof(ih) + sizeof(arg);
  int err;
  memset(&ih, 0, sizeof(ih));
  memset(&arg, 0, sizeof(arg));
  ih.len = reqsize;
  ih.opcode = FUSE_INTERRUPT;
  ih.unique = (req->in.h.unique | 1);
  arg.unique = req->in.h.unique;
  spin_unlock(fiq);
  if (nbytes < reqsize)
    return -22;
  err = fuse_copy_one(cs, &ih, sizeof(ih));
  if (!err)
    err = fuse_copy_one(cs, &arg, sizeof(arg));
  fuse_copy_finish(cs);
  return err ? err : reqsize;
}
)";

// v7.3's, whose request is the first of a list (container_of).
constexpr std::string_view kInterruptOf73 = R"(
void list_del_init(struct list_head *entry);
int fuse_read_interrupt(struct list_head *interrupts,
                        struct fuse_copy_state *cs) {
  struct fuse_req *req = ({
    void *__mptr = (void *)(interrupts->next);
    _Static_assert(__builtin_types_compatible_p(
        typeof(*(interrupts->next)),
        typeof(((struct fuse_req *)0)->intr_entry)), "mismatch");
    ((struct fuse_req *)(__mptr -
                         __builtin_offsetof(struct fuse_req, intr_entry)));
  });
  struct fuse_interrupt_in arg = { .unique = req->in.h.unique };
  struct fuse_in_header ih = {
    .opcode = FUSE_INTERRUPT,
    .unique = (req->in.h.unique | 1),
    .len = sizeof(ih) + sizeof(arg),
  };
  int err;
  list_del_init(&req->intr_entry);
  err = fuse_copy_one(cs, &ih, sizeof(ih));
  if (!err)
    err = fuse_copy_one(cs, &arg, sizeof(arg));
  fuse_copy_finish(cs);
  return err ? err : ih.len;
}
)";

constexpr std::string_view kForget = R"(
int fuse_read_single_forget(struct fuse_iqueue *fiq,
                            struct fuse_copy_state *cs) {
  int err;
  struct fuse_forget_link *forget = fuse_dequeue_forget(fiq, 1, 0);
  struct fuse_forget_in arg = { .nlookup = forget->forget_one.nlookup };
  struct fuse_in_header ih = {
    .opcode = FUSE_FORGET,
    .nodeid = forget->forget_one.nodeid,
    .unique = fuse_get_unique_locked(fiq),
    .len = sizeof(ih) + sizeof(arg),
  };
  spin_unlock(fiq);
  kfree(forget);
  err = fuse_copy_one(cs, &ih, sizeof(ih));
  if (!err)
    err = fuse_copy_one(cs, &arg, sizeof(arg));
  fuse_copy_finish(cs);
  if (err)
    return err;
  return ih.len;
}
)";

constexpr std::string_view kBatch = R"(
int fuse_read_batch_forget(struct fuse_iqueue *fiq, struct fuse_copy_state *cs,
                           size_t nbytes) {
  int err;
  unsigned max_forgets;
  unsigned count;
  struct fuse_forget_link *head;
  struct fuse_batch_forget_in arg = { .count = 0 };
  struct fuse_in_header ih = {
    .opcode = FUSE_BATCH_FORGET,
    .unique = fuse_get_unique_locked(fiq),
    .len = sizeof(ih) + sizeof(arg),
  };
  if (nbytes < ih.len) {
    spin_unlock(fiq);
    return -22;
  }
  max_forgets = (nbytes - ih.len) / sizeof(struct fuse_forget_one);
  head = fuse_dequeue_forget(fiq, max_forgets, &count);
  spin_unlock(fiq);
  arg.count = count;
  ih.len += count * sizeof(struct fuse_forget_one);
  err = fuse_copy_one(cs, &ih, sizeof(ih));
  if (!err)
    err = fuse_copy_one(cs, &arg, sizeof(arg));
  while (head) {
    struct fuse_forget_link *forget = head;
    if (!err) {
      err = fuse_copy_one(cs, &forget->forget_one, sizeof(forget->forget_one));
    }
    head = forget->next;
    kfree(forget);
  }
  fuse_copy_finish(cs);
  if (err)
    return err;
  return ih.len;
}
)";

constexpr std::string_view kVoid = R"(
void nothing(struct fuse_copy_state *cs) {
  struct fuse_in_header ih = { .opcode = FUSE_FORGET, .len = sizeof(ih) };
  int err;
  err = fuse_copy_one(cs, &ih, sizeof(ih));
  return;
}
)";

std::vector<std::string> RowsOfSource(std::string_view code) {
  absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit =
      ParseUnit(code, {"-std=gnu11"}, "fs/fuse/dev.c");
  EXPECT_THAT(unit, absl_testing::IsOk());
  std::vector<clang::ASTContext *> contexts = {&(*unit)->getASTContext()};
  return HandBuiltRows("k", contexts, "");
}

std::vector<std::string> RowsOf(std::string_view code) {
  return RowsOfSource(absl::StrCat(kPrelude, code));
}

std::string Row(std::string_view function, std::string_view op,
                std::string_view in, std::string_view header) {
  return absl::StrCat(
      "k fs/fuse/dev.c:", function, "#1 derived | via=fuse_copy_one | op=", op,
      " | in=", in,
      " | out=- | flags=in_pages:0,out_pages:0,out_argvar:0,is_ext:0,ext_idx:0,"
      "noreply:1,page_zeroing:0,page_replace:0 | compat=none | guard=- | "
      "header=",
      header);
}

TEST(HandBuiltTest, TheKernelsThreeAreDerived) {
  EXPECT_THAT(RowsOf(kInterrupt),
              ElementsAre(Row("fuse_read_interrupt", "36[FUSE_INTERRUPT]",
                              "8[sizeof(arg)]", "len,opcode,unique")));
  EXPECT_THAT(RowsOf(kInterruptOf73),
              ElementsAre(Row("fuse_read_interrupt", "36[FUSE_INTERRUPT]",
                              "8[sizeof(arg)]", "len,opcode,unique")));
  EXPECT_THAT(RowsOf(kForget),
              ElementsAre(Row("fuse_read_single_forget", "2[FUSE_FORGET]",
                              "8[sizeof(arg)]", "len,nodeid,opcode,unique")));
  EXPECT_THAT(
      RowsOf(kBatch),
      ElementsAre(Row("fuse_read_batch_forget", "42[FUSE_BATCH_FORGET]",
                      "8[sizeof(arg)];"
                      "bytes[len == arg0.fuse_batch_forget_in.count*16]",
                      "len,opcode,unique")));
}

// A header alone is a request too.
TEST(HandBuiltTest, ARequestWithNoArgumentsIsDerived) {
  EXPECT_THAT(RowsOf(R"(
int bare(struct fuse_copy_state *cs) {
  struct fuse_in_header ih = { .opcode = FUSE_FORGET, .len = sizeof(ih) };
  int err;
  err = fuse_copy_one(cs, &ih, sizeof(ih));
  if (err)
    return err;
  return ih.len;
}
)"),
              ElementsAre(Row("bare", "2[FUSE_FORGET]", "-", "len,opcode")));
}

// After the header's copy, a result that is no copy's.
constexpr std::string_view kFails = "  err = fiq != 0;\n  if (!err)\n";

// Another function that is given the state, and may copy.
constexpr std::string_view kMore =
    "{ void send_more(struct fuse_copy_state *cs); send_more(cs); }";

struct Miss {
  std::string_view code;
  std::string_view from;
  std::string_view to;
};

// The rows of the edited source, the prelude included.
std::vector<std::string> RowsAfter(const Miss &miss) {
  std::string code = absl::StrCat(kPrelude, miss.code);
  if (!miss.from.empty()) {
    EXPECT_THAT(code, HasSubstr(miss.from));
    code = absl::StrReplaceAll(code, {{miss.from, miss.to}});
  }
  return RowsOfSource(code);
}

// One change of a function above after which its row must not be derived.
TEST(HandBuiltTest, ANearMissIsNotDerived) {
  constexpr auto kMisses = std::to_array<Miss>(
      {// The copies are not what the header's len says, or not all of it.
       Miss{.code = kForget,
            .from = ".len = sizeof(ih) + sizeof(arg)",
            .to = ".len = sizeof(ih)"},
       Miss{.code = kForget, .from = "&arg, sizeof(arg)", .to = "&arg, 4"},
       Miss{.code = kForget,
            .from = "&ih, sizeof(ih)",
            .to = "&ih, sizeof(arg)"},
       Miss{.code = kForget, .from = "return ih.len", .to = "return 8"},
       Miss{.code = kForget,
            .from = "  if (!err)\n    err = fuse_copy_one(cs, &arg",
            .to = "  if (forget)\n    err = fuse_copy_one(cs, &arg"},
       Miss{.code = kForget,
            .from = "err = fuse_copy_one(cs, &ih",
            .to = "fuse_copy_one(cs, &ih"},
       Miss{.code = kForget,
            .from = "&arg, sizeof(arg)",
            .to = "&ih, sizeof(ih)"},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "err = fuse_copy_one(cs, &arg, sizeof(arg));"},
       // What is copied is not what the function's statements say.
       Miss{.code = kInterrupt,
            .from = "memset(&arg, 0, sizeof(arg));",
            .to = ""},
       Miss{.code = kInterrupt,
            .from = "memset(&ih, 0, sizeof(ih));",
            .to = "memset(&ih, 0, 8);"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "spin_unlock(&ih);"},
       Miss{.code = kInterrupt, .from = "spin_unlock(fiq);", .to = "ih.len++;"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = R"(asm("" : "=m"(ih.len));)"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "{ u32 *p = &ih.len; *p = 1; }"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "reqsize = 8;"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "for (int i = 0; i < 2; i++) ih.pid = i;"},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "ih.pid = 4;"},
       // The list is not as long as the count, or is not what is copied.
       Miss{.code = kBatch, .from = "arg.count = count;", .to = ""},
       Miss{.code = kBatch,
            .from = "arg.count = count;",
            .to = "arg.count = count; count = 1;"},
       Miss{.code = kBatch,
            .from = "ih.len += count * sizeof(struct fuse_forget_one);",
            .to = ""},
       Miss{.code = kBatch,
            .from = "count * sizeof(struct fuse_forget_one)",
            .to = "count * 8"},
       Miss{.code = kBatch,
            .from = "&forget->forget_one, sizeof(forget->forget_one)",
            .to = "&forget->forget_one, 8"},
       Miss{.code = kBatch,
            .from = "&forget->forget_one, sizeof(forget->forget_one)",
            .to = "&head->forget_one, 16"},
       Miss{.code = kBatch, .from = "head = forget->next;", .to = ""},
       Miss{.code = kBatch,
            .from = "head = forget->next;",
            .to = "head = forget->next; if (head) head = head->next;"},
       Miss{.code = kBatch,
            .from = "head = forget->next;",
            .to = "head = forget->next; if (cs) break;"},
       Miss{.code = kBatch,
            .from = "max_forgets, &count)",
            .to = "max_forgets, 0); count = 1;"},
       Miss{.code = kBatch,
            .from = "if (!err)\n    err = fuse_copy_one(cs, &arg, "
                    "sizeof(arg));",
            .to = ""},
       // The copies are some of the time, or others are made too.
       Miss{.code = kForget,
            .from = "    err = fuse_copy_one(cs, &arg, sizeof(arg));\n",
            .to = "    goto out;\n  err = fuse_copy_one(cs, &arg, "
                  "sizeof(arg));\nout:\n"},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "again: fuse_copy_finish(cs);"},
       Miss{.code = kForget,
            .from = "  if (!err)\n",
            .to = "  if (fiq)\n    return ih.len;\n  if (!err)\n"},
       Miss{.code = kForget, .from = "return err;", .to = "return ih.len;"},
       Miss{
           .code = kForget, .from = "return err;", .to = "return *(int *)fiq;"},
       Miss{.code = kForget, .from = "  if (!err)\n", .to = kFails},
       Miss{.code = kForget, .from = "fuse_copy_finish(cs);", .to = kMore},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "{ struct fuse_copy_state *same = cs; (void)same; }"},
       Miss{.code = kBatch, .from = "if (!err) {", .to = "if (nbytes) {"},
       Miss{.code = kBatch, .from = "if (!err) {", .to = "if (err) {"},
       Miss{.code = kBatch,
            .from = "head = forget->next;",
            .to = "if (nbytes) head = forget->next;"},
       Miss{.code = kBatch,
            .from = "      err = fuse_copy_one(cs, &forget",
            .to = "      fuse_copy_one(cs, &forget"},
       Miss{.code = kBatch,
            .from = "      err = fuse_copy_one(cs, &forget",
            .to = "      count = fuse_copy_one(cs, &forget"},
       Miss{.code = kBatch,
            .from = "    head = forget->next;",
            .to = "    err = fuse_copy_one(cs, &forget->forget_one, 16);\n"
                  "    head = forget->next;"},
       // The list is not what fuse_dequeue_forget gave, or its count is not.
       Miss{.code = kBatch,
            .from = "arg.count = count;",
            .to = "arg.count = count; head = head->next;"},
       Miss{.code = kBatch,
            .from = "arg.count = count;",
            .to = "arg.count = count; if (nbytes) head = 0;"},
       Miss{.code = kBatch,
            .from = "arg.count = count;",
            .to = "arg.count = count; head->next = 0;"},
       Miss{.code = kBatch,
            .from = "arg.count = count;",
            .to = "arg.count = count; "
                  "head = fuse_dequeue_forget(fiq, 1, &max_forgets);"},
       Miss{
           .code = kBatch, .from = "head = fuse_deq", .to = "head = other_deq"},
       Miss{.code = kBatch,
            .from = "head = fuse_dequeue_forget(",
            .to = "extern struct fuse_forget_link *(*hook)(struct fuse_iqueue "
                  "*, unsigned, unsigned *); head = hook("},
       Miss{.code = kBatch,
            .from = "  head = fuse_dequeue_forget(fiq, max_forgets, &count);\n"
                    "  spin_unlock(fiq);\n  arg.count = count;\n",
            .to = "  arg.count = count;\n"
                  "  head = fuse_dequeue_forget(fiq, max_forgets, &count);\n"},
       Miss{.code = kBatch, .from = "unsigned count;", .to = "int count;"},
       Miss{.code = kBatch, .from = "{ u32 count;", .to = "{ u8 count;"},
       Miss{.code = kBatch, .from = "{ u32 count;", .to = "{ u32 count : 8;"},
       Miss{.code = kBatch, .from = "while (head)", .to = "while (nbytes)"},
       Miss{.code = kBatch,
            .from = "head = fuse_dequeue_forget(fiq, max_forgets, &count);",
            .to = "head = 0; count = 0;"},
       Miss{.code = kBatch,
            .from = "arg.count = count;",
            .to = "arg.count = count; arg.count = 1;"},
       // What a link has is not what is copied.
       Miss{.code = kBatch, .from = "&forget->forget_one,", .to = "forget,"},
       Miss{.code = kBatch,
            .from = "&forget->forget_one,",
            .to = "&((struct fuse_req *)fiq)->in.h,"},
       Miss{.code = kBatch, .from = "&forget->forget_one,", .to = "&*forget,"},
       Miss{.code = kBatch,
            .from = "sizeof(forget->forget_one)",
            .to = "nbytes"},
       Miss{.code = kBatch,
            .from = "head = forget->next;",
            .to = "ih.pid = 1; head = forget->next;"},
       // The header's len is not known.
       Miss{.code = kForget,
            .from = ".len = sizeof(ih) + sizeof(arg)",
            .to = ".len = fiq != 0"},
       Miss{.code = kInterrupt,
            .from = "unsigned reqsize = ",
            .to = "unsigned reqsize; reqsize = "},
       Miss{.code = kInterrupt,
            .from = "unsigned reqsize = ",
            .to = "unsigned reqsize = nbytes + "},
       Miss{.code = kInterrupt,
            .from = "ih.len = reqsize",
            .to = "ih.len += 48"},
       Miss{.code = kInterrupt,
            .from = "ih.len = reqsize",
            .to = "ih.len = req->in.h.len"},
       Miss{.code = kBatch,
            .from = "count * sizeof(struct fuse_forget_one);",
            .to = "count * sizeof(struct fuse_forget_one); "
                  "ih.len += count * sizeof(struct fuse_forget_one);"},
       Miss{.code = kBatch, .from = "+= count * ", .to = "+= nbytes + "},
       Miss{.code = kBatch, .from = "+= count * ", .to = "+= nbytes * "},
       Miss{.code = kBatch, .from = "+= count * ", .to = "+= 2 * "},
       Miss{.code = kBatch,
            .from = "count * sizeof(struct fuse_forget_one);",
            .to = "count * count;"},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "ih.len += 8;"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "ih.pid += 1;"},
       // A store too late, or undone.
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "arg.nlookup = 4;"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "memset(&arg, 0, sizeof(arg));"},
       Miss{.code = kInterrupt,
            .from = "memset(&arg, 0, sizeof(arg));",
            .to = "memset(&arg, 1, sizeof(arg));"},
       Miss{.code = kInterrupt,
            .from = "  memset(&ih, 0, sizeof(ih));\n"
                    "  memset(&arg, 0, sizeof(arg));\n  ih.len = reqsize;",
            .to = "  memset(&arg, 0, sizeof(arg));\n  ih.len = reqsize;\n"
                  "  memset(&ih, 0, sizeof(ih));"},
       // The structs copied are not the function's two, whole, in order.
       Miss{.code = kInterrupt,
            .from = "struct fuse_interrupt_in arg;",
            .to = "static struct fuse_interrupt_in arg;"},
       Miss{.code = kInterrupt,
            .from = "struct fuse_interrupt_in arg;",
            .to = "struct fuse_interrupt_in arg, more;"},
       Miss{.code = kInterrupt,
            .from = "struct fuse_interrupt_in arg;",
            .to = "struct fuse_interrupt_in given(void);\n"
                  "  struct fuse_interrupt_in arg = given();"},
       Miss{.code = kForget,
            .from = "&arg, sizeof(arg)",
            .to = "*(void **)fiq, sizeof(arg)"},
       Miss{.code = kForget,
            .from = "  err = fuse_copy_one(cs, &ih",
            .to = "  err = fuse_copy_one(cs, &arg, sizeof(arg));\n"
                  "  err = fuse_copy_one(cs, &ih"},
       Miss{.code = kForget,
            .from = "err = fuse_copy_one(cs, &arg",
            .to = "*(int *)fiq = fuse_copy_one(cs, &arg"},
       Miss{.code = kForget,
            .from = "err = fuse_copy_one(cs, &arg, sizeof(arg));",
            .to = "{ int other; other = fuse_copy_one(cs, &arg, 8); }"},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "{ void *p; p = &ih; }"},
       Miss{.code = kForget,
            .from = "int fuse_copy_one(struct fuse_copy_state *cs, void *val, "
                    "unsigned size);",
            .to = "#define fuse_copy_one(cs, val, size) "
                  "fuse_copy_one(cs, val, size, 0)\n"
                  "int (fuse_copy_one)(struct fuse_copy_state *cs, void *val, "
                  "unsigned size, int how);"},
       Miss{.code = kForget,
            .from = "return ih.len;",
            .to = "return fiq ? 48 : ih.len;"},
       Miss{.code = kVoid, .from = "  return;\n", .to = ""},
       // A value that is more than one, and a declaration of another kind.
       Miss{.code = kInterrupt,
            .from = "unsigned reqsize = sizeof(ih) + sizeof(arg);",
            .to = "unsigned reqsize = ({ int f(void); 48; });"},
       Miss{.code = kForget,
            .from = ".nlookup = forget->forget_one.nlookup",
            .to = ".nlookup = (*(u64 *)fiq)++"},
       Miss{.code = kForget,
            .from = "  int err;\n",
            .to = "  int err;\n  int more[2];\n"},
       Miss{.code = kInterrupt,
            .from = "struct fuse_interrupt_in arg;",
            .to = "struct fuse_interrupt_in arg;\n  struct fuse_interrupt_in "
                  "more;"},
       Miss{.code = kInterrupt,
            .from = "struct fuse_interrupt_in arg;",
            .to = "struct fuse_interrupt_in arg = *(struct fuse_interrupt_in "
                  "*)fiq;"},
       Miss{.code = kForget,
            .from = "struct fuse_forget_in { u64 nlookup; };",
            .to = "struct fuse_forget_in { u32 a; u32 : 32; u64 nlookup; };"},
       Miss{.code = kForget,
            .from = "struct fuse_forget_in arg = { .nlookup = "
                    "forget->forget_one.nlookup };",
            .to = "struct fuse_forget_in arg;"},
       // Another list, or one of the state.
       Miss{.code = kBatch,
            .from = "arg.count = count;",
            .to = "arg.count = count;\n  struct fuse_forget_link *two;\n  "
                  "unsigned n;\n  two = fuse_dequeue_forget(fiq, 1, &n);"},
       Miss{.code = kBatch,
            .from = "fuse_dequeue_forget(fiq, max",
            .to = "fuse_dequeue_forget((void *)cs, max"},
       Miss{.code = kBatch,
            .from = "(fiq, max_forgets, &count)",
            .to = "((void *)&max_forgets, 1, &count)"},
       Miss{.code = kBatch,
            .from = "max_forgets, &count)",
            .to = "max_forgets++, &count)"},
       // What runs before the copies does more than the forms do.
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "ih.len -= 8;"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "*(int *)fiq += 1;"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "memset(fiq, 0, 8);"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "unsigned n;\n  memset(&n, 0, sizeof(n));"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "if (nbytes) {}"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "if (cs)\n    return -5;"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "if (nbytes)\n    return -5;\n  else\n    spin_unlock(fiq);"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "if (nbytes) {\n    kfree(cs);\n    return -5;\n  }"},
       Miss{.code = kInterrupt, .from = "return -22;", .to = "return 0;"},
       Miss{.code = kInterrupt,
            .from = "return -22;",
            .to = "spin_unlock(fiq);"},
       // A copy by another state, and what is no copy after the first.
       Miss{.code = kForget,
            .from = "struct fuse_copy_state *cs) {",
            .to = "struct fuse_copy_state **all) {\n#define cs *all"},
       Miss{.code = kForget,
            .from = "fuse_copy_one(cs, &arg",
            .to = "fuse_copy_one((void *)fiq, &arg"},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "fuse_copy_finish((void *)fiq);"},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "kfree(forget);"},
       Miss{.code = kForget, .from = "  if (!err)\n", .to = "  if (!fiq)\n"},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "if (!err)\n    kfree(forget);"},
       Miss{.code = kForget, .from = "  if (err)\n    return err;\n", .to = ""},
       Miss{.code = kForget,
            .from = "    return err;\n",
            .to = "    return err;\n  fuse_copy_finish(cs);\n"},
       Miss{.code = kForget,
            .from = "    return err;\n  return ih.len;",
            .to = "    return err;\n  else\n    return ih.len;"},
       Miss{.code = kForget,
            .from = "  if (err)\n",
            .to = "  if (err)\n    kfree(forget);\n  if (err)\n"},
       Miss{.code = kForget, .from = "return ih.len;", .to = "return ih.pid;"},
       Miss{.code = kInterrupt,
            .from = "return err ? err",
            .to = "return err ? 0"},
       Miss{.code = kVoid,
            .from = "  return;",
            .to = "  if (err)\n    return;\n  return;"},
       // A loop with a step of another form.
       Miss{
           .code = kBatch,
           .from = "    struct fuse_forget_link *forget = head;",
           .to =
               "    kfree(head);\n    struct fuse_forget_link *forget = head;"},
       Miss{.code = kBatch,
            .from = "  while (head) {\n"
                    "    struct fuse_forget_link *forget = head;",
            .to = "  struct fuse_forget_link *forget = head;\n"
                  "  while (head) {\n    kfree(fiq);"},
       Miss{.code = kBatch, .from = "*forget = head;", .to = "*forget;"},
       Miss{.code = kBatch, .from = "*forget = head;", .to = "*forget = 0;"},
       Miss{.code = kBatch,
            .from = "    head = forget->next;",
            .to = "    kfree(fiq);"},
       Miss{.code = kBatch,
            .from = "    head = forget->next;",
            .to = "    forget->next = head;"},
       Miss{.code = kBatch,
            .from = "    head = forget->next;",
            .to = "    head = forget;"},
       Miss{.code = kBatch,
            .from = "    head = forget->next;",
            .to = "    head = forget->other;"},
       Miss{.code = kBatch,
            .from = "    kfree(forget);",
            .to = "    forget = 0;"},
       Miss{.code = kBatch,
            .from = "    kfree(forget);",
            .to = "    spin_unlock(forget);"},
       Miss{.code = kBatch,
            .from = "    kfree(forget);",
            .to = "    kfree(head);"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "spin_unlock(&ih.len);"},
       Miss{.code = kBatch,
            .from = "  int err;\n",
            .to = "  int err;\n  ((struct fuse_req *)fiq)->in.h.len += 1;\n"},
       Miss{.code = kForget,
            .from = "return ih.len;",
            .to = "return ih.len;\n  return 0;"},
       Miss{.code = kBatch,
            .from = "arg.count = count;",
            .to = "arg.count = count;\n  kfree(head);"},
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "if (nbytes) {\n    ih.pid = 1;\n    return -5;\n  }"},
       Miss{.code = kVoid,
            .from = "  int err;\n",
            .to = "  int err;\n  if (1)\n    return;\n"},
       Miss{.code = kForget,
            .from = "fuse_copy_finish(cs);",
            .to = "if (!err)\n    err = fuse_copy_one(cs, &arg, sizeof(arg));"},
       Miss{.code = kBatch,
            .from = "    struct fuse_forget_link *forget = head;\n",
            .to = "    kfree(fiq);\n#define forget head\n"},
       Miss{.code = kBatch,
            .from = " *fuse_dequeue_forget(struct fuse_iqueue *fiq,\n"
                    "                                             unsigned "
                    "max, unsigned *countp);",
            .to = " *fuse_dequeue_forget(struct fuse_iqueue *fiq, unsigned "
                  "max, unsigned *countp, "
                  "int how);\n"
                  "#define fuse_dequeue_forget(fiq, max, count) "
                  "fuse_dequeue_forget(fiq, max, count, 0)"},
       // Nor anything of a kind the analysis does not list.
       Miss{.code = kForget,
            .from = "spin_unlock(fiq);",
            .to = "{ int n[err]; (void)n; } spin_unlock(fiq);"},
       // The first struct is another one's bytes, and nothing is returned.
       Miss{.code = kInterrupt,
            .from = "spin_unlock(fiq);",
            .to = "{ struct fuse_interrupt_in other(void); arg = other(); }"},
       Miss{.code = kVoid, .from = "", .to = ""}});
  for (const Miss &miss : kMisses) {
    // A row is a line of a file.
    EXPECT_THAT(
        RowsAfter(miss),
        ElementsAre(testing::AllOf(
            HasSubstr(" not modelled: hand-built request | op="),
            HasSubstr(" | not derived: "), testing::Not(HasSubstr("\n")))))
        << miss.from << " -> " << miss.to;
  }
}

// A value is whatever reads and stores nothing.
TEST(HandBuiltTest, AValueMayBeReadAnyWay) {
  EXPECT_THAT(RowsAfter({.code = kForget,
                         .from = ".nlookup = forget->forget_one.nlookup",
                         .to = ".nlookup = *(u64 *)fiq + ~0ull"}),
              ElementsAreArray(RowsOf(kForget)));
}

// A header no function fills is one the analysis knows the opcode of alone.
TEST(HandBuiltTest, AHeaderOutsideAFunctionIsNotDerived) {
  for (std::string_view code :
       {"struct fuse_in_header stray = { .opcode = FUSE_FORGET };",
        "int stray(int a[sizeof((struct fuse_in_header){ .opcode = "
        "FUSE_FORGET })]);"}) {
    EXPECT_THAT(
        RowsOf(code),
        ElementsAre("k fs/fuse/dev.c:stray not modelled: hand-built request | "
                    "op=2[FUSE_FORGET]"))
        << code;
  }
}

}  // namespace
}  // namespace dcfs
