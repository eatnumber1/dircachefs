// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The analysis (analysis.h) on objects that are not a local struct fuse_args
// but in a struct: the kernel's patterns, and the near misses that must still
// refuse. The obligations, O16 on, are those of the design note.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis_fixture.h"
#include "tools/fuse_extract/carriers_fixture.h"

namespace dcfs {
namespace {

using ::testing::UnorderedElementsAre;
using ::testing::UnorderedElementsAreArray;

// dir.c's fuse_readlink_folio, file.c's fuse_do_readfolio and readdir.c's
// fuse_readdir_uncached (v7.3): the object is a member of a local struct (O16),
// by its own name or a pointer's (O17). The reply's size is the field of the
// first argument, itself in the struct, that `count` was stored in too (O18),
// or not said (O19). The path on which fuse_readdir_alloc_buf fails is a shape
// too, as no condition is decided.
TEST(AnalysisTest, AnObjectAStructHoldsIsFollowed) {
  std::string sent = "fuse_simple_request";
  EXPECT_THAT(
      CarrierRows(R"(
int fuse_readlink_folio(struct fuse_mount *fm, struct folio *folio,
                        unsigned size) {
  struct fuse_folio_desc desc = { .length = size - 1 };
  struct fuse_args_pages ap = {
    .num_folios = 1, .folios = &folio, .descs = &desc,
  };
  ap.args.opcode = FUSE_READLINK;
  ap.args.nodeid = 7;
  ap.args.out_pages = 1;
  ap.args.out_argvar = 1;
  ap.args.page_zeroing = 1;
  ap.args.out_numargs = 1;
  ap.args.out_args[0].size = desc.length;
  return fuse_simple_request(fm, &ap.args);
}
static void fuse_short_read(struct fuse_args_pages *ap) {
  (void)ap->folios[0];
}
int fuse_do_readfolio(struct fuse_mount *fm, struct folio *folio, size_t len) {
  struct fuse_folio_desc desc = { .length = len };
  struct fuse_io_args ia = {
    .ap.args.page_zeroing = 1, .ap.args.out_pages = 1,
    .ap.num_folios = 1, .ap.folios = &folio, .ap.descs = &desc,
  };
  long res;
  fuse_read_args_fill(&ia, 9, desc.length, FUSE_READ);
  res = fuse_simple_request(fm, &ia.ap.args);
  if (res < desc.length)
    fuse_short_read(&ia.ap);
  return 0;
}
static int fuse_readdir_alloc_buf(struct fuse_args_pages *ap, size_t *size) {
  unsigned i;
  ap->folios = fuse_folios_alloc(*size, 0, &ap->descs);
  if (!ap->folios)
    return 0;
  for (i = 0; i < 4; i++)
    ap->descs[i].length = 4096;
  ap->num_folios = 4;
  ap->args.out_pages = 1;
  return 1;
}
long fuse_readdir_uncached(struct fuse_mount *fm, size_t size) {
  struct fuse_io_args ia = {};
  struct fuse_args_pages *ap = &ia.ap;
  int pages = fuse_readdir_alloc_buf(ap, &size);
  if (!pages)
    return -12;
  fuse_read_args_fill(&ia, 0, size, FUSE_READDIR);
  return fuse_simple_request(fm, &ap->args);
})"),
      UnorderedElementsAre(
          Derived("fuse_readlink_folio#1", sent, "5[FUSE_READLINK]", "-",
                  "any[desc.length]", "-", PagedFlags(false, true, true, true)),
          Derived("fuse_do_readfolio#1", sent, "15[FUSE_READ]", kReadIn,
                  kReadOut, "-", PagedFlags(false, true, true, true)),
          Derived("fuse_readdir_uncached#1", sent, "28[FUSE_READDIR]", kReadIn,
                  kReadOut, "opaque", PagedFlags(false, true, true, false)),
          Derived("fuse_readdir_uncached#1", sent, "28[FUSE_READDIR]", kReadIn,
                  kReadOut, "opaque", PagedFlags(false, false, true, false))));
}

// file.c's fuse_perform_write (v7.3): the struct is declared again in each turn
// of the loop, its pages filled by one callee and the request by another,
// which sends it, all by pointers to the struct or a part of it. A store to
// another field of the first argument, or to the reply after the send,
// leaves the count.
TEST(AnalysisTest, AStructFilledAndSentByCalleesIsFollowed) {
  std::string payload = ";bytes[len == arg0.fuse_write_in.size]";
  auto shape = [&](std::string_view in, std::string_view guard) {
    return Derived("fuse_perform_write#1", "fuse_send_write_pages",
                   "16[FUSE_WRITE]", absl::StrCat(in, payload),
                   "8[sizeof(ia->write.out)]", guard,
                   PagedFlags(true, false, false, false));
  };
  EXPECT_THAT(CarrierRows(R"(
static void fuse_write_args_fill(struct fuse_io_args *ia, struct fuse_mount *fm,
                                 u64 pos, size_t count) {
  struct fuse_args *args = &ia->ap.args;
  ia->write.in.fh = 1;
  ia->write.in.offset = pos;
  ia->write.in.size = count;
  args->opcode = FUSE_WRITE;
  args->in_numargs = 2;
  if (fm->fc->minor < 9)
    args->in_args[0].size = FUSE_COMPAT_WRITE_IN_SIZE;
  else
    args->in_args[0].size = sizeof(ia->write.in);
  args->in_args[0].value = &ia->write.in;
  args->in_args[1].size = count;
  args->out_numargs = 1;
  args->out_args[0].size = sizeof(ia->write.out);
  args->out_args[0].value = &ia->write.out;
}
static long fuse_send_write_pages(struct fuse_io_args *ia,
                                  struct fuse_mount *fm, u64 pos,
                                  size_t count) {
  struct fuse_args_pages *ap = &ia->ap;
  struct fuse_write_in *inarg = &ia->write.in;
  long err;
  fuse_write_args_fill(ia, fm, pos, count);
  ia->write.in.flags = 5;
  inarg->write_flags |= 2;
  err = fuse_simple_request(fm, &ap->args);
  if (!err && ia->write.out.size > count)
    err = -5;
  count = ia->write.out.size;
  return err;
}
static long fuse_fill_write_pages(struct fuse_io_args *ia, unsigned max) {
  struct fuse_args_pages *ap = &ia->ap;
  ap->args.in_pages = 1;
  while (ap->num_folios < max) {
    ap->folios[ap->num_folios] = 0;
    ap->descs[ap->num_folios].length = 1;
    ap->num_folios++;
    ia->write.folio_locked = 1;
  }
  return ap->num_folios;
}
long fuse_perform_write(struct fuse_mount *fm, u64 pos) {
  long err;
  do {
    long count;
    struct fuse_io_args ia = {};
    struct fuse_args_pages *ap = &ia.ap;
    ap->folios = fuse_folios_alloc(4, 0, &ap->descs);
    if (!ap->folios)
      break;
    count = fuse_fill_write_pages(&ia, 4);
    if (count <= 0)
      err = count;
    else
      err = fuse_send_write_pages(&ia, fm, pos, count);
  } while (!err);
  return err;
})"),
              UnorderedElementsAre(shape("24[FUSE_COMPAT_WRITE_IN_SIZE]",
                                         "fuse_conn.minor < 9 && opaque"),
                                   shape("40[sizeof(ia->write.in)]",
                                         "!(fuse_conn.minor < 9) && opaque")));
}

// The struct escapes as the object does: its address or that of a part on the
// way to the object kept anywhere but in a pointer that names it, and the
// address of another member, which container_of could take back to the object,
// but where each use of the pointer is a load or a store through it (O16, O17).
TEST(AnalysisTest, AStructThatEscapesIsRefused) {
  std::vector<std::pair<std::string, std::string>> cases;
  std::string code = R"(
void keep(void *p);
void look(void **io);
void change(struct fuse_args_pages **ap);
void sink(int *p);
void *kept;
struct args_holder { struct fuse_args_pages *p; void **io; };
extern struct fuse_args *stray;
extern struct fuse_args_pages *other_pages;
void logv(const char *format, ...);
static void sized(void **io, int n) { int sizes[n]; *io = 0; }
static void renames(struct fuse_args *args) {
  struct fuse_args **other = &args;
  (*other)->opcode = FUSE_GETATTR;
}
static void reach(void **io) { keep(io); }
static void copies(void **io) { void **q = io; *q = 0; }
static void assigns(void **io) { io = 0; }
static void address(struct fuse_folio_desc *d) { sink((int *)&d->length); }
struct sub { struct fuse_folio_desc d; struct fuse_args args; };
)";
  auto add = [&](std::string_view function, std::string_view between,
                 std::string_view why) {
    absl::StrAppend(&code, HeldRequest(function, between));
    cases.emplace_back(function, why);
  };
  std::string neighbour = " takes the address of a neighbour of the object";
  std::string its = "` takes its address";
  add("whole", "keep(&ia);", absl::StrCat("`&ia", its));
  add("cleared", "memset(&ia, 0, sizeof(ia));", absl::StrCat("`&ia", its));
  add("stored", "kept = &ia.ap;", absl::StrCat("`&ia.ap", its));
  add("assigned", "struct fuse_args_pages *ap; ap = &ia.ap; change(&ap);",
      absl::StrCat("`ap = &ia.ap", its));
  add("moved", "struct fuse_args_pages *ap = &ia.ap; change(&ap);",
      absl::StrCat("`&ia.ap", its));
  add("next", "struct fuse_args_pages *ap = &ia.ap; ap++;",
      absl::StrCat("`&ia.ap", its));
  add("chosen", "struct fuse_args_pages *ap = fm ? &ia.ap : other_pages;",
      absl::StrCat("`fm ? &ia.ap : other_pages", its));
  add("listed", "struct args_holder h = { &ia.ap };",
      absl::StrCat("`{ &ia.ap }", its));
  add("static_name", "keep(&ia.ap.args.opcode);",
      "`&ia.ap.args.opcode` takes the address of a field");
  add("no_body", "look(&ia.io);", absl::StrCat("`look(&ia.io)`", neighbour));
  add("passes_on", "reach(&ia.io);",
      absl::StrCat("`reach(&ia.io)`", neighbour));
  add("copied", "copies(&ia.io);", absl::StrCat("`copies(&ia.io)`", neighbour));
  add("param_stored", "assigns(&ia.io);",
      absl::StrCat("`assigns(&ia.io)`", neighbour));
  add("cast", "sink((int *)&ia.io);",
      absl::StrCat("`(int *)&ia.io`", neighbour));
  add("array", "sink(ia.counts);", absl::StrCat("`ia.counts`", neighbour));
  add("neighbour_kept", "void **io = &ia.io; look(io);",
      absl::StrCat("`look(io)`", neighbour));
  add("indirect", "void (*fn)(void **) = look; fn(&ia.io);",
      absl::StrCat("`fn(&ia.io)`", neighbour));
  add("variadic", "logv(0, &ia.io);",
      absl::StrCat("`logv(0, &ia.io)`", neighbour));
  add("not_followed", "sized(&ia.io, 2);",
      absl::StrCat("`sized(&ia.io, 2)`", neighbour));
  add("kept_beside", "kept = &ia.io;", absl::StrCat("`&ia.io`", neighbour));
  add("compared", "(void)(kept == &ia.io);",
      absl::StrCat("`&ia.io`", neighbour));
  add("negated", "void **io = &ia.io; (void)!io;",
      absl::StrCat("`!io`", neighbour));
  add("pointer_moved", "void **io = &ia.io; io = 0;",
      absl::StrCat("`&ia.io`", neighbour));
  add("held_elsewhere", "struct args_holder h; h.io = &ia.io;",
      absl::StrCat("`h.io = &ia.io`", neighbour));
  add("value_kept", "kept = ia.ap.args.in_args[0].value = &ia.read.in;",
      absl::StrCat("`&ia.read.in`", neighbour));
  add("other_objects_value", "stray->in_args[0].value = &ia.read.in;",
      absl::StrCat("`&ia.read.in`", neighbour));
  add("renamed", "renames(&ia.ap.args);",
      "`renames(&ia.ap.args)` passes it to renames: the pointer `args` is "
      "changed or its address taken");
  add("other_type", "void *ap = &ia.ap; (void)ap;",
      "`&ia.ap` takes its address");
  add("named_register",
      "register struct fuse_args_pages *ap asm(\"rbx\") = &ia.ap; (void)ap;",
      absl::StrCat("`&ia.ap", its));
  std::vector<std::string> rows;
  for (const auto &[function, why] : cases) {
    for (std::string &row : EscapedFrom(function, "ia", why)) {
      rows.push_back(std::move(row));
    }
  }
  absl::StrAppend(&code, R"(
long part(struct fuse_mount *fm) {
  struct sub s = {};
  address(&s.d);
  return fuse_simple_request(fm, &s.args);
})");
  for (std::string &row :
       EscapedFrom("part", "s", absl::StrCat("`address(&s.d)`", neighbour))) {
    rows.push_back(std::move(row));
  }
  rows.push_back(Refused("sized",
                         "the function is not analysed: `sizes` is of a kind "
                         "the analysis does not list: type VariableArray"));
  EXPECT_THAT(CarrierRows(code), UnorderedElementsAreArray(rows));
}

// The rules on other structs than the kernel's: an array given on from what a
// parameter points to, the element of another array than the object's, a kind
// that is not listed, the address of a name, and what is beside the object
// sent as if it were one (O16, O17).
TEST(AnalysisTest, OtherStructsThatEscapeAreRefused) {
  std::string neighbour = " takes the address of a neighbour of the object";
  std::vector<std::string> rows =
      EscapedFrom("given_on", "o", absl::StrCat("`gives(&o.pair)`", neighbour));
  auto add = [&](std::string_view function, std::string_view why) {
    for (std::string &row : EscapedFrom(function, "o", why)) {
      rows.push_back(std::move(row));
    }
  };
  add("other_array", absl::StrCat("`&o.pair`", neighbour));
  std::string unlisted =
      "the function is not analysed: `__extension__ o.slots` is of a kind the "
      "analysis does not list: unary operator __extension__";
  add("not_listed", unlisted);
  rows.push_back(Refused("not_listed", unlisted));
  rows.push_back(Refused("punned", absl::StrCat("the object `o` escapes: "
                                                "`&o.pair`",
                                                neighbour)));
  rows.push_back(Refused(
      "punned#1",
      "`fuse_simple_request(fm, &o.pair)` sends `&o.pair`, which is not a "
      "local struct fuse_args or a parameter"));
  EXPECT_THAT(CarrierRows(R"(
struct pair { int n[2]; };
struct slot { void *value; };
struct odd {
  struct pair pair; int : 3; struct slot *slots; struct fuse_args args;
};
void sink(int *p);
static void gives(struct pair *p) { sink(p->n); }
long given_on(struct fuse_mount *fm) {
  struct odd o = { .pair = { { 1 } } };
  o.args.opcode = FUSE_LOOKUP;
  gives(&o.pair);
  return fuse_simple_request(fm, &o.args);
}
long other_array(struct fuse_mount *fm) {
  struct odd o = {};
  o.args.opcode = FUSE_LOOKUP;
  o.slots[0].value = &o.pair;
  return fuse_simple_request(fm, &o.args);
}
long not_listed(struct fuse_mount *fm) {
  struct odd o = {};
  (void)__extension__ o.slots;
  return fuse_simple_request(fm, &o.args);
}
long punned(struct fuse_mount *fm) {
  struct odd o = {};
  return fuse_simple_request(fm, &o.pair);
}
)"),
              UnorderedElementsAreArray(rows));
}

// What the function may do to the struct beside the object, and with pointers
// to the parts of it: each request is derived (O16, O17).
TEST(AnalysisTest, AUseOfTheStructBesideTheObjectChangesNothing) {
  std::string code = R"(
static void zero(void **io) { *io = 0; }
static void peek(void **io) { (void)*io; }
struct padded { int n; int : 3; struct fuse_args args; int last; };
static void describe(struct fuse_folio_desc *d) {
  d->length = 1;
  d[0].offset++;
}
struct sub { struct fuse_folio_desc d; struct fuse_args args; };
)";
  std::vector<std::string> rows;
  auto add = [&](std::string_view function, std::string_view between) {
    absl::StrAppend(&code, HeldRequest(function, between));
    rows.push_back(Derived(absl::StrCat(function, "#1"), "fuse_simple_request",
                           "1[FUSE_LOOKUP]", "-", "-"));
  };
  add("plain", "ia.io = 0; ia.ap.num_folios++; (void)ia.write.out.size;");
  add("through", "zero(&ia.io);");
  add("looked_at", "peek(&ia.io);");
  add("names", R"(
  struct fuse_io_args *outer = &ia;
  struct fuse_args_pages *middle = &outer->ap;
  struct fuse_args *inner = &middle->args;
  struct fuse_args *same = inner;
  same->uid = 1;
  outer->io = 0;
  zero(&outer->io);)");
  add("neighbour", R"(
  struct fuse_write_in *in = &ia.write.in;
  void **io = &ia.io;
  in->fh = 1;
  *io = 0;
  zero(io);)");
  add("assigned",
      "struct fuse_args_pages *ap; ap = &ia.ap; ap->num_folios = 1;");
  add("or_null",
      "struct fuse_args_pages *ap = fm ? &ia.ap : 0; "
      "struct fuse_args_pages *other = !fm ? (void *)0 : &ia.ap; "
      "ap->num_folios = other->num_folios;");
  add("read_out", "struct fuse_io_args copy = ia; (void)copy;");
  add("unevaluated", "(void)sizeof(&ia.io); (void)sizeof(ia.counts);");
  absl::StrAppend(&code, R"(
long by_part(struct fuse_mount *fm) {
  struct sub s = { .d = { 1, 2 } };
  s.args.opcode = FUSE_LOOKUP;
  describe(&s.d);
  return fuse_simple_request(fm, &s.args);
})");
  absl::StrAppend(&code, R"(
long after_padding(struct fuse_mount *fm) {
  struct padded p = { .args.opcode = FUSE_LOOKUP, .last = 3 };
  return fuse_simple_request(fm, &p.args);
})");
  rows.push_back(Derived("after_padding#1", "fuse_simple_request",
                         "1[FUSE_LOOKUP]", "-", "-"));
  rows.push_back(
      Derived("by_part#1", "fuse_simple_request", "1[FUSE_LOOKUP]", "-", "-"));
  EXPECT_THAT(CarrierRows(code), UnorderedElementsAreArray(rows));
}

// A struct with no one path of structs to one object: fuse_i.h's union
// fuse_file_args, two objects, an array of them. What sends such an object is
// a row, as is what sends one a pointer reaches (O3, O16).
TEST(AnalysisTest, AnObjectWithNoOnePathToItIsNotFollowed) {
  std::string tail = ", which is not a local struct fuse_args or a parameter";
  auto row = [&](std::string_view function, std::string_view call,
                 std::string_view object) {
    return Refused(absl::StrCat(function, "#1"),
                   absl::StrCat("`", call, "` sends `", object, "`", tail));
  };
  EXPECT_THAT(
      CarrierRows(R"(
struct fuse_release_args { struct fuse_args args; int inode; };
union fuse_file_args { struct fuse_release_args release_args; int open; };
struct in_union { union fuse_file_args u; int n; };
struct anonymous { union { struct fuse_args args; int n; }; };
struct two { struct fuse_args a; struct fuse_args b; };
struct several { struct fuse_args a[1]; };
static long send(struct fuse_mount *fm, struct fuse_release_args *ra) {
  return fuse_simple_request(fm, &ra->args);
}
long of_union(struct fuse_mount *fm) {
  struct in_union f = {};
  return send(fm, &f.u.release_args);
}
long of_anonymous(struct fuse_mount *fm) {
  struct anonymous f = {};
  return fuse_simple_request(fm, &f.args);
}
long of_two(struct fuse_mount *fm) {
  struct two t = {};
  return fuse_simple_request(fm, &t.a);
}
long of_array(struct fuse_mount *fm) {
  struct several s = {};
  return fuse_simple_request(fm, &s.a[0]);
}
long of_static(struct fuse_mount *fm) {
  static struct fuse_release_args r;
  return send(fm, &r);
}
long of_pointer(struct fuse_mount *fm, struct fuse_release_args **p) {
  struct fuse_release_args *ra = *p;
  return send(fm, ra);
}
long (*const taken)(struct fuse_mount *, struct fuse_release_args *) = send;
)"),
      UnorderedElementsAre(
          row("of_union", "send(fm, &f.u.release_args)", "&f.u.release_args"),
          row("of_anonymous", "fuse_simple_request(fm, &f.args)", "&f.args"),
          row("of_two", "fuse_simple_request(fm, &t.a)", "&t.a"),
          row("of_array", "fuse_simple_request(fm, &s.a[0])", "&s.a[0]"),
          row("of_static", "send(fm, &r)", "&r"),
          row("of_pointer", "send(fm, ra)", "ra"),
          Refused("send",
                  "its address is taken, and it sends the object or its effect "
                  "is not derived: a send through the pointer is not "
                  "derived")));
}

// A size counted by a field beside the object is that field's only while
// nothing may have stored in it since, the first argument is that struct, as
// far as the field, and nothing reads an element's value (O18).
TEST(AnalysisTest, ACountBesideTheObjectIsTheFieldsWhileItHolds) {
  std::string changed =
      "out_args[0].size: a store may have changed "
      "`arg0.fuse_read_in.size`, which counts it";
  std::string other =
      "out_args[0].size: `arg0.fuse_read_in.size`, which counts it, is not in "
      "the first argument as it is sent";
  std::string read = "15[FUSE_READ]";
  std::string flags = PagedFlags(false, false, true, false);
  std::vector<std::string> rows;
  std::string code = R"(
static void zero32(u32 *p) { *p = 0; }
static void outsize(struct fuse_io_args *ia) { ia->write.out.size = 0; }
static void loads(struct fuse_args *args) { (void)args->in_args[0].value; }
static void loads_out(struct fuse_args *args) { (void)args->out_args[0].value; }
)";
  auto add = [&](std::string_view function, std::string_view between,
                 std::string_view why) {
    absl::StrAppend(&code, "long ", function, R"((struct fuse_mount *fm,
                                                  size_t len) {
  struct fuse_io_args ia = {};
  struct fuse_io_args second = {};
  fuse_read_args_fill(&ia, 0, len, FUSE_READ);
  )",
                    between, R"(
  return fuse_simple_request(fm, &ia.ap.args);
}
)");
    std::string site = absl::StrCat(function, "#1");
    rows.push_back(why.empty() ? Derived(site, "fuse_simple_request", read,
                                         kReadIn, kReadOut, "-", flags)
                               : Refused(site, why, read));
  };
  add("kept", "ia.read.in.flags |= 1; ia.read.attr_ver = 2; ia.io = 0;", "");
  add("second_object", "second.read.in.size = 1;", "");
  add("stored", "ia.read.in.size = 1;", changed);
  add("counted_up", "ia.read.in.size++;", changed);
  add("whole_in", "struct fuse_read_in in = {}; ia.read.in = in;", changed);
  add("overlaid", "ia.write.in.fh = 1;", changed);
  add("overlaid_by_callee", "outsize(&ia);", changed);
  add("by_name", "struct fuse_read_in *in = &ia.read.in; in->size = 1;",
      changed);
  add("by_pointer", "zero32(&ia.read.in.size);", changed);
  add("another_first", "ia.ap.args.in_args[0].value = &ia.write.out;", other);
  add("short_first", "ia.ap.args.in_args[0].size = 16;", other);
  add("no_first", "ia.ap.args.in_numargs = 0;", other);
  // An element's value is the address of that struct, by which container_of
  // reaches the object: no one may load it.
  auto add_loaded = [&](std::string_view function, std::string_view between) {
    add(function, between, "");
    rows.pop_back();
    for (std::string &row : EscapedFrom(
             function, "ia",
             "the value of an element is loaded, and one is the address of a "
             "neighbour of the object")) {
      rows.push_back(std::move(row));
    }
  };
  add_loaded("value_loaded", "loads(&ia.ap.args);");
  add_loaded("reply_loaded", "loads_out(&ia.ap.args);");
  add_loaded("reached_by_its_value",
             absl::StrCat("const struct fuse_read_in *in = "
                          "ia.ap.args.in_args[0].value; (",
                          ContainerOf("in", "struct fuse_io_args", "read.in"),
                          ")->ap.args.opcode = 3;"));
  add_loaded("reply_copied",
             "ia.ap.args.out_args[0].value = &ia.read.in; "
             "struct fuse_arg o = ia.ap.args.out_args[0]; "
             "((struct fuse_read_in *)o.value)->size = 1;");
  add("of_second", "ia.ap.args.in_args[0].value = &second.read.in;", other);
  rows.push_back(Refused(
      "of_second",
      "the object `second` escapes: `&second.read.in` takes the address of a "
      "neighbour of the object"));
  // The whole struct stored; and, in one function, the field and the size hold
  // one variable, or the field holds more of it than the size.
  absl::StrAppend(&code, R"(
long whole(struct fuse_mount *fm, struct fuse_io_args *from) {
  struct fuse_io_args ia = {};
  ia = *from;
  return fuse_simple_request(fm, &ia.ap.args);
}
long direct(struct fuse_mount *fm, unsigned n, unsigned m) {
  struct fuse_io_args ia = {};
  ia.ap.args.opcode = FUSE_READ;
  ia.ap.args.in_numargs = 1;
  ia.ap.args.in_args[0].size = sizeof(ia.read.in);
  ia.ap.args.in_args[0].value = &ia.read.in;
  ia.ap.args.out_numargs = 1;
  ia.ap.args.out_args[0].size = n;
  ia.read.in.size = n;
  return fuse_simple_request(fm, &ia.ap.args);
}
long other_width(struct fuse_mount *fm, size_t n) {
  struct fuse_io_args ia = {};
  ia.ap.args.opcode = FUSE_READ;
  ia.ap.args.in_numargs = 1;
  ia.ap.args.in_args[0].size = sizeof(ia.read.in);
  ia.ap.args.in_args[0].value = &ia.read.in;
  ia.ap.args.out_numargs = 1;
  ia.ap.args.out_args[0].size = n;
  ia.read.in.offset = n;
  return fuse_simple_request(fm, &ia.ap.args);
}
struct signed_in { int count; };
struct counts { struct signed_in in; struct fuse_args args; };
long other_sign(struct fuse_mount *fm, int n) {
  struct counts c = {};
  c.args.opcode = FUSE_READ;
  c.args.in_numargs = 1;
  c.args.in_args[0].size = sizeof(c.in);
  c.args.in_args[0].value = &c.in;
  c.args.out_numargs = 1;
  c.args.out_args[0].size = n;
  c.in.count = n;
  return fuse_simple_request(fm, &c.args);
})");
  absl::StrAppend(&code, R"(
long read_of_a_sign(struct fuse_mount *fm, int n) {
  struct counts c = {};
  c.args.opcode = FUSE_READ;
  c.args.in_numargs = 1;
  c.args.in_args[0].size = sizeof(c.in);
  c.args.in_args[0].value = &c.in;
  c.args.out_numargs = 1;
  c.in.count = n;
  c.args.out_args[0].size = c.in.count;
  return fuse_simple_request(fm, &c.args);
})");
  rows.push_back(Refused("read_of_a_sign#1",
                         "out_args[0].size: `c.in.count` is not a constant, "
                         "strlen+1 or a variable the function never changes",
                         read));
  rows.push_back(Refused("other_sign#1",
                         "out_args[0].size: `n` has values out_args[0].size "
                         "cannot hold",
                         read));
  rows.push_back(
      Refused("whole#1", "opcode: the whole object is stored by `ia = *from`"));
  rows.push_back(Derived("direct#1", "fuse_simple_request", read,
                         "40[sizeof(ia.read.in)]", kReadOut));
  rows.push_back(Refused("other_width#1",
                         "out_args[0].size: `n` has values out_args[0].size "
                         "cannot hold",
                         read));
  EXPECT_THAT(CarrierRows(code), UnorderedElementsAreArray(rows));
}

// Two members of one struct type, each the second field of a struct with no
// name, one of those in the other: two places (O16, O18). Each unit declares
// them for itself, and a callee's store in another is to the same place.
TEST(AnalysisTest, FieldsOfStructsWithNoNameAreApart) {
  constexpr std::string_view kNested = R"(
struct rec { u32 size; u32 pad; };
struct nested {
  struct {
    struct {
      struct { struct fuse_args args; struct rec a; };
      struct rec b;
    };
  };
};
)";
  std::string code = absl::StrCat(kNested, "void other(struct nested *s);\n");
  auto add = [&](std::string_view function, std::string_view between) {
    absl::StrAppend(&code, "long ", function, R"((struct fuse_mount *fm,
                                                  unsigned n) {
  struct nested s = {};
  s.args.opcode = FUSE_LOOKUP;
  s.args.in_numargs = 2;
  s.args.in_args[0].size = sizeof(s.a);
  s.args.in_args[0].value = &s.a;
  s.args.in_args[1].size = n;
  )",
                    between, R"(
  return fuse_simple_request(fm, &s.args);
}
)");
  };
  add("its_own", "s.a.size = n; s.b.size = 1;");
  add("the_others", "s.b.size = n;");
  add("in_another_unit", "s.a.size = n; other(&s);");
  std::string op = "1[FUSE_LOOKUP]";
  EXPECT_THAT(
      RowsOfFiles(
          {{.name = "fs/fuse/fixture.c", .code = code},
           {.name = "fs/fuse/other.c",
            .code = absl::StrCat(
                kNested, "void other(struct nested *s) { s->a.size = 4; }")}}),
      UnorderedElementsAre(
          Derived("its_own#1", "fuse_simple_request", op,
                  "8[sizeof(s.a)];bytes[len == arg0.rec.size]", "-"),
          Refused("the_others#1",
                  "in_args[1].size: `arg0.rec.size`, which counts it, is not "
                  "in the first argument as it is sent",
                  op),
          Derived("in_another_unit#1", "fuse_simple_request", op,
                  "8[sizeof(s.a)];eq[n]", "-")));
}

// A reply's size that is not known is not said, and the request derived, only
// for the last reply and one that may be shorter (O19, args.h's out_argvar).
TEST(AnalysisTest, AReplysSizeIsLeftUnsaidOnlyWhenItMayBeShorter) {
  std::string flags = PagedFlags(false, false, true, false);
  std::string unknown =
      "`desc->length` is not a constant, strlen+1 or a variable the function "
      "never changes";
  std::string op = "39[FUSE_IOCTL]";
  auto reply = [](std::string_view function, std::string_view stores) {
    return absl::StrCat("long ", function, R"((struct fuse_mount *fm,
                                     struct fuse_folio_desc *desc) {
  struct fuse_args args = {};
  args.opcode = FUSE_IOCTL;
  args.out_numargs = 2;
  args.out_args[0].size = 32;
  args.out_args[1].size = desc->length;
  )",
                        stores, R"(
  return fuse_simple_request(fm, &args);
}
)");
  };
  EXPECT_THAT(
      CarrierRows(absl::StrCat(
          reply("last", "args.out_argvar = 1;"), reply("whole", ""),
          reply("not_last",
                "args.out_argvar = 1; args.out_args[0].size = desc->length; "
                "args.out_args[1].size = 1;"),
          reply("request",
                "args.out_argvar = 1; args.in_numargs = 1; "
                "args.in_args[0].size = desc->length;"))),
      UnorderedElementsAre(
          Derived("last#1", "fuse_simple_request", op, "-",
                  "32;any[desc->length]", "-", flags),
          Refused("whole#1", absl::StrCat("out_args[1].size: ", unknown), op),
          Refused("not_last#1", absl::StrCat("out_args[0].size: ", unknown),
                  op),
          Refused("request#1", absl::StrCat("in_args[0].size: ", unknown),
                  op)));
}

// An initialiser that names fields of the object sets those alone; one the
// analysis cannot read whole leaves every slot unknown (O16).
TEST(AnalysisTest, AnInitialisersFieldsAreTheObjects) {
  std::string op = "1[FUSE_LOOKUP]";
  std::string sent = "fuse_simple_request";
  EXPECT_THAT(
      CarrierRows(R"(
long flags_set(struct fuse_mount *fm) {
  struct fuse_io_args ia = { .ap.args.opcode = FUSE_LOOKUP,
                             .ap.args.nodeid = 9, .ap.args.out_pages = 1 };
  return fuse_simple_request(fm, &ia.ap.args);
}
long beside(struct fuse_mount *fm) {
  struct fuse_io_args ia = { .write.in.fh = 4, .counts = { 1, 2 } };
  ia.ap.args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &ia.ap.args);
}
long element_set(struct fuse_mount *fm) {
  struct fuse_io_args ia = { .ap.args.in_args = { { 8 } } };
  ia.ap.args.opcode = FUSE_LOOKUP;
  ia.ap.args.in_numargs = 1;
  return fuse_simple_request(fm, &ia.ap.args);
}
long not_constant(struct fuse_mount *fm, int out) {
  struct fuse_io_args ia = { .ap.args.out_pages = out };
  ia.ap.args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &ia.ap.args);
}
long copied(struct fuse_mount *fm, struct fuse_io_args *from) {
  struct fuse_io_args ia = *from;
  ia.ap.args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &ia.ap.args);
}
long part_copied(struct fuse_mount *fm, struct fuse_args_pages *from) {
  struct fuse_io_args ia = { .ap = *from };
  ia.ap.args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &ia.ap.args);
}
long reply_set(struct fuse_mount *fm) {
  struct fuse_io_args ia = { .ap.args.out_args = { { 8 } } };
  ia.ap.args.opcode = FUSE_LOOKUP;
  ia.ap.args.out_numargs = 1;
  return fuse_simple_request(fm, &ia.ap.args);
}
long by_two_names(struct fuse_mount *fm) {
  struct fuse_io_args ia = { .ap.args.ext_idx = 1 };
  struct fuse_args *args = &ia.ap.args;
  ia.ap.args.opcode = FUSE_LOOKUP;
  args->in_numargs = 1;
  args->in_args[ia.ap.args.ext_idx].size = 8;
  ia.ap.args.in_args[args->ext_idx].size = 8;
  return fuse_simple_request(fm, &ia.ap.args);
}
static void done(struct fuse_args *args, int error) { (void)error; }
long completed(struct fuse_mount *fm) {
  struct fuse_io_args ia = { .ap.args.opcode = FUSE_LOOKUP,
                             .ap.args.end = done };
  return fuse_simple_request(fm, &ia.ap.args);
}
extern int logv(const char *format, ...);
unsigned long unevaluated = sizeof(logv("", (struct fuse_args *)0));
long unset(struct fuse_mount *fm) {
  struct fuse_io_args ia;
  ia.ap.args.opcode = FUSE_LOOKUP;
  return fuse_simple_request(fm, &ia.ap.args);
})"),
      UnorderedElementsAre(
          Derived("flags_set#1", sent, op, "-", "-", "-",
                  PagedFlags(false, true, false, false)),
          Derived("beside#1", sent, op, "-", "-"),
          Derived("completed#1", sent, op, "-", "-"),
          Refused("element_set#1",
                  "in_args[0].size: the initialiser gives it `{ { 8 } }`", op),
          Refused("not_constant#1", "out_pages: the initialiser gives it `out`",
                  op),
          Refused("copied#1",
                  "in_numargs: the initialiser `*from` is not a list", op),
          Refused("part_copied#1",
                  "in_numargs: the initialiser `*from` is not a list", op),
          Refused("reply_set#1",
                  "out_args[0].size: the initialiser gives it `{ { 8 } }`", op),
          Refused("by_two_names#1",
                  "in_args[0].size: `ia.ap.args.in_args[args->ext_idx].size = "
                  "8` stores at an index the analysis cannot evaluate",
                  op),
          Refused("unevaluated",
                  "`logv(\"\", (struct fuse_args *)0)` passes `(struct "
                  "fuse_args *)0` to no parameter of the callee"),
          Refused("unset#1", "in_numargs: the object has no initialiser", op)));
}

}  // namespace
}  // namespace dcfs
