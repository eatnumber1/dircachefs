// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Every condition on what the daemon wrote and what follows from it
// (replies.h), on the kernel's own patterns (dir.c, file.c, readdir.c, dev.c),
// and near misses.
#include "tools/fuse_extract/replies.h"

#include <linux/fuse.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/opcodes.h"
#include "tools/fuse_extract/read_functions.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kKernel = R"(
# 1 "include/uapi/linux/fuse.h"
struct fuse_attr { unsigned long size; unsigned mode; };
struct fuse_attr_out { struct fuse_attr attr; };
struct fuse_entry_out { unsigned long nodeid; struct fuse_attr attr; };
struct fuse_write_out { unsigned size; };
struct fuse_write_in { unsigned size; };
struct fuse_out_header { unsigned len; int error; };
struct fuse_dirent { unsigned namelen; char name[]; };
# 1 "include/linux/kernel.h"
typedef unsigned long size_t;
struct inode;
struct iov_iter;
void *ERR_PTR(long error);
void *memchr(const void *s, int c, size_t n);
size_t strnlen(const char *s, size_t n);
size_t iov_iter_count(const struct iov_iter *i);
struct inode *ilookup5(unsigned long id, void *data);
int is_old(struct inode *inode);
int raw(void);
# 1 "fs/fuse/dir.c"
void fuse_make_bad(struct inode *inode) { is_old(inode); }
)";

// The rows of `code`, whole.
absl::StatusOr<std::vector<std::string>> WholeRowsOf(
    std::string_view code, const ReadFunctions &read,
    const std::vector<std::string> &requests) {
  absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit =
      ParseUnit(absl::StrCat(kKernel, code), {"-std=gnu11"}, "fs/fuse/dir.c");
  EXPECT_THAT(unit, IsOk());
  std::vector<clang::ASTContext *> contexts = {&(*unit)->getASTContext()};
  std::vector<Opcode> opcodes = {
      {.name = "FUSE_GETATTR", .value = FUSE_GETATTR}};
  return ReplyRows("k", contexts, "", read, requests, opcodes);
}

// The same without whose answer each is about.
absl::StatusOr<std::vector<std::string>> RowsOf(
    std::string_view code, const ReadFunctions &read = {}) {
  absl::StatusOr<std::vector<std::string>> rows = WholeRowsOf(code, read, {});
  if (rows.ok()) {
    for (std::string &row : *rows) {
      std::vector<std::string> parts = absl::StrSplit(row, " | for=");
      row = parts.front();
    }
  }
  return rows;
}

std::string Row(std::string_view rest) {
  return absl::StrCat("k fs/fuse/dir.c:", rest);
}

// dir.c's fuse_invalid_attr and fuse_do_getattr (v7.3). A macro is said by what
// it stands for too.
TEST(RepliesTest, APredicateAndWhoAsksItAreRows) {
  EXPECT_THAT(
      RowsOf(R"(
int fuse_valid_type(int m) { return (m & __SCHAR_MAX__) == 8; }
static _Bool fuse_valid_size(unsigned long size) { return size <= 9; }
int fuse_invalid_attr(struct fuse_attr *attr) {
  return !fuse_valid_type(attr->mode) || !fuse_valid_size(attr->size);
}
int fuse_do_getattr(struct inode *inode) {
  struct fuse_attr_out outarg;
  int err = raw();
  if (!err) {
    if (fuse_invalid_attr(&outarg.attr) || is_old(inode)) {
      fuse_make_bad(inode);
      err = -5;
    }
  }
  return err;
})"),
      IsOkAndHolds(ElementsAre(
          Row("fuse_do_getattr reply#1 if `fuse_invalid_attr(&outarg.attr) || "
              "is_old(inode)` | then returns -EIO, and the inode is bad | else "
              "goes on"),
          Row("fuse_invalid_attr reply#1 holds if "
              "`!fuse_valid_type(attr->mode) || !fuse_valid_size(attr->size)`"),
          Row("fuse_valid_size reply#1 holds if `size <= 9`"),
          Row("fuse_valid_type reply#1 holds if `(m & __SCHAR_MAX__) == 8`, "
              "which is `(m & 127) == 8`"))));
}

// What says how much there is, and not whether, is no predicate.
TEST(RepliesTest, AFunctionThatSaysWhetherIsAPredicate) {
  EXPECT_THAT(
      RowsOf("int none(struct fuse_entry_out *o) { return !o->nodeid; }"
             "long minus(struct fuse_entry_out *o) { return -o->nodeid; }"),
      IsOkAndHolds(ElementsAre(Row("none reply#1 holds if `!o->nodeid`"))));
}

TEST(RepliesTest, ARuleSaysWhoseAnswerItIsAbout) {
  EXPECT_THAT(
      WholeRowsOf(
          "int f(struct fuse_entry_out *o) {"
          " if (o->nodeid) return -5; return 0; }",
          {}, {"k fs/fuse/dir.c:f#1 derived | via=g | op=3[GETATTR] | in="}),
      IsOkAndHolds(ElementsAre(
          Row("f reply#1 if `o->nodeid` | then returns -EIO | else returns 0"
              " | for=FUSE_GETATTR"))));
}

// The ends of the two sides of `if (outarg.nodeid == 7)`, after `before` and
// with `after` behind it; the condition is a row only when they differ.
std::string EndsOf(std::string_view before, std::string_view then,
                   std::string_view after) {
  absl::StatusOr<std::vector<std::string>> rows = RowsOf(absl::StrCat(
      "int f(struct inode *inode) { struct fuse_entry_out outarg; ", before,
      " if (outarg.nodeid == 7) ", then, after, " }"));
  EXPECT_THAT(rows, IsOkAndHolds(SizeIs(1)));
  std::string row = rows->front();
  std::vector<std::string> fields =
      absl::StrSplit(row, absl::MaxSplits(" | ", 1));
  return fields.back();
}

// The end of a path is a constant that the function returns on all of them.
TEST(RepliesTest, AnEndIsWhatEveryPathReturns) {
  // dev.c's fuse_dev_do_write: the error is set before it is known.
  EXPECT_EQ(EndsOf("int err = -22;", "goto out;",
                   " err = raw(); out: return err ? err : raw();"),
            "then returns -EINVAL | else goes on");
  // file.c's fuse_send_write: and is returned by `?:`.
  EXPECT_EQ(EndsOf("int err = raw();", "err = -5;", " return err ?: raw();"),
            "then returns -EIO | else goes on");
  EXPECT_EQ(EndsOf("int err = 0;", "return -5;", " return err ?: 3;"),
            "then returns -EIO | else returns 3");
  EXPECT_EQ(EndsOf("int err = 0;", "return -5;", " return err ? 4 : 3;"),
            "then returns -EIO | else returns 3");
  EXPECT_EQ(EndsOf("int err = 1;", "return -5;", " return err ? 4 : 3;"),
            "then returns -EIO | else returns 4");
  EXPECT_EQ(EndsOf("", "return raw() ? 4 : 3;", " return -5000;"),
            "then goes on | else returns -5000");
  // A condition that is known has one side.
  EXPECT_EQ(EndsOf("int err = 0;", "err = -5;",
                   " if (!err) return 1; if (__builtin_expect(!!err, 0))"
                   " return -err; return 2;"),
            "then returns 5 | else returns 1");
  // One that is no variable's, or is made by a sign that is not followed.
  EXPECT_EQ(
      EndsOf("int err = 1;", "return ~err;", " outarg.nodeid = 1; return 0;"),
      "then goes on | else returns 0");
  // More than one end, none, and a loop.
  EXPECT_EQ(EndsOf("", "{ for (;;) raw(); }", " return 0;"),
            "then goes on | else returns 0");
  EXPECT_EQ(EndsOf("int n = 0;", "{ if (raw()) return -5; return 0; }",
                   " while (raw()) n = 1; return n;"),
            "then returns -EIO or 0 | else goes on");
  EXPECT_EQ(EndsOf("_Bool bad = 4;", "return bad;", " return 0;"),
            "then returns 1 | else returns 0");
}

// What may change a variable in a way that is not followed makes it unknown.
TEST(RepliesTest, AValueThatMayChangeIsNotKnown) {
  for (std::string_view change : {"err++;", "err += 1;", "take(&err);",
                                  R"(asm("" : "=r"(err));)", "err = raw();"}) {
    EXPECT_EQ(EndsOf("extern void take(int *); int err = -5;", "return 1;",
                     absl::StrCat(change, " return err;")),
              "then returns 1 | else goes on")
        << change;
  }
  EXPECT_EQ(EndsOf("static int err = -5;", "return 1;", " return err;"),
            "then returns 1 | else goes on");
}

// The inode is bad only where every path made it so.
TEST(RepliesTest, AnInodeIsBadOnEveryPath) {
  EXPECT_EQ(EndsOf("", "{ fuse_make_bad(inode); return raw(); }", " return 0;"),
            "then goes on, and the inode is bad | else returns 0");
  for (std::string_view then :
       {"{ if (raw()) fuse_make_bad(inode); return -5; }",
        "{ if (raw()) raw(); else fuse_make_bad(inode); return -5; }"}) {
    EXPECT_EQ(EndsOf("", then, " return 0;"),
              "then returns -EIO | else returns 0")
        << then;
  }
}

// A function with no value to return only says whether the inode is bad.
TEST(RepliesTest, AFunctionWithNoValueGoesOn) {
  EXPECT_THAT(
      RowsOf("void f(struct inode *inode, struct fuse_entry_out *o) {"
             " if (o->nodeid) { fuse_make_bad(inode); return; } raw(); }"),
      IsOkAndHolds(ElementsAre(
          Row("f reply#1 if `o->nodeid` | then goes on, and the inode is bad | "
              "else goes on"))));
}

// Whether a function with `body`, that has `o`, a reply, has a row.
absl::StatusOr<std::vector<std::string>> RowsIn(std::string_view others,
                                                std::string_view body) {
  return RowsOf(absl::StrCat(others, "int f(struct fuse_entry_out *o) { ", body,
                             " return 0; }"));
}

// What the daemon wrote is followed through what is given it.
TEST(RepliesTest, WhatIsMadeOfAReplyIsFollowed) {
  constexpr std::string_view kOthers =
      "static int twice(int n) { return 2 * n; }"
      "static int first(const char *s) { return s[0]; }"
      "struct holder { struct fuse_write_out out; struct inode *inode; };"
      "extern struct holder *held; enum { ONE = 1 };"
      "static struct inode *found(struct fuse_entry_out *o) {"
      " return ilookup5(o->nodeid, 0); }"
      "static int is_one(void) { return raw() == 1; }"
      "static long minus(struct fuse_entry_out *o) { return -o->nodeid; }";
  for (std::string_view body :
       {"unsigned long n = o->nodeid; if (n) return -5;",
        "unsigned long n; n = o->nodeid + 1; if (n) return -5;",
        "if (twice(o->nodeid) == 2) return -5;",
        "if (held->out.size > 4) return -5;",
        "if (strnlen((const char *)o, 4) == 4) return -5;",
        "if (memchr((const char *)o, 0, 4)) return -5;",
        "const char *at = memchr(o, 0, 4); if (at) return -5;",
        "const char *at = memchr((const void *)o, 0, 4); if (at) return -5;",
        "if (memchr(((struct fuse_dirent *)o)->name, 0, 4)) return 1;",
        "if (o->nodeid == ONE) return -5;",
        "held->out.size = o->nodeid; if (minus(o)) return -5;",
        "const char *at = memchr((const char *)o, 0, 4); if (at) return -5;",
        "if (({ unsigned long n = o->nodeid; n; })) return -5;",
        "if (is_old(ilookup5(o->nodeid, 0)) && o->nodeid) return -5;"}) {
    EXPECT_THAT(RowsIn(kOthers, body),
                IsOkAndHolds(Contains(HasSubstr(":f reply#1 if "))))
        << body;
  }
  // The kernel's own: an inode that was found by a node id, a size, and what a
  // parameter that no reply is given has.
  for (std::string_view body :
       {"struct inode *i = ilookup5(o->nodeid, 0); if (is_old(i)) return 1;",
        "if (is_old(found(o))) return 1;", "if (is_one()) return 1;",
        "if (sizeof(o->nodeid) == 8) return -5;", "if (raw()) return -5;",
        "if (first(\"\")) return -5;", "if (held->inode) return -5;"}) {
    EXPECT_THAT(RowsIn(kOthers, body), IsOkAndHolds(IsEmpty())) << body;
  }
}

// dev.c: how long what the daemon writes is, there alone; and its error, but
// not where it is handed on.
TEST(RepliesTest, TheLengthAndTheErrorOfAnAnswer) {
  constexpr std::string_view kWrite =
      "int f(struct iov_iter *from) { struct fuse_out_header oh;"
      " if (iov_iter_count(from) < sizeof(oh)) return -22;"
      " if (oh.error > 0) return -22; int err = oh.error;"
      " if (err) return -5; unsigned len = oh.len; if (len > 9) return -7;"
      " return 0; }";
  EXPECT_THAT(RowsOf(kWrite),
              IsOkAndHolds(ElementsAre(HasSubstr("if `oh.error > 0`"),
                                       HasSubstr("if `len > 9`"))));
  EXPECT_THAT(RowsOf(absl::StrCat("\n# 1 \"fs/fuse/dev.c\"\n", kWrite)),
              IsOkAndHolds(ElementsAre(
                  HasSubstr("reply#1 if `iov_iter_count(from) < sizeof(oh)`"),
                  HasSubstr("reply#2 if `oh.error > 0`"),
                  HasSubstr("reply#3 if `len > 9`"))));
}

// A condition whose sides come to the same, or that is no `if`, has a line too,
// of another kind.
TEST(RepliesTest, AConditionThatRefusesNothingIsListed) {
  constexpr std::string_view kBody =
      "int n = 0; if (0 && o->nodeid) return -5; if (o->nodeid == 1) n = raw();"
      " while (o->nodeid == 2) n = raw(); do n = raw(); while (o->nodeid == 3);"
      " for (; o->nodeid == 4;) n = raw(); for (;;) { if (raw()) break; }"
      " switch (o->nodeid) { default: n = raw(); }"
      " n = o->nodeid == 5 ? raw() : 1; n = o->nodeid ?: 1;"
      " n = o->nodeid ?: 2; return n;";
  EXPECT_THAT(
      RowsIn("", kBody),
      IsOkAndHolds(ElementsAre(
          Row("f asks `0 && o->nodeid`"), Row("f asks `o->nodeid == 1`"),
          Row("f asks `o->nodeid == 2`"), Row("f asks `o->nodeid == 3`"),
          Row("f asks `o->nodeid == 4`"), Row("f asks `o->nodeid == 5`"),
          Row("f asks `o->nodeid`, 3 times"))));
}

// The names that min() makes are numbered over a unit: not in a row.
TEST(RepliesTest, ANumberedNameIsNotInARow) {
  EXPECT_THAT(
      RowsIn("",
             "unsigned long __UNIQUE_ID_x = o->nodeid;"
             " if (__UNIQUE_ID_x > __SCHAR_MAX__) return -5;"),
      IsOkAndHolds(ElementsAre(Row("f reply#1 if `__UNIQUE_ID_x > "
                                   "__SCHAR_MAX__` | then returns -EIO | else "
                                   "returns 0"))));
}

// What a person read has a row of its own.
TEST(RepliesTest, ARuleThatWasReadIsARow) {
  ReadFunctions read = {{"open-id",
                         {.does = ReadFunction::Does::kRule,
                          .words = "the id is known; else EIO",
                          .sources = {"fs/fuse/a.c:f", "fs/fuse/b.c:g?"}}}};
  EXPECT_THAT(RowsOf("", read),
              IsOkAndHolds(ElementsAre("k rule open-id | fs/fuse/a.c:f "
                                       "fs/fuse/b.c:g? | the id is known; else "
                                       "EIO")));
}

// What is not followed, each a way for a rule to have no row (design: "The
// rules of a reply"): reply_rules_read.txt is for these.
TEST(RepliesTest, TheLimitsOfWhatIsFollowed) {
  constexpr std::string_view kOthers =
      "struct kept { unsigned long id; }; extern struct kept *kept;"
      "struct fuse_arg { unsigned size; }; extern struct fuse_arg *last;"
      "extern long setpos(unsigned long to); extern void put(int *to);";
  for (std::string_view body : {
           // A value kept in a struct of the kernel's own.
           "kept->id = o->nodeid; if (kept->id == 1) return -5;",
           // A helper outside fs/fuse that refuses.
           "return setpos(o->nodeid);",
           // A value stored through a pointer.
           "unsigned long n = 0, *p = &n; *p = o->nodeid; if (n) return -5;",
           // What is found by a value.
           "if (is_old(ilookup5(o->nodeid, 0))) return -5;",
           // A mask or a clamp that drops what the daemon said.
           "unsigned mode = o->attr.mode & 07777; raw(); return mode != 0;",
           "int n = o->attr.mode > 9 ? 9 : 1; raw(); return n != 0;",
           // An integer that is in no struct of the header, as an ioctl's.
           "int id = 0; put(&id); if (id <= 0) return -22;",
           // How long the last argument of an answer came out.
           "if (last->size > 4) return -5;",
       }) {
    absl::StatusOr<std::vector<std::string>> rows = RowsIn(kOthers, body);
    EXPECT_THAT(rows, IsOkAndHolds(Not(Contains(HasSubstr("| then returns")))))
        << body;
  }
}

// Who writes a struct of the header is said by its name, or by the list.
TEST(RepliesTest, AStructNobodyListedFails) {
  EXPECT_THAT(RowsOf("\n# 1 \"include/uapi/linux/fuse.h\"\n"
                     "struct fuse_new { int n; };"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("who writes a struct fuse_new?")));
}

}  // namespace
}  // namespace dcfs
