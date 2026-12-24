// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The analysis (analysis.h) on objects on the heap (O22 of the design note):
// the kernel's patterns, and the near misses that must still refuse.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/substitute.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/analysis_fixture.h"
#include "tools/fuse_extract/carriers_fixture.h"
#include "tools/fuse_extract/heap_fixture.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::UnorderedElementsAre;
using ::testing::UnorderedElementsAreArray;

std::string InitRow(std::string_view site, std::string_view via,
                    std::string_view compat, std::string_view guard) {
  return Derived(site, via, "26[FUSE_INIT]", "12[sizeof(ia->in)]",
                 "12[sizeof(ia->out)]", guard,
                 PagedFlags(false, false, true, false), compat);
}

// inode.c's fuse_send_init of v6.12, which allocates the object, fills it and
// sends it by a member that does not wait, and frees it when it was not sent;
// and of v7.3, which has it from fuse_new_init, and may wait.
TEST(HeapTest, AnObjectOfZeroedMemoryIsFollowed) {
  constexpr std::string_view kFill = R"(
  ia->in.major = 7;
  ia->args.opcode = FUSE_INIT;
  ia->args.in_numargs = 1;
  ia->args.in_args[0].size = sizeof(ia->in);
  ia->args.in_args[0].value = &ia->in;
  ia->args.out_numargs = 1;
  ia->args.out_argvar = 1;
  ia->args.out_args[0].size = sizeof(ia->out);
  ia->args.out_args[0].value = &ia->out;
  ia->args.force = 1;
)";
  EXPECT_THAT(
      HeapRows(absl::StrCat(R"(
void send_init_6_12(struct fuse_mount *fm) {
  struct fuse_init_args *ia;
  ia = )",
                            Kzalloc("sizeof(*ia)", "0xcc0 | 0x8000"), R"(;
  ia->fm = fm;)",
                            kFill, R"(
  ia->args.end = process_init_reply;
  if (fuse_simple_background(fm, &ia->args, 0xcc0) != 0)
    process_init_reply(&ia->args, -107);
}
static struct fuse_init_args *fuse_new_init(struct fuse_mount *fm) {
  struct fuse_init_args *ia;
  ia = )",
                            KzallocObj("*ia", "0xcc0"), R"(;
  ia->fm = fm;)",
                            kFill, R"(
  return ia;
}
int fuse_send_init(struct fuse_mount *fm, int sync) {
  struct fuse_init_args *ia = fuse_new_init(fm);
  int err;
  if (sync) {
    err = fuse_simple_request(fm, &ia->args);
  } else {
    ia->args.end = process_init_reply;
    err = fuse_simple_background(fm, &ia->args, 0xcc0);
    if (!err)
      return 0;
  }
  process_init_reply(&ia->args, err);
  return 0;
})")),
      UnorderedElementsAre(InitRow("send_init_6_12#1", "fuse_simple_background",
                                   "none", "opaque"),
                           InitRow("fuse_send_init#1", "fuse_simple_request",
                                   "adjusted", "opaque"),
                           InitRow("fuse_send_init#2", "fuse_simple_background",
                                   "none", "opaque")));
}

TEST(HeapTest, APointerGivenAnObjectEachTurnIsFollowed) {
  auto row = [](std::string_view via, std::string_view compat) {
    return Derived("fuse_direct_io#1", via, "15[FUSE_READ]", kReadIn, kReadOut,
                   "opaque", PagedFlags(false, true, true, false), compat);
  };
  EXPECT_THAT(HeapRows(absl::StrCat(DirectIo(), R"(
long fuse_direct_io(struct fuse_mount *fm, void *io, size_t count, int async) {
  struct fuse_io_args *ia;
  long res = 0;
  ia = fuse_io_alloc(io, 4);
  if (!ia)
    return -12;
  while (count) {
    long nres;
    ia->ap.args.out_pages = 1;
    nres = fuse_send_read(fm, ia, res, count, async);
    if (!async || nres < 0)
      fuse_io_free(ia);
    ia = 0;
    if (nres < 0)
      break;
    count -= nres;
    res += nres;
    if (count) {
      ia = fuse_io_alloc(io, 4);
      if (!ia)
        break;
    }
  }
  if (ia)
    fuse_io_free(ia);
  return res;
})")),
              UnorderedElementsAre(row("fuse_send_read", "none"),
                                   row("fuse_send_read", "adjusted")));
}

// file.c's fuse_readahead of v6.18: the pointer to a part of the object is
// declared before there is one, and given its address in each turn. It names
// the object of the turn (O17). The callee sends it by either member, and gives
// it back when it was not sent.
TEST(HeapTest, APointerGivenTheObjectsAddressLaterNamesIt) {
  auto row = [](std::string_view via, std::string_view compat) {
    return Derived("fuse_readahead#1", via, "15[FUSE_READ]", kReadIn, kReadOut,
                   "opaque",
                   "flags=in_pages:0,out_pages:1,out_argvar:1,is_ext:0,"
                   "ext_idx:0,noreply:0,page_zeroing:1,page_replace:1",
                   compat);
  };
  EXPECT_THAT(HeapRows(absl::StrCat(DirectIo(), R"(
static void fuse_send_readpages(struct fuse_mount *fm, struct fuse_io_args *ia,
                                u64 pos, size_t count, int async) {
  struct fuse_args_pages *ap = &ia->ap;
  long err;
  ap->args.out_pages = 1;
  ap->args.page_zeroing = 1;
  ap->args.page_replace = 1;
  if (pos + (count - 1) == 7) {
    count--;
    ap->descs[ap->num_folios - 1].length--;
  }
  fuse_read_args_fill(ia, pos, count, FUSE_READ);
  if (async) {
    ap->args.end = fuse_aio_complete_req;
    err = fuse_simple_background(fm, &ap->args, 0xcc0);
    if (!err)
      return;
  } else {
    err = fuse_simple_request(fm, &ap->args);
  }
  fuse_aio_complete_req(&ap->args, err);
}
void fuse_readahead(struct fuse_mount *fm, unsigned nr_pages, int async) {
  while (nr_pages) {
    struct fuse_io_args *ia;
    struct fuse_args_pages *ap;
    ia = fuse_io_alloc(0, nr_pages);
    if (!ia)
      break;
    ap = &ia->ap;
    ap->descs[ap->num_folios].length = 4096;
    ap->num_folios++;
    fuse_send_readpages(fm, ia, 0, nr_pages, async);
    nr_pages--;
  }
})")),
              UnorderedElementsAre(row("fuse_send_readpages", "none"),
                                   row("fuse_send_readpages", "adjusted")));
}

// A request of an object on the heap, whose pointer `ia` is given `source`,
// with `between` before the send and `after` it.
std::string SentFromHeap(std::string_view function, std::string_view source,
                         std::string_view between = "",
                         std::string_view after = "",
                         std::string_view send =
                             "fuse_simple_request(fm, "
                             "&ia->ap.args)") {
  return absl::StrCat("void ", function,
                      R"((struct fuse_mount *fm, unsigned n) {
  struct fuse_io_args *ia;
  ia = )",
                      source, R"(;
  ia->ap.args.opcode = FUSE_LOOKUP;
  )",
                      between, "\n  ", send, ";\n  ", after, "\n}\n");
}

// The pointer is one the analysis follows only while each store gives it a new
// object of zeros as large as what it points to, or none (O22).
TEST(HeapTest, OtherSourcesOfAPointerAreNotFollowed) {
  std::string code = absl::Substitute(R"(
enum { ___GFP_SKIP_ZERO_BIT = 24 };
struct fuse_io_args *stray;
void *take(void *p);
static struct fuse_io_args *either(int n) {
  struct fuse_io_args *ia;
  ia = $0;
  if (n)
    return stray;
  return ia;
}
static struct fuse_io_args *two(int n) {
  struct fuse_io_args *a, *b;
  a = $1;
  b = $2;
  return n ? a : b;
}
static struct fuse_io_args *none(void) { return 0; }
struct fuse_io_args *elsewhere(void);
static struct fuse_io_args *(*pointer)(int);
)",
                                      Zeroed(), Kzalloc("sizeof(*a)", "0"),
                                      Kzalloc("sizeof(*b)", "0"));
  std::vector<std::string> rows;
  auto add = [&](std::string_view function, std::string_view source,
                 std::string_view between = "") {
    absl::StrAppend(&code, SentFromHeap(function, source, between));
    rows.push_back(Refused(
        absl::StrCat(function, "#1"),
        "`fuse_simple_request(fm, &ia->ap.args)` sends `&ia->ap.args`, which "
        "is not a local struct fuse_args or a parameter"));
  };
  add("not_zeroed", "kmalloc_noprof(sizeof(*ia), 0)");
  add("too_small", Kzalloc("sizeof(*ia) - 1", "0"));
  add("too_large", Kzalloc("sizeof(*ia) * 2", "0"));
  add("of_a_variable", Kzalloc("n", "0"));
  add("skips_zeroing", Kzalloc("sizeof(*ia)", "1u << 24"));
  add("flags_not_known", Kzalloc("sizeof(*ia)", "n"));
  add("flags_not_known_7_3", KzallocObj("ia[0]", "n"));
  add("kept_first",
      "({ void *p = kzalloc_noprof(sizeof(*ia), 0); take(p); p; })");
  add("stored_by_name", "({ void *p; take(&p); p; })");
  add("of_a_parameter", "(void *)fm");
  add("sum", "(struct fuse_io_args *)kzalloc_noprof(sizeof(*ia), 0) + n");
  add("global", "stray");
  add("one_return_of_two", "either(n)");
  add("one_object_of_two", "two(n)");
  add("no_object", "none()");
  add("no_body", "elsewhere()");
  add("by_pointer", "pointer(n)");
  add("given_another", Zeroed(), "if (n) ia = stray;");
  add("moved", Zeroed(), "ia++;");
  add("address_taken", Zeroed(), "take(&ia);");
  add("only_none", "0");
  // Of the functions that make one and do not return it alone, their own.
  rows.push_back(Refused(
      "either", "the object `ia` escapes: `return ia` takes its address"));
  for (std::string_view object : {"a", "b"}) {
    rows.push_back(Refused("two", absl::StrCat("the object `", object,
                                               "` escapes: `n ? a : b` takes "
                                               "its address")));
  }
  EXPECT_THAT(HeapRows(code), UnorderedElementsAreArray(rows));
}

// The variables between the allocation and the pointer, and the helper's, are
// locals that hold nothing else (O22): not a static, whose value is of another
// call, one in a register the program names, a parameter, nor one with no
// store. The size is no expression the analysis does not read.
TEST(HeapTest, OtherVariablesOfAnAllocationAreNotFollowed) {
  std::string zeroed = Zeroed();
  std::string code = absl::Substitute(R"(
struct fuse_io_args *stray;
size_t (*measure)(void);
size_t measured(void);
static struct fuse_io_args *of_a_static(void) {
  static struct fuse_io_args *ia;
  ia = $0;
  return ia;
}
static struct fuse_io_args *of_its_parameter(struct fuse_io_args *ia) {
  ia = $0;
  return ia;
}
static struct fuse_io_args *of_no_store(void) {
  struct fuse_io_args *ia;
  return ia;
}
static struct fuse_io_args *of_two_stores(int n) {
  struct fuse_io_args *ia;
  ia = $0;
  if (n)
    ia = stray;
  return ia;
}
void a_static(struct fuse_mount *fm) {
  static struct fuse_io_args *ia;
  ia = $0;
  fuse_simple_request(fm, &ia->ap.args);
}
void a_register(struct fuse_mount *fm) {
  register struct fuse_io_args *ia asm("rbx");
  ia = $0;
  fuse_simple_request(fm, &ia->ap.args);
}
void by_a_parameter(struct fuse_mount *fm, void *p) {
  struct fuse_io_args *ia;
  p = $0;
  ia = p;
  fuse_simple_request(fm, &ia->ap.args);
}
)",
                                      zeroed);
  std::vector<std::string> rows;
  auto refuse = [&](std::string_view function) {
    rows.push_back(Refused(
        absl::StrCat(function, "#1"),
        "`fuse_simple_request(fm, &ia->ap.args)` sends `&ia->ap.args`, which "
        "is not a local struct fuse_args or a parameter"));
  };
  refuse("a_static");
  refuse("a_register");
  refuse("by_a_parameter");
  auto add = [&](std::string_view function, std::string_view source) {
    absl::StrAppend(&code, SentFromHeap(function, source));
    refuse(function);
  };
  add("from_a_static", "of_a_static()");
  add("from_a_parameter", "of_its_parameter(0)");
  rows.push_back(Refused(
      "from_a_parameter",
      "`of_its_parameter(0)` sends `0`, which is not a local struct fuse_args "
      "or a parameter, to of_its_parameter, whose effect is not derived: the "
      "pointer `ia` is changed or its address taken; `return ia` takes its "
      "address"));
  add("from_no_store", "of_no_store()");
  add("from_two_stores", "of_two_stores(n)");
  add("through_a_static",
      absl::StrCat("({ static void *p; p = ", zeroed, "; p; })"));
  add("of_a_sum", Kzalloc("n + 1", "0"));
  auto sized = [](std::string_view size) {
    return absl::StrCat("({ const size_t s = ", size, "; ", Kzalloc("s", "0"),
                        "; })");
  };
  add("of_a_measure", sized("measured()"));
  add("of_a_pointers_measure", sized("measure()"));
  add("of_two", sized("size_mul(sizeof(*ia), 2)"));
  EXPECT_THAT(HeapRows(code), UnorderedElementsAreArray(rows));
}

// A variable that holds the allocation is loaded at one place, and that place
// is run once for each object: another turn of a loop, or a goto back, would
// load the first one's object again (O22).
TEST(HeapTest, AnAllocationLoadedAgainIsNotANewObject) {
  std::string code;
  std::vector<std::string> rows;
  std::string zeroed = Kzalloc("sizeof(struct fuse_io_args)", "0");
  auto add = [&](std::string_view function, std::string_view before,
                 std::string_view source, std::string_view after) {
    absl::StrAppend(&code, "void ", function,
                    "(struct fuse_mount *fm, int n) {\n  ", before,
                    "\n    struct fuse_io_args *ia = ", source, R"(;
    ia->ap.args.opcode = FUSE_LOOKUP;
    ia->ap.args.in_numargs++;
    ia->ap.args.in_args[0].size = 4;
    fuse_simple_request(fm, &ia->ap.args);
)",
                    after, "}\n");
  };
  auto refuse = [&](std::string_view function) {
    rows.push_back(Refused(
        absl::StrCat(function, "#1"),
        "`fuse_simple_request(fm, &ia->ap.args)` sends `&ia->ap.args`, which "
        "is not a local struct fuse_args or a parameter"));
  };
  std::string given = absl::StrCat("void *p = ", zeroed, ";");
  add("in_a_loop", absl::StrCat(given, "while (n--) {"), "p", "}");
  add("by_a_goto", absl::StrCat(given, "again: ;"), "p",
      "if (n--) goto again;");
  add("in_a_block", absl::StrCat(given, "while (n--) {"), "({ n++; p; })", "}");
  for (std::string_view function : {"in_a_loop", "by_a_goto", "in_a_block"}) {
    refuse(function);
  }
  // Another name of the one object, one argument more in each turn.
  add("typed",
      absl::StrCat("struct fuse_io_args *p = ", zeroed, "; while (n--) {"), "p",
      "}");
  rows.push_back(
      Refused("typed#1", "opcode: more than 32 shapes reach this point"));
  // Loaded once, or once for each time its block is entered.
  add("once", given, "p", "");
  add("each_turn", "while (n--) {", zeroed, "}");
  rows.push_back(
      Derived("once#1", "fuse_simple_request", "1[FUSE_LOOKUP]", "4", "-"));
  rows.push_back(Derived("each_turn#1", "fuse_simple_request", "1[FUSE_LOOKUP]",
                         "4", "-"));
  EXPECT_THAT(HeapRows(code), UnorderedElementsAreArray(rows));
}

// The initialiser that gives the object is applied by whatever the CFG holds of
// it: Clang's leaves out parentheses, and what _Generic and
// __builtin_choose_expr choose stands for them (CFG.cpp, CFGBuilder::Visit).
// One the CFG does not hold, or C does not evaluate, gives none.
TEST(HeapTest, AnInitialiserIsAppliedInAnyForm) {
  std::string code = absl::Substitute(R"(
static struct fuse_io_args *made(void) {
  struct fuse_io_args *ia;
  ia = $0;
  ia->ap.args.opcode = FUSE_LOOKUP;
  return ia;
}
void not_held(void) {
  (void)sizeof(({ struct fuse_io_args *ia = made(); 1; }));
}
void not_evaluated(void) {
  (void)__builtin_constant_p(({ struct fuse_io_args *ia = made(); 1; }));
}
)",
                                      Zeroed());
  std::vector<std::string> rows = {
      Refused("not_held",
              "the object `ia` escapes: `made()` is not an element of Clang's "
              "CFG"),
      Refused("not_evaluated",
              "the object `ia` escapes: `made()` is in an operand that is not "
              "evaluated")};
  auto add = [&](std::string_view function, std::string_view init) {
    absl::SubstituteAndAppend(&code, R"(
void $0(struct fuse_mount *fm, int n) {
  struct fuse_io_args *ia = $1;
  if (n) {
    ia = $2;
  }
  fuse_simple_request(fm, &ia->ap.args);
}
)",
                              function, init, Zeroed());
    rows.push_back(Derived(absl::StrCat(function, "#1"), "fuse_simple_request",
                           "1[FUSE_LOOKUP]", "-", "-", "opaque"));
    rows.push_back(Derived(absl::StrCat(function, "#1"), "fuse_simple_request",
                           "0[{}]", "-", "-"));
  };
  add("bare", "made()");
  add("in_parentheses", "((made()))");
  add("selected", "_Generic(0, int: made(), default: 0)");
  add("chosen", "__builtin_choose_expr(1, (made()), 0)");
  EXPECT_THAT(HeapRows(code), UnorderedElementsAreArray(rows));
}

// A unit in which the name of the flag that skips zeroing is something else
// has no such flag.
TEST(HeapTest, AUnitWithoutTheFlagThatSkipsZeroing) {
  EXPECT_THAT(
      HeapRows(absl::StrCat("typedef int ___GFP_SKIP_ZERO_BIT;\n",
                            SentFromHeap("named_otherwise", Zeroed()))),
      UnorderedElementsAre(Derived("named_otherwise#1", "fuse_simple_request",
                                   "1[FUSE_LOOKUP]", "-", "-")));
}

// What may be done with such a pointer: to compare it, to name the object by
// another pointer that is only ever its one object's, to give the object back.
TEST(HeapTest, UsesOfThePointerThatKeepTheObject) {
  std::string code;
  std::vector<std::string> rows;
  std::string zeroed = Zeroed();
  auto add = [&](std::string_view function, std::string_view between,
                 std::string_view guard) {
    absl::StrAppend(&code, SentFromHeap(function, zeroed, between));
    rows.push_back(Derived(absl::StrCat(function, "#1"), "fuse_simple_request",
                           "1[FUSE_LOOKUP]", "-", "-", guard));
  };
  add("plain", "", "-");
  add("tested", "if (ia == 0 || !ia) return; (void)(n ? 1 : ia != 0);",
      "opaque");
  add("tested_alone", "if (ia) n = 1; while (ia) break; do n++; while (!ia);",
      "opaque");
  add("chosen", "n = ia ? 1 : 2; for (; ia; ) break;", "opaque");
  add("tested_with_another", "n = ia && n;", "-");
  add("freed_on_a_path", "if (n) { kfree(ia); return; }", "opaque");
  absl::SubstituteAndAppend(&code, R"(
void named(struct fuse_mount *fm) {
  struct fuse_io_args *ia = $0;
  struct fuse_args_pages *ap = &ia->ap;
  ap->args.opcode = FUSE_LOOKUP;
  fuse_simple_request(fm, &ia->ap.args);
}
void again(struct fuse_mount *fm) {
  struct fuse_io_args *ia = 0;
  ia = $1;
  ia->ap.args.opcode = FUSE_GETATTR;
  kfree(ia);
  ia = $1;
  fuse_simple_request(fm, &ia->ap.args);
}
)",
                            KzallocOf618("sizeof(struct fuse_io_args)", "0"),
                            zeroed);
  rows.push_back(
      Derived("named#1", "fuse_simple_request", "1[FUSE_LOOKUP]", "-", "-"));
  rows.push_back(Derived("again#1", "fuse_simple_request", "0[{}]", "-", "-"));
  EXPECT_THAT(HeapRows(code), UnorderedElementsAreArray(rows));
}

// A test of the pointer says which way there is an object only where it is an
// if's or a loop's: a switch on the same has other edges.
TEST(HeapTest, ASwitchOnThePointerTellsNothing) {
  std::string code;
  std::vector<std::string> rows;
  for (const auto &[function, cases] :
       std::vector<std::pair<std::string_view, std::string_view>>{
           {"two_edges", "case 1: ia->ap.args.noreply = 1;"},
           {"three_edges",
            "case 1: ia->ap.args.noreply = 1; break; case 0: break;"}}) {
    absl::StrAppend(&code,
                    SentFromHeap(function, Zeroed(),
                                 absl::StrCat("switch (!ia) { ", cases, " }")));
    for (std::string_view noreply : {"0", "1"}) {
      rows.push_back(Derived(
          absl::StrCat(function, "#1"), "fuse_simple_request", "1[FUSE_LOOKUP]",
          "-", "-", "-",
          absl::StrCat("flags=in_pages:0,out_pages:0,out_argvar:0,is_ext:0,"
                       "ext_idx:0,noreply:",
                       noreply, ",page_zeroing:0,page_replace:0")));
    }
  }
  EXPECT_THAT(HeapRows(code), UnorderedElementsAreArray(rows));
}

// The object escapes by its pointer as a local's does by its address: another
// pointer given it, unless that is only ever its one object's; its value kept
// or returned from a function that does not make it.
TEST(HeapTest, AnObjectWhosePointerIsKeptEscapes) {
  std::string code = R"(
struct fuse_io_args *kept;
void *take(void *p);
)";
  std::vector<std::string> rows;
  std::string zeroed = Zeroed();
  std::string its = "` takes its address";
  auto add = [&](std::string_view function, std::string_view between,
                 std::string_view text) {
    absl::StrAppend(&code, SentFromHeap(function, zeroed, between));
    for (std::string &row :
         EscapedFrom(function, "ia", absl::StrCat("`", text, its))) {
      rows.push_back(std::move(row));
    }
  };
  add("stored", "kept = ia;", "kept = ia");
  add("given", "take(ia);", "ia");
  add("in_a_value", "(void)({ ia; });", "{ ia; }");
  add("chosen", "kept = n ? ia : 0;", "n ? ia : 0");
  add("through_its_address", "n = (*&ia->ap.args).opcode;", "*&ia->ap.args");
  add("next_to_it", "kept = ia + 1;", "ia + 1");
  add("named_when_it_may_change",
      "struct fuse_args_pages *ap = &ia->ap; ia = 0; (void)ap;", "&ia->ap");
  add("named_from_within",
      absl::StrCat(
          "struct fuse_io_args *same = ",
          ContainerOf("&ia->ap.args", "struct fuse_io_args", "ap.args"),
          "; same->ap.args.opcode = FUSE_GETATTR;"),
      "(void *)(&ia->ap.args)");
  absl::StrAppend(&code,
                  SentFromHeap("kept_as_stored", zeroed,
                               absl::StrCat("kept = ia = ", zeroed, ";")));
  for (std::string &row : EscapedFrom(
           "kept_as_stored", "ia",
           absl::StrCat("the pointer `ia` is changed or its address taken"))) {
    rows.push_back(std::move(row));
  }
  absl::SubstituteAndAppend(&code, R"(
struct fuse_args_pages *returns_a_part(struct fuse_mount *fm) {
  struct fuse_io_args *ia = $0;
  fuse_simple_request(fm, &ia->ap.args);
  return &ia->ap;
}
)",
                            zeroed);
  for (std::string &row : EscapedFrom("returns_a_part", "ia",
                                      "`return &ia->ap` takes its address")) {
    rows.push_back(std::move(row));
  }
  EXPECT_THAT(HeapRows(code), UnorderedElementsAreArray(rows));
}

// A pointer names the object only where each path to its use gave it the
// address of a part of that one object, after the object was made (O17).
TEST(HeapTest, APointerThatMayBeGivenAnotherObjectNamesNone) {
  std::string code = R"(
struct fuse_args_pages *stray;
void change(struct fuse_args_pages **p);
)";
  std::vector<std::string> rows;
  std::string zeroed = Zeroed();
  constexpr std::string_view kStored = "ap->args.in_numargs = 1;";
  auto add = [&](std::string_view function, std::string_view between,
                 std::string_view why) {
    absl::StrAppend(
        &code, SentFromHeap(function, zeroed,
                            absl::StrCat("struct fuse_args_pages *ap;", between,
                                         kStored)));
    for (std::string &row : EscapedFrom(function, "ia", why)) {
      rows.push_back(std::move(row));
    }
  };
  auto follow = [&](std::string_view function, std::string_view between,
                    std::string_view guard) {
    absl::StrAppend(
        &code, SentFromHeap(function, zeroed,
                            absl::StrCat("struct fuse_args_pages *ap;", between,
                                         "ap->args.out_numargs = 1; ap->args."
                                         "out_args[0].size = 4;")));
    rows.push_back(Derived(absl::StrCat(function, "#1"), "fuse_simple_request",
                           "1[FUSE_LOOKUP]", "-", "4", guard));
  };
  std::string given = "`ap = &ia->ap` takes its address";
  absl::StrAppend(&code, R"(
static void fill(struct fuse_io_args *ia) {
  struct fuse_args_pages *ap;
  ap = &ia->ap;
  ap->args.out_numargs = 1;
}
)");
  follow("given_a_parameters_part", "fill(ia); ap = &ia->ap;", "-");
  follow("given_once", "ap = &ia->ap;", "-");
  follow("given_twice", "ap = &ia->ap; ap->num_folios = 1; ap = &ia->ap;", "-");
  follow("given_on_each_path",
         "if (n) { ap = &ia->ap; } else { ap = &(ia)->ap; }", "opaque");
  // By a statement with no braces that a test or a loop runs.
  follow("given_in_each_arm", "if (n) ap = &ia->ap; else ap = &ia->ap;",
         "opaque");
  follow("given_in_a_while", "ap = &ia->ap; while (n--) ap = &ia->ap;",
         "opaque");
  follow("given_in_a_do", "do ap = &ia->ap; while (n--);", "opaque");
  follow("given_in_a_for",
         "for (ap = &ia->ap; n--; ap = &ia->ap) ap = &ia->ap;", "opaque");
  add("given_in_a_test", "if (ap = &ia->ap) n++;", given);
  add("given_in_a_for_test", "for (; ap = &ia->ap;) break;", given);
  add("not_analysed", "ap = &ia->ap; unsigned v[2] = { [0 ... 1] = n++ };",
      "the function is not analysed: Clang's CFG holds `n` more than once");
  add("not_selected",
      "ap = &ia->ap; (void)_Generic(0, int: 0, default: ap->num_folios);",
      given);
  add("not_given_on_a_path", "if (n) ap = &ia->ap;", given);
  add("given_another", "ap = &ia->ap; if (n) ap = stray;", given);
  add("given_none", "ap = &ia->ap; if (n) ap = 0;", given);
  add("used_before", "if (n) ap->num_folios = 1; ap = &ia->ap;", given);
  add("of_the_object_before", absl::StrCat("ap = &ia->ap; ia = ", zeroed, ";"),
      given);
  add("moved_on", "ap = &ia->ap; ap++;", given);
  add("given_away", "ap = &ia->ap; change(&ap);", given);
  add("value_kept", "stray = ap = &ia->ap;", given);
  EXPECT_THAT(HeapRows(code), UnorderedElementsAreArray(rows));
}

// A request that is not waited for holds the object after the call: it is
// derived only when nothing can store in the object, or in the field that
// counts an argument, from then on, in the function, in one it gives the object
// to, or in one it returns it to (O22).
TEST(HeapTest, AStoreAfterASendThatDoesNotWaitRefusesIt) {
  std::string background = "fuse_simple_background(fm, &ia->ap.args, 0)";
  std::string zeroed = Zeroed();
  std::string code = absl::Substitute(R"(
static void relabel(struct fuse_args *args) { args->opcode = FUSE_GETATTR; }
static void copied(struct fuse_args *args) {
  struct fuse_in_arg own = {};
  args->in_args[0] = own;
}
static struct fuse_io_args *sent(struct fuse_mount *fm) {
  struct fuse_io_args *ia;
  ia = $0;
  ia->ap.args.opcode = FUSE_LOOKUP;
  fuse_simple_background(fm, &ia->ap.args, 0);
  return ia;
}
)",
                                      zeroed);
  std::string op = "1[FUSE_LOOKUP]";
  std::string outlives =
      "the request outlives the call: no funnel member that waits for the "
      "reply sends it";
  std::vector<std::string> rows = {Refused("sent#1", outlives, op)};
  auto add = [&](std::string_view function, std::string_view after,
                 bool derived) {
    absl::StrAppend(&code,
                    SentFromHeap(function, zeroed, "", after, background));
    std::string site = absl::StrCat(function, "#1");
    rows.push_back(derived ? Derived(site, "fuse_simple_background", op, "-",
                                     "-", "opaque", kDefaultFlags, "none")
                           : Refused(site, outlives, op));
  };
  add("left", "", true);
  add("read", "n = ia->ap.args.opcode; n = ia->read.in.size;", true);
  add("freed", "kfree(ia);", true);
  add("forgotten", "ia = 0;", true);
  add("stored", "ia->ap.args.opcode = FUSE_GETATTR;", false);
  add("stored_beside", "ia->read.in.size = 4;", true);  // counts nothing here
  add("on_a_path", "if (n) ia->ap.args.in_numargs++;", false);
  add("by_a_callee", "relabel(&ia->ap.args);", false);
  add("whole", "copied(&ia->ap.args);", false);
  // The field beside the object that counts the reply is told with it, by the
  // field (fuse_read_args_fill's `count` is it) or by the variable it holds.
  auto add_read = [&](std::string_view function, std::string_view after,
                      bool derived) {
    absl::StrAppend(
        &code, SentFromHeap(function, zeroed,
                            "fuse_read_args_fill(ia, 0, n, FUSE_READ);", after,
                            background));
    std::string site = absl::StrCat(function, "#1");
    rows.push_back(derived
                       ? Derived(site, "fuse_simple_background",
                                 "15[FUSE_READ]", kReadIn, kReadOut, "opaque",
                                 PagedFlags(false, false, true, false), "none")
                       : Refused(site, outlives, "15[FUSE_READ]"));
  };
  add_read("the_count_kept", "ia->read.in.flags = 4;", true);
  add_read("the_count_stored", "ia->read.in.size = 4;", false);
  absl::StrAppend(&code, SentFromHeap("the_variable_counts", zeroed, R"(
  ia->read.in.size = n;
  ia->ap.args.in_numargs = 2;
  ia->ap.args.in_args[0].size = sizeof(ia->read.in);
  ia->ap.args.in_args[0].value = &ia->read.in;
  ia->ap.args.in_args[1].size = n;)",
                                      "ia->read.in.size = 4;", background));
  rows.push_back(Refused("the_variable_counts#1", outlives, op));
  // Sent by the function itself, whose sizes still name the variable.
  auto add_direct = [&](std::string_view function, std::string_view after) {
    absl::SubstituteAndAppend(&code, R"(
void $0(struct fuse_req *req, unsigned n, unsigned m) {
  struct fuse_io_args *ia;
  ia = $1;
  ia->read.in.size = n;
  ia->ap.args.opcode = FUSE_LOOKUP;
  ia->ap.args.in_numargs = 2;
  ia->ap.args.in_args[0].size = sizeof(ia->read.in);
  ia->ap.args.in_args[0].value = &ia->read.in;
  ia->ap.args.in_args[1].size = n;
  req->args = &ia->ap.args;
  $2
}
)",
                              function, zeroed, after);
  };
  add_direct("direct_count_kept", "ia->read.in.flags = 4;");
  rows.push_back(
      Derived("direct_count_kept#1", "-", op,
              absl::StrCat(kReadIn, ";bytes[len == arg0.fuse_read_in.size]"),
              "-", "-", kDefaultFlags, "none"));
  add_direct("direct_count_stored", "ia->read.in.size = 4;");
  rows.push_back(Refused("direct_count_stored#1", outlives, op));
  // The field still counts once another was given a variable.
  add_direct("direct_count_stored_late",
             "ia->read.in.flags = m; ia->read.in.size = 4;");
  rows.push_back(Refused("direct_count_stored_late#1", outlives, op));
  absl::StrAppend(&code, R"(
void sent_by_the_maker(struct fuse_mount *fm) {
  struct fuse_io_args *ia;
  ia = sent(fm);
  ia->ap.args.opcode = FUSE_GETATTR;
}
)");
  EXPECT_THAT(HeapRows(code), UnorderedElementsAreArray(rows));
}

// An object that a request which was not waited for holds may be sent again, by
// a member that waits: that one's reply gives the function the object back, but
// not from the first request. So neither send is derived (O7, O22). The member
// here runs no post-funnel stage, which would refuse them by itself.
TEST(HeapTest, AnObjectARequestStillHoldsIsNotGivenBackByAnother) {
  std::string waits = "waits(fm, &ia->ap.args);";
  std::string background = "fuse_simple_background(fm, &ia->ap.args, 0)";
  std::string code = absl::StrCat(
      R"(
long waits(struct fuse_mount *fm, struct fuse_args *args) {
  struct fuse_req req;
  fuse_args_to_req(&req, args);
  return 0;
}
)",
      SentFromHeap("sent_twice", Zeroed(), "",
                   absl::StrCat(waits, "ia->ap.args.opcode = FUSE_GETATTR;"),
                   background));
  std::string op = "1[FUSE_LOOKUP]";
  std::vector<SourceFile> files = {
      {.name = "fs/fuse/fixture.c",
       .code = absl::StrCat(kPrelude, HeapSource(code))}};
  EXPECT_THAT(
      RowsOfSources(files, {.synchronous = {"waits"}}),
      IsOkAndHolds(UnorderedElementsAre(
          Refused("sent_twice#1",
                  "the request outlives the call: no funnel member that waits "
                  "for the reply sends it",
                  op),
          Refused("sent_twice#2",
                  "opcode: a send hands the object to the request, which may "
                  "change it"),
          // The path on which the first send had no memory for its request.
          Refused("sent_twice#2",
                  absl::StrCat("site not wholly derived | via=waits | op=", op,
                               " | in=- | out=- | ", kDefaultFlags,
                               " | compat=none | guard=opaque")))));
}

// The first argument may be a local struct, not one in the object's. Nothing is
// known of it once a request that is not waited for holds the object, so no
// size is that of a field of it (O11, O20).
TEST(HeapTest, ALocalStructCountsOnlyForASendThatWaits) {
  std::string code;
  auto add = [&](std::string_view function, std::string_view size,
                 std::string_view send) {
    absl::SubstituteAndAppend(&code, R"(
void $0(struct fuse_mount *fm, unsigned n) {
  struct fuse_read_in in = {};
  struct fuse_io_args *ia;
  ia = $1;
  in.size = n;
  ia->ap.args.opcode = FUSE_LOOKUP;
  ia->ap.args.in_numargs = 2;
  ia->ap.args.in_args[0].size = sizeof(in);
  ia->ap.args.in_args[0].value = &in;
  ia->ap.args.in_args[1].size = $2;
  $3;
  in.size = 0;
}
)",
                              function, Zeroed(), size, send);
  };
  std::string waits = "fuse_simple_request(fm, &ia->ap.args)";
  std::string background = "fuse_simple_background(fm, &ia->ap.args, 0)";
  add("waited", "n", waits);
  add("not_waited", "n", background);
  add("read_back", "in.size", waits);
  add("read_back_not_waited", "in.size", background);
  std::string op = "1[FUSE_LOOKUP]";
  std::string counted = "40[sizeof(in)];bytes[len == arg0.fuse_read_in.size]";
  EXPECT_THAT(
      HeapRows(code),
      UnorderedElementsAre(
          Derived("waited#1", "fuse_simple_request", op, counted, "-"),
          Derived("read_back#1", "fuse_simple_request", op, counted, "-"),
          Derived("not_waited#1", "fuse_simple_background", op,
                  "40[sizeof(in)];eq[n]", "-", "opaque", kDefaultFlags, "none"),
          Refused("read_back_not_waited#1",
                  "in_args[1].size: `in.size` is not a constant, strlen+1 or a "
                  "variable the function never changes",
                  op)));
}

// The maker's own faults are its caller's: an object that escapes in it
// escapes, and one made by a function that leads back to its caller is not told
// apart from the caller's (O13, O22).
TEST(HeapTest, AMakerWhoseObjectEscapesRefusesItsCallers) {
  std::string why =
      "`leaks(fm)` passes it to leaks: `kept = ia` takes its address";
  std::vector<std::string> rows = EscapedFrom("caller", "ia", why);
  rows.push_back(Refused(
      "leaks", "the object `ia` escapes: `kept = ia` takes its address"));
  EXPECT_THAT(HeapRows(absl::Substitute(R"(
struct fuse_io_args *kept;
static struct fuse_io_args *leaks(struct fuse_mount *fm) {
  struct fuse_io_args *ia;
  ia = $0;
  kept = ia;
  return ia;
}
void caller(struct fuse_mount *fm) {
  struct fuse_io_args *ia;
  ia = leaks(fm);
  fuse_simple_request(fm, &ia->ap.args);
}
)",
                                        Zeroed())),
              UnorderedElementsAreArray(rows));
}

}  // namespace
}  // namespace dcfs
