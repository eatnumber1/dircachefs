// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The analysis on small C sources made of the kernel's own patterns: each
// test names the pattern's origin and asserts the exact rows or the exact
// refusal. The obligations O1 to O8 are those of the design note; the test
// of each is named in the comment above it.
#include "tools/fuse_extract/analysis.h"

#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "clang/AST/ASTContext.h"
#include "clang/Analysis/CFG.h"
#include "clang/Basic/AttrKinds.h"
#include "clang/Frontend/ASTUnit.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis_fixture.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::UnorderedElementsAre;
using ::testing::UnorderedElementsAreArray;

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

// xattr.c's fuse_setxattr: a size by a guard on a field of the connection
// (fuse_i.h's fuse_conn::setxattr_ext), a name, a size from a parameter
// that the function never changes.
TEST(AnalysisTest, ATernarySizeGivesOneShapePerGuard) {
  std::string tail = ";cstr[name];eq[size]";
  EXPECT_THAT(
      RowsOf(R"(
long setxattr(struct fuse_mount *fm, const char *name, unsigned size) {
  struct fuse_args args = {};
  struct fuse_getattr_in inarg;
  args.opcode = FUSE_SETXATTR;
  args.in_numargs = 3;
  args.in_args[0].size = fm->fc->setxattr_ext ?
      sizeof(inarg) : FUSE_COMPAT_SETXATTR_IN_SIZE;
  args.in_args[1].size = strlen(name) + 1;
  args.in_args[1].value = name;
  args.in_args[2].size = size;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Derived("setxattr#1", "fuse_simple_request", "21[FUSE_SETXATTR]",
                  absl::StrCat("16[sizeof(inarg)]", tail), "-",
                  "fuse_conn.setxattr_ext"),
          Derived("setxattr#1", "fuse_simple_request", "21[FUSE_SETXATTR]",
                  absl::StrCat("8[FUSE_COMPAT_SETXATTR_IN_SIZE]", tail), "-",
                  "!(fuse_conn.setxattr_ext)")));
}

// xattr.c's fuse_getxattr: the reply is 8 bytes when `size` is 0, `size`
// bytes otherwise, and a size_t does not fit the 32-bit size (Fit). A site
// is derived whole or not at all: its derivable arm is a refusal too, or a
// reader of the derived rows alone would take the reply as always 8 bytes.
TEST(AnalysisTest, ASiteWithOneRefusedShapeIsRefusedWhole) {
  EXPECT_THAT(
      RowsOf(R"(
long arm(struct fuse_mount *fm, size_t size) {
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  args.out_args[0].size = size ? size : 8;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Refused("arm#1",
                  "out_args[0].size: `size` has values out_args[0].size "
                  "cannot hold",
                  "3[FUSE_GETATTR]"),
          WhollyRefused("arm#1", "fuse_simple_request", "3[FUSE_GETATTR]", "-",
                        "8", "opaque")));
}

constexpr char kXattr[] = R"(
struct fuse_setxattr_in { u32 size; u32 flags; u32 setxattr_flags; u32 pad; };
struct fuse_getxattr_in { u32 size; u32 padding; };
struct fuse_getxattr_out { u32 size; u32 padding; };
)";

// xattr.c's fuse_setxattr and fuse_getxattr: a size_t neither size holds in
// full is stored in the payload's size, or the reply's, and in a field of the
// first argument's struct, so both are the same 32 bits (O11).
TEST(AnalysisTest, ASizeThatIsAFieldOfTheFirstArgumentIsCounted) {
  std::string sent = "fuse_simple_request";
  std::string set = "21[FUSE_SETXATTR]";
  std::string get = "22";
  std::string payload = ";cstr[name];bytes[len == arg0.fuse_setxattr_in.size]";
  EXPECT_THAT(
      RowsOf(absl::StrCat(kXattr, R"(
int fuse_setxattr(struct fuse_mount *fm, const char *name, const void *value,
                  size_t size, int flags, unsigned int extra_flags) {
  struct fuse_args args = {};
  struct fuse_setxattr_in inarg;
  memset(&inarg, 0, sizeof(inarg));
  inarg.size = size;
  inarg.flags = flags;
  inarg.setxattr_flags = extra_flags;
  args.opcode = FUSE_SETXATTR;
  args.in_numargs = 3;
  args.in_args[0].size = fm->fc->setxattr_ext ?
      sizeof(inarg) : FUSE_COMPAT_SETXATTR_IN_SIZE;
  args.in_args[0].value = &inarg;
  args.in_args[1].size = strlen(name) + 1;
  args.in_args[1].value = name;
  args.in_args[2].size = size;
  args.in_args[2].value = value;
  return fuse_simple_request(fm, &args);
}
long fuse_getxattr(struct fuse_mount *fm, void *value, size_t size) {
  struct fuse_args args = {};
  struct fuse_getxattr_in inarg;
  struct fuse_getxattr_out outarg;
  memset(&inarg, 0, sizeof(inarg));
  inarg.size = size;
  args.opcode = 22;
  args.in_numargs = 1;
  args.in_args[0].size = sizeof(inarg);
  args.in_args[0].value = &inarg;
  args.out_numargs = 1;
  if (size) {
    args.out_argvar = 1;
    args.out_args[0].size = size;
    args.out_args[0].value = value;
  } else {
    args.out_args[0].size = sizeof(outarg);
    args.out_args[0].value = &outarg;
  }
  return fuse_simple_request(fm, &args);
})")),
      UnorderedElementsAre(
          Derived("fuse_setxattr#1", sent, set,
                  absl::StrCat("16[sizeof(inarg)]", payload), "-",
                  "fuse_conn.setxattr_ext"),
          Derived("fuse_setxattr#1", sent, set,
                  absl::StrCat("8[FUSE_COMPAT_SETXATTR_IN_SIZE]", payload), "-",
                  "!(fuse_conn.setxattr_ext)"),
          Derived("fuse_getxattr#1", sent, get, "8[sizeof(inarg)]",
                  "bytes[len == arg0.fuse_getxattr_in.size]", "opaque",
                  "flags=in_pages:0,out_pages:0,out_argvar:1,is_ext:0,"
                  "ext_idx:0,noreply:0,page_zeroing:0,page_replace:0"),
          Derived("fuse_getxattr#1", sent, get, "8[sizeof(inarg)]",
                  "8[sizeof(outarg)]",
                  "!(arg0.fuse_getxattr_in.size) && opaque")));
}

// A request whose first argument is `in` bytes of a struct whose field `count`
// holds `size`, and whose payload is `size` bytes, with `before` where the
// field is stored and `after` between the payload's size and the send.
std::string CountedPayload(std::string_view function, std::string_view before,
                           std::string_view after,
                           std::string_view in = "sizeof(in)",
                           std::string_view params = "") {
  return absl::StrCat("long ", function, "(struct fuse_mount *fm, size_t size",
                      params, R"() {
  struct fuse_args args = {};
  struct counted in;
  )",
                      before, R"(
  args.opcode = FUSE_SETXATTR;
  args.in_numargs = 2;
  args.in_args[0].size = )",
                      in, R"(;
  args.in_args[0].value = &in;
  args.in_args[1].size = size;
  )",
                      after, R"(
  return fuse_simple_request(fm, &args);
}
)");
}

constexpr char kCounted[] = R"(
#pragma clang diagnostic ignored "-Wint-conversion"
struct inner { u32 n; };
struct counted {
  u32 flags; u32 count; unsigned short narrow; int sign; u64 wide;
  union { u32 a; u32 b; }; struct inner in; u32 list[2]; void *pointer;
};
extern struct counted other;
void fill_counted(struct counted *c);
void look(const u32 *n);
void *memcpy(void *, const void *, unsigned long);
)";

// Everything a function may do with the first argument's struct that leaves
// the field the payload's length: other fields stored and read, whole and in
// parts, a memset before, sizeof, and a store on each path (O11).
TEST(AnalysisTest, APayloadIsCountedWhateverElseIsDoneToTheStruct) {
  std::string in = "48[sizeof(in)];bytes[len == arg0.counted.count]";
  std::string op = "21[FUSE_SETXATTR]";
  std::vector<std::string> rows;
  std::string code = kCounted;
  for (const auto &[function, before, after] :
       std::vector<std::tuple<std::string, std::string, std::string>>{
           {"others",
            "in.count = size; in.flags = 1; in.flags |= 2; in.sign++;",
            "in.wide = in.count + in.flags; size + sizeof(in.count);"},
           {"last_store", "in.count = 1; in = other; in.count = size;", ""},
           {"cleared",
            "in.count = 3; memset(&in, 0, sizeof(in)); "
            "in.count = size;",
            "{ struct counted copy = in; (void)copy; }"},
           {"parts", "in.in.n = 1; in.a = 2; in.count = size;", ""}}) {
    absl::StrAppend(&code, CountedPayload(function, before, after));
    rows.push_back(Derived(absl::StrCat(function, "#1"), "fuse_simple_request",
                           op, in, "-"));
  }
  absl::StrAppend(
      &code,
      CountedPayload("both_paths",
                     "if (fm) in.count = size; else in.count = size;", ""));
  rows.push_back(
      Derived("both_paths#1", "fuse_simple_request", op, in, "-", "opaque"));
  // A variable the size holds in full is named by the field too.
  absl::StrAppend(&code, CountedPayload("held_whole", "in.count = m;",
                                        "args.in_args[1].size = m; "
                                        "(void)args.out_args[0].size;",
                                        "sizeof(in)", ", u32 m"));
  rows.push_back(Derived("held_whole#1", "fuse_simple_request", op, in, "-"));
  EXPECT_THAT(RowsOf(code), UnorderedElementsAreArray(rows));
}

// What makes the field another number than the payload's length, or not known
// to be the same: each refuses the size as before (O11).
TEST(AnalysisTest, ASizeIsCountedOnlyByAFieldThatHoldsIt) {
  std::string_view set = "in.count = size;";
  std::string code = absl::StrCat(kCounted, R"(
static void peek(struct fuse_args *args) {
  *(u32 *)args->in_args[0].value = 1;
}
static void deeper(struct fuse_args *args) { peek(args); }
static void with(struct fuse_args *args, struct counted *c) { c->count = 1; }
)");
  std::vector<std::string> rows;
  auto refused = [&](std::string_view function, std::string_view body) {
    absl::StrAppend(&code, body);
    rows.push_back(Refused(absl::StrCat(function, "#1"),
                           "in_args[1].size: `size` has values "
                           "in_args[1].size cannot hold",
                           "21[FUSE_SETXATTR]"));
  };
  for (const auto &[function, before, after] : std::vector<
           std::tuple<std::string_view, std::string_view, std::string_view>>{
           // Another value, or none, in the field.
           {"unset", "", ""},
           {"constant", "in.count = 8;", ""},
           {"computed", "in.count = size + 1;", ""},
           {"added", "in.count += size;", ""},
           {"cast", "in.count = (unsigned char)size;", ""},
           {"another_size", "size_t n = fm != 0; in.count = n;", ""},
           {"unsigned_again", "u32 n = size; n++; in.count = n;", ""},
           // A field C converts the size to other bits in.
           {"narrow", "in.narrow = size;", ""},
           {"sign", "in.sign = size;", ""},
           {"wide", "in.wide = size;", ""},
           {"pointer", "in.pointer = size;", ""},
           // A field that is no field of the struct itself.
           {"nested", "in.in.n = size;", ""},
           {"overlaid", "in.a = size;", ""},
           {"listed", "in.list[0] = size;", ""},
           // Changed between its store and the send.
           {"cleared_after", set, "in.count = 0;"},
           {"incremented", set, "in.count++;"},
           {"masked", set, "in.count &= 7;"},
           {"whole", set, "in = other;"},
           {"memset_after", set, "memset(&in, 0, sizeof(in));"},
           {"part_after", set, "in.in.n = 0;"},
           {"one_path", "if (fm) in.count = size;", ""},
           {"one_path_after", set, "if (fm) in.count = 0;"},
           {"in_a_loop", set, "while (fm->fc) { in.count = 0; }"},
           // Reached by an alias, before or after.
           {"field_address", set, "look(&in.count);"},
           {"struct_address", set, "fill_counted(&in);"},
           {"kept_address", "struct counted *p = &in; in.count = size;",
            "p->count = 0;"},
           {"kept_memset",
            "struct counted *p = memset(&in, 0, 0); in.count = size;",
            "p->count = 0;"},
           {"array", set, "look(in.list);"},
           {"memset_value", set, "memset(&other, &in, 1);"},
           {"with_object", set, "with(&args, &in);"},
           {"stored_elsewhere", set, "args.out_args[0].size = &in;"},
           {"two_values",
            "size_t m = fm != 0; "
            "if (fm) in.count = size; else in.count = m;",
            ""},
           {"copied_over", set, "memcpy(&in, &other, sizeof(in));"},
           {"from_it", set, "memcpy(&other, &in, sizeof(in));"},
           {"assembled", set, R"(asm("" : "+m"(in));)"},
           {"in_a_bracket", set, "fm += &in - &other;"},
           {"kept_store", set,
            "const void *p = (args.in_args[1].value = &in);"},
           {"out_value", set, "args.out_args[0].value = &in;"},
           {"through_value", set, "*(u32 *)args.in_args[0].value = 1;"},
           {"through_element", set,
            "struct fuse_in_arg e = args.in_args[0]; *(u32 *)e.value = 1;"},
           {"through_reply", set,
            "struct fuse_arg e = args.out_args[0]; *(u32 *)e.value = 1;"},
           {"through_object", set,
            "struct fuse_args e = args; *(u32 *)e.in_args[0].value = 1;"},
           {"through_callee", set, "peek(&args);"},
           {"through_two", set, "deeper(&args);"},
           // The store may not happen, or in another order.
           {"unevaluated", "(void)__builtin_constant_p(in.count = size);", ""},
           {"no_element", set,
            "(void)_Generic(0, int: 0, default: in.count = 0);"},
           {"unordered", set, "fm += (in.count = 0) + (in.count = size);"},
           // Another struct, or none, is the first argument.
           {"another_struct", set, "args.in_args[0].value = &other;"},
           {"no_value", set, "args.in_args[0].value = 0;"},
           {"moved_on", set,
            "struct counted later; args.in_args[0].value = &later;"},
           {"not_sent", set, "args.in_args[0].size = 7;"},
       }) {
    refused(function, CountedPayload(function, before, after));
  }
  // A first argument whose size is not known to cover the field, and a union,
  // whose other member may be stored.
  refused("unknown_first",
          CountedPayload("unknown_first", set, "", "first", ", u32 first"));
  refused("a_union", R"(
long a_union(struct fuse_mount *fm, size_t size) {
  struct fuse_args args = {};
  union { u32 count; u32 other; } in;
  in.count = size;
  in.other = 0;
  args.opcode = FUSE_SETXATTR;
  args.in_numargs = 2;
  args.in_args[0].size = sizeof(in);
  args.in_args[0].value = &in;
  args.in_args[1].size = size;
  return fuse_simple_request(fm, &args);
})");
  // The struct begins anew each time its declaration is reached, which here is
  // only ever after the store.
  refused("jumped", R"(
long jumped(struct fuse_mount *fm, size_t size) {
  struct fuse_args args = {};
  goto inside;
again:;
  struct counted in = {};
  if (size) goto send;
inside:
  in.count = size;
  if (fm) goto again;
send:
  args.opcode = FUSE_SETXATTR;
  args.in_numargs = 2;
  args.in_args[0].size = sizeof(in);
  args.in_args[0].value = &in;
  args.in_args[1].size = size;
  return fuse_simple_request(fm, &args);
})");
  // A reply's size where no first argument is sent.
  absl::StrAppend(&code, R"(
long none_sent(struct fuse_mount *fm, size_t size) {
  struct fuse_args args = {};
  struct counted in;
  in.count = size;
  args.opcode = FUSE_SETXATTR;
  args.in_args[0].size = sizeof(in);
  args.in_args[0].value = &in;
  args.out_numargs = 1;
  args.out_args[0].size = size;
  return fuse_simple_request(fm, &args);
})");
  rows.push_back(Refused("none_sent#1",
                         "out_args[0].size: `size` has values "
                         "out_args[0].size cannot hold",
                         "21[FUSE_SETXATTR]"));
  EXPECT_THAT(RowsOf(code), UnorderedElementsAreArray(rows));
}

// A post-funnel stage is not applied, but it is given the object, and may
// store through the address of the first argument's struct: one whose effect is
// not derived, or that a function it calls gives the object back to, leaves the
// struct unknown (ValuesUsed).
TEST(AnalysisTest, AStageThatMayLoadAValueLeavesTheStructUnknown) {
  std::string code = absl::StrCat(
      kPrelude, kCounted, R"(
struct fuse_args *kept;
void leaks(struct fuse_args *args) { kept = args; }
void again(struct fuse_args *args);
static void round(struct fuse_args *args) { again(args); }
void again(struct fuse_args *args) { round(args); }
)",
      CountedPayload("leaked", "in.count = size;", "leaks(&args);"),
      CountedPayload("in_a_round", "in.count = size;", "again(&args);"));
  SliceOptions options = KernelStages();
  options.stages.insert("leaks");
  options.stages.insert("again");
  std::vector<SourceFile> files = {{.name = "fs/fuse/fixture.c", .code = code}};
  std::string why =
      "in_args[1].size: `size` has values in_args[1].size cannot hold";
  EXPECT_THAT(RowsOfSources(files, options),
              IsOkAndHolds(UnorderedElementsAre(
                  Refused("leaked#1", why, "21[FUSE_SETXATTR]"),
                  Refused("in_a_round#1", why, "21[FUSE_SETXATTR]"))));
}

// The kernel's static_assert and BUILD_BUG_ON_ZERO in a function body
// (fs/fuse/dir.c and others): the declaration's message is a string literal
// that Clang gives no type, which the census must not ask the type of.
TEST(AnalysisTest, AStaticAssertInAFunctionIsNotAnExpressionWithAType) {
  EXPECT_THAT(RowsOf(R"(
long asserted(struct fuse_mount *fm) {
  struct fuse_args args = {};
  _Static_assert(sizeof(struct fuse_getattr_in) == 16, "the size is the ABI");
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = 4;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(Derived("asserted#1", "fuse_simple_request",
                                           "1[FUSE_LOOKUP]", "4", "-")));
}

// A branch is a guard on the shapes it makes, and a path no execution takes
// is a path all the same (O4: every CFG path). A condition that is not a
// field of the connection is opaque.
TEST(AnalysisTest, ABranchAndAnImpossiblePathAreBothShapes) {
  EXPECT_THAT(RowsOf(R"(
long branch(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = 4;
  if (fm->fc->minor)
    args.in_numargs = 2;
  if (0)
    args.in_numargs = 3;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(
                  Derived("branch#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                          "4", "-", "!(fuse_conn.minor) && opaque"),
                  Derived("branch#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                          "4;0[{}]", "-", "fuse_conn.minor && opaque"),
                  Derived("branch#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                          "4;0[{}];0[{}]", "-", "opaque")));
}

// The escape row of `function`'s object `args`, and the row of its first
// send after the escape, which the escape made Top.
std::vector<std::string> Escaped(std::string_view function,
                                 std::string_view why) {
  return {Refused(function, absl::StrCat("the object `args` escapes: ", why)),
          Refused(absl::StrCat(function, "#1"),
                  absl::StrCat("opcode: the object escapes: ", why))};
}

std::string NotListed(std::string_view text, std::string_view kind) {
  return absl::StrCat("the function is not analysed: `", text,
                      "` is of a kind the analysis does not list: ", kind);
}

// The rows of a function with a kind of C that is not listed (kinds.h): its
// own, and those of its object `args` and of its one send.
std::vector<std::string> NotListedRows(std::string_view function,
                                       std::string_view text,
                                       std::string_view kind) {
  std::string why = NotListed(text, kind);
  std::vector<std::string> rows = Escaped(function, why);
  rows.push_back(Refused(function, why));
  return rows;
}

// Every row of `parts`.
std::vector<std::string> AllOf(std::vector<std::vector<std::string>> parts) {
  std::vector<std::string> rows;
  for (std::vector<std::string> &part : parts) {
    rows.insert(rows.end(), std::make_move_iterator(part.begin()),
                std::make_move_iterator(part.end()));
  }
  return rows;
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

// The flags of a row whose element `index` is an extension.
std::string ExtensionFlags(int index) {
  return absl::StrCat(
      "flags=in_pages:0,out_pages:0,out_argvar:0,is_ext:1,ext_idx:", index,
      ",noreply:0,page_zeroing:0,page_replace:0");
}

// A function that sends a FUSE_CREATE of two elements, 16 and 4 bytes, after
// the statements `between`.
std::string Extended(std::string_view function, std::string_view between,
                     std::string_view params = ", struct fuse_in_arg ext") {
  return absl::StrCat("long ", function, "(struct fuse_mount *fm", params,
                      R"() {
  struct fuse_args args = {};
  args.opcode = FUSE_CREATE;
  args.in_numargs = 2;
  args.in_args[0].size = 16;
  args.in_args[1].size = 4;
  )",
                      between, R"(
  return fuse_simple_request(fm, &args);
}
)");
}

// dir.c's get_create_ext, with what the kernel's WARN_ON and ARRAY_SIZE expand
// to (v7.3-rc7, include/linux/array_size.h, compiler.h): the callee stores the
// count it finds plus one, and copies a whole element of a computed size at the
// index it found. Run from its caller's shape, the count and the index are
// constants, and the element is the extension, for the shape says so (O12,
// O13). Without the extension the row is the caller's.
TEST(AnalysisTest, AWholeElementCopyIsTheExtensionOnlyWhereTheShapeSaysSo) {
  std::string op = "35[FUSE_CREATE]";
  std::string copied =
      "in_args[1].size: a whole element is copied by `args.in_args[1] = ext`";
  std::string sent = "fuse_simple_request";
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          R"(
void kfree(const void *);
int security(struct fuse_in_arg *ext);
static int get_create_ext(struct fuse_args *args) {
  struct fuse_in_arg ext = { .size = 0, .value = 0 };
  int err = security(&ext);
  if (!err && ext.size) {
    ({
      int warned = !!(args->in_numargs >=
          (sizeof(args->in_args) / sizeof((args->in_args)[0]) +
           ((int)sizeof(struct {
             _Static_assert(!(__builtin_types_compatible_p(
                 typeof((args->in_args)), typeof(&(args->in_args)[0]))),
                 "must be array"); }))));
      if (__builtin_expect(!!(warned), 0)) asm volatile("ud2");
      __builtin_expect(!!(warned), 0);
    });
    args->is_ext = 1;
    args->ext_idx = args->in_numargs++;
    args->in_args[args->ext_idx] = ext;
  } else {
    kfree(ext.value);
  }
  return err;
}
static void free_ext_value(struct fuse_args *args) {
  if (args->is_ext)
    kfree(args->in_args[args->ext_idx].value);
}
)",
          Extended("create", "if (get_create_ext(&args)) return -1;"),
          R"(
long freed(struct fuse_mount *fm) {
  struct fuse_args args = {};
  long err;
  args.opcode = FUSE_CREATE;
  get_create_ext(&args);
  err = fuse_simple_request(fm, &args);
  free_ext_value(&args);
  return err;
})",
          // A copy the shape does not call the extension: no flag, another
          // index, and an index that is no element.
          Extended("no_flag", "args.ext_idx = 1; args.in_args[1] = ext;"),
          Extended("elsewhere", "args.is_ext = 1; args.in_args[1] = ext;"),
          Extended("after_stage",
                   "args.is_ext = 1; args.ext_idx = 1; "
                   "fuse_adjust_compat(fm->fc, &args); "
                   "args.in_args[1] = ext;"),
          Extended("no_flag_known",
                   "args.is_ext = fm->fc->minor; "
                   "args.ext_idx = 1; "
                   "args.in_args[1] = ext;"))),
      UnorderedElementsAre(
          Derived("create#1", sent, op, "16;4", "-", "opaque"),
          Derived("create#1", sent, op, "16;4;ext[ext]", "-", "opaque",
                  ExtensionFlags(2)),
          Derived("freed#1", sent, op, "-", "-"),
          Derived("freed#1", sent, op, "ext[ext]", "-", "opaque",
                  ExtensionFlags(0)),
          Refused("no_flag#1", copied, op), Refused("elsewhere#1", copied, op),
          Refused("after_stage#1", copied, op),
          Refused("no_flag_known#1",
                  "is_ext: `fm->fc->minor` is not a constant, strlen+1 or a "
                  "variable the function never changes",
                  op)));
}

// An index the object itself holds is the element that slot names, when it is
// a constant within the array and nothing in the statement may change it; and
// the value of `x++` is what x had (O13).
TEST(AnalysisTest, AnIndexReadFromTheObjectIsItsElement) {
  std::string op = "35[FUSE_CREATE]";
  std::string sent = "fuse_simple_request";
  auto no_index = [&](std::string_view function, std::string_view text) {
    return Refused(absl::StrCat(function, "#1"),
                   absl::StrCat("in_args[0].size: `", text,
                                "` stores at an index the analysis cannot "
                                "evaluate"),
                   op);
  };
  std::string flags =
      "flags=in_pages:0,out_pages:0,out_argvar:0,is_ext:0,ext_idx:";
  std::string rest = ",noreply:0,page_zeroing:0,page_replace:0";
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          R"(
static unsigned moves(struct fuse_args *args) {
  args->ext_idx = 0;
  return 7;
}
)",
          Extended("one",
                   "args.ext_idx = 1; args.in_args[args.ext_idx].size "
                   "= 8;"),
          Extended("reply",
                   "args.out_numargs = 1; "
                   "args.out_args[args.ext_idx].size = 8;"),
          Extended("old_value", "args.ext_idx = args.in_numargs++;"),
          Extended("old_value_down", "args.ext_idx = args.in_numargs--;"),
          Extended("new_value", "args.ext_idx = ++args.in_numargs;"),
          Extended("other_count", "args.ext_idx = c++;", ", int c"),
          Extended("unknown_count", "args.ext_idx = args.in_args[c].size++;",
                   ", int c"),
          Extended("unknown_value",
                   "args.in_pages = args.in_numargs = c; "
                   "args.ext_idx = args.in_pages++;",
                   ", int c"),
          Extended("reply_copied",
                   "args.out_numargs = 1; "
                   "args.out_args[0] = o;",
                   ", struct fuse_arg o"),
          Extended("past",
                   "args.ext_idx = 4; args.in_args[args.ext_idx].size "
                   "= 8;"),
          Extended("unknown",
                   "args.ext_idx = fm->fc->minor; "
                   "args.in_args[args.ext_idx].size = 8;"),
          Extended("other_object",
                   "args.ext_idx = 1; "
                   "args.in_args[other->ext_idx].size = 8;",
                   ", struct fuse_args *other"),
          Extended("no_slot", "args.in_args[args.uid].size = 8;"),
          Extended("moved",
                   "args.ext_idx = 1; "
                   "args.in_args[args.ext_idx].size = moves(&args);"),
          Extended("raised",
                   "args.ext_idx = 1; "
                   "args.in_args[args.ext_idx].size++;"))),
      UnorderedElementsAre(
          Derived("one#1", sent, op, "16;8", "-", "-",
                  absl::StrCat(flags, 1, rest)),
          Derived("reply#1", sent, op, "16;4", "8"),
          Derived("old_value#1", sent, op, "16;4;0[{}]", "-", "-",
                  absl::StrCat(flags, 2, rest)),
          Derived("old_value_down#1", sent, op, "16", "-", "-",
                  absl::StrCat(flags, 2, rest)),
          Refused("new_value#1",
                  "ext_idx: `++args.in_numargs` is not a constant, strlen+1 "
                  "or a variable the function never changes",
                  op),
          Refused("other_count#1",
                  "ext_idx: `c++` is not a constant, strlen+1 or a variable "
                  "the function never changes",
                  op),
          Refused("unknown_count#1",
                  "ext_idx: `args.in_args[c].size++` is not a constant, "
                  "strlen+1 or a variable the function never changes",
                  op),
          Refused("unknown_value#1",
                  "in_numargs: `c` is a parameter: the values its callers "
                  "give are not derived",
                  op),
          Refused("reply_copied#1",
                  "out_args[0].size: a whole element is copied by "
                  "`args.out_args[0] = o`",
                  op),
          no_index("past", "args.in_args[args.ext_idx].size = 8"),
          Refused("unknown#1",
                  "ext_idx: `fm->fc->minor` is not a constant, strlen+1 or a "
                  "variable the function never changes",
                  op),
          no_index("other_object", "args.in_args[other->ext_idx].size = 8"),
          no_index("no_slot", "args.in_args[args.uid].size = 8"),
          no_index("moved", "args.in_args[args.ext_idx].size = moves(&args)"),
          Derived("raised#1", sent, op,
                  "16;5[args.in_args[args.ext_idx]"
                  ".size++]",
                  "-", "-", absl::StrCat(flags, 1, rest))));
}

// A callee sees the object as its caller left it, each shape by itself, and
// at each of its calls: a count it adds one to is the caller's (O13).
TEST(AnalysisTest, ACalleeSeesItsCallersShape) {
  std::string op = "35[FUSE_CREATE]";
  std::string sent = "fuse_simple_request";
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          R"(
static void add(struct fuse_args *args) { args->in_numargs++; }
static void add_two(struct fuse_args *args) { add(args); add(args); }
static long add_and_send(struct fuse_mount *fm, struct fuse_args *args) {
  add(args);
  return fuse_simple_request(fm, args);
}
)",
          Extended("twice", "add(&args); add(&args);"),
          Extended("nested", "add_two(&args);"),
          Extended("branches",
                   "if (ext.size) args.in_numargs = 0; "
                   "add(&args);"),
          Extended("unknown", "args.in_numargs = ext.size; add(&args);"),
          R"(
long through(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_CREATE;
  return add_and_send(fm, &args);
})")),
      UnorderedElementsAre(
          Derived("twice#1", sent, op, "16;4;0[{}];0[{}]", "-"),
          Derived("nested#1", sent, op, "16;4;0[{}];0[{}]", "-"),
          Derived("branches#1", sent, op, "16", "-", "opaque"),
          Derived("branches#1", sent, op, "16;4;0[{}]", "-", "opaque"),
          Refused("unknown#1",
                  "in_numargs: `args->in_numargs++` changes a value that is "
                  "not a constant",
                  op),
          Derived("through#1", "add_and_send", op, "0[{}]", "-")));
}

// A reference in an operand of sizeof or alignof, or in a typeof, is no use of
// the object, whatever it stands in: C evaluates none, and a store there is no
// store. Beside the operand, and in an index of the array whose size is taken
// when the type is variably modified, it is one (O12).
TEST(AnalysisTest, AnOperandThatIsNotEvaluatedIsNoUse) {
  std::string op = "35[FUSE_CREATE]";
  std::string sent = "fuse_simple_request";
  std::vector<std::string> rows;
  std::string code;
  for (const auto &[function, between] :
       std::vector<std::pair<std::string_view, std::string_view>>{
           {"of_object", "typeof(args) *p = 0; (void)p;"},
           {"of_array", "typeof(args.in_args) *p = 0; (void)p;"},
           {"of_element", "typeof(args.in_args[0]) *p = 0; (void)p;"},
           {"of_address", "typeof(&args.in_args[0]) p = 0; (void)p;"},
           {"of_field", "typeof(args.opcode) *p = 0; (void)p;"},
           {"of_store", "typeof(args.in_numargs++) n = 0; (void)n;"},
           {"of_sent", "typeof(unknown_fill(&args)) *p = 0; (void)p;"},
           {"sized", "(void)sizeof(args.in_numargs++);"},
           {"sized_pointer", "(void)sizeof(&args);"},
           {"aligned", "(void)__alignof__(args.in_args);"},
           {"in_the_type", "(void)sizeof(typeof(args.in_numargs++));"},
           {"statement",
            "(void)sizeof(({ struct fuse_args *p = &args; "
            "p->in_numargs; }));"},
           {"indexing", "(void)(&ext)[__alignof__(args.in_args) - 8];"}}) {
    absl::StrAppend(&code, Extended(function, between));
    rows.push_back(
        Derived(absl::StrCat(function, "#1"), sent, op, "16;4", "-"));
  }
  absl::StrAppend(
      &code, Extended("beside", "(void)(sizeof(args) + args.in_numargs++);"),
      Extended("index_kept", "(void)&args.in_args[sizeof(args.opcode) - 4];"),
      Extended("varies",
               "char buf[ext.size]; "
               "(void)sizeof(buf[args.in_numargs++]);"));
  rows.push_back(Derived("beside#1", sent, op, "16;4;0[{}]", "-"));
  for (std::vector<std::string> &refused :
       std::vector<std::vector<std::string>>{
           Escaped("index_kept",
                   "`&args.in_args[sizeof(args.opcode) - 4]` takes the "
                   "address of an element"),
           NotListedRows("varies", "buf", "type VariableArray")}) {
    rows.insert(rows.end(), refused.begin(), refused.end());
  }
  EXPECT_THAT(RowsOf(code), UnorderedElementsAreArray(rows));
}

// file.c's __fuse_copy_file_range: a backward goto re-stores the opcode and
// the reply's size after the send, and the send runs again (O4: a fixpoint
// over the loop). The fields the fallback does not store again are what they
// were before the first send, as nobody else stores in them (O21).
TEST(AnalysisTest, AGotoBackAfterASendIsAFixpoint) {
  EXPECT_THAT(RowsOf(R"(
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
                          "48[FUSE_COPY_FILE_RANGE_64]", "40", "8", "opaque"),
                  Derived("copy#1", "fuse_simple_request",
                          "47[FUSE_COPY_FILE_RANGE]", "40", "24", "opaque")));
}

// A store after a send and a second send: of what others may store in while the
// first waits, here one field, the second sees only what was stored after the
// first (O7, O21).
TEST(AnalysisTest, ASecondSendSeesOnlyTheStoresAfterTheFirst) {
  EXPECT_THAT(
      RowsOf(R"(
long reached_by_others(struct fuse_mount *fm, struct fuse_args **p) {
  (*p)->in_numargs = 1;
  return fuse_simple_request(fm, *p);
}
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
                  "in_numargs: a request had the object, and others may store "
                  "in it, in fs/fuse/fixture.c:reached_by_others: "
                  "`(*p)->in_numargs = 1`",
                  "3[FUSE_GETATTR]"),
          Refused("reached_by_others#1",
                  "`fuse_simple_request(fm, *p)` sends `*p`, which is not a "
                  "local struct fuse_args or a parameter")));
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
// it sends (the funnel's own stores are part of its summary, O3). A retry with
// no input keeps the in_pages of the send before it, which nobody else stores
// in (O21).
TEST(AnalysisTest, ARetryLoopWithAnIncrementAndASendInACallee) {
  std::string flags =
      "flags=in_pages:0,out_pages:1,out_argvar:1,is_ext:0,ext_idx:0,"
      "noreply:0,page_zeroing:0,page_replace:0";
  std::string paged =
      "flags=in_pages:1,out_pages:1,out_argvar:1,is_ext:0,ext_idx:0,"
      "noreply:0,page_zeroing:0,page_replace:0";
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
                          "32;16", "opaque", flags),
                  Derived("ioctl#1", "fuse_send_ioctl", "39[FUSE_IOCTL]", "32",
                          "32;16", "opaque", paged),
                  Derived("ioctl#1", "fuse_send_ioctl", "39[FUSE_IOCTL]",
                          "32;eq[in_size]", "32;16", "opaque", paged)));
}

// file.c's fuse_file_put sends `&ra->args`, by a pointer it reads from a
// struct: a send of an object the analysis does not follow is a row that says
// so (O3, the funnel closure).
TEST(AnalysisTest, ASendOfAnObjectThatIsNotARootIsARow) {
  EXPECT_THAT(
      RowsOf(absl::StrCat(kSendIoctl, R"(
struct fuse_release_args { struct fuse_args args; void *inode; };
struct fuse_file { struct fuse_release_args *release_args; };
long file_put(struct fuse_mount *fm, struct fuse_file *ff) {
  struct fuse_release_args *ra = ff->release_args;
  ra->args.opcode = FUSE_IOCTL;
  return fuse_send_ioctl(fm, &ra->args);
})")),
      UnorderedElementsAre(Refused(
          "file_put#1",
          "`fuse_send_ioctl(fm, &ra->args)` sends `&ra->args`, which is not a "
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

// include/linux/bitops.h's __check_bitop_pr: a function named in a typeof,
// whose parent is a type, not a statement. It is not a call, so it stays
// counted as taken (a row for a sender, none for the others).
TEST(AnalysisTest, AFunctionNamedInATypeofIsNotACall) {
  EXPECT_THAT(RowsOf(R"(
void other(int);
_Static_assert(__builtin_types_compatible_p(typeof(other), void(int)), "");
_Static_assert(__builtin_types_compatible_p(
    typeof(__fuse_simple_request),
    long(struct fuse_mount *, struct fuse_args *)), "");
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
  EXPECT_THAT(RowsOf(R"(
long of_a_field(struct fuse_mount *fm) {
  struct fuse_args args = {};
  asm volatile("" : "+m"(args.opcode));
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(
                  Escaped("of_a_field",
                          "`asm volatile(\"\" : \"+m\"(args.opcode))` takes "
                          "the address of a field")));
}

// A pointer to the object held in a local that may point elsewhere too is not
// followed: it is an escape, not a lost store.
TEST(AnalysisTest, APointerLocalToTheObjectIsAnEscape) {
  EXPECT_THAT(
      RowsOf(R"(
long alias(struct fuse_mount *fm, struct fuse_args *other) {
  struct fuse_args args = {};
  struct fuse_args *p = &args;
  if (other)
    p = other;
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

// A function that is twice on the chain of calls the object is passed down has
// two frames with one set of variables, so a value of the first would be taken
// for the second's and replaced by its arguments: `itself` is sent with
// FUSE_OPEN and 8 bytes, never with the 99 and 4 its inner call gives. By
// itself, by another function, or by each of its two parameters, it is an
// escape (O14).
TEST(AnalysisTest, AFunctionTwiceOnTheChainOfCallsIsAnEscape) {
  auto back = [](std::string_view call, std::string_view callee,
                 std::string_view first) {
    return absl::StrCat("`", call, "` passes it to ", callee,
                        ": the calls it makes lead back to ", first,
                        ", whose two runs the analysis does not tell apart");
  };
  std::string by_each = back("each(0, a, 4)", "each", "each");
  EXPECT_THAT(
      RowsOf(R"(
long itself(struct fuse_mount *fm, struct fuse_args *a, int op, unsigned n) {
  struct fuse_args args = {};
  if (n == 4) {
    a->in_numargs = 1;
    return 0;
  }
  args.opcode = op;
  args.in_args[0].size = n;
  itself(fm, &args, 99, 4);
  return fuse_simple_request(fm, &args);
}
long calls_itself(struct fuse_mount *fm) { return itself(fm, 0, FUSE_OPEN, 8); }
long outer(struct fuse_mount *fm, struct fuse_args *a, int op, unsigned n);
static void between(struct fuse_mount *fm, struct fuse_args *a) {
  outer(fm, a, 99, 4);
}
long outer(struct fuse_mount *fm, struct fuse_args *a, int op, unsigned n) {
  struct fuse_args args = {};
  if (n == 4) {
    a->in_numargs = 1;
    return 0;
  }
  args.opcode = op;
  args.in_args[0].size = n;
  between(fm, &args);
  return fuse_simple_request(fm, &args);
}
long calls_outer(struct fuse_mount *fm) { return outer(fm, 0, FUSE_OPEN, 8); }
static void each(struct fuse_args *a, struct fuse_args *b, unsigned n) {
  if (n == 8) {
    a->in_args[0].size = n;
    each(0, a, 4);
    return;
  }
  b->in_numargs = 1;
}
long calls_each(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_OPEN;
  each(&args, 0, 8);
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAreArray(AllOf(
          {Escaped("itself",
                   back("itself(fm, &args, 99, 4)", "itself", "itself")),
           Escaped("outer", back("between(fm, &args)", "between", "outer")),
           Escaped("calls_each",
                   absl::StrCat("`each(&args, 0, 8)` passes it to each: ",
                                by_each)),
           {Refused("each",
                    absl::StrCat("`each(0, a, 4)` sends `0`, which is not a "
                                 "local struct fuse_args or a parameter, to "
                                 "each, whose effect is not derived: ",
                                 by_each))}})));
}

// A row of `site` whose op a call of its function gives, in `caller`.
std::string DerivedFor(std::string_view site, std::string_view caller,
                       std::string_view op, std::string_view in,
                       std::string_view guard = "-") {
  std::string via =
      absl::StrCat("fuse_simple_request | caller=fs/fuse/", caller);
  return Derived(site, via, op, in, "-", guard);
}

// file.c's fuse_send_open and dir.c's fuse_rename_common: the opcode is a
// parameter, which its callers give (file.c's fuse_file_open, `isdir ?
// FUSE_OPENDIR : FUSE_OPEN`), and the struct's size another. The site has a
// row for each call and each value of its arguments, in any unit (O15).
TEST(AnalysisTest, AnOpcodeFromAParameterIsARowForEachCall) {
  std::string common = R"(
long fuse_rename_common(struct fuse_mount *fm, const char *name, int opcode,
                        size_t argsize);
long fuse_send_open(struct fuse_mount *fm, int opcode);
)";
  EXPECT_THAT(
      RowsOfFiles(
          {{.name = "fs/fuse/fixture.c", .code = absl::StrCat(common, R"(
long fuse_send_open(struct fuse_mount *fm, int opcode) {
  struct fuse_args args = {};
  args.opcode = opcode;
  args.in_numargs = 1;
  args.in_args[0].size = 8;
  return fuse_simple_request(fm, &args);
}
long fuse_file_open(struct fuse_mount *fm, int isdir) {
  int opcode = isdir ? FUSE_OPENDIR : FUSE_OPEN;
  return fuse_send_open(fm, opcode);
}
long fuse_rename_common(struct fuse_mount *fm, const char *name, int opcode,
                        size_t argsize) {
  struct fuse_args args = {};
  args.opcode = opcode;
  args.in_numargs = 2;
  args.in_args[0].size = argsize;
  args.in_args[1].size = strlen(name) + 1;
  args.in_args[1].value = name;
  return fuse_simple_request(fm, &args);
})")},
           {.name = "fs/fuse/other.c", .code = absl::StrCat(common, R"(
long fuse_rename2(struct fuse_mount *fm, const char *to, unsigned flags) {
  if (flags)
    return fuse_rename_common(fm, to, 45, 16);
  (void)sizeof(fuse_rename_common(fm, to, 99, 16));
  return fuse_rename_common(fm, to, 12, 8);
}
long opens(struct fuse_mount *fm) { return fuse_send_open(fm, FUSE_OPEN); }
)")}}),
      UnorderedElementsAre(
          DerivedFor("fuse_send_open#1", "fixture.c:fuse_file_open#1",
                     "27[FUSE_OPENDIR]", "8", "opaque"),
          DerivedFor("fuse_send_open#1", "fixture.c:fuse_file_open#1",
                     "14[FUSE_OPEN]", "8", "opaque"),
          DerivedFor("fuse_send_open#1", "other.c:opens#1", "14[FUSE_OPEN]",
                     "8"),
          DerivedFor("fuse_rename_common#1", "other.c:fuse_rename2#1", "45",
                     "16;cstr[name]"),
          DerivedFor("fuse_rename_common#1", "other.c:fuse_rename2#2", "12",
                     "8;cstr[name]")));
}

// A call that gives no constant, a function whose address is taken, one no
// unit calls, and a call by another declaration of its symbol: each refuses
// the site, all its calls (O15).
TEST(AnalysisTest, AnOpcodeNoCallGivesAConstantForIsRefused) {
  auto sender = [](std::string_view name) {
    return absl::StrCat("long ", name, R"((struct fuse_mount *fm, int op) {
  struct fuse_args args = {};
  args.opcode = op;
  return fuse_simple_request(fm, &args);
}
)");
  };
  auto why = [](std::string_view site, std::string_view reason) {
    return Refused(site, absl::StrCat("opcode: `op` is a parameter", reason));
  };
  auto known = [](std::string_view site, std::string_view caller) {
    return absl::StrCat("k fs/fuse/fixture.c:", site,
                        " not derived: site not wholly derived ",
                        "| via=fuse_simple_request | caller=fs/fuse/", caller,
                        " | op=14[FUSE_OPEN] | in=- | out=- | ", kDefaultFlags,
                        " | compat=adjusted | guard=-");
  };
  EXPECT_THAT(
      RowsOfFiles({{.name = "fs/fuse/fixture.c",
                    .code = absl::StrCat(
                        sender("varied"), sender("taken"), sender("never"),
                        sender("renamed"), sender("passed"), "static ",
                        sender("quiet"), sender("aliased"), sender("unread"),
                        R"(
long other_name(struct fuse_mount *fm, int op)
    __attribute__((alias("aliased")));
long calls_aliased(struct fuse_mount *fm) { return aliased(fm, FUSE_OPEN); }
long calls_unread(struct fuse_mount *fm) {
  return unread(fm, __extension__ FUSE_OPEN);
}
long gives(struct fuse_mount *fm, int op) {
  varied(fm, FUSE_OPEN);
  return varied(fm, fm->fc->minor);
}
long calls_taken(struct fuse_mount *fm) { return taken(fm, FUSE_OPEN); }
long (*const pointer)(struct fuse_mount *, int) = taken;
long hands_on(struct fuse_mount *fm, int op) { return passed(fm, op); }
long indirectly(long (*call)(void)) { return call(); }
)")},
                   {.name = "fs/fuse/other.c", .code = R"(
long label(struct fuse_mount *fm, int op) asm("renamed");
long calls_renamed(struct fuse_mount *fm) { return label(fm, FUSE_OPEN); }
long calls_unknown(struct fuse_mount *fm) { return label(fm, fm->fc->minor); }
long quiet(struct fuse_mount *fm, int op);
long calls_quiet(struct fuse_mount *fm) { return quiet(fm, FUSE_OPEN); }
static long never(struct fuse_mount *fm, int op) { return op; }
long calls_never(struct fuse_mount *fm) { return never(fm, FUSE_OPEN); }
)"}}),
      UnorderedElementsAre(
          known("varied#1", "fixture.c:gives#1"),
          why("varied#1",
              ", and `varied(fm, fm->fc->minor)` in "
              "fs/fuse/fixture.c:gives gives no constant for it"),
          why("taken#1",
              ", and the function's address is taken: it may be "
              "called with any"),
          why("aliased#1",
              ", and the function has another symbol by an alias: "
              "it may be called with any"),
          why("unread#1",
              ", and `unread(fm, __extension__ FUSE_OPEN)` in "
              "fs/fuse/fixture.c:calls_unread is in a function "
              "that is not analysed"),
          Refused("calls_unread", NotListed("__extension__ FUSE_OPEN",
                                            "unary operator __extension__")),
          why("never#1", ", and no unit given calls the function"),
          DerivedFor("quiet#1", "other.c:calls_quiet#1", "14[FUSE_OPEN]", "-"),
          known("renamed#1", "other.c:calls_renamed#1"),
          why("renamed#1",
              ", and `label(fm, fm->fc->minor)` in "
              "fs/fuse/other.c:calls_unknown gives no constant "
              "for it"),
          why("passed#1",
              ", and `passed(fm, op)` in "
              "fs/fuse/fixture.c:hands_on gives no constant for "
              "it")));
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

// A helper that stores every field a row reads, so that nothing but the
// alias can make a row of its object wrong.
constexpr char kFill[] = R"(
static void fill(struct fuse_args *args) {
  args->opcode = FUSE_LOOKUP;
  args->in_numargs = 1;
  args->out_numargs = 0;
  args->in_pages = 0;
  args->out_pages = 0;
  args->out_argvar = 0;
  args->is_ext = 0;
  args->ext_idx = 0;
  args->noreply = 0;
  args->page_zeroing = 0;
  args->page_replace = 0;
  args->in_args[0].size = 4;
}
)";

// An alias taken before a helper stores the fields outlives the point where
// it was taken: a store through it after the helper is not seen, so an
// escape anywhere in the function refuses every send of the object (S1).
TEST(AnalysisTest, AnAliasTakenBeforeAHelperStoresIsAnEscape) {
  EXPECT_THAT(
      RowsOf(absl::StrCat(kFill, R"(
long alias_elem(struct fuse_mount *fm) {
  struct fuse_args args = {};
  struct fuse_in_arg *a = &args.in_args[0];
  fill(&args);
  a->size = 8;
  return fuse_simple_request(fm, &args);
})")),
      UnorderedElementsAreArray(Escaped(
          "alias_elem", "`&args.in_args[0]` takes the address of an element")));
}

// The value of the store into a request is the object's address: a send
// whose value is used is an escape, and a row of the funnel closure (S1).
TEST(AnalysisTest, AnAliasFromTheSendsValueIsAnEscape) {
  std::string why = "`req.args = &args` takes its address";
  EXPECT_THAT(
      RowsOf(absl::StrCat(kFill, R"(
long alias_send(struct fuse_mount *fm) {
  struct fuse_args args = {};
  struct fuse_req req;
  struct fuse_args *p = (req.args = &args);
  fill(&args);
  p->in_args[0].size = 8;
  return fuse_simple_request(fm, &args);
})")),
      UnorderedElementsAre(
          Refused("alias_send",
                  absl::StrCat("the object `args` escapes: ", why)),
          Refused("alias_send#1",
                  "`req.args = &args` sends `&args`, but its value is used"),
          Refused("alias_send#2",
                  absl::StrCat("opcode: the object escapes: ", why))));
}

// A variably modified type is evaluated at run time where neither the
// statement tree nor Clang's CFG shows it (CFG.cpp's FindVA sees only
// arrays of arrays): in a declaration, under sizeof, and in a parameter;
// its kind is not listed (S2, step 3). A caller of a function with such
// a parameter names that type, and is refused too.
TEST(AnalysisTest, AVariablyModifiedTypeRefusesTheFunction) {
  std::string kind = "type VariableArray";
  std::vector<std::string> rows =
      AllOf({NotListedRows("vm_decl", "p", kind),
             NotListedRows("vm_sizeof", "buf", kind),
             NotListedRows("vm_eq", "q", kind),
             NotListedRows("vm_param", "bump", kind),
             {Refused("bump", NotListed("bump", kind))}});
  EXPECT_THAT(RowsOf(R"(
long vm_decl(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  char (*p)[++args.in_numargs] = 0;
  args.in_args[0].size = 4;
  return fuse_simple_request(fm, &args);
}
long vm_sizeof(struct fuse_mount *fm, int n) {
  struct fuse_args args = {};
  char buf[2][n];
  args.opcode = FUSE_LOOKUP;
  (void)sizeof(buf[args.in_numargs++]);
  args.in_args[0].size = 4;
  return fuse_simple_request(fm, &args);
}
long vm_eq(struct fuse_mount *fm, unsigned size) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = size;
  char (*q)[size++] = 0;
  return fuse_simple_request(fm, &args);
}
static void bump(struct fuse_args *args, char (*b)[args->in_numargs++]) {
  (void)b;
}
long vm_param(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  bump(&args, 0);
  args.in_args[0].size = 4;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(rows));
}

// Clang's CFG holds the arguments of __builtin_constant_p and
// __builtin_classify_type, which C does not evaluate: a store in the first's
// is an escape (S2, step 3), a store in a declaration's initialiser inside
// it too, and the second is not listed.
TEST(AnalysisTest, AStoreInAnOperandThatIsNotEvaluatedIsAnEscape) {
  std::string why = " is in an operand that is not evaluated";
  std::vector<std::string> rows =
      AllOf({Escaped("bcp", absl::StrCat("`args.in_numargs++`", why)),
             Escaped("bcp_decl", absl::StrCat("`args.in_numargs = 2`", why)),
             NotListedRows("bct", "__builtin_classify_type",
                           "builtin function __builtin_classify_type")});
  EXPECT_THAT(RowsOf(R"(
long bcp(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  (void)__builtin_constant_p(args.in_numargs++);
  args.in_args[0].size = 4;
  return fuse_simple_request(fm, &args);
}
long bct(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  (void)__builtin_classify_type(args.in_numargs++);
  args.in_args[0].size = 4;
  return fuse_simple_request(fm, &args);
}
long bcp_decl(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = 4;
  (void)__builtin_constant_p(({ unsigned n = (args.in_numargs = 2); n; }));
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(rows));
}

// A GNU range designator repeats its expression in the semantic form, and
// Clang's CFG holds it once for each element, though C evaluates it once:
// a function whose CFG holds a statement twice is refused.
TEST(AnalysisTest, AStatementTheCfgHoldsTwiceRefusesTheFunction) {
  EXPECT_THAT(RowsOf(R"(
long ranged(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  unsigned v[3] = { [0 ... 2] = args.in_numargs++ };
  args.in_args[0].size = 4;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(Escaped(
                  "ranged",
                  "the function is not analysed: Clang's CFG holds `args` "
                  "more than once")));
}

// A reference the CFG does not hold, in an arm _Generic does not select
// (CFGBuilder visits through Expr::IgnoreParens, which steps over the
// selection), is never applied: it is an escape, not a lost or a phantom
// store (S2, step 2). One in a typeof is no use (O12).
TEST(AnalysisTest, AReferenceTheCfgDoesNotHoldIsAnEscape) {
  std::string why = "`args.in_numargs++` is not an element of Clang's CFG";
  std::vector<std::string> rows = Escaped("generic", why);
  EXPECT_THAT(RowsOf(R"(
long generic(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  (void)_Generic(0, int: 0, default: args.in_numargs++);
  args.in_args[0].size = 4;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(rows));
}

// A cleanup function runs at the end of its variable's scope with no call
// in the source (D4): the CFG's element for it is of a kind that is not
// listed, which refuses the function's objects, and the cleanup function
// counts as one whose address is taken.
TEST(AnalysisTest, ACleanupFunctionRefusesTheFunction) {
  EXPECT_THAT(
      RowsOf(R"(
static void send_at_exit(struct fuse_args *args) {
  fuse_simple_request(0, args);
}
long cleanup(void) {
  struct fuse_args args __attribute__((cleanup(send_at_exit))) = {};
  args.opcode = FUSE_LOOKUP;
  return 0;
})"),
      UnorderedElementsAre(
          Refused(
              "cleanup",
              absl::StrCat(
                  "the object `args` escapes: ",
                  NotListed("CleanupFunction (send_at_exit)",
                            absl::StrCat("CFG element ",
                                         clang::CFGElement::CleanupFunction)))),
          Refused("send_at_exit",
                  "its address is taken, and it sends the object or its "
                  "effect is not derived: a send through the pointer is not "
                  "derived")));
}

// Control the CFG does not model: a function that returns twice and a
// computed goto are not listed, and an asm goto is no terminator that is,
// which refuses the function's objects (S2, step 3).
TEST(AnalysisTest, JumpsTheCfgDoesNotModelRefuseTheFunction) {
  std::vector<std::string> rows = AllOf(
      {NotListedRows("resumed", "save_context", "attribute returns_twice"),
       NotListedRows("computed", "&&send", "statement AddrLabelExpr"),
       Escaped("asmgoto", NotListed("asm goto(\"\" :::: out)",
                                    "CFG terminator GCCAsmStmt"))});
  EXPECT_THAT(RowsOf(R"(
__attribute__((returns_twice)) int save_context(void);
long resumed(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  if (save_context())
    return 0;
  return fuse_simple_request(fm, &args);
}
long computed(struct fuse_mount *fm, int which) {
  struct fuse_args args = {};
  void *target = which ? &&send : &&out;
  args.opcode = FUSE_LOOKUP;
  goto *target;
send:
  return fuse_simple_request(fm, &args);
out:
  return 0;
}
long asmgoto(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  asm goto("" :::: out);
  return fuse_simple_request(fm, &args);
out:
  return 0;
})"),
              UnorderedElementsAreArray(rows));
}

// A struct fuse_args parameter by value is an object of the function, whose
// fields its caller gives (D5).
TEST(AnalysisTest, AParameterByValueIsARoot) {
  EXPECT_THAT(RowsOf(R"(
long byval(struct fuse_mount *fm, struct fuse_args a) {
  return fuse_simple_request(fm, &a);
})"),
              UnorderedElementsAre(Refused(
                  "byval#1",
                  "opcode: the object is a parameter, whose fields its caller "
                  "gives")));
}

// The choke point is the field fuse_req::args: an initialiser, a compound
// literal, a copy of a whole request, a conversion of a request's address
// and the address of the field are each a row (D6).
TEST(AnalysisTest, EveryOtherWayToSetARequestsArgsIsARow) {
  std::string init =
      "`{ .args = &global_args }` sets a request's args in an "
      "initialiser";
  EXPECT_THAT(
      RowsOf(R"(
extern struct fuse_args global_args;
void *memcpy(void *, const void *, unsigned long);
void init_list(void) {
  struct fuse_req r = { .args = &global_args };
}
void literal(struct fuse_req *req) {
  *req = (struct fuse_req){ .args = &global_args };
}
void copy(struct fuse_req *req, const struct fuse_req *old) {
  *req = *old;
}
void bytes(struct fuse_req *req, const struct fuse_req *old) {
  memcpy(req, old, sizeof(*req));
}
void slot(struct fuse_req *req) {
  struct fuse_args **p = &req->args;
  *p = &global_args;
}
struct fuse_req global_req = { .args = &global_args };)"),
      UnorderedElementsAre(
          Refused("init_list", init), Refused("literal", init),
          Refused("global_req", init),
          Refused("literal",
                  "`(struct fuse_req){ .args = &global_args }` copies a whole "
                  "struct fuse_req"),
          Refused("copy", "`*old` copies a whole struct fuse_req"),
          Refused("bytes",
                  "`req` converts a struct fuse_req's address to `void *`"),
          Refused("bytes",
                  "`old` converts a struct fuse_req's address to "
                  "`const void *`"),
          Refused("slot",
                  "`&req->args` uses a request's args by a form the "
                  "analysis does not recognise")));
}

// A store after the post-funnel stage, made in the function or by a helper,
// is Top: the stage's rewrite of the row would be wrong (D7, O8). The
// funnel's mark that it waits for the reply is not such a store.
TEST(AnalysisTest, AStoreAfterThePostFunnelStageIsTop) {
  EXPECT_THAT(RowsOf(R"(
static void set_size(struct fuse_args *args) {
  args->in_args[0].size = 8;
}
long stage_direct(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  fuse_adjust_compat(fm->fc, &args);
  args.in_args[0].size = 8;
  return fuse_simple_request(fm, &args);
}
long stage_helper(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  fuse_adjust_compat(fm->fc, &args);
  set_size(&args);
  return fuse_simple_request(fm, &args);
}
long stage_only(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = 8;
  fuse_adjust_compat(fm->fc, &args);
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(
                  Derived("stage_only#1", "fuse_simple_request",
                          "1[FUSE_LOOKUP]", "8", "-"),
                  Refused("stage_direct#1",
                          "in_args[0].size: stored after the post-funnel "
                          "stage fuse_adjust_compat",
                          "1[FUSE_LOOKUP]"),
                  Refused("stage_helper#1",
                          "in_args[0].size: stored after the post-funnel "
                          "stage fuse_adjust_compat",
                          "1[FUSE_LOOKUP]")));
}

// strlen+1 names a string only when the string's variable never changes,
// the same element's value is that string, and `.len + 1` is a struct
// qstr's, whose value is its name (D8; dir.c's `entry->d_name.len + 1`,
// and fuse_lookup_init's `name->len + 1` of a `const struct qstr *`).
TEST(AnalysisTest, AStringSizeNeedsTheSameStringAsItsValue) {
  std::string op = "10[FUSE_UNLINK]";
  EXPECT_THAT(
      RowsOf(R"(
struct blob { unsigned len; const char *name; };
long str_moved(struct fuse_mount *fm, const char *name) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(name) + 1;
  name = "ab";
  args.in_args[1].value = name;
  return fuse_simple_request(fm, &args);
}
long str_other(struct fuse_mount *fm, const char *name, const char *other) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(name) + 1;
  args.in_args[1].value = other;
  return fuse_simple_request(fm, &args);
}
long str_blob(struct fuse_mount *fm, const struct blob *b) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = b->len + 1;
  args.in_args[1].value = b->name;
  return fuse_simple_request(fm, &args);
}
long str_qstr(struct fuse_mount *fm, const struct qstr *name) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = name->len + 1;
  args.in_args[1].value = name->name;
  return fuse_simple_request(fm, &args);
}
long str_dentry(struct fuse_mount *fm, struct dentry *entry) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = entry->d_name.len + 1;
  args.in_args[1].value = entry->d_name.name;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Refused("str_moved#1",
                  "in_args[1].size: `strlen(name) + 1`: the string `name` is "
                  "not a variable the function never changes",
                  op),
          Refused("str_other#1",
                  "in_args[1].size: strlen+1 of `name`, but its element's "
                  "value is not that string",
                  op),
          Refused("str_blob#1",
                  "in_args[1].size: `b->len + 1` is not a constant, strlen+1 "
                  "or a variable the function never changes",
                  op),
          Derived("str_qstr#1", "fuse_simple_request", op,
                  "0[sizeof(struct fuse_zero_header)];cstr[name]", "-"),
          Derived("str_dentry#1", "fuse_simple_request", op,
                  "0[sizeof(struct fuse_zero_header)];cstr[entry->d_name]",
                  "-")));
}

// A field on a string's path stored by the function between the strlen and
// the value, the record holding it stored whole, a union member overlaying
// it (a field nested in one too), or the string's bytes stored through it,
// make the size no string's: the variable is unchanged but the path is not
// (O9). A union whose members the function does not store is no bar (as
// v6.18's dentry, whose d_name shares a union with __d_name). An array is
// a string like a pointer.
TEST(AnalysisTest, AStoreToAStringsPathRefusesItsSize) {
  std::string op = "10[FUSE_UNLINK]";
  std::string moved =
      "in_args[1].size: `strlen(b->s) + 1`: the string `b->s` is not a "
      "variable the function never changes";
  EXPECT_THAT(
      RowsOf(R"(
struct holder { char *s; };
long path_moved(struct fuse_mount *fm, struct holder *b, char *other) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(b->s) + 1;
  b->s = other;
  args.in_args[1].value = b->s;
  return fuse_simple_request(fm, &args);
}
long name_moved(struct fuse_mount *fm, struct dentry *entry,
                const unsigned char *x) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = entry->d_name.len + 1;
  entry->d_name.name = x;
  args.in_args[1].value = entry->d_name.name;
  return fuse_simple_request(fm, &args);
}
long bytes_moved(struct fuse_mount *fm, struct holder *b) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(b->s) + 1;
  b->s[0] = 0;
  args.in_args[1].value = b->s;
  return fuse_simple_request(fm, &args);
}
long holder_moved(struct fuse_mount *fm, struct holder *b,
                  const struct holder *other) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(b->s) + 1;
  *b = *other;
  args.in_args[1].value = b->s;
  return fuse_simple_request(fm, &args);
}
struct overlaid {
  union { char *s; unsigned long bits; struct { unsigned lo, hi; } half; };
};
long union_kept(struct fuse_mount *fm, struct overlaid *b) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(b->s) + 1;
  args.in_args[1].value = b->s;
  return fuse_simple_request(fm, &args);
}
long union_nested(struct fuse_mount *fm, struct overlaid *b) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(b->s) + 1;
  b->half.lo = 0;
  args.in_args[1].value = b->s;
  return fuse_simple_request(fm, &args);
}
long union_moved(struct fuse_mount *fm, struct overlaid *b) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(b->s) + 1;
  b->bits = 0;
  args.in_args[1].value = b->s;
  return fuse_simple_request(fm, &args);
}
struct inline_name { char s[8]; };
long array_kept(struct fuse_mount *fm, struct inline_name *b) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(b->s) + 1;
  args.in_args[1].value = b->s;
  return fuse_simple_request(fm, &args);
}
long array_moved(struct fuse_mount *fm, struct inline_name *b) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(b->s) + 1;
  b->s[0] = 0;
  args.in_args[1].value = b->s;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Refused("path_moved#1", moved, op),
          Refused("name_moved#1",
                  "in_args[1].size: `entry->d_name.len + 1`: the string "
                  "`entry->d_name` is not a variable the function never "
                  "changes",
                  op),
          Refused("bytes_moved#1", moved, op),
          Refused("holder_moved#1", moved, op),
          Derived("union_kept#1", "fuse_simple_request", op,
                  "0[sizeof(struct fuse_zero_header)];cstr[b->s]", "-"),
          Refused("union_nested#1", moved, op),
          Refused("union_moved#1", moved, op),
          Derived("array_kept#1", "fuse_simple_request", op,
                  "0[sizeof(struct fuse_zero_header)];cstr[b->s]", "-"),
          Refused("array_moved#1", moved, op)));
}

// A qstr's `len` stored by the function makes `.len + 1` no string's size,
// as a store to its `name` does: on v6.12's dentry, whose d_name is in no
// union, nothing else sees `entry->d_name.len = 1`. `hash_len` overlays
// `len` (dcache.h's qstr), so a store to it, from any qstr, counts too (O9).
TEST(AnalysisTest, AStoreToAStringsLengthRefusesItsSize) {
  std::string op = "10[FUSE_UNLINK]";
  EXPECT_THAT(
      RowsOf(R"(
long len_moved(struct fuse_mount *fm, struct dentry *entry) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  entry->d_name.len = 1;
  args.in_args[1].size = entry->d_name.len + 1;
  args.in_args[1].value = entry->d_name.name;
  return fuse_simple_request(fm, &args);
}
long hash_len_moved(struct fuse_mount *fm, const struct qstr *name,
                    struct qstr *other) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  other->hash_len = 0;
  args.in_args[1].size = name->len + 1;
  args.in_args[1].value = name->name;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Refused("len_moved#1",
                  "in_args[1].size: `entry->d_name.len + 1`: the function "
                  "stores the qstr's `len`, or a field that overlays it",
                  op),
          Refused("hash_len_moved#1",
                  "in_args[1].size: `name->len + 1`: the function stores the "
                  "qstr's `len`, or a field that overlays it",
                  op)));
}

// dir.c's fuse_unlink as `function`, with `params` after `fm`, the name
// `string`, and `between` (statements) between its size and its value.
std::string Unlink(std::string_view function, std::string_view params,
                   std::string_view string, std::string_view between) {
  return absl::StrCat("long ", function, "(struct fuse_mount *fm", params,
                      R"() {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen()",
                      string, R"() + 1;
)",
                      between, R"(
  args.in_args[1].value = )",
                      string, R"(;
  return fuse_simple_request(fm, &args);
}
)");
}

// A store to a string's bytes is a store whatever the pointer goes through
// on its way: a cast, an addition, an index of the cast pointer, the arm of
// a conditional. A read through the same forms is a read (OnlyRead, O9).
TEST(AnalysisTest, AStoreToAStringsBytesThroughACastIsNotARead) {
  std::string op = "10[FUSE_UNLINK]";
  std::string name =
      "in_args[1].size: `strlen(name) + 1`: the string `name` is not a "
      "variable the function never changes";
  std::string by_name = ", const char *name";
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          "struct holder { char *s; };\n",
          Unlink("cast_deref", by_name, "name", "  *((char *)name + 1) = 0;"),
          Unlink("cast_index", by_name, "name", "  ((char *)name)[0] = 0;"),
          Unlink("arith_deref", ", struct holder *b", "b->s",
                 "  *(b->s + 1) = 0;"),
          Unlink("arm_deref", ", const char *name, int c", "name",
                 "  *(c ? (char *)name : 0) = 0;"),
          Unlink("cast_inc", by_name, "name", "  ((char *)name)[1]++;"),
          Unlink("cast_read", ", const char *name, int *out", "name",
                 "  *out = *((const char *)name + 1) == 'a';"))),
      UnorderedElementsAre(
          Refused("cast_deref#1", name, op), Refused("cast_index#1", name, op),
          Refused("arith_deref#1",
                  "in_args[1].size: `strlen(b->s) + 1`: the string `b->s` is "
                  "not a variable the function never changes",
                  op),
          Refused("arm_deref#1", name, op), Refused("cast_inc#1", name, op),
          Derived("cast_read#1", "fuse_simple_request", op,
                  "0[sizeof(struct fuse_zero_header)];cstr[name]", "-")));
}

// A guard a consumer may prune on names a field of struct fuse_conn reached
// through a variable the function never changes; any other condition,
// a callee's integer parameter among them, is opaque (D9).
TEST(AnalysisTest, GuardsResolveOnlyToConnectionFields) {
  std::string op = "3[FUSE_GETATTR]";
  EXPECT_THAT(
      RowsOf(R"(
static void set_reply(struct fuse_args *args, unsigned minor) {
  if (minor < 9)
    args->out_args[0].size = 56;
}
long callee_guard(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  args.out_args[0].size = 104;
  set_reply(&args, 0);
  return fuse_simple_request(fm, &args);
}
long conn_guard(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  args.out_args[0].size = 104;
  if (fm->fc->minor < 9)
    args.out_args[0].size = 56;
  return fuse_simple_request(fm, &args);
}
long moved_guard(struct fuse_mount *fm, struct fuse_conn *other) {
  struct fuse_conn *fc = fm->fc;
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  args.out_args[0].size = 104;
  fc = other;
  if (fc->minor < 9)
    args.out_args[0].size = 56;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(Derived("callee_guard#1", "fuse_simple_request", op,
                                   "-", "56", "opaque"),
                           Derived("callee_guard#1", "fuse_simple_request", op,
                                   "-", "104", "opaque"),
                           Derived("conn_guard#1", "fuse_simple_request", op,
                                   "-", "56", "fuse_conn.minor < 9"),
                           Derived("conn_guard#1", "fuse_simple_request", op,
                                   "-", "104", "!(fuse_conn.minor < 9)"),
                           Derived("moved_guard#1", "fuse_simple_request", op,
                                   "-", "56", "opaque"),
                           Derived("moved_guard#1", "fuse_simple_request", op,
                                   "-", "104", "opaque")));
}

// A condition on a variable is one on the field of the first argument that was
// given it, while the variable, and the field, are only ever read by name and
// the field is one that is sent and holds all of it (O10, O11).
TEST(AnalysisTest, AGuardIsTheFieldThatWasGivenItsVariable) {
  struct Case {
    std::string_view name;
    std::string_view literal = {};  // of the guard, empty when it is opaque
    std::string_view before = {};
    std::string_view tested = "size";
    std::string_view first = "sizeof(inarg)";  // the first argument's size
    std::string_view in = "8[sizeof(inarg)]";  // and what a row says of it
    std::string_view after = {};
  };
  constexpr std::string_view kSize = "arg0.fuse_getxattr_in.size";
  constexpr std::string_view kSet = "inarg.size = size;";
  std::string code = absl::StrCat(kXattr, "void look(u32 *n);");
  std::vector<std::string> rows;
  for (const Case &each : std::vector<Case>{
           Case{.name = "whole", .literal = kSize, .before = kSet},
           Case{.name = "counted_up",
                .literal = kSize,
                .before = "size++; inarg.size = size;"},
           Case{.name = "of_two",
                .literal = "arg0.fuse_getxattr_in.padding",
                .before = "inarg.size = size; inarg.padding = pad;",
                .tested = "pad"},
           Case{.name = "of_the_other",
                .literal = kSize,
                .before = "inarg.size = size; inarg.padding = pad;"},
           Case{.name = "in_both",
                .literal = kSize,
                .before = "inarg.padding = size; inarg.size = size;"},
           Case{.name = "looked_at",
                .before = "look(&size); inarg.size = size;"},
           Case{.name = "in_assembly",
                .before = R"(asm("" : "+r"(size)); inarg.size = size;)"},
           Case{.name = "of_all_calls",
                .before = "static u32 all; inarg.size = all;",
                .tested = "all"},
           Case{.name = "not_a_variable",
                .before = "u32 list[2]; inarg.size = size;",
                .tested = "*list"},
           Case{.name = "not_sent_whole",
                .before = "inarg.padding = pad;",
                .tested = "pad",
                .first = "4",
                .in = "4"},
           Case{.name = "size_not_known",
                .before = kSet,
                .first = "pad",
                .in = "eq[pad]"},
           Case{.name = "not_sent",
                .before = kSet,
                .in = "-",
                .after = "args.in_numargs = 0;"},
           Case{.name = "value_loaded",
                .before = kSet,
                .after = "(void)args.in_args[0].value;"},
       }) {
    absl::StrAppend(&code, "long ", each.name,
                    R"((struct fuse_mount *fm, u32 size, u32 pad) {
  struct fuse_args args = {};
  struct fuse_getxattr_in inarg = {};
  )",
                    each.before, R"(
  args.opcode = 22;
  args.in_numargs = 1;
  args.in_args[0].size = )",
                    each.first, R"(;
  args.in_args[0].value = &inarg;
  args.out_numargs = 1;
  args.out_args[0].size = 4;
  if ()",
                    each.tested, ") args.out_args[0].size = 8;", each.after,
                    "return fuse_simple_request(fm, &args); }");
    std::string guard = "opaque";
    std::string negated = "opaque";
    if (!each.literal.empty()) {
      guard = absl::StrCat(each.literal, " && opaque");
      negated = absl::StrCat("!(", each.literal, ") && opaque");
    }
    std::string site = absl::StrCat(each.name, "#1");
    rows.push_back(
        Derived(site, "fuse_simple_request", "22", each.in, "8", guard));
    rows.push_back(
        Derived(site, "fuse_simple_request", "22", each.in, "4", negated));
  }
  EXPECT_THAT(RowsOf(code), UnorderedElementsAreArray(rows));
}

// Of two rows that differ only in their guards, the one with more says nothing
// new; rows that differ in what they send are each a row.
TEST(AnalysisTest, EachArmOfAChainOfTestsIsARow) {
  std::string op = "3[FUSE_GETATTR]";
  EXPECT_THAT(
      RowsOf(R"(
long chain(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  if (fm->fc->setxattr_ext)
    args.out_args[0].size = 1;
  else if (fm->fc->minor < 9)
    args.out_args[0].size = 2;
  else
    args.out_args[0].size = 3;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Derived("chain#1", "fuse_simple_request", op, "-", "1",
                  "fuse_conn.setxattr_ext"),
          Derived("chain#1", "fuse_simple_request", op, "-", "2",
                  "!(fuse_conn.setxattr_ext) && fuse_conn.minor < 9"),
          Derived("chain#1", "fuse_simple_request", op, "-", "3",
                  "!(fuse_conn.minor < 9) && !(fuse_conn.setxattr_ext)")));
}

// The reply sizes of a GETATTR whose size is 56 under `condition` and 104
// otherwise, in a function `name` with the parameters `params` and the
// statements `after` between the condition and the send.
std::string GuardedReply(std::string_view name, std::string_view params,
                         std::string_view condition,
                         std::string_view after = "") {
  return absl::StrCat("long ", name, "(struct fuse_mount *fm", params, R"() {
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  args.out_args[0].size = 104;
  if ()",
                      condition, R"()
    args.out_args[0].size = 56;
)",
                      after, R"(
  return fuse_simple_request(fm, &args);
}
)");
}

// Both rows of GuardedReply's function `name`, the first with `literal`.
std::vector<std::string> GuardedRows(std::string_view name,
                                     std::string_view literal,
                                     std::string_view negated) {
  std::string op = "3[FUSE_GETATTR]";
  std::string site = absl::StrCat(name, "#1");
  return {Derived(site, "fuse_simple_request", op, "-", "56", literal),
          Derived(site, "fuse_simple_request", op, "-", "104", negated)};
}

// A literal resolves only when the comparison preserves the field's value:
// a signed field compared as unsigned is opaque, one compared as signed
// and an unsigned bit-field promoted to int are not. A field of another
// record, or a bound that is not a constant, is opaque. A store to the
// field anywhere in the
// function, through the same path or another, makes the literal opaque;
// a callee's struct fuse_conn * parameter resolves (D9, O10).
TEST(AnalysisTest, AGuardResolvesOnlyWhenItsValueIsTheFields) {
  std::vector<std::string> rows;
  for (const auto &[name, literal] :
       std::vector<std::pair<std::string, std::string>>{
           {"signed_guard", "opaque"},
           {"signed_kept", "fuse_conn.max_stack_depth < 2"},
           {"promoted_guard", "fuse_conn.setxattr_ext < 2"},
           {"mount_guard", "opaque"},
           {"var_bound", "opaque"},
           {"stored_guard", "opaque"},
           {"other_stored_guard", "opaque"},
           {"callee_conn_guard", "fuse_conn.minor < 9"}}) {
    std::string negated =
        literal == "opaque" ? literal : absl::StrCat("!(", literal, ")");
    for (std::string &row : GuardedRows(name, literal, negated)) {
      rows.push_back(std::move(row));
    }
  }
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          GuardedReply("signed_guard", "", "fm->fc->max_stack_depth < 2u"),
          GuardedReply("signed_kept", "", "fm->fc->max_stack_depth < 2"),
          GuardedReply("promoted_guard", "", "fm->fc->setxattr_ext < 2"),
          GuardedReply("mount_guard", "", "fm->fc"),
          GuardedReply("var_bound", ", unsigned x", "fm->fc->minor < x"),
          GuardedReply("stored_guard", "", "fm->fc->minor < 9",
                       "  fm->fc->minor = 12;"),
          GuardedReply("other_stored_guard", ", struct fuse_conn *other",
                       "fm->fc->minor < 9", "  other->minor = 12;"),
          R"(
static void conn_reply(struct fuse_args *args, struct fuse_conn *fc) {
  if (fc->minor < 9)
    args->out_args[0].size = 56;
}
long callee_conn_guard(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  args.out_args[0].size = 104;
  conn_reply(&args, fm->fc);
  return fuse_simple_request(fm, &args);
})")),
      UnorderedElementsAreArray(rows));
}

// An integer variable is a size's value only when the field holds every
// value of its type: not a size_t, nor a negative int (Fit).
TEST(AnalysisTest, AVariableWhoseTypeTheFieldCannotHoldIsTop) {
  EXPECT_THAT(RowsOf(R"(
long wide_size(struct fuse_mount *fm, size_t n) {
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  args.out_args[0].size = n;
  return fuse_simple_request(fm, &args);
}
long signed_size(struct fuse_mount *fm, int m) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = m;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(
                  Refused("wide_size#1",
                          "out_args[0].size: `n` has values out_args[0].size "
                          "cannot hold",
                          "3[FUSE_GETATTR]"),
                  Refused("signed_size#1",
                          "in_args[0].size: `m` has values in_args[0].size "
                          "cannot hold",
                          "1[FUSE_LOOKUP]")));
}

// A function that sends a FUSE_LOOKUP of one element after the statements
// `between`, which fill it.
std::string Filled(std::string_view function, std::string_view between,
                   std::string_view params = "") {
  return absl::StrCat("long ", function, "(struct fuse_mount *fm", params,
                      R"() {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  )",
                      between, R"(
  return fuse_simple_request(fm, &args);
}
)");
}

// The rows of Filled functions: each function's item, or why its size is
// refused when the text starts with a space.
std::vector<std::string> FilledRows(
    const std::vector<std::pair<std::string_view, std::string>> &items) {
  std::vector<std::string> rows;
  for (const auto &[function, item] : items) {
    std::string site = absl::StrCat(function, "#1");
    rows.push_back(item[0] == ' '
                       ? Refused(site, absl::StrCat("in_args[0].size:", item),
                                 "1[FUSE_LOOKUP]")
                       : Derived(site, "fuse_simple_request", "1[FUSE_LOOKUP]",
                                 item, "-"));
  }
  return rows;
}

// A callee's own variable is not the caller's: it is Top at the call. So is a
// parameter whose argument is no constant or unchanged variable, or that is
// changed in the callee, or not given.
TEST(AnalysisTest, ACalleesOwnValuesAreTopInTheCaller) {
  std::string own = "`, a value of its own";
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          R"(
unsigned next(void);
static void own_local(struct fuse_args *a) {
  unsigned n = next();
  a->in_args[0].size = n;
}
static void own_size(struct fuse_args *a, unsigned n) {
  a->in_args[0].size = n;
}
static void own_changed(struct fuse_args *a, unsigned n) {
  n++;
  a->in_args[0].size = n;
}
)",
          Filled("local", "own_local(&args);"),
          Filled("computed", "own_size(&args, next());"),
          Filled("moved", "unsigned n = 4; n = next(); own_size(&args, n);"),
          Filled("changed", "own_changed(&args, 4);"))),
      UnorderedElementsAreArray(FilledRows(
          {{"local", absl::StrCat(" the summary of own_local gives `n", own)},
           {"computed", absl::StrCat(" the summary of own_size gives `n", own)},
           {"moved", absl::StrCat(" the summary of own_size gives `n", own)},
           {"changed",
            " `n` is not a constant, strlen+1 or a variable the function "
            "never changes"}})));
}

// file.c's fuse_lk_fill (its opcode) and fuse_setlk (`int opcode = c ?
// FUSE_SETLKW : FUSE_SETLK`): a callee's parameter is the argument, a constant
// of the parameter's type or the caller's unchanged variable, a row for each
// value it may have (O14).
TEST(AnalysisTest, ACalleesParameterIsItsArgument) {
  std::string sent = "fuse_simple_request";
  std::string own = "`, a value of its own";
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          R"(
enum { FUSE_GETLK = 31, FUSE_SETLK = 32, FUSE_SETLKW = 33 };
static void fuse_lk_fill(struct fuse_args *args, int opcode, int flock) {
  args->opcode = opcode;
  args->in_numargs = 1;
  args->in_args[0].size = 48;
}
long fuse_getlk(struct fuse_mount *fm) {
  struct fuse_args args = {};
  fuse_lk_fill(&args, FUSE_GETLK, 0);
  return fuse_simple_request(fm, &args);
}
long fuse_setlk(struct fuse_mount *fm, int sleep) {
  struct fuse_args args = {};
  int opcode = sleep ? FUSE_SETLKW : FUSE_SETLK;
  fuse_lk_fill(&args, opcode, 0);
  return fuse_simple_request(fm, &args);
}
long minus(struct fuse_mount *fm) {
  struct fuse_args args = {};
  fuse_lk_fill(&args, -1, 0);
  return fuse_simple_request(fm, &args);
}
static void sized(struct fuse_args *a, unsigned n) { a->in_args[0].size = n; }
static void wide(struct fuse_args *a, size_t n) { a->in_args[0].size = n; }
static void byte(struct fuse_args *a, unsigned char n) {
  a->in_args[0].size = n;
}
static void both(struct fuse_args *a, unsigned n) {
  a->in_numargs = 2;
  a->in_args[0].size = n;
  a->in_args[1].size = n;
}
static void through(struct fuse_args *a, unsigned n) { sized(a, n); }
long pair(struct fuse_mount *fm, int c) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  both(&args, c ? 1 : 2);
  return fuse_simple_request(fm, &args);
}
)",
          Filled("constant", "sized(&args, 4);"),
          Filled("wide_constant",
                 "wide(&args, sizeof(struct fuse_getattr_in));"),
          Filled("cut", "byte(&args, 260);"),
          Filled("cut_arm", "byte(&args, fm ? 260 : 260);"),
          Filled("nested", "through(&args, 4);"),
          Filled("variable", "sized(&args, m);", ", unsigned m"),
          Filled("narrower", "sized(&args, m);", ", unsigned char m"),
          Filled("signed_one", "sized(&args, m);", ", int m"),
          Filled("wide_one", "wide(&args, m);", ", size_t m"))),
      UnorderedElementsAreArray(AllOf(
          {{Derived("fuse_getlk#1", sent, "31[FUSE_GETLK]", "48", "-"),
            Derived("fuse_setlk#1", sent, "33[FUSE_SETLKW]", "48", "-",
                    "opaque"),
            Derived("fuse_setlk#1", sent, "32[FUSE_SETLK]", "48", "-",
                    "opaque"),
            Refused("minus#1", "opcode: the value -1 does not fit opcode"),
            Derived("pair#1", sent, "1[FUSE_LOOKUP]", "1;1", "-", "opaque"),
            Derived("pair#1", sent, "1[FUSE_LOOKUP]", "2;2", "-", "opaque"),
            Refused("cut_arm#1",
                    absl::StrCat("in_args[0].size: the summary of byte gives "
                                 "`n",
                                 own),
                    "1[FUSE_LOOKUP]")},
           FilledRows({{"constant", "4"},
                       {"wide_constant", "16[sizeof(struct fuse_getattr_in)]"},
                       {"cut", "4[260]"},
                       {"nested", "4"},
                       {"variable", "eq[m]"},
                       {"narrower", "eq[m]"},
                       {"signed_one",
                        absl::StrCat(" the summary of sized gives `n", own)},
                       {"wide_one",
                        " `m` has values in_args[0].size cannot hold"}})})));
}

// dir.c's fuse_lookup_init, v6.12's `name->len + 1`, called with a
// `const struct qstr *` or with `&entry->d_name`: the string's path goes on
// from the argument's, which the caller must keep unchanged with the fields the
// callee reads from it (O14).
TEST(AnalysisTest, ACalleesStringIsItsCallersPath) {
  std::string own = " the summary of init gives `name`, a value of its own";
  std::string own_s = " the summary of plain gives `s`, a value of its own";
  std::string dentry = ", struct dentry *entry";
  std::string code = absl::StrCat(
      R"(
struct other { unsigned hash; unsigned len; const unsigned char *name; };
struct pair { struct qstr q; struct other o; const char *text; };
void look(const struct qstr *q);
void change(struct qstr *q);
static void init(struct fuse_args *args, const struct qstr *name) {
  args->in_args[0].size = name->len + 1;
  args->in_args[0].value = name->name;
}
static void plain(struct fuse_args *args, const char *s) {
  args->in_args[0].size = strlen(s) + 1;
  args->in_args[0].value = s;
}
void flag(bool given);
static void in_parentheses(struct fuse_args *args, const char *s) {
  args->in_args[0].size = strlen((s)) + 1;
  args->in_args[0].value = s;
}
static void field_of(struct fuse_args *args, const struct qstr *q) {
  args->in_args[0].size = strlen(q->name) + 1;
  args->in_args[0].value = q->name;
}
static void whole(struct fuse_args *args, struct qstr q) {
  args->in_args[0].size = 4;
  args->in_args[0].value = &q;
}
static void bytes(struct fuse_args *args, const void *s) {
  args->in_args[0].size = strlen(s) + 1;
  args->in_args[0].value = s;
}
static void deeper(struct fuse_args *args, struct dentry *d) {
  init(args, &d->d_name);
}
static void size_only(struct fuse_args *args, const char *s) {
  args->in_args[0].size = strlen(s) + 1;
}
)",
      Filled("pointer", "init(&args, name);", ", const struct qstr *name"),
      Filled("address", "init(&args, &entry->d_name);", dentry),
      Filled("looked_at", "look(&entry->d_name); init(&args, &entry->d_name);",
             dentry),
      Filled("two_deep", "deeper(&args, entry);", dentry),
      Filled("string", "plain(&args, name);", ", const char *name"),
      Filled("field", "plain(&args, p->text);", ", struct pair *p"),
      Filled("split", "size_only(&args, name); args.in_args[0].value = name;",
             ", const char *name"),
      // The caller changes the pointer, or a field on the path, before or
      // after; or lets another do it through the address.
      Filled("moved", "init(&args, name); name = 0;",
             ", const struct qstr *name"),
      Filled("name_changed",
             "init(&args, &entry->d_name); "
             "entry->d_name.name = 0;",
             dentry),
      Filled("len_changed", "init(&args, q); q->len = 1;", ", struct qstr *q"),
      Filled("overlaid", "init(&args, q); q->hash_len = 1;",
             ", struct qstr *q"),
      Filled("given_away",
             "init(&args, &entry->d_name); "
             "change(&entry->d_name);",
             dentry),
      Filled("kept",
             "const struct qstr *k = &entry->d_name; "
             "init(&args, &entry->d_name);",
             dentry),
      // Not a path, or of a record the callee takes for another.
      Filled("local", "struct qstr q = {}; init(&args, &q);"),
      Filled("converted", "init(&args, (const void *)&p->o);",
             ", struct pair *p"),
      Filled("implicit", "const void *v = p; init(&args, v);",
             ", struct pair *p"),
      Filled("array", "init(&args, qs);", ", struct qstr qs[2]"),
      Filled("parenthesised", "in_parentheses(&args, name);",
             ", const char *name"),
      Filled("a_field", "field_of(&args, &p->q);", ", struct pair *p"),
      Filled("len_raised", "init(&args, q); q->len++;", ", struct qstr *q"),
      Filled("given_indirectly",
             "init(&args, &entry->d_name); "
             "fp(&entry->d_name);",
             ", struct dentry *entry, void (*fp)(const struct qstr *)"),
      Filled("given_as_flag",
             "init(&args, &entry->d_name); "
             "flag(&entry->d_name);",
             dentry),
      Filled("array_object", "struct qstr qs[1] = {}; init(&args, qs);"),
      Filled("dereferenced", "init(&args, *names);",
             ", const struct qstr *const *names"),
      Filled("by_value", "whole(&args, *name);", ", const struct qstr *name"),
      Filled("own_address", "bytes(&args, &q->name);", ", struct qstr *q"),
      Filled("literal", "plain(&args, \"ab\");"),
      Filled("chosen", "plain(&args, c ? a : \"\");",
             ", const char *a, int c"));
  EXPECT_THAT(RowsOf(code), UnorderedElementsAreArray(FilledRows(
                                {{"pointer", "cstr[name]"},
                                 {"address", "cstr[entry->d_name]"},
                                 {"looked_at", "cstr[entry->d_name]"},
                                 {"two_deep", "cstr[entry->d_name]"},
                                 {"string", "cstr[name]"},
                                 {"field", "cstr[p->text]"},
                                 {"split", "cstr[name]"},
                                 {"moved", own},
                                 {"name_changed", own},
                                 {"len_changed", own},
                                 {"overlaid", own},
                                 {"given_away", own},
                                 {"kept", own},
                                 {"local", own},
                                 {"converted", own},
                                 {"implicit", own},
                                 {"array", "cstr[qs]"},
                                 {"parenthesised", "cstr[name]"},
                                 {"a_field", "cstr[p->q.name]"},
                                 {"len_raised", own},
                                 {"given_indirectly", own},
                                 {"given_as_flag", own},
                                 {"array_object", own},
                                 {"dereferenced", own},
                                 {"by_value", "4"},
                                 {"own_address",
                                  " the summary of bytes gives `s`, "
                                  "a value of its own"},
                                 {"literal", own_s},
                                 {"chosen", own_s}})));
}

// A callee in another unit reads fields that are other declarations, which the
// caller's own stores are not looked up by: its string is its own, its numbers
// are the arguments still.
TEST(AnalysisTest, AStringOfACalleeInAnotherUnitIsItsOwn) {
  EXPECT_THAT(
      RowsOfFiles(
          {{.name = "fs/fuse/fixture.c",
            .code = absl::StrCat(
                "void init(struct fuse_args *args, const struct qstr *name);\n"
                "void sized(struct fuse_args *args, unsigned n);\n"
                "void longer(struct fuse_args *args);\n",
                Filled("not_given", "longer(&args);"),
                Filled("string", "init(&args, name);",
                       ", const struct qstr *name"),
                Filled("number", "sized(&args, 4);"))},
           {.name = "fs/fuse/other.c", .code = R"(
void init(struct fuse_args *args, const struct qstr *name) {
  args->in_args[0].size = name->len + 1;
  args->in_args[0].value = name->name;
}
void sized(struct fuse_args *args, unsigned n) { args->in_args[0].size = n; }
void longer(struct fuse_args *args, unsigned n, const char *s) {
  args->in_args[0].size = n;
  args->in_args[0].value = s;
}
)"}}),
      UnorderedElementsAreArray(FilledRows(
          {{"string", " the summary of init gives `name`, a value of its own"},
           {"not_given",
            " the summary of longer gives `n`, a value of its own"},
           {"number", "4"}})));
}

// dir.c's fuse_symlink, `unsigned len = strlen(link) + 1`: a local that never
// changes is what its initialiser gives, when its type holds it (O14).
TEST(AnalysisTest, ALocalIsWhatItsInitialiserGives) {
  std::string link = ", const char *link";
  std::string value = " args.in_args[0].value = link;";
  std::string never =
      "` is not a constant, strlen+1 or a variable the function never changes";
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          Filled("length",
                 absl::StrCat("unsigned len = strlen(link) + 1; "
                              "args.in_args[0].size = len;",
                              value),
                 link),
          Filled("signed_length",
                 absl::StrCat("const int len = strlen(link) + 1; "
                              "args.in_args[0].size = len;",
                              value),
                 link),
          Filled("constant", "unsigned n = 8; args.in_args[0].size = n;"),
          Filled("short_length",
                 absl::StrCat("unsigned short len = strlen(link) + 1; "
                              "args.in_args[0].size = len;",
                              value),
                 link),
          Filled("cut",
                 "unsigned char n = fm ? 300 : 300; "
                 "args.in_args[0].size = n;"),
          Filled("negative", "int n = -8; args.in_args[0].size = n;"),
          Filled("itself", "unsigned n = n; args.in_args[0].size = n;"),
          Filled("copy", "unsigned n = m; args.in_args[0].size = n;",
                 ", unsigned m"),
          Filled("changed", "unsigned n = 8; n = 9; args.in_args[0].size = n;"),
          Filled("other_string",
                 "unsigned len = strlen(link) + 1; "
                 "args.in_args[0].size = len; args.in_args[0].value = m;",
                 ", const char *link, const char *m"))),
      UnorderedElementsAreArray(FilledRows(
          {{"length", "cstr[link]"},
           {"signed_length", "cstr[link]"},
           {"constant", "8"},
           {"short_length", "eq[len]"},
           {"cut", "eq[n]"},
           {"negative", " the value -8 does not fit in_args[0].size"},
           {"itself", "eq[n]"},
           {"copy", "eq[n]"},
           {"changed", absl::StrCat(" `n", never)},
           {"other_string",
            " strlen+1 of `link`, but its element's value is not that "
            "string"}})));
}

// A flag a parameter gives is no row for each call: only an op is (O15).
TEST(AnalysisTest, AFlagFromAParameterIsRefused) {
  EXPECT_THAT(
      RowsOf(Filled("flagged", "args.noreply = quiet;", ", bool quiet")),
      UnorderedElementsAre(
          Refused("flagged#1",
                  "noreply: `quiet` is a parameter: the values its callers "
                  "give are not derived",
                  "1[FUSE_LOOKUP]")));
}

// dir.c's fuse_lookup_init from v6.18: the qstr's `len` bytes, and then the
// NUL as an element of its own. A row says each for what it is (O14).
TEST(AnalysisTest, ANameSentWithoutItsNulIsNamedSo) {
  std::string qstr = ", const struct qstr *name, const char *other";
  auto two = [&](std::string_view function, std::string_view size,
                 std::string_view value) {
    return Filled(function,
                  absl::StrCat("args.in_numargs = 2; "
                               "args.in_args[0].size = name->len; "
                               "args.in_args[0].value = name->name; "
                               "args.in_args[1].size = ",
                               size, "; args.in_args[1].value = ", value, ";"),
                  qstr);
  };
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          two("lookup", "1", "\"\""), two("not_empty", "1", "\"a\""),
          two("nul_first", "1", R"("\0a")"), two("longer", "2", "\"\""),
          two("wide", "1", "L\"\""), two("no_literal", "1", "other"),
          Filled("no_value", "args.in_args[0].size = name->len;", qstr),
          Filled("loaded_value",
                 "args.in_args[0].size = name->len; "
                 "args.in_args[0].value = *list;",
                 ", const struct qstr *name, char **list"),
          Filled("field_value",
                 "args.in_args[0].size = name->len; "
                 "args.in_args[0].value = &name->name;",
                 qstr),
          Filled("function_value",
                 "args.in_args[0].size = name->len; "
                 "args.in_args[0].value = &strlen;",
                 qstr),
          Filled("other_value",
                 "args.in_args[0].size = name->len; "
                 "args.in_args[0].value = other;",
                 qstr),
          Filled("len_changed",
                 "q->len = 2; args.in_args[0].size = q->len; "
                 "args.in_args[0].value = q->name;",
                 ", struct qstr *q"),
          Filled("less", "args.in_args[0].size = name->len - 1;", qstr))),
      UnorderedElementsAreArray(FilledRows(
          {{"lookup", "chars[name];nul[\"\"]"},
           {"not_empty", "chars[name];1"},
           {"nul_first", R"(chars[name];nul["\0a"])"},
           {"longer", "chars[name];2"},
           {"wide", "chars[name];1"},
           {"no_literal", "chars[name];1"},
           {"no_value",
            " the length of `name`, but its element's value is not that "
            "string"},
           {"other_value",
            " the length of `name`, but its element's value is not that "
            "string"},
           {"loaded_value",
            " the length of `name`, but its element's value is not that "
            "string"},
           {"field_value",
            " `name->len`: the string `name` is not a variable the function "
            "never changes"},
           {"function_value",
            " the length of `name`, but its element's value is not that "
            "string"},
           {"len_changed",
            " `q->len`: the function stores the qstr's `len`, or a field that "
            "overlays it"},
           {"less",
            " `name->len - 1` is not a constant, strlen+1 or a variable the "
            "function never changes"}})));
}

// One call that passes the object twice: each parameter's summary assumes
// no alias of it, and one call can apply only one of them (Checked).
TEST(AnalysisTest, ACallThatPassesTheObjectTwiceIsAnEscape) {
  EXPECT_THAT(
      RowsOf(R"(
static void two(struct fuse_args *a, struct fuse_args *b) {
  b->in_numargs = 1;
  b->in_args[0].size = 4;
}
long twice_passed(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  two(&args, &args);
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAreArray(Escaped(
          "twice_passed", "`two(&args, &args)` uses the object twice")));
}

// A send whose store is the value of a statement expression keeps the
// object's address: an escape, and a row of the funnel closure
// (ValueUnused).
TEST(AnalysisTest, ASendThatIsAStatementExpressionsValueIsAnEscape) {
  std::string why = "`req->args = &args` takes its address";
  EXPECT_THAT(
      RowsOf(R"(
long sx_send(struct fuse_mount *fm, struct fuse_req *req) {
  struct fuse_args args = {};
  struct fuse_args *p = ({ req->args = &args; });
  args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Refused("sx_send", absl::StrCat("the object `args` escapes: ", why)),
          Refused("sx_send#1",
                  "`req->args = &args` sends `&args`, but its value is used"),
          Refused("sx_send#2",
                  absl::StrCat("opcode: the object escapes: ", why))));
}

// A local root sent by a funnel member that does not wait for the reply
// (req.c's fuse_simple_background): the request outlives the call, so the
// object's stores after it and its end are not the request's. The row is
// refused.
TEST(AnalysisTest, ASendThatDoesNotWaitForTheReplyIsRefused) {
  EXPECT_THAT(RowsOf(R"(
int simple_background(struct fuse_mount *fm, struct fuse_args *args) {
  struct fuse_req req;
  fuse_args_to_req(&req, args);
  return 0;
}
long background(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  return simple_background(fm, &args);
})"),
              UnorderedElementsAre(Refused(
                  "background#1",
                  "the request outlives the call: no funnel member that "
                  "waits for the reply sends it",
                  "1[FUSE_LOOKUP]")));
}

// A funnel member named as waiting that no unit defines is a wrong name for
// this kernel: the run fails rather than refuse every row.
TEST(AnalysisTest, AWaitingFunnelMemberNoUnitDefinesFails) {
  SliceOptions options = KernelStages();
  options.synchronous.insert("fuse_chan_send");
  std::vector<SourceFile> files = {
      {.name = "fs/fuse/fixture.c", .code = kPrelude}};
  EXPECT_THAT(
      RowsOfSources(files, options),
      StatusIs(absl::StatusCode::kNotFound, HasSubstr("fuse_chan_send")));
}

// The other types a request's args can be reached in: a record holding a
// request (or an array of them) copied whole, a request's address turned
// into an integer, and a union holding a request, whose other members
// overlay its args (HoldsRequest, RequestCast, D6).
TEST(AnalysisTest, EveryTypeThatHoldsARequestIsFollowed) {
  EXPECT_THAT(
      RowsOf(R"(
extern struct fuse_args global_args;
struct wrapped { struct fuse_req r; };
struct several { int n; struct fuse_req rs[2]; };
struct view { struct fuse_args *a; };
union punned { struct fuse_req r; struct view o; };
void copy_wrapped(struct wrapped *a, const struct wrapped *b) { *a = *b; }
void copy_several(struct several *a, const struct several *b) { *a = *b; }
unsigned long req_addr(struct fuse_req *req) { return (unsigned long)req; }
void pun(union punned *u) { u->o.a = &global_args; }
void pun_init(void) { union punned u = { .o = { &global_args } }; })"),
      UnorderedElementsAre(
          Refused("copy_wrapped", "`*b` copies a whole struct fuse_req"),
          Refused("copy_several", "`*b` copies a whole struct fuse_req"),
          Refused("req_addr",
                  "`(unsigned long)req` converts a struct fuse_req's address "
                  "to `unsigned long`"),
          Refused("pun",
                  "`u->o` is a member of a union that holds a struct "
                  "fuse_req"),
          Refused("pun_init",
                  "`{ .o = { &global_args } }` sets a union that holds a "
                  "struct fuse_req")));
}

// A local declared in a loop holds a value per iteration: two sizes stored
// from it are not one variable's value (the unchanged-variable rule).
TEST(AnalysisTest, AVariableDeclaredInALoopIsNotUnchanged) {
  std::string op = "1[FUSE_LOOKUP]";
  std::string why =
      "`s` is not a constant, strlen+1 or a variable the "
      "function never changes";
  EXPECT_THAT(
      RowsOf(R"(
long loopvar(struct fuse_mount *fm, const unsigned *sizes) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 2;
  for (int i = 0; i < 2; i++) {
    unsigned s = sizes[i];
    if (i)
      args.in_args[1].size = s;
    else
      args.in_args[0].size = s;
  }
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          WhollyRefused("loopvar#1", "fuse_simple_request", op, "0[{}];0[{}]",
                        "-", "opaque"),
          Refused("loopvar#1", absl::StrCat("in_args[0].size: ", why), op),
          Refused("loopvar#1", absl::StrCat("in_args[1].size: ", why), op)));
}

// The rows of `files`, each parsed with `arguments` and no prelude, for the
// kernel `k` with `root` stripped from the file names.
absl::StatusOr<std::vector<std::string>> RowsOfUnits(
    const std::vector<SourceFile> &files,
    const std::vector<std::string> &arguments, std::string_view root,
    const SliceOptions &options) {
  std::vector<std::unique_ptr<clang::ASTUnit>> units;
  std::vector<clang::ASTContext *> contexts;
  for (const SourceFile &file : files) {
    absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit =
        ParseUnit(file.code, arguments, file.name);
    if (!unit.ok()) {
      return unit.status();
    }
    contexts.push_back(&(*unit)->getASTContext());
    units.push_back(*std::move(unit));
  }
  return KernelRows("k", contexts, root, options);
}

// The root given is stripped from each file name with the `/` after it; a
// name it does not begin is printed whole (extract_main's --root).
TEST(AnalysisTest, TheRootIsStrippedFromTheFileNames) {
  std::vector<SourceFile> files = {
      {.name = "fs/fuse/fixture.c", .code = absl::StrCat(kPrelude, R"(
long unknown(struct fuse_mount *fm) {
  struct fuse_args args = {};
  unknown_fill(&args);
  return fuse_simple_request(fm, &args);
})")}};
  std::string why =
      "`unknown_fill(&args)` passes it to unknown_fill: unknown_fill has no "
      "body in the units given";
  EXPECT_THAT(
      RowsOfUnits(files, {"-std=gnu11"}, "fs", KernelStages()),
      IsOkAndHolds(UnorderedElementsAre(
          absl::StrCat("k fuse/fixture.c:unknown not derived: the object "
                       "`args` escapes: ",
                       why),
          absl::StrCat("k fuse/fixture.c:unknown#1 not derived: opcode: the "
                       "object escapes: ",
                       why))));
  EXPECT_THAT(RowsOfUnits(files, {"-std=gnu11"}, "elsewhere", KernelStages()),
              IsOkAndHolds(UnorderedElementsAreArray(Escaped("unknown", why))));
}

// A source Clang cannot parse, or a file its driver makes no compilation of
// (an object file: no cc1 job, so buildASTFromCodeWithArgs returns null),
// is an error that names the file, not rows.
TEST(AnalysisTest, ASourceClangCannotParseIsAnError) {
  EXPECT_THAT(ParseUnit("int x = ;", {"-std=gnu11"}, "bad.c"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("Clang could not parse bad.c")));
  EXPECT_THAT(ParseUnit("int x;", {"-std=gnu11"}, "built.o"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("Clang could not parse built.o")));
  std::vector<SourceFile> files = {{.name = "bad.c", .code = "int x = ;"}};
  EXPECT_THAT(RowsOfSources(files, KernelStages()),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("Clang could not parse bad.c")));
}

// What the funnel closure does not follow to a send: a local of static
// storage (no root), an object reached through a pointer to a pointer, a
// pointer held in a local, and a `void *` parameter converted implicitly
// (IsSubject); a call that hands such an object to a callee whose effect
// is not derived, and one to a callee that only stores (CallClosureRows).
TEST(AnalysisTest, ObjectsTheClosureDoesNotFollowAreRows) {
  std::string tail = ", which is not a local struct fuse_args or a parameter";
  EXPECT_THAT(
      RowsOf(R"(
long from_static(struct fuse_mount *fm) {
  static struct fuse_args s;
  s.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &s);
}
long from_deref(struct fuse_mount *fm, struct fuse_args **pp) {
  return fuse_simple_request(fm, *pp);
}
long from_void(struct fuse_mount *fm, void *opaque) {
  return fuse_simple_request(fm, opaque);
}
void fill_other(struct fuse_args **pp) {
  struct fuse_args *p = *pp;
  unknown_fill(p);
  fuse_set_zero_arg0(p);
})"),
      UnorderedElementsAre(
          Refused(
              "from_static#1",
              absl::StrCat("`fuse_simple_request(fm, &s)` sends `&s`", tail)),
          Refused(
              "from_deref#1",
              absl::StrCat("`fuse_simple_request(fm, *pp)` sends `*pp`", tail)),
          Refused("from_void#1",
                  absl::StrCat("`fuse_simple_request(fm, opaque)` sends "
                               "`opaque`",
                               tail)),
          Refused("fill_other",
                  absl::StrCat("`unknown_fill(p)` sends `p`", tail,
                               ", to unknown_fill, whose effect is not "
                               "derived: unknown_fill has no body in the "
                               "units given"))));
}

// A store into a request kept by a designated initialiser (two parents: the
// syntactic designator and the semantic list), the object's address in
// such an initialiser, and a send that is a statement expression's
// statement but not its value (ValueUnused, Parent).
TEST(AnalysisTest, ASendsValueKeptInAnInitialiserIsAnEscape) {
  std::string op = "1[FUSE_LOOKUP]";
  EXPECT_THAT(
      RowsOf(R"(
struct holder2 { struct fuse_args *p; };
long kept(struct fuse_req *req) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  struct holder2 h = { .p = req->args = &args };
  return h.p != 0;
}
long designated(struct fuse_mount *fm) {
  struct fuse_args args = {};
  struct holder2 h = { .p = &args };
  return fuse_simple_request(fm, h.p);
}
long in_statement_expression(struct fuse_req *req) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  ({ req->args = &args; 0; });
  return 0;
})"),
      UnorderedElementsAre(
          Refused("kept",
                  "the object `args` escapes: `req->args = &args` "
                  "takes its address"),
          Refused("kept#1",
                  "`req->args = &args` sends `&args`, but its value is used"),
          Refused("designated",
                  "the object `args` escapes: `&args` takes its address"),
          Refused("designated#1",
                  "`fuse_simple_request(fm, h.p)` sends `h.p`, which is not a "
                  "local struct fuse_args or a parameter"),
          Refused("in_statement_expression#1",
                  "the request outlives the call: no funnel member that "
                  "waits for the reply sends it",
                  op)));
}

// A static function declared and defined nowhere has no body: an escape
// (Engine::Definition looks in other units only for external linkage).
TEST(AnalysisTest, AStaticCalleeWithNoDefinitionIsAnEscape) {
  EXPECT_THAT(RowsOf(R"(
static void hidden(struct fuse_args *args);
long via_hidden(struct fuse_mount *fm) {
  struct fuse_args args = {};
  hidden(&args);
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(Escaped(
                  "via_hidden",
                  "`hidden(&args)` passes it to hidden: hidden has no body in "
                  "the units given")));
}

// A string's variable that is not one value in all of the function: a local
// with no initialiser, a static local, a global, and a struct qstr held by
// value, which is not an integer or a pointer (Invariant).
TEST(AnalysisTest, AStringsVariableMustBeAnUnchangedScalarLocal) {
  std::string op = "10[FUSE_UNLINK]";
  auto moved = [](std::string_view string) {
    return absl::StrCat("in_args[1].size: `strlen(", string,
                        ") + 1`: the string `", string,
                        "` is not a variable the function never changes");
  };
  auto declared = [](std::string_view function, std::string_view params,
                     std::string_view declaration) {
    return absl::StrCat("long ", function, "(struct fuse_mount *fm", params,
                        ") {\n", declaration, R"(
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = strlen(s) + 1;
  args.in_args[1].value = s;
  return fuse_simple_request(fm, &args);
}
)");
  };
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          "const char *global_name;\n",
          declared("no_init", ", const char *name",
                   "  const char *s;\n  s = name;"),
          declared("static_local", "", "  static const char *s = \"ab\";"),
          Unlink("global", "", "global_name", ""),
          R"(
long by_value(struct fuse_mount *fm, struct qstr q) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = q.len + 1;
  args.in_args[1].value = q.name;
  return fuse_simple_request(fm, &args);
})")),
      UnorderedElementsAre(
          Refused("no_init#1", moved("s"), op),
          Refused("static_local#1", moved("s"), op),
          Refused("global#1", moved("global_name"), op),
          Refused("by_value#1",
                  "in_args[1].size: `q.len + 1`: the string `q` is not a "
                  "variable the function never changes",
                  op)));
}

// The value of a string's variable read in each way ValueOnlyRead takes as
// harmless (design, step 4): a condition of an if, a while, a do and a
// for, a `!`, a logical operator, an operand of sizeof, a comma's left, a
// return, an initialiser and an initialiser list, a statement expression's
// value, a statement that discards it, a value carried by a comma's right,
// a unary +, - or ~, and a `->` on a cast of it whose field is loaded.
// Each of these sites is derived.
TEST(AnalysisTest, AStringReadInEveryHarmlessWayIsDerived) {
  std::string by_name = ", const char *name";
  std::vector<std::pair<std::string_view, std::string_view>> reads = {
      {"if_cond", "  if (name) {}"},
      {"while_cond", "  while (name) break;"},
      {"do_cond", "  do {} while (name);"},
      {"negation", "  (void)!name;"},
      {"for_cond", "  for (; name;) break;"},
      {"logical", "  (void)(name && fm);"},
      {"in_sizeof", "  (void)sizeof(name + 1);"},
      {"in_typeof", "  typeof(name + 0) t = 0;"},
      {"comma_left", "  (void)(name + 0, 0);"},
      {"comma_right", "  (void)((0, name) == 0);"},
      {"returned", "  if (!fm) return (long)name;"},
      {"copied", "  const char *copy = name; (void)copy;"},
      {"listed", "  const char *list[1] = { name }; (void)list;"},
      {"statement_value", "  (void)({ name + 0; });"},
      {"discarded", "  name + 0;"},
      {"plus", "  (void)(+(unsigned long)name == 0);"},
      {"minus", "  (void)(-(long)name == 0);"},
      {"complement", "  (void)(~(unsigned long)name == 0);"},
      {"cast_arrow", "  (void)(((const struct holder *)name)->s == 0);"},
  };
  std::string code = "struct holder { char *s; };\n";
  std::vector<std::string> rows;
  for (const auto &[function, between] : reads) {
    absl::StrAppend(&code, Unlink(function, by_name, "name", between));
    // An if's or a loop's condition is a guard, here opaque; `&&` in a
    // value is no terminator that labels an edge (Engine::Edges).
    bool guarded = absl::StrContains(between, "if") ||
                   absl::StrContains(between, "while") ||
                   absl::StrContains(between, "for");
    rows.push_back(Derived(absl::StrCat(function, "#1"), "fuse_simple_request",
                           "10[FUSE_UNLINK]",
                           "0[sizeof(struct fuse_zero_header)];cstr[name]", "-",
                           guarded ? "opaque" : "-"));
  }
  EXPECT_THAT(RowsOf(code), UnorderedElementsAreArray(rows));
}

// What is not harmless: an indirect call's argument, a for loop's
// first clause, a field in an operand of typeof (whose parent is a type:
// design, step 4), and a `->` on a cast of it whose array field decays (not
// loaded). Each makes the size no string's. An operand of __extension__, and
// `.` on a value carried as a whole struct, are not listed.
TEST(AnalysisTest, AStringUsedOtherwiseIsNotARead) {
  std::string op = "10[FUSE_UNLINK]";
  std::string name =
      "in_args[1].size: `strlen(name) + 1`: the string `name` is not a "
      "variable the function never changes";
  std::string by_name = ", const char *name";
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          "struct inline_name { char s[8]; };\n",
          Unlink("indirect", ", const char *name, void (*fp)(const char *)",
                 "name", "  fp(name);"),
          Unlink("extension", by_name, "name",
                 "  (void)(__extension__ (name + 0) == 0);"),
          Unlink("for_init", by_name, "name", "  for (name + 0;;) break;"),
          "struct named { char *s; };\n",
          Unlink("field_in_typeof", ", struct named *b", "b->s",
                 "  typeof(b->s + 0) t = 0;"),
          Unlink("cast_array", by_name, "name",
                 "  (void)strlen(((const struct inline_name *)name)->s);"),
          "struct inner2 { char *s; int n; };\n"
          "struct outer { struct inner2 in; };\n",
          Unlink("member_of_value", ", const struct outer *o", "o->in.s",
                 "  (void)((0, o->in).n == 0);"))),
      UnorderedElementsAreArray(AllOf(
          {{Refused("indirect#1", name, op), Refused("for_init#1", name, op),
            Refused("field_in_typeof#1",
                    "in_args[1].size: `strlen(b->s) + 1`: the string `b->s` is "
                    "not a variable the function never changes",
                    op),
            Refused("cast_array#1", name, op)},
           NotListedRows("extension", "__extension__ (name + 0)",
                         "unary operator __extension__"),
           NotListedRows("member_of_value", "(void)((0, o->in).n == 0)",
                         "statement ExprWithCleanups")})));
}

// A guard negated by `!` is the negation of the field's literal (D9).
TEST(AnalysisTest, ANegatedConnectionFieldIsANegatedGuard) {
  std::string op = "3[FUSE_GETATTR]";
  EXPECT_THAT(
      RowsOf(R"(
long negated(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_GETATTR;
  args.out_numargs = 1;
  if (!fm->fc->setxattr_ext)
    args.out_args[0].size = 8;
  else
    args.out_args[0].size = 16;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(Derived("negated#1", "fuse_simple_request", op, "-",
                                   "8", "!(fuse_conn.setxattr_ext)"),
                           Derived("negated#1", "fuse_simple_request", op, "-",
                                   "16", "!(!(fuse_conn.setxattr_ext))")));
}

// Sizes that look like a string's and are not: strlen less one, plus two,
// a qstr's other field plus one, an indirect call plus one, a call of
// another function plus one, and a pointer (Classify). A floating type is not
// listed.
TEST(AnalysisTest, SizesThatAreNotAStringsAreTop) {
  std::string op = "10[FUSE_UNLINK]";
  auto top = [&](std::string_view function, std::string_view text) {
    return Refused(absl::StrCat(function, "#1"),
                   absl::StrCat("in_args[1].size: `", text,
                                "` is not a constant, strlen+1 or a variable "
                                "the function never changes"),
                   op);
  };
  auto size = [](std::string_view function, std::string_view params,
                 std::string_view value) {
    return absl::StrCat("long ", function, "(struct fuse_mount *fm", params,
                        R"() {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 2;
  fuse_set_zero_arg0(&args);
  args.in_args[1].size = )",
                        value, R"(;
  return fuse_simple_request(fm, &args);
}
)");
  };
  EXPECT_THAT(
      RowsOf(absl::StrCat(
          "#pragma clang diagnostic ignored \"-Wint-conversion\"\n"
          "unsigned long other_len(const char *);\n",
          size("less", ", const char *name", "strlen(name) - 1"),
          size("plus_two", ", const char *name", "strlen(name) + 2"),
          size("hash", ", struct qstr *q", "q->hash + 1"),
          size("indirect",
               ", const char *name, unsigned long (*len)(const char *)",
               "len(name) + 1"),
          size("other", ", const char *name", "other_len(name) + 1"),
          size("pointer", ", const char *name", "name"),
          size("floating", ", double d", "d"))),
      UnorderedElementsAreArray(AllOf(
          {{top("less", "strlen(name) - 1"),
            top("plus_two", "strlen(name) + 2"), top("hash", "q->hash + 1"),
            top("indirect", "len(name) + 1"),
            top("other", "other_len(name) + 1"), top("pointer", "name")},
           NotListedRows("floating", "floating", "builtin type double")})));
}

// The uses of the object a plan classifies other than the kernel's: a send
// by a store when the object has escaped, a helper that changes its
// pointer, __extension__ on the object (not listed) and the arm a
// __builtin_choose_expr chooses, the object as a comma's left (C
// loads it: a read), a copy out of it whole and a store of it whole, a
// typeof of it, and a variadic argument (UseOf and its parts).
TEST(AnalysisTest, EveryOtherUseOfTheObjectIsClassified) {
  std::string top = "opcode: the whole object is stored by `args = *src`";
  EXPECT_THAT(
      RowsOf(R"(
void logv(const char *, ...);
long escaped_send(struct fuse_req *req) {
  struct fuse_args args = {};
  unknown_fill(&args);
  req->args = &args;
  return 0;
}
static void reset(struct fuse_args *args) { args = 0; }
long via_reset(struct fuse_mount *fm) {
  struct fuse_args args = {};
  reset(&args);
  return fuse_simple_request(fm, &args);
}
long extension(struct fuse_mount *fm) {
  struct fuse_args args = {};
  (void)__extension__ args;
  return fuse_simple_request(fm, &args);
}
long chosen(struct fuse_mount *fm) {
  struct fuse_args args = {};
  __builtin_choose_expr(1, args, 0).opcode = 1;
  return fuse_simple_request(fm, &args);
}
long comma(struct fuse_mount *fm) {
  struct fuse_args args = {};
  (void)(args, 0);
  return fuse_simple_request(fm, &args);
}
long whole(struct fuse_mount *fm, const struct fuse_args *src) {
  struct fuse_args args = {};
  struct fuse_args copy = args;
  (void)copy;
  args = *src;
  return fuse_simple_request(fm, &args);
}
long variadic(struct fuse_mount *fm) {
  struct fuse_args args = {};
  logv("x", &args);
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Escaped("escaped_send",
                  "`unknown_fill(&args)` passes it to unknown_fill: "
                  "unknown_fill has no body in the units given")[0],
          Escaped("escaped_send",
                  "`unknown_fill(&args)` passes it to unknown_fill: "
                  "unknown_fill has no body in the units given")[1],
          Escaped("via_reset",
                  "`reset(&args)` passes it to reset: the pointer `args` is "
                  "changed or its address taken")[0],
          Escaped("via_reset",
                  "`reset(&args)` passes it to reset: the pointer `args` is "
                  "changed or its address taken")[1],
          NotListedRows("extension", "__extension__ args",
                        "unary operator __extension__")[0],
          NotListedRows("extension", "__extension__ args",
                        "unary operator __extension__")[1],
          NotListedRows("extension", "__extension__ args",
                        "unary operator __extension__")[2],
          Escaped("chosen",
                  "`__builtin_choose_expr(1, args, 0)` uses the object")[0],
          Escaped("chosen",
                  "`__builtin_choose_expr(1, args, 0)` uses the object")[1],
          Derived("comma#1", "fuse_simple_request", "0[{}]", "-", "-"),
          Refused("whole#1", top),
          Escaped("variadic",
                  "`logv(\"x\", &args)` passes it to logv as other than a "
                  "struct fuse_args *")[0],
          Escaped("variadic",
                  "`logv(\"x\", &args)` passes it to logv as other than a "
                  "struct fuse_args *")[1]));
}

// The stores to fields and elements a plan classifies other than the
// kernel's: untracked fields, an index outside the array (either side), an
// index the analysis cannot evaluate (a size and a value), a whole element
// read, the array, an element and a field named in a typeof, a field's
// address, and
// the compound stores (+=, -=, *=, --, and += of a variable).
TEST(AnalysisTest, EveryOtherStoreToAFieldIsClassified) {
  std::string op = "1[FUSE_LOOKUP]";
  EXPECT_THAT(
      RowsOf(R"(
long untracked(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.nodeid = 5;
  args.force = 1;
  return fuse_simple_request(fm, &args);
}
long past_end(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.in_args[4].size = 1;
  return fuse_simple_request(fm, &args);
}
long before_start(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.in_args[-1].size = 1;
  return fuse_simple_request(fm, &args);
}
long unknown_index(struct fuse_mount *fm, int n, const char *name) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[n].size = 4;
  args.in_args[n].value = name;
  return fuse_simple_request(fm, &args);
}
long element_read(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  struct fuse_in_arg a = args.in_args[0];
  (void)a;
  return fuse_simple_request(fm, &args);
}
long array_kept(struct fuse_mount *fm) {
  struct fuse_args args = {};
  struct fuse_in_arg *p = args.in_args;
  (void)p;
  return fuse_simple_request(fm, &args);
}
long field_address(struct fuse_mount *fm) {
  struct fuse_args args = {};
  u32 *o = &args.opcode;
  (void)o;
  return fuse_simple_request(fm, &args);
}
long compound(struct fuse_mount *fm, unsigned n) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 3;
  args.in_numargs--;
  args.in_args[0].size = 10;
  args.in_args[0].size += 4;
  args.in_args[0].size -= 2;
  args.in_args[1].size = 3;
  args.in_args[1].size *= 2;
  return fuse_simple_request(fm, &args);
}
long added(struct fuse_mount *fm, unsigned n) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_numargs += n;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Derived("untracked#1", "fuse_simple_request", op, "-", "-"),
          Escaped("past_end", "`args.in_args[4]` is outside the array")[0],
          Refused("past_end#1",
                  "opcode: the object escapes: `args.in_args[4]` is outside "
                  "the array"),
          Escaped("before_start", "`args.in_args[-1]` is outside the array")[0],
          Refused("before_start#1",
                  "opcode: the object escapes: `args.in_args[-1]` is outside "
                  "the array"),
          Refused("unknown_index#1",
                  "in_args[0].size: `args.in_args[n].size = 4` stores at an "
                  "index the analysis cannot evaluate",
                  op),
          Derived("element_read#1", "fuse_simple_request", op, "-", "-"),
          Escaped("array_kept",
                  "`args.in_args` is used other than by an index")[0],
          Escaped("array_kept",
                  "`args.in_args` is used other than by an index")[1],
          Escaped("field_address",
                  "`&args.opcode` takes the address of a field")[0],
          Escaped("field_address",
                  "`&args.opcode` takes the address of a field")[1],
          Refused("compound#1",
                  "in_args[1].size: `args.in_args[1].size *= 2` is not "
                  "interpreted",
                  op),
          Refused("added#1",
                  "in_numargs: `args.in_numargs += n` is not interpreted",
                  op)));
}

// Values a field cannot hold, or does not hold as a row reads it: a
// string's length in the opcode, a count decremented below zero and one
// incremented past its field's width (a constant stored is converted to
// the field's type first, so only compound stores leave its range), a
// count larger than its array, and an unchanged variable that is not a
// parameter in a field that is not a size (Fit, Refusal).
TEST(AnalysisTest, ValuesAFieldCannotHoldAreRefused) {
  std::string op = "1[FUSE_LOOKUP]";
  EXPECT_THAT(
      RowsOf(R"(
long length_opcode(struct fuse_mount *fm, const char *name) {
  struct fuse_args args = {};
  args.opcode = strlen(name) + 1;
  return fuse_simple_request(fm, &args);
}
long negative(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 0;
  args.in_numargs--;
  return fuse_simple_request(fm, &args);
}
long too_wide(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 255;
  args.in_numargs += 1;
  return fuse_simple_request(fm, &args);
}
long too_many(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 5;
  return fuse_simple_request(fm, &args);
}
long local_opcode(struct fuse_mount *fm) {
  struct fuse_args args = {};
  const u32 op = fm->fc->minor;
  args.opcode = op;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Refused("length_opcode#1",
                  "opcode: a string length is stored in opcode"),
          Refused("negative#1",
                  "in_numargs: the value -1 does not fit in_numargs", op),
          Refused("too_wide#1",
                  "in_numargs: the value 256 does not fit in_numargs", op),
          Refused("too_many#1", "in_numargs: 5 is more than the array holds",
                  op),
          Refused("local_opcode#1", "opcode: `op` is not a constant")));
}

// A string's size whose element's value is not that string: in a reply
// (which has no value slot), with no value stored, and with another path
// from the same variable (StringRefusal, D8).
TEST(AnalysisTest, AStringSizeWithoutItsStringIsRefused) {
  std::string op = "10[FUSE_UNLINK]";
  EXPECT_THAT(
      RowsOf(R"(
struct pair { const char *s; const char *t; };
long in_reply(struct fuse_mount *fm, const char *name) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.out_numargs = 1;
  args.out_args[0].size = strlen(name) + 1;
  return fuse_simple_request(fm, &args);
}
long no_value(struct fuse_mount *fm, const char *name) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 1;
  args.in_args[0].size = strlen(name) + 1;
  return fuse_simple_request(fm, &args);
}
long other_path(struct fuse_mount *fm, const struct pair *b) {
  struct fuse_args args = {};
  args.opcode = FUSE_UNLINK;
  args.in_numargs = 1;
  args.in_args[0].size = strlen(b->s) + 1;
  args.in_args[0].value = b->t;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Refused("in_reply#1",
                  "out_args[0].size: strlen+1 of `name`, but its element's "
                  "value is not that string",
                  op),
          Refused("no_value#1",
                  "in_args[0].size: strlen+1 of `name`, but its element's "
                  "value is not that string",
                  op),
          Refused("other_path#1",
                  "in_args[0].size: strlen+1 of `b->s`, but its element's "
                  "value is not that string",
                  op)));
}

// Initialisers of the object: zero through a nested list with an array
// filler, and a field set to what is not known (InitialFields).
TEST(AnalysisTest, AnInitialiserIsZeroOnlyWhenEveryValueIs) {
  std::string op = "1[FUSE_LOOKUP]";
  EXPECT_THAT(RowsOf(R"(
long nested_zero(struct fuse_mount *fm) {
  struct fuse_args args = { .opcode = 0, .in_args = { { 0 } } };
  args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &args);
}
long nonzero(struct fuse_mount *fm, unsigned char n) {
  struct fuse_args args = { .in_numargs = n };
  args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(
                  Derived("nested_zero#1", "fuse_simple_request", op, "-", "-"),
                  Refused("nonzero#1",
                          "in_numargs: the initialiser gives it `n`", op)));
}

// A funnel member that waits for the reply and runs no post-funnel stage:
// its rows say compat=none.
TEST(AnalysisTest, ASendWithNoPostFunnelStageIsNotAdjusted) {
  SliceOptions options = KernelStages();
  options.synchronous.insert("wait_unadjusted");
  std::vector<SourceFile> files = {
      {.name = "fs/fuse/fixture.c", .code = absl::StrCat(kPrelude, R"(
static void force(struct fuse_args *args) { args->force = 1; }
long wait_unadjusted(struct fuse_args *args) {
  struct fuse_req req;
  if (args->force)
    return -1;
  force(args);
  fuse_args_to_req(&req, args);
  return 0;
}
long plain(void) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  return wait_unadjusted(&args);
})")}};
  EXPECT_THAT(RowsOfSources(files, options),
              IsOkAndHolds(UnorderedElementsAre(
                  Derived("plain#1", "wait_unadjusted", "1[FUSE_LOOKUP]", "-",
                          "-", "opaque", kDefaultFlags, "none"))));
}

// Calls a send site is found in other than the kernel's: a callee whose
// object parameter comes first, and an old-style definition called with
// fewer arguments than it has parameters (SendSites, CallClosureRows), whose
// type has no prototype and is not listed.
TEST(AnalysisTest, SendSitesOfOtherCallShapes) {
  EXPECT_THAT(
      RowsOf(R"(
static long send_first(struct fuse_args *args, struct fuse_mount *fm) {
  return fuse_simple_request(fm, args);
}
long first(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  return send_first(&args, fm);
}
long old_style(a, fm) struct fuse_args *a; struct fuse_mount *fm; {
  return fuse_simple_request(fm, a);
}
long fewer(struct fuse_args *p) { return old_style(p); })"),
      UnorderedElementsAre(
          Derived("first#1", "send_first", "1[FUSE_LOOKUP]", "-", "-"),
          Refused("fewer", NotListed("old_style", "type FunctionNoProto"))));
}

// A callee that never returns leaves no state after its call, so the send
// after it has no shape, and a row that says so (Run: a block first reached
// with no shapes, and an exit never reached).
TEST(AnalysisTest, ACalleeThatNeverReturnsLeavesNoShape) {
  EXPECT_THAT(RowsOf(R"(
static void spin(struct fuse_args *args) {
  args->opcode = FUSE_LOOKUP;
  for (;;) {
  }
}
long after_spin(struct fuse_mount *fm) {
  struct fuse_args args = {};
  spin(&args);
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(Refused(
                  "after_spin#1",
                  "no shape reaches it: each path to it stays in a callee, or "
                  "has no object")));
}

// Code that sets nothing of a request: a conversion of a pointer to an
// incomplete type and of a request's address to a boolean, initialisers of
// a request that leave its args zero, a nested brace list and a statement
// expression with a for loop (whose absent clauses are null children) in
// an initialiser, a store of null into a
// request's args, a union that holds no request, and a function whose
// address is taken that neither sends nor fails to derive (RequestUse,
// AddressTakenRows). Beside them, a request's args named in a typeof, and
// the address of a function with no body taken, are rows.
TEST(AnalysisTest, CodeThatSetsNoRequestsArgsIsNoRow) {
  EXPECT_THAT(
      RowsOf(R"(
struct opaque;
void take(void *);
void register_cb(void (*)(struct fuse_args *));
void conversions(struct opaque *p, struct fuse_req *req) {
  take(p);
  _Bool b = req;
  (void)b;
}
void initialisers(struct fuse_mount *fm) {
  struct fuse_req r0 = { 0 };
  struct fuse_req r1 = {};
  int m[1][1] = { { 0 } };
  int v[1] = { ({ for (;;) break; 0; }) };
  union { int a; long b; } u = { 1 };
}
void cleared(struct fuse_req *req) { req->args = 0; }
void callbacks(void) {
  register_cb(fuse_set_zero_arg0);
  register_cb(unknown_fill);
}
void named(void) {
  typeof(((struct fuse_req *)0)->args) p = 0;
  (void)p;
})"),
      UnorderedElementsAre(
          Refused("unknown_fill",
                  "its address is taken, and it sends the object or its "
                  "effect is not derived: a send through the pointer is not "
                  "derived"),
          Refused("named",
                  "`((struct fuse_req *)0)->args` uses a request's args by a "
                  "form the analysis does not recognise")));
}

// A kernel whose struct fuse_args differs from the prelude's: a 64-bit
// size (Fit's widest field), a field the analysis does not know (it fails
// closed), a reply array that is a pointer, more request
// elements than a row has, a request whose args is not its first field,
// and a strlen that takes two arguments (FieldUse, StringSize,
// ArgsInitialised).
TEST(AnalysisTest, OtherLayoutsOfTheArgumentsAreFollowedOrRefused) {
  constexpr char kWide[] = R"(
struct fuse_in_arg { unsigned long long size; const void *value; };
struct fuse_arg { unsigned size; void *value; };
struct fuse_args {
  unsigned opcode; unsigned char in_numargs; unsigned char out_numargs;
  struct fuse_in_arg in_args[4]; struct fuse_arg *out_args; int extra;
};
struct fuse_req { int flags; struct fuse_args *args; };
struct fuse_mount;
static void to_req(struct fuse_req *req, struct fuse_args *args) {
  req->args = args;
}
long wait_send(struct fuse_mount *fm, struct fuse_args *args) {
  struct fuse_req req;
  to_req(&req, args);
  return 0;
}
static unsigned long strlen(const char *s, int n) { return n; }
long big(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.in_numargs = 1;
  args.in_args[0].size = 5;
  return wait_send(fm, &args);
}
long out_pointer(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.out_args[0].size = 1;
  return wait_send(fm, &args);
}
long extra_field(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.extra = 1;
  return wait_send(fm, &args);
}
long extra_initialised(struct fuse_mount *fm) {
  struct fuse_args args = { .opcode = 1, .extra = 2 };
  return wait_send(fm, &args);
}
long two_arguments(struct fuse_mount *fm, const char *name) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.in_numargs = 1;
  args.in_args[0].size = strlen(name, 1) + 1;
  args.in_args[0].value = name;
  return wait_send(fm, &args);
}
void requests(void) {
  struct fuse_req a = { .flags = 1 };
  struct fuse_req b = { 1, 0 };
}
)";
  constexpr char kFive[] = R"(
struct fuse_in_arg { unsigned size; const void *value; };
struct fuse_args {
  unsigned opcode; unsigned char in_numargs; struct fuse_in_arg in_args[5];
};
struct fuse_req { struct fuse_args *args; };
struct fuse_mount;
long wait_send(struct fuse_mount *fm, struct fuse_args *args) {
  struct fuse_req req;
  req.args = args;
  return 0;
}
long five(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.in_args[0].size = 1;
  return wait_send(fm, &args);
}
)";
  std::vector<SourceFile> files = {{.name = "fs/fuse/wide.c", .code = kWide},
                                   {.name = "fs/fuse/five.c", .code = kFive}};
  EXPECT_THAT(
      RowsOfUnits(files, {"-std=gnu11"}, "", {.synchronous = {"wait_send"}}),
      IsOkAndHolds(UnorderedElementsAre(
          absl::StrCat("k fs/fuse/wide.c:big#1 derived | via=wait_send | "
                       "op=1 | in=5 | out=- | ",
                       kDefaultFlags, " | compat=none | guard=-"),
          "k fs/fuse/wide.c:out_pointer not derived: the object `args` "
          "escapes: `args.out_args` is used other than by an index",
          "k fs/fuse/wide.c:out_pointer#1 not derived: opcode: the object "
          "escapes: `args.out_args` is used other than by an index",
          "k fs/fuse/wide.c:extra_field not derived: the object `args` "
          "escapes: the field extra is not known",
          "k fs/fuse/wide.c:extra_field#1 not derived: opcode: the object "
          "escapes: the field extra is not known",
          "k fs/fuse/wide.c:extra_initialised#1 not derived: opcode: the "
          "initialiser gives it `2`",
          "k fs/fuse/wide.c:two_arguments#1 not derived: in_args[0].size: "
          "`strlen(name, 1) + 1` is not a constant, strlen+1 or a variable "
          "the function never changes | op=1",
          "k fs/fuse/five.c:five not derived: the object `args` escapes: "
          "`args.in_args` is used other than by an index",
          "k fs/fuse/five.c:five#1 not derived: opcode: the object escapes: "
          "`args.in_args` is used other than by an index")));
}

// An unnamed bit-field takes no initialiser: the semantic list holds one
// per named field, in order (SemaInit.cpp, FillInEmptyInitializations
// skips isUnnamedBitField), so a request's args after one is initialised by
// the list's element before its field index, and is seen set.
TEST(AnalysisTest, AnUnnamedBitFieldTakesNoInitialiser) {
  std::vector<SourceFile> files = {{.name = "fs/fuse/padded.c", .code = R"(
struct fuse_args { unsigned opcode; };
struct fuse_req { int flags; int : 3; struct fuse_args *args; };
void padded(struct fuse_args *a) {
  struct fuse_req r = { 1, a };
})"}};
  EXPECT_THAT(RowsOfUnits(files, {"-std=gnu11"}, "", {}),
              IsOkAndHolds(UnorderedElementsAre(
                  "k fs/fuse/padded.c:padded not derived: `{ 1, a }` sets a "
                  "request's args in an initialiser")));
}

// The list of a request nested in another's list is the row
// (ArgsInitialised); a union named fuse_req is a union that holds a request
// (UnionUse), not a struct whose fields ArgsInitialised indexes.
TEST(AnalysisTest, ANestedListAndAUnionRequestAreRows) {
  std::vector<SourceFile> files = {{.name = "fs/fuse/nested.c", .code = R"(
struct fuse_args { unsigned opcode; };
struct fuse_req { struct fuse_args *args; };
struct holder { struct fuse_req r; };
void nested(struct fuse_args *a) {
  struct holder h = { { a } };
})"},
                                   {.name = "fs/fuse/union.c", .code = R"(
struct fuse_args { unsigned opcode; };
union fuse_req { struct fuse_args *args; long raw; };
void as_union(struct fuse_args *a) {
  union fuse_req r = { a };
})"}};
  EXPECT_THAT(
      RowsOfUnits(files, {"-std=gnu11"}, "", {}),
      IsOkAndHolds(UnorderedElementsAre(
          "k fs/fuse/nested.c:nested not derived: `{ a }` sets a request's "
          "args in an initialiser",
          "k fs/fuse/union.c:as_union not derived: `{ a }` sets a union that "
          "holds a struct fuse_req")));
}

// An integer wider than 64 bits (the kernel's u128) has values a 32-bit size
// cannot hold: the field keeps them modulo 2^32 (Preserves). A _BitInt is not
// listed.
TEST(AnalysisTest, AVariableWiderThan64BitsDoesNotFitASize) {
  std::string why =
      "in_args[0].size: `n` has values in_args[0].size cannot hold";
  std::string op = "1[FUSE_LOOKUP]";
  auto sized = [](std::string_view function, std::string_view type) {
    return absl::StrCat("long ", function, "(struct fuse_mount *fm, ", type,
                        R"( n) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = n;
  return fuse_simple_request(fm, &args);
}
)");
  };
  EXPECT_THAT(RowsOf(absl::StrCat(sized("u128", "unsigned __int128"),
                                  sized("s128", "__int128"),
                                  sized("bits129", "unsigned _BitInt(129)"))),
              UnorderedElementsAreArray(AllOf(
                  {{Refused("u128#1", why, op), Refused("s128#1", why, op)},
                   NotListedRows("bits129", "bits129", "type BitInt")})));
}

// A union that holds a request, initialised through the designators of a
// list above it, has no braces of its own: it is a list of the semantic form
// only, whichever member it sets (WholeTreeVisitor, UnionUse).
TEST(AnalysisTest, AUnionInitialisedWithNoBracesOfItsOwnIsARow) {
  std::vector<SourceFile> files = {{.name = "fs/fuse/request.c", .code = R"(
struct fuse_args { unsigned opcode; };
union fuse_req { struct fuse_args *args; long raw; };
struct holder { union fuse_req r; };
void embedded(struct fuse_args *a) {
  struct holder h = { .r.args = a };
})"},
                                   {.name = "fs/fuse/overlaid.c", .code = R"(
struct fuse_args { unsigned opcode; };
struct fuse_req { struct fuse_args *args; };
struct holder { union { struct fuse_req r; void *raw[8]; } u; };
void overlaid(struct fuse_args *a) {
  struct holder h = { .u.raw = { a } };
})"}};
  EXPECT_THAT(
      RowsOfUnits(files, {"-std=gnu11"}, "", {}),
      IsOkAndHolds(UnorderedElementsAre(
          "k fs/fuse/request.c:embedded not derived: `.args = a` sets a union "
          "that holds a struct fuse_req",
          "k fs/fuse/overlaid.c:overlaid not derived: `.raw = { a }` sets a "
          "union that holds a struct fuse_req")));
}

// A builtin that checks its own argument takes it with no conversion to its
// parameter's type (SemaChecking.cpp, BuiltinLaunder), so what it does with a
// pointer is its own: the builtin is not listed. A listed one whose parameter
// is another pointer is an escape (CallUse).
TEST(AnalysisTest, ABuiltinIsListedOrRefusesTheFunction) {
  EXPECT_THAT(RowsOf(R"(
long laundered(struct fuse_mount *fm) {
  struct fuse_args args = {};
  (void)__builtin_launder(&args);
  return fuse_simple_request(fm, &args);
}
long prefetched(struct fuse_mount *fm) {
  struct fuse_args args = {};
  __builtin_prefetch(&args);
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(
                  AllOf({NotListedRows("laundered", "__builtin_launder",
                                       "builtin function __builtin_launder"),
                         Escaped("prefetched", "`&args` takes its address")})));
}

// A local whose initialiser Clang's CFG does not hold is not known to be set
// once: CFGBuilder::VisitDeclSubExpr steps over an ExprWithCleanups, which
// plain C gives an initialiser that calls __builtin_os_log_format
// (SemaChecking.cpp). Neither is listed.
TEST(AnalysisTest, AnInitialiserTheCfgDoesNotHoldRefusesTheFunction) {
  EXPECT_THAT(
      RowsOf(R"(
long cleaned(struct fuse_mount *fm, const unsigned *sizes, char *buf) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 2;
  for (int i = 0; i < 2; i++) {
    unsigned s = sizes[i] + (__builtin_os_log_format(buf, "x") == 0);
    if (i)
      args.in_args[1].size = s;
    else
      args.in_args[0].size = s;
  }
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAreArray(NotListedRows(
          "cleaned", "sizes[i] + (__builtin_os_log_format(buf, \"x\") == 0)",
          "statement ExprWithCleanups")));
}

// A parameter named in a body need not be the function's: one of a
// prototype declared there is in scope in the prototype. It is no object of
// the function, so a send of it is a row (IsSubject).
TEST(AnalysisTest, AParameterOfAPrototypeInABodyIsNoSubject) {
  EXPECT_THAT(
      RowsOf(R"(
void prototyped(struct fuse_mount *fm) {
  long later(struct fuse_args *b,
             char (*p)[sizeof(fuse_simple_request(fm, b))]);
})"),
      UnorderedElementsAre(Refused(
          "prototyped#1",
          "`fuse_simple_request(fm, b)` sends `b`, which is not a local struct "
          "fuse_args or a parameter")));
}

// A parenthesised value that is a block's last statement is carried on only
// when the block is a statement expression's: the statement's parent, past
// the parentheses, is the block of an if (Carried).
TEST(AnalysisTest, AValueInAnotherBlockIsCarriedNowhere) {
  EXPECT_THAT(RowsOf(Unlink("block", ", const char *name", "name",
                            "  if (fm) { (name + 0); }")),
              UnorderedElementsAre(Refused(
                  "block#1",
                  "in_args[1].size: `strlen(name) + 1`: the string `name` is "
                  "not a variable the function never changes",
                  "10[FUSE_UNLINK]")));
}

// A GNU cast to a union that holds a request makes one whose args is the
// value cast (CK_ToUnion), with no initialiser to see it in.
TEST(AnalysisTest, ACastToAUnionThatHoldsARequestIsARow) {
  EXPECT_THAT(RowsOf(R"(
union punned { struct fuse_args *a; struct fuse_req r; };
void take(union punned u);
void to_union(struct fuse_args *p) { take((union punned)p); })"),
              UnorderedElementsAre(Refused(
                  "to_union", NotListed("(union punned)p", "cast ToUnion"))));
}

// An array of the object named in an operand of __alignof__ that is another
// array's index is no element of the object: `tbl`'s element is stored (a
// packed struct fuse_in_arg is aligned to 1, so the store would be one of
// in_args[1].size). It is no use of the object at all (O12).
TEST(AnalysisTest, AnArrayInTheIndexOfAnotherIsNotItsElement) {
  std::vector<SourceFile> files = {{.name = "fs/fuse/fixture.c", .code = R"(
struct fuse_in_arg {
  unsigned size; const void *value;
} __attribute__((packed));
struct fuse_args {
  unsigned opcode; unsigned char in_numargs; struct fuse_in_arg in_args[4];
};
struct fuse_req { struct fuse_args *args; };
static void to_req(struct fuse_req *req, struct fuse_args *args) {
  req->args = args;
}
long wait_send(struct fuse_args *args) {
  struct fuse_req req;
  to_req(&req, args);
  return 0;
}
long indexed(struct fuse_in_arg *tbl) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.in_numargs = 2;
  tbl[__alignof__(args.in_args)].size = 7;
  return wait_send(&args);
})"}};
  EXPECT_THAT(
      RowsOfUnits(files, {"-std=gnu11"}, "", {.synchronous = {"wait_send"}}),
      IsOkAndHolds(UnorderedElementsAre(Derived("indexed#1", "wait_send", "1",
                                                "0[{}];0[{}]", "-", "-",
                                                kDefaultFlags, "none"))));
}

// A deferred statement runs at the end of its block, not where it is
// written (-fdefer-ts, C2y's TS 25755), and Clang's CFG has no place for it.
TEST(AnalysisTest, ADeferredStatementRefusesTheFunction) {
  std::vector<SourceFile> files = {
      {.name = "fs/fuse/fixture.c", .code = absl::StrCat(kPrelude, R"(
long deferred(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  _Defer args.opcode = FUSE_GETATTR;
  return fuse_simple_request(fm, &args);
})")}};
  EXPECT_THAT(RowsOfUnits(files, {"-std=gnu11", "-Xclang", "-fdefer-ts"}, "",
                          KernelStages()),
              IsOkAndHolds(testing::Contains(Refused(
                  "deferred", NotListed("_Defer args.opcode = FUSE_GETATTR",
                                        "statement DeferStmt")))));
}

// An _Atomic record holds what it is made of: a copy of one that holds a
// request copies its args.
TEST(AnalysisTest, AnAtomicRequestIsARequest) {
  EXPECT_THAT(RowsOf(R"(
struct wrapped { _Atomic(struct fuse_req) r; };
void copied(struct wrapped *to, const struct wrapped *from) { *to = *from; }
void atomic(_Atomic(struct fuse_req) *to, _Atomic(struct fuse_req) *from) {
  *to = *from;
})"),
              UnorderedElementsAre(
                  Refused("copied", "`*from` copies a whole struct fuse_req"),
                  Refused("atomic", NotListed("atomic", "type Atomic")),
                  Refused("atomic", "`*from` copies a whole struct fuse_req")));
}

// A field's width is its type's, not its storage's: a flag that is a _Bool
// and no bit-field holds 0 and 1, so one incremented twice is 1, and a
// _BitInt(1) in a byte is 0 again.
TEST(AnalysisTest, AFieldsWidthIsNotItsStorage) {
  // The rows of a function that increments a field of the type twice.
  auto twice = [](std::string_view type) {
    return RowsOfUnits({{.name = "fs/fuse/fixture.c",
                         .code = absl::StrCat("struct fuse_args { unsigned "
                                              "opcode; ",
                                              type, R"( in_pages; };
struct fuse_req { struct fuse_args *args; };
long wait_send(struct fuse_args *args) {
  struct fuse_req req;
  req.args = args;
  return 0;
}
long twice(void) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.in_pages++;
  args.in_pages++;
  return wait_send(&args);
})")}},
                       {"-std=gnu11"}, "", {.synchronous = {"wait_send"}});
  };
  EXPECT_THAT(
      twice("_Bool"),
      IsOkAndHolds(UnorderedElementsAre(Refused(
          "twice#1", "in_pages: the value 2 does not fit in_pages", "1"))));
  EXPECT_THAT(twice("unsigned _BitInt(1)"),
              IsOkAndHolds(UnorderedElementsAreArray(
                  NotListedRows("twice", "{}", "type BitInt"))));
}

// What the kinds the kernel's own macros use do to an object: a field read by
// the ?: with no middle operand is a read, and a size it gives is not
// interpreted; a jump to a label a statement expression declares, as
// wait_event's, is a path; a callee renamed by an asm label is another
// function than the one of its name another unit defines
// (Engine::Definition).
TEST(AnalysisTest, KindsWithTheirOwnRulesFollowThem) {
  std::string op = "1[FUSE_LOOKUP]";
  EXPECT_THAT(
      RowsOfFiles({{.name = "fs/fuse/fixture.c", .code = R"(
long either(struct fuse_mount *fm, int err) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  err = args.in_numargs ?: err;
  return err ?: fuse_simple_request(fm, &args);
}
long either_size(struct fuse_mount *fm, unsigned n) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  args.in_args[0].size = n ?: 8;
  return fuse_simple_request(fm, &args);
}
long local_label(struct fuse_mount *fm, int done) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  ({ __label__ out; if (done) goto out; args.opcode = FUSE_GETATTR; out:; });
  return fuse_simple_request(fm, &args);
}
void renamed(struct fuse_args *args) asm("other_fill");
long via_label(struct fuse_mount *fm) {
  struct fuse_args args = {};
  renamed(&args);
  return fuse_simple_request(fm, &args);
})"},
                   {.name = "fs/fuse/other.c",
                    .code = "void renamed(struct fuse_args *args) {}"}}),
      UnorderedElementsAreArray(AllOf(
          {{Derived("either#1", "fuse_simple_request", op, "-", "-"),
            Derived("local_label#1", "fuse_simple_request", op, "-", "-",
                    "opaque"),
            Derived("local_label#1", "fuse_simple_request", "3[FUSE_GETATTR]",
                    "-", "-", "opaque"),
            Refused("either_size#1",
                    "in_args[0].size: `n ?: 8` is not a constant, strlen+1 or "
                    "a variable the function never changes",
                    op)},
           Escaped("via_label",
                   "`renamed(&args)` passes it to renamed: renamed has no "
                   "body in the units given")})));
}

// A field of an element that is neither its size nor its value, as a kernel
// may add, may change the request's shape: it is not known, as a field of the
// object is not, in a request's element and in a reply's.
TEST(AnalysisTest, AnElementsUnknownFieldIsAnEscape) {
  std::vector<SourceFile> files = {{.name = "fs/fuse/fixture.c", .code = R"(
struct fuse_in_arg { unsigned size; const void *value; unsigned more; };
struct fuse_arg { unsigned size; void *value; unsigned more; };
struct fuse_args {
  unsigned opcode;
  struct fuse_in_arg in_args[4]; struct fuse_arg out_args[2];
};
struct fuse_req { struct fuse_args *args; };
static void to_req(struct fuse_req *req, struct fuse_args *args) {
  req->args = args;
}
long wait_send(struct fuse_args *args) {
  struct fuse_req req;
  to_req(&req, args);
  return 0;
}
long in_element(void) {
  struct fuse_args args = {};
  args.in_args[0].more = 8;
  return wait_send(&args);
}
long out_element(void) {
  struct fuse_args args = {};
  args.out_args[0].more = 8;
  return wait_send(&args);
}
long value(void *p) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.out_args[0].value = p;
  return wait_send(&args);
})"}};
  std::string why = "the field more of an element is not known";
  EXPECT_THAT(
      RowsOfUnits(files, {"-std=gnu11"}, "", {.synchronous = {"wait_send"}}),
      IsOkAndHolds(UnorderedElementsAreArray(
          AllOf({Escaped("in_element", why),
                 Escaped("out_element", why),
                 {Derived("value#1", "wait_send", "1", "-", "-", "-",
                          kDefaultFlags, "none")}}))));
}

// A local kept in a register by name may be changed by assembly that names
// the register and no operand: it is not known to be unchanged (Invariant).
TEST(AnalysisTest, AVariableInANamedRegisterIsNotUnchanged) {
  EXPECT_THAT(RowsOf(R"(
long registered(struct fuse_mount *fm, unsigned m) {
  struct fuse_args args = {};
  register unsigned n asm("rbx") = m;
  args.opcode = FUSE_LOOKUP;
  args.in_numargs = 1;
  asm volatile("inc %rbx");
  args.in_args[0].size = n;
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAre(Refused(
                  "registered#1",
                  "in_args[0].size: `n` is not a constant, strlen+1 or a "
                  "variable the function never changes",
                  "1[FUSE_LOOKUP]")));
}

// A declaration at file scope of a kind that is not listed is a row, though
// it has no name, and so is a variable that has one in its initialiser.
TEST(AnalysisTest, AnUnlistedKindAtFileScopeIsARow) {
  std::vector<SourceFile> files = {{.name = "fs/fuse/fixture.c", .code = R"(
#pragma comment(lib, "m")
int number = __extension__ 1;
)"}};
  EXPECT_THAT(
      RowsOfUnits(files, {"-std=gnu11", "-fms-extensions"}, "", {}),
      IsOkAndHolds(UnorderedElementsAre(
          Refused("-",
                  "it is not analysed: `` is of a kind the analysis does not "
                  "list: declaration PragmaComment"),
          Refused("number",
                  "it is not analysed: `__extension__ 1` is of a kind the "
                  "analysis does not list: unary operator __extension__"))));
}

// The kernel's trace headers include themselves as "./fuse_trace.h".
TEST(AnalysisTest, ARowNamesItsFileWithoutDots) {
  std::vector<SourceFile> files = {
      {.name = "fs/fuse/./fixture.c", .code = "int number = __extension__ 1;"}};
  EXPECT_THAT(RowsOfUnits(files, {"-std=gnu11"}, "", {}),
              IsOkAndHolds(UnorderedElementsAre(Refused(
                  "number",
                  "it is not analysed: `__extension__ 1` is of a kind the "
                  "analysis does not list: unary operator __extension__"))));
}

// An `_Atomic int` is signed: compared with an unsigned constant a negative
// value is a large one, so the guard is not the field's value.
TEST(AnalysisTest, AnAtomicFieldGivesNoGuard) {
  std::vector<SourceFile> files = {{.name = "fs/fuse/fixture.c", .code = R"(
struct fuse_args { unsigned opcode; unsigned char in_numargs; };
struct fuse_req { struct fuse_args *args; };
struct fuse_conn { _Atomic int x; };
long wait_send(struct fuse_args *args) {
  struct fuse_req req;
  req.args = args;
  return 0;
}
long guarded(struct fuse_conn *fc) {
  struct fuse_args args = {};
  args.opcode = 1;
  if (fc->x < 9U)
    args.opcode = 2;
  return wait_send(&args);
})"}};
  EXPECT_THAT(
      RowsOfUnits(files, {"-std=gnu11"}, "", {.synchronous = {"wait_send"}}),
      IsOkAndHolds(UnorderedElementsAreArray(
          NotListedRows("guarded", "fc->x", "cast AtomicToNonAtomic"))));
}

// An args pointer handed to a callee declared without a prototype, which may
// be the funnel, or passed past a variadic callee's parameters, and a request
// handed so, whose args the callee may set, are rows.
TEST(AnalysisTest, APointerNoParameterTakesIsARow) {
  EXPECT_THAT(
      RowsOf(R"(
long untyped();
long variadic(int n, ...);
long no_prototype(struct fuse_args **p) { return untyped(*p); }
long past_parameters(struct fuse_args **p, struct fuse_req *req) {
  return variadic(1, *p) + variadic(1, req);
})"),
      UnorderedElementsAre(
          Refused("no_prototype", NotListed("untyped", "type FunctionNoProto")),
          Refused("no_prototype",
                  "`untyped(*p)` passes `*p` to no parameter of the callee"),
          Refused("past_parameters",
                  "`variadic(1, *p)` passes `*p` to no parameter of the "
                  "callee"),
          Refused("past_parameters",
                  "`variadic(1, req)` passes `req` to no parameter of the "
                  "callee")));
}

// Assembly given a whole request, or its address, may set its args.
TEST(AnalysisTest, AssemblyGivenARequestIsARow) {
  EXPECT_THAT(
      RowsOf(R"(
void output(struct fuse_req *req) { asm("" : "=m"(*req)); }
void address(struct fuse_req *req) { asm("" : : "r"(req) : "memory"); }
void field(int *n) { asm("" : "+m"(*n)); })"),
      UnorderedElementsAre(
          Refused("output",
                  "`asm(\"\" : \"=m\"(*req))` gives assembly a struct "
                  "fuse_req"),
          Refused("address",
                  "`asm(\"\" : : \"r\"(req) : \"memory\")` gives assembly a "
                  "struct fuse_req")));
}

// The rules rest on C: an lvalue operand is loaded, a member expression
// names a field, and no function has another's body in its own. C++ and
// Objective-C break them, and so does a block: the send in `nested` below
// would be no row. A unit of any of them fails the run (KernelRows).
TEST(AnalysisTest, AUnitThatIsNotPlainCFails) {
  std::string nested = R"(
struct fuse_args { unsigned opcode; };
struct fuse_req { struct fuse_args *args; };
void nested(struct fuse_req *req) {
  void (^send)(struct fuse_args *) = ^(struct fuse_args *a) { req->args = a; };
})";
  EXPECT_THAT(RowsOfUnits({{.name = "fs/fuse/blocks.c", .code = nested}},
                          {"-std=gnu11", "-fblocks"}, "", {}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("fs/fuse/blocks.c is not plain C")));
  EXPECT_THAT(RowsOfUnits({{.name = "fs/fuse/plus.c", .code = "int x;"}},
                          {"-xc++"}, "", {}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("fs/fuse/plus.c is not plain C")));
  EXPECT_THAT(RowsOfUnits({{.name = "fs/fuse/objective.c", .code = "int x;"}},
                          {"-xobjective-c"}, "", {}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("fs/fuse/objective.c is not plain C")));
}

// A copy of a request that is one element of an initialiser: Clang writes the
// load of `*old` only in the list's semantic form (SemaInit.cpp,
// CheckSubElementType), whatever the element's designator, depth or braces.
TEST(AnalysisTest, ARequestCopiedIntoAnInitialiserIsARow) {
  std::string why = "`*old` copies a whole struct fuse_req";
  EXPECT_THAT(
      RowsOf(R"(
struct wrapped { struct fuse_req r; };
struct deeper { int n; struct wrapped w; };
struct any { void *p; };
void listed(struct fuse_req *old) { struct wrapped w = { *old }; }
void designated(struct fuse_req *old) { struct wrapped w = { .r = *old }; }
void nested(struct fuse_req *old) { struct deeper d = { 1, { *old } }; }
void unbraced(struct fuse_req *old) { struct deeper d = { 1, *old }; }
void element(struct fuse_req *old) { struct fuse_req rs[2] = { [1] = *old }; }
void pointer(struct fuse_req *old) { struct any a = { .p = old }; })"),
      UnorderedElementsAre(
          Refused("listed", why), Refused("designated", why),
          Refused("nested", why), Refused("unbraced", why),
          Refused("element", why),
          Refused("pointer",
                  "`old` converts a struct fuse_req's address to `void *`")));
}

// What both forms of a list hold is one object with one action a statement: an
// object declared in a statement expression that is an element is followed as
// any other.
TEST(AnalysisTest, AnObjectInAnInitialisersElementIsOneRoot) {
  EXPECT_THAT(RowsOf(R"(
long element(struct fuse_mount *fm) {
  long v[1] = { ({
    struct fuse_args args = {};
    args.opcode = FUSE_LOOKUP;
    args.in_numargs = 1;
    args.in_args[0].size = 4;
    fuse_simple_request(fm, &args);
  }) };
  return v[0];
})"),
              UnorderedElementsAre(Derived("element#1", "fuse_simple_request",
                                           "1[FUSE_LOOKUP]", "4", "-")));
}

// A function is found by its symbol, which an asm label or `#pragma
// redefine_extname`, on any of its declarations, makes another than its name:
// one defined under a label is not the function of its name that another unit
// calls, but the one its label names. A symbol that is also a unit's static
// function's means that one there, so it is not looked for elsewhere.
TEST(AnalysisTest, AFunctionIsFoundByItsSymbol) {
  std::string sent = "fuse_simple_request";
  auto no_body = [](std::string_view name) {
    return absl::StrCat("`", name, "(&args)` passes it to ", name, ": ", name,
                        " has no body in the units given");
  };
  EXPECT_THAT(
      RowsOfFiles({{.name = "fs/fuse/fixture.c", .code = R"(
void fill_it(struct fuse_args *args);
void moved(struct fuse_args *args);
void late(struct fuse_args *args);
void by_label(struct fuse_args *args) asm("other_symbol");
void hidden(struct fuse_args *args) asm("taken");
static void takes(struct fuse_args *args) asm("taken");
static void takes(struct fuse_args *args) { args->opcode = FUSE_LOOKUP; }
void own(struct fuse_args *args) asm("kept");
static void kept(struct fuse_args *args) { args->opcode = FUSE_LOOKUP; }
long by_own(struct fuse_mount *fm) {
  struct fuse_args args = {};
  own(&args);
  return fuse_simple_request(fm, &args);
}
long by_name(struct fuse_mount *fm) {
  struct fuse_args args = {};
  fill_it(&args);
  return fuse_simple_request(fm, &args);
}
long by_moved(struct fuse_mount *fm) {
  struct fuse_args args = {};
  moved(&args);
  return fuse_simple_request(fm, &args);
}
long by_late(struct fuse_mount *fm) {
  struct fuse_args args = {};
  late(&args);
  return fuse_simple_request(fm, &args);
}
long by_symbol(struct fuse_mount *fm) {
  struct fuse_args args = {};
  by_label(&args);
  return fuse_simple_request(fm, &args);
}
long by_hidden(struct fuse_mount *fm) {
  struct fuse_args args = {};
  hidden(&args);
  return fuse_simple_request(fm, &args);
})"},
                   {.name = "fs/fuse/other.c", .code = R"(
void fill_it(struct fuse_args *args) asm("\001other_symbol");
void fill_it(struct fuse_args *args) { args->opcode = FUSE_GETATTR; }
#pragma redefine_extname moved moved_symbol
void moved(struct fuse_args *args) { args->opcode = FUSE_GETATTR; }
void late(struct fuse_args *args) { args->opcode = FUSE_GETATTR; }
void late(struct fuse_args *args);
#pragma redefine_extname late late_symbol
void kept(struct fuse_args *args) { args->opcode = FUSE_GETATTR; }
void taken(struct fuse_args *args) { args->opcode = FUSE_GETATTR; })"}}),
      UnorderedElementsAreArray(AllOf(
          {Escaped("by_name", no_body("fill_it")),
           Escaped("by_moved", no_body("moved")),
           Escaped("by_late", no_body("late")),
           Escaped("by_hidden", no_body("hidden")),
           Escaped("by_own", no_body("own")),
           {Derived("by_symbol#1", sent, "3[FUSE_GETATTR]", "-", "-")}})));
}

// The strlen a size is made of is the one of that symbol.
TEST(AnalysisTest, AStrlenOfAnotherSymbolIsNotAStringsLength) {
  EXPECT_THAT(RowsOf(absl::StrCat(
                  "unsigned long strlen(const char *) asm(\"measure\");\n",
                  Unlink("measured", ", const char *name", "name", ""))),
              UnorderedElementsAre(Refused(
                  "measured#1",
                  "in_args[1].size: `strlen(name) + 1` is not a constant, "
                  "strlen+1 or a variable the function never changes",
                  "10[FUSE_UNLINK]")));
}

// An attribute is a function's whichever of its declarations it is written
// on: weak on one after the body, which another unit's body may replace, and
// returns_twice on one after the call.
TEST(AnalysisTest, AnAttributeOfALaterDeclarationIsSeen) {
  std::string weak = NotListed(
      "replaced", absl::StrCat("attribute implicit ", clang::attr::Weak));
  EXPECT_THAT(
      RowsOfFiles({{.name = "fs/fuse/fixture.c", .code = R"(
void replaced(struct fuse_args *args);
long elsewhere(struct fuse_mount *fm) {
  struct fuse_args args = {};
  replaced(&args);
  return fuse_simple_request(fm, &args);
}
int save_context(void);
long resumed(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  if (save_context())
    return 0;
  return fuse_simple_request(fm, &args);
}
__attribute__((returns_twice)) int save_context(void);)"},
                   {.name = "fs/fuse/other.c", .code = R"(
void replaced(struct fuse_args *args) { args->opcode = FUSE_LOOKUP; }
void replaced(struct fuse_args *args);
#pragma weak replaced
)"}}),
      UnorderedElementsAreArray(AllOf(
          {Escaped(
               "elsewhere",
               absl::StrCat("`replaced(&args)` passes it to replaced: ", weak)),
           NotListedRows("resumed", "save_context", "attribute returns_twice"),
           {absl::StrCat("k fs/fuse/other.c:replaced not derived: ", weak)}})));
}

// __builtin_va_start names the last parameter and does not evaluate it
// (CGBuiltin.cpp: only the va_list is emitted), though Clang's CFG holds it.
TEST(AnalysisTest, AStoreInTheParameterVaStartNamesIsAnEscape) {
  EXPECT_THAT(RowsOf(R"(
long started(struct fuse_mount *fm, int n, ...) {
  struct fuse_args args = {};
  __builtin_va_list ap;
  args.opcode = FUSE_LOOKUP;
  __builtin_va_start(ap, (args.opcode = FUSE_GETATTR, n));
  __builtin_va_end(ap);
  return fuse_simple_request(fm, &args);
})"),
              UnorderedElementsAreArray(Escaped(
                  "started",
                  "`args.opcode = FUSE_GETATTR` is in an operand that is not "
                  "evaluated")));
}

// A union with a pointer to a request, in a member of its own or in a record
// or an array it holds, gives the pointer another type: a store through that
// one sets the request's args with no conversion to see. Every use of its
// members is a row, a transparent one's argument too.
TEST(AnalysisTest, AUnionThatPointsToARequestIsARow) {
  auto member = [](std::string_view text) {
    return absl::StrCat("`", text,
                        "` is a member of a union that points to a struct "
                        "fuse_req");
  };
  EXPECT_THAT(
      RowsOf(R"(
extern struct fuse_args global_args;
struct shadow { struct fuse_args *a; };
struct holder { int n; struct fuse_req r; };
union pun { struct fuse_req *r; struct shadow *s; };
union deep { struct { struct holder **h[2]; } in; struct shadow ***s; };
union taken { struct fuse_req *r; struct shadow *s; }
    __attribute__((transparent_union));
union harmless { struct fuse_mount *m; struct shadow *s; };
void punned(struct fuse_req *req) {
  union pun p;
  p.r = req;
  p.s->a = &global_args;
}
void initialised(struct fuse_req *req) {
  ((union pun){ .r = req }).s->a = &global_args;
}
void deeply(union deep *d) { (**d->s)->a = &global_args; }
void take(union taken t) { t.s->a = &global_args; }
void give(struct fuse_req *req) { take(req); }
void other(union harmless *h) { h->s->a = &global_args; })"),
      UnorderedElementsAre(
          Refused("punned", member("p.r")), Refused("punned", member("p.s")),
          Refused("initialised", member("((union pun){ .r = req }).s")),
          Refused("initialised",
                  "`{ .r = req }` sets a union that points to a struct "
                  "fuse_req"),
          Refused("deeply", member("d->s")), Refused("take", member("t.s")),
          Refused("give",
                  "`req` sets a union that points to a struct fuse_req")));
}

// The address of a pointer to a request, or of a record that holds one, turned
// into another type gives the pointer another type in its turn: a store
// through that one sets the request's args with no conversion of the request's
// own address to see (RequestCast). Kept in its type it is no row.
TEST(AnalysisTest, AConversionOfARequestPointersAddressIsARow) {
  auto converts = [](std::string_view text, std::string_view to) {
    return absl::StrCat("`", text,
                        "` converts the address of a pointer to a struct "
                        "fuse_req to `",
                        to, "`");
  };
  EXPECT_THAT(
      RowsOf(R"(
extern struct fuse_args global_args;
struct shadow { struct fuse_args *a; };
struct entry { int n; struct fuse_req *req; };
void *memcpy(void *, const void *, unsigned long);
void copied(struct fuse_req *req) {
  struct shadow *s;
  memcpy(&s, &req, sizeof(s));
  s->a = &global_args;
}
void punned(struct fuse_req *req) {
  (*(struct shadow **)&req)->a = &global_args;
}
unsigned long numbered(struct fuse_req *req) { return (unsigned long)&req; }
void held(struct entry *e, void *to) { memcpy(to, e, sizeof(*e)); }
void kept(struct fuse_req **p, struct entry *e) {
  struct fuse_req *const *q = p;
  const struct entry *f = e;
})"),
      UnorderedElementsAre(
          Refused("copied", converts("&req", "const void *")),
          Refused("punned",
                  converts("(struct shadow **)&req", "struct shadow **")),
          Refused("numbered", converts("(unsigned long)&req", "unsigned long")),
          Refused("held", converts("e", "const void *"))));
}

// An attribute is a type's and a variable's too, whichever of its declarations
// it is written on: the function that names one before it is refused.
TEST(AnalysisTest, AnAttributeOfALaterTypeOrVariableIsSeen) {
  std::string alias = "attribute may_alias";
  EXPECT_THAT(
      RowsOf(R"(
typedef int loose;
struct tagged;
extern int number;
void by_typedef(loose *p) {}
void by_record(struct tagged *p) {}
int by_variable(void) { return number; }
typedef int loose __attribute__((may_alias));
struct tagged { int n; } __attribute__((may_alias));
extern int number __attribute__((deprecated));
)"),
      UnorderedElementsAre(
          Refused("by_typedef", NotListed("by_typedef", alias)),
          Refused("by_record", NotListed("by_record", alias)),
          Refused("by_variable", NotListed("number", "attribute deprecated")),
          Refused("number",
                  "it is not analysed: `number` is of a kind the analysis does "
                  "not list: attribute deprecated")));
}

// Two actions on the object that no sequence point separates happen in the
// order the compiler takes (C11 6.5p3, 6.5.2.2p10, 6.7.9p23), and Clang's CFG
// is one order: a call's arguments, a list's elements, an operator's operands
// and an assembly's. A comma, a logical operator, a conditional and a
// statement expression's statements are in order.
TEST(AnalysisTest, ActionsNoSequencePointSeparatesAreAnEscape) {
  std::string sent = "fuse_simple_request";
  auto twice = [](std::string_view function, std::string_view text) {
    return Escaped(function,
                   absl::StrCat("`", text,
                                "` acts on the object twice with no sequence "
                                "point between"));
  };
  EXPECT_THAT(
      RowsOf(R"(
static long find(struct fuse_args *a) { a->opcode = FUSE_LOOKUP; return 0; }
static long stat(struct fuse_args *a) { a->opcode = FUSE_GETATTR; return 0; }
static long pair(long a, long b) { return a + b; }
long arguments(struct fuse_mount *fm) {
  struct fuse_args args = {};
  return pair(find(&args), fuse_simple_request(fm, &args));
}
long elements(struct fuse_mount *fm) {
  struct fuse_args args = {};
  long v[2] = { find(&args), args.opcode = 4 };
  return fuse_simple_request(fm, &args);
}
long designators(struct fuse_mount *fm) {
  struct fuse_args args = {};
  struct { struct { long a; } in; long b; } v = {
    .b = find(&args), .in.a = stat(&args) };
  return fuse_simple_request(fm, &args);
}
long one_element(struct fuse_mount *fm) {
  struct fuse_args args = {};
  struct { struct { long a; } in; long b; } v[1] = { { .in.a = find(&args) } };
  return fuse_simple_request(fm, &args);
}
long operands(struct fuse_mount *fm) {
  struct fuse_args args = {};
  return find(&args) + (1 + fuse_simple_request(fm, &args));
}
long assembled(struct fuse_mount *fm) {
  struct fuse_args args = {};
  asm("" : : "r"(find(&args)), "r"(stat(&args)));
  return fuse_simple_request(fm, &args);
}
long ordered(struct fuse_mount *fm) {
  struct fuse_args args = {};
  long v = find(&args), w = stat(&args);
  v = (find(&args), stat(&args)) || find(&args);
  v = stat(&args) ? find(&args) : find(&args);
  v = find(&args) ?: stat(&args);
  return ({ stat(&args); fuse_simple_request(fm, &args); });
})"),
      UnorderedElementsAreArray(AllOf(
          {twice("arguments",
                 "pair(find(&args), fuse_simple_request(fm, &args))"),
           twice("elements", "{ find(&args), args.opcode = 4 }"),
           twice("designators", "{ .b = find(&args), .in.a = stat(&args) }"),
           {Derived("one_element#1", sent, "1[FUSE_LOOKUP]", "-", "-")},
           twice("operands",
                 "find(&args) + (1 + fuse_simple_request(fm, &args))"),
           twice("assembled",
                 "asm(\"\" : : \"r\"(find(&args)), \"r\"(stat(&args)))"),
           {Derived("ordered#1", sent, "3[FUSE_GETATTR]", "-", "-")}})));
}

// A signed bit-field holds a sign in one of its bits: 1 stored in an `int : 1`
// is -1, and 127 is the largest value of an 8-bit one.
TEST(AnalysisTest, ASignedFieldHasOneBitLess) {
  std::vector<SourceFile> files = {{.name = "fs/fuse/fixture.c", .code = R"(
struct fuse_args {
  unsigned opcode; int in_pages : 1; signed char ext_idx;
};
struct fuse_req { struct fuse_args *args; };
static void to_req(struct fuse_req *req, struct fuse_args *args) {
  req->args = args;
}
long wait_send(struct fuse_args *args) {
  struct fuse_req req;
  to_req(&req, args);
  return 0;
}
long flag(void) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.in_pages = 1;
  return wait_send(&args);
}
long largest(void) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.ext_idx = 127;
  return wait_send(&args);
}
long past(void) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.ext_idx = 127;
  args.ext_idx++;
  return wait_send(&args);
})"}};
  EXPECT_THAT(
      RowsOfUnits(files, {"-std=gnu11"}, "", {.synchronous = {"wait_send"}}),
      IsOkAndHolds(UnorderedElementsAre(
          Refused("flag#1", "in_pages: the value 1 does not fit in_pages", "1"),
          Derived("largest#1", "wait_send", "1", "-", "-", "-",
                  "flags=in_pages:0,out_pages:0,out_argvar:0,is_ext:0,"
                  "ext_idx:127,noreply:0,page_zeroing:0,page_replace:0",
                  "none"),
          Refused("past#1", "ext_idx: the value 128 does not fit ext_idx",
                  "1"))));
}

// An attribute Clang does not know, as GCC's scalar_storage_order, leaves no
// node to look up, only a warning: it is an error, and so is asking Clang for
// no warning at all, which would hide it.
TEST(AnalysisTest, AnAttributeClangDoesNotKnowIsAnError) {
  std::string swapped =
      "struct s { int n; } "
      "__attribute__((scalar_storage_order(\"big-endian\")));";
  EXPECT_THAT(ParseUnit(swapped, {"-std=gnu11"}, "swapped.c"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("Clang could not parse swapped.c")));
  EXPECT_THAT(
      ParseUnit("int x;", {"-std=gnu11", "-w"}, "silent.c"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("silent.c")));
}

// A post-funnel stage no unit defines is a wrong name for this kernel, whose
// stage would be analysed as any callee.
TEST(AnalysisTest, APostFunnelStageNoUnitDefinesFails) {
  SliceOptions options = KernelStages();
  options.stages.insert("fuse_adjust_later");
  std::vector<SourceFile> files = {
      {.name = "fs/fuse/fixture.c", .code = kPrelude}};
  EXPECT_THAT(
      RowsOfSources(files, options),
      StatusIs(absl::StatusCode::kNotFound, HasSubstr("fuse_adjust_later")));
}

// Assembly outside every function may define one that sends: in a file of
// fs/fuse it is a row, but for the data EXPORT_SYMBOL writes (export.h's
// ___EXPORT_SYMBOL, v6.12's and v7.3's), and that with a statement more is one.
TEST(AnalysisTest, AssemblyAtFileScopeIsARow) {
  std::string code = R"(
asm("sends: jmp fuse_simple_request");
asm(".section \".export_symbol\",\"a\" ; __export_symbol_f: ; .asciz \"GPL\" "
    "; .asciz \"\" ; .balign 8 ; .quad f ; .previous");
asm(".section \".export_symbol\",\"a\" ; __export_symbol_g: ; .asciz \"GPL\" "
    "; .ascii \"\" \"\\0\" ; .balign 8 ; .quad g ; .previous");
asm(".section \".export_symbol\",\"a\" ; __export_symbol_h: ; .asciz \"GPL\" "
    "; .asciz \"\" ; .balign 8 ; .quad h ; .previous ; h: ret");
)";
  std::string changed = R"(
asm(".section \".export_symbol\",\"a\" ; __export_symbol_i: ; .asciz \"GPL\" "
    "; .asciz \"\" ; .balign 8 ; ret ; .previous");
)";
  std::string why = "assembly outside every function, which may send, starts `";
  EXPECT_THAT(
      RowsOfUnits({{.name = "fs/fuse/fixture.c", .code = code},
                   {.name = "fs/fuse/changed.c", .code = changed},
                   {.name = "kernel/other.c", .code = code}},
                  {"-std=gnu11"}, "", {}),
      IsOkAndHolds(UnorderedElementsAre(
          Refused("-", absl::StrCat(why, "sends: jmp fuse_simple_request`")),
          Refused("-", absl::StrCat(why, ".section \".export_symbol\",\"a\"`")),
          absl::StrCat("k fs/fuse/changed.c:- not derived: ", why,
                       ".section \".export_symbol\",\"a\"`"))));
}

// A string's size kept in an `unsigned` and stored in a wider size has lost
// bits a direct store would keep (O14), whether the variable is a local or a
// callee's parameter, and whatever wider one it goes through after.
TEST(AnalysisTest, AStringsSizeKeptInANarrowerVariableIsRefused) {
  std::vector<SourceFile> files = {{.name = "fs/fuse/fixture.c", .code = R"(
struct fuse_in_arg { unsigned long size; const void *value; };
struct fuse_args {
  unsigned opcode; unsigned char in_numargs; struct fuse_in_arg in_args[4];
};
struct fuse_req { struct fuse_args *args; };
unsigned long strlen(const char *);
static void to_req(struct fuse_req *req, struct fuse_args *args) {
  req->args = args;
}
long wait_send(struct fuse_args *args) {
  struct fuse_req req;
  to_req(&req, args);
  return 0;
}
long narrow(const char *link) {
  struct fuse_args args = {};
  unsigned len = strlen(link) + 1;
  args.opcode = 1;
  args.in_numargs = 1;
  args.in_args[0].size = len;
  args.in_args[0].value = link;
  return wait_send(&args);
}
static void fill(struct fuse_args *args, unsigned n) {
  args->in_args[0].size = n;
}
static void fill_wide(struct fuse_args *args, unsigned long n) {
  args->in_args[0].size = n;
}
long given(const char *link) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.in_numargs = 1;
  fill(&args, strlen(link) + 1);
  args.in_args[0].value = link;
  return wait_send(&args);
}
long kept_then_given(const char *link) {
  struct fuse_args args = {};
  unsigned len = strlen(link) + 1;
  args.opcode = 1;
  args.in_numargs = 1;
  fill_wide(&args, len);
  args.in_args[0].value = link;
  return wait_send(&args);
}
long whole(const char *link) {
  struct fuse_args args = {};
  args.opcode = 1;
  args.in_numargs = 1;
  fill_wide(&args, strlen(link) + 1);
  args.in_args[0].value = link;
  return wait_send(&args);
})"}};
  std::string why =
      "in_args[0].size: the size of `link` was kept in a variable narrower "
      "than in_args[0].size";
  absl::StatusOr<std::vector<std::string>> rows =
      RowsOfUnits(files, {"-std=gnu11"}, "", {.synchronous = {"wait_send"}});
  EXPECT_THAT(rows,
              IsOkAndHolds(UnorderedElementsAre(
                  Refused("narrow#1", why, "1"), Refused("given#1", why, "1"),
                  Refused("kept_then_given#1", why, "1"),
                  ::testing::AllOf(HasSubstr(":whole#1 derived"),
                                   HasSubstr(" | in=cstr[link] | ")))));
}

// A cleanup function of another variable than the object, which may reach the
// object by an alias, refuses the function the object is declared in, before
// that variable, and one it is passed to.
TEST(AnalysisTest, ACleanupOfAnotherVariableRefusesTheFunction) {
  std::string why = NotListed(
      "CleanupFunction (unlock)",
      absl::StrCat("CFG element ", clang::CFGElement::CleanupFunction));
  EXPECT_THAT(
      RowsOf(R"(
static void unlock(int *lock) { *lock = 0; }
long locked(struct fuse_mount *fm) {
  struct fuse_args args = {};
  int lock __attribute__((cleanup(unlock))) = 1;
  args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &args);
}
static void fill_locked(struct fuse_args *args) {
  int lock __attribute__((cleanup(unlock))) = 1;
  args->opcode = FUSE_LOOKUP;
}
long passed(struct fuse_mount *fm) {
  struct fuse_args args = {};
  fill_locked(&args);
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAreArray(AllOf(
          {Escaped("locked", why),
           Escaped("passed", absl::StrCat("`fill_locked(&args)` passes it to "
                                          "fill_locked: ",
                                          why))})));
}

}  // namespace
}  // namespace dcfs
