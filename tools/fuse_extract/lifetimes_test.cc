// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The analysis (analysis.h) on what becomes of an object besides its fields'
// stores: a size read back from a struct (O20), an object sent again (O21),
// what holds it reached from it, and its end (O22). The obligations are those
// of the design note.
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/substitute.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/analysis_fixture.h"
#include "tools/fuse_extract/carriers_fixture.h"

namespace dcfs {
namespace {

using ::testing::UnorderedElementsAre;
using ::testing::UnorderedElementsAreArray;

// ioctl.c's fuse_priv_ioctl (v7.3): both sizes are read back from the fields
// of the first argument, which some paths leave zero, so each is that field
// (O20). With each near miss: a store to the field, or to the whole struct,
// after it was read, on one path or by a loop; another field of it; another
// struct's; a field the first argument is too short for, or of another sign.
TEST(CarriersTest, ASizeReadBackFromTheFirstArgumentIsItsField) {
  std::string op = "39[FUSE_IOCTL]";
  std::string in = "32[sizeof(in)]";
  std::vector<std::string> rows;
  std::string code = R"(
struct fuse_ioctl_in {
  u64 fh; u32 flags; u32 cmd; u64 arg; u32 in_size; u32 out_size;
};
struct signed_in { int count; void *where; };
static void sized(struct fuse_args *args) {
  struct fuse_ioctl_in own = {};
  args->in_args[1].size = own.in_size;
}
)";
  auto add = [&](std::string_view function, std::string_view before,
                 std::string_view after, std::string_view size,
                 std::string_view why) {
    absl::StrAppend(&code, "long ", function, R"((struct fuse_mount *fm, int n,
                                                  size_t size) {
  struct fuse_args args = {};
  struct fuse_ioctl_in in, other = {};
  struct signed_in sign = {};
  memset(&in, 0, sizeof(in));
  if (n & 1)
    in.in_size = size;
  args.opcode = FUSE_IOCTL;
  args.in_numargs = 2;
  args.in_args[0].size = sizeof(in);
  args.in_args[0].value = &in;
  )",
                    before, "args.in_args[1].size = ", size, ";", after, R"(
  return fuse_simple_request(fm, &args);
}
)");
    std::string site = absl::StrCat(function, "#1");
    rows.push_back(
        why.empty()
            ? Derived(site, "fuse_simple_request", op,
                      absl::StrCat(in, ";bytes[len == arg0.fuse_ioctl_in.",
                                   "in_size]"),
                      "-", "opaque")
            : Refused(site, absl::StrCat("in_args[1].size: ", why), op));
  };
  auto unknown = [](std::string_view size) {
    return absl::StrCat("`", size,
                        "` is not a constant, strlen+1 or a variable the "
                        "function never changes");
  };
  add("read_back", "", "in.out_size = 4;", "in.in_size", "");
  add("stored_after", "", "in.in_size = 4;", "in.in_size",
      unknown("in.in_size"));
  add("on_one_path", "", "if (n) in.in_size++;", "in.in_size",
      unknown("in.in_size"));
  add("cleared_after", "", "memset(&in, 0, sizeof(in));", "in.in_size",
      unknown("in.in_size"));
  add("of_another", "", "", "other.in_size", unknown("other.in_size"));
  add("short_first", "args.in_args[0].size = 24;", "", "in.in_size",
      unknown("in.in_size"));
  add("other_width", "", "", "in.arg", unknown("in.arg"));
  add("computed", "", "", "in.in_size + 1", unknown("in.in_size + 1"));
  add("by_pointer", "struct fuse_ioctl_in *p = &other;", "", "p->in_size",
      unknown("p->in_size"));
  add("declared_after", "", "int k = n; (void)k;", "in.in_size", "");
  add("of_a_sign",
      "args.in_args[0].size = sizeof(sign); args.in_args[0].value = &sign;", "",
      "sign.count", unknown("sign.count"));
  add("not_an_integer", "", "", "sign.where", unknown("sign.where"));
  add("other_struct_first", "args.in_args[0].value = &sign;", "", "in.in_size",
      unknown("in.in_size"));
  absl::StrAppend(&code, R"(
long both(struct fuse_mount *fm, size_t size) {
  struct fuse_args args = {};
  struct fuse_ioctl_in in;
  memset(&in, 0, sizeof(in));
  in.out_size = size;
  args.opcode = FUSE_IOCTL;
  args.in_numargs = 1;
  args.in_args[0].size = sizeof(in);
  args.in_args[0].value = &in;
  args.out_numargs = 1;
  args.out_args[0].size = in.out_size;
  return fuse_simple_request(fm, &args);
}
long in_a_loop(struct fuse_mount *fm, int n) {
  struct fuse_args args = {};
  struct fuse_ioctl_in in = {};
  args.opcode = FUSE_IOCTL;
  args.in_numargs = 1;
  args.in_args[0].size = sizeof(in);
  args.in_args[0].value = &in;
  args.out_numargs = 1;
  args.out_args[0].size = in.out_size;
  while (n--)
    in.out_size = n;
  return fuse_simple_request(fm, &args);
}
long in_a_callee(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_IOCTL;
  args.in_numargs = 2;
  sized(&args);
  return fuse_simple_request(fm, &args);
})");
  // The struct begins anew between the load of its field and the send.
  absl::StrAppend(&code, R"(
long declared_again(struct fuse_mount *fm, int n, u32 size) {
  struct fuse_args args = {};
  args.opcode = FUSE_IOCTL;
  args.in_numargs = 2;
  goto first;
again:;
  struct fuse_ioctl_in in = {};
  if (n)
    goto send;
first:
  in.in_size = size;
  args.in_args[0].size = sizeof(in);
  args.in_args[0].value = &in;
  args.in_args[1].size = in.in_size;
  if (n)
    goto again;
send:
  return fuse_simple_request(fm, &args);
})");
  rows.push_back(
      Refused("declared_again#1",
              absl::StrCat("in_args[1].size: ", unknown("in.in_size")), op));
  rows.push_back(Derived("both#1", "fuse_simple_request", op, in,
                         "bytes[len == arg0.fuse_ioctl_in.out_size]"));
  rows.push_back(
      Refused("in_a_loop#1",
              absl::StrCat("out_args[0].size: ", unknown("in.out_size")), op));
  rows.push_back(
      Refused("in_a_callee#1",
              absl::StrCat("in_args[1].size: ", unknown("own.in_size")), op));
  EXPECT_THAT(CarrierRows(code), UnorderedElementsAreArray(rows));
}

// fs/fuse/file.c's completions (v6.12's container_of, and v7.3's): they reach
// what holds the object from it, read that and free it, or store in it, which
// is then a store in the caller's struct. $0 is container_of.
constexpr char kCompletions[] = R"(
void kfree(const void *p);
static void fuse_io_free(struct fuse_io_args *ia) {
  kfree(ia->ap.folios);
  kfree(ia);
}
static void fuse_aio_complete_req(struct fuse_args *args, int err) {
  struct fuse_io_args *ia = $0;
  struct fuse_args_pages *ap = &ia->ap;
  (void)ia->io;
  (void)ap->folios[0];
  (void)args->out_args[0].size;
  fuse_io_free(ia);
}
)";

std::string Completions() {
  return absl::Substitute(kCompletions,
                          ContainerOf("args", "typeof(*ia)", "ap.args"));
}

TEST(CarriersTest, WhatHoldsTheObjectIsReachedFromIt) {
  std::string op = "15[FUSE_READ]";
  std::string changes = absl::Substitute(
      R"(
static void resize(struct fuse_args *args) {
  struct fuse_io_args *ia = ({
    void *__mptr = (void *)(args);
    _Static_assert(1, "checked");
    ((struct fuse_io_args *)(__mptr - __builtin_offsetof(struct fuse_io_args,
                                                         ap.args))); });
  ia->read.in.size = 1;
}
static void relabel(struct fuse_args *args) {
  struct fuse_args_pages *ap = $0;
  struct fuse_io_args *ia = $1;
  ia->ap.args.opcode = FUSE_READ;
  ia->io = 0;
}
)",
      ContainerOf("args", "typeof(*ap)", "args"),
      ContainerOf("ap", "struct fuse_io_args", "ap"));
  EXPECT_THAT(
      CarrierRows(absl::StrCat(Completions(), changes, R"(
long relabelled(struct fuse_mount *fm, size_t n) {
  struct fuse_io_args ia = {};
  fuse_read_args_fill(&ia, 0, n, FUSE_READDIR);
  relabel(&ia.ap.args);
  return fuse_simple_request(fm, &ia.ap.args);
}
long resized(struct fuse_mount *fm, size_t n) {
  struct fuse_io_args ia = {};
  fuse_read_args_fill(&ia, 0, n, FUSE_READ);
  resize(&ia.ap.args);
  return fuse_simple_request(fm, &ia.ap.args);
}
long completed(struct fuse_mount *fm, struct fuse_io_args **from, int err) {
  struct fuse_io_args *ia = *from;
  fuse_aio_complete_req(&ia->ap.args, err);
  return 0;
}
void (*const end)(struct fuse_args *, int) = fuse_aio_complete_req;
long freed(struct fuse_mount *fm, int err) {
  struct fuse_io_args ia = { .ap.args.opcode = FUSE_READ };
  fuse_aio_complete_req(&ia.ap.args, err);
  return fuse_simple_request(fm, &ia.ap.args);
})")),
      UnorderedElementsAre(
          Derived("relabelled#1", "fuse_simple_request", op, kReadIn, kReadOut,
                  "-", PagedFlags(false, false, true, false)),
          Refused("resized#1",
                  "out_args[0].size: a store may have changed "
                  "`arg0.fuse_read_in.size`, which counts it",
                  op),
          Refused("freed#1",
                  "no shape reaches it: each path to it stays in a callee, or "
                  "has no object")));
}

// What is not container_of from the object to a struct that holds it there is
// an escape (O22): another offset, another arithmetic, a pointer kept, a
// struct that does not hold it, a pointer to what is beside it, a type that is
// no struct, a pointer that is stored in.
TEST(CarriersTest, OtherConversionsOfTheObjectsAddressAreEscapes) {
  std::vector<std::string> rows;
  std::string code = R"(
void sink(void *p);
struct other { int n; };
struct holder { int n; struct fuse_args args; };
)";
  auto add = [&](std::string_view function, std::string_view body,
                 std::string_view why) {
    absl::StrAppend(
        &code, "static void ", function, "_does(struct fuse_args *args) {",
        body, "}\n",
        HeldRequest(function, absl::StrCat(function, "_does(&ia.ap.args);")));
    for (std::string &row : EscapedFrom(
             function, "ia",
             absl::StrCat("`", function, "_does(&ia.ap.args)` passes it to ",
                          function, "_does: ", why))) {
      rows.push_back(std::move(row));
    }
  };
  std::string outer = ContainerOf("args", "struct fuse_io_args", "ap.args");
  std::string from = "`(void *)(args)` takes its address";
  std::string bytes = "`(void *)args` takes its address";
  add("shifted",
      absl::StrCat("struct fuse_io_args *ia = ", outer,
                   " + 0; ia->ap.args.opcode = 1;"),
      from);
  add("elsewhere",
      "struct fuse_io_args *ia = ({ (struct fuse_io_args *)((void *)args - 8); "
      "}); ia->io = 0;",
      bytes);
  add("added",
      "struct fuse_io_args *ia = ({ (struct fuse_io_args *)((void *)args + 0); "
      "}); ia->io = 0;",
      bytes);
  add("unrelated",
      "struct other *o = ({ (struct other *)((void *)args - 0); }); o->n = 1;",
      bytes);
  add("by_a_variable",
      "unsigned long n = 0; struct fuse_io_args *ia = "
      "({ (struct fuse_io_args *)((void *)args - n); }); ia->io = 0;",
      bytes);
  add("kept",
      "struct fuse_io_args *ia = ({ void *p = (void *)args; sink(p); "
      "(struct fuse_io_args *)(p - __builtin_offsetof(struct fuse_io_args, "
      "ap.args)); }); ia->io = 0;",
      bytes);
  add("uncast",
      "struct fuse_io_args *ia = ({ (struct fuse_io_args *)args; }); "
      "ia->io = 0;",
      "`(struct fuse_io_args *)args` takes its address");
  add("other_value",
      "struct fuse_io_args *ia = ({ (struct fuse_io_args *)0; }); "
      "void *p = args; sink(ia); sink(p);",
      "`args` takes its address");
  add("labelled",
      "struct fuse_io_args *ia = ({ goto l; l: (struct fuse_io_args *)0; }); "
      "void *p = args; sink(ia); sink(p);",
      "`args` takes its address");
  add("moved", absl::StrCat("struct fuse_io_args *ia = ", outer, "; ia++;"),
      from);
  add("no_offset", "char *c = ({ (char *)((char *)args - 0); }); *c = 0;",
      "`(char *)args` takes its address");
  add("given_later",
      "struct fuse_io_args *ia = ({ void *p; p = (void *)args; "
      "(struct fuse_io_args *)(p - __builtin_offsetof(struct fuse_io_args, "
      "ap.args)); }); ia->io = 0;",
      bytes);
  // From what holds the object: to the object, to another struct with one, and
  // from what is beside it.
  auto in_place = [&](std::string_view function, std::string_view between,
                      std::string_view why) {
    absl::StrAppend(&code, HeldRequest(function, between));
    for (std::string &row : EscapedFrom(function, "ia", why)) {
      rows.push_back(std::move(row));
    }
  };
  in_place("inwards",
           "struct fuse_args *a = ({ (struct fuse_args *)((void *)&ia - 0); });"
           " a->opcode = 2;",
           "`(void *)&ia` takes its address");
  in_place("sideways",
           "struct holder *h = ({ (struct holder *)((void *)&ia.ap - 8); });"
           " h->n = 2;",
           "`(void *)&ia.ap` takes its address");
  in_place("from_beside",
           "struct fuse_io_args *back = "
           "({ (struct fuse_io_args *)((void *)&ia.io - 8); }); back->io = 0;",
           "`(void *)&ia.io` takes the address of a neighbour of the object");
  EXPECT_THAT(CarrierRows(absl::StrCat(Completions(), code)),
              UnorderedElementsAreArray(rows));
}

// fs/fuse/dev.c's readers and writers of a request's arguments (v7.3): the
// copy to the daemon, the reply's, which shortens the last reply, the requests
// others send, from structs of their own. $0 is container_of.
constexpr char kConsumers[] = R"(
struct fuse_file { struct fuse_release_args *release_args; };
struct fuse_release_args { struct fuse_args args; int inode; };
struct fuse_retrieve_args { struct fuse_args_pages ap; int inarg; };
int fuse_copy_args(unsigned n, struct fuse_arg *args) {
  int err = 0;
  unsigned i;
  for (i = 0; !err && i < n; i++) {
    struct fuse_arg *arg = &args[i];
    err = arg->size > 4;
  }
  return err;
}
int fuse_dev_do_read(struct fuse_req *req) {
  struct fuse_args *args;
  args = req->args;
  return fuse_copy_args(args->in_numargs, (struct fuse_arg *)args->in_args);
}
int fuse_copy_out_args(struct fuse_args *args, unsigned nbytes) {
  if (args->out_argvar) {
    struct fuse_arg *lastarg = &args->out_args[args->out_numargs - 1];
    lastarg->size -= nbytes;
  }
  return fuse_copy_args(args->out_numargs, args->out_args);
}
int fuse_dev_do_write(struct fuse_req *req, unsigned nbytes) {
  return fuse_copy_out_args(req->args, nbytes);
}
void fuse_request_end(struct fuse_req *req) {
  if (req->args->end)
    req->args->end(req->args, 0);
}
static void fuse_release_end(struct fuse_args *args, int error) {
  struct fuse_release_args *ra = $0;
  kfree(ra);
}
void fuse_prepare_release(struct fuse_file *ff) {
  struct fuse_release_args *ra = ff->release_args;
  ra->args.opcode = 18;
  ra->args.in_numargs = 1;
  ra->args.in_args[0].size = 24;
  ra->args.end = fuse_release_end;
}
void fuse_retrieve(struct fuse_retrieve_args **from) {
  struct fuse_retrieve_args *ra = *from;
  struct fuse_args_pages *ap;
  struct fuse_args *args;
  ap = &ra->ap;
  args = &ap->args;
  args->opcode = 41;
  args->in_numargs = 2;
  args->in_args[1].size = 8;
}
)";

std::string Consumers() {
  return absl::Substitute(kConsumers,
                          ContainerOf("args", "typeof(*ra)", "args"));
}

// A request sent twice, `between` the two.
std::string SentTwice(std::string_view function, std::string_view between) {
  return absl::StrCat("long ", function, R"((struct fuse_mount *fm) {
  struct fuse_args args = {};
  long err;
  args.opcode = FUSE_COPY_FILE_RANGE_64;
  args.in_numargs = 1;
  args.in_args[0].size = 56;
  args.out_numargs = 1;
  args.out_args[0].size = 16;
  err = fuse_simple_request(fm, &args);
  if (err != -38)
    return err;
  )",
                      between, R"(
  return fuse_simple_request(fm, &args);
}
)");
}

// file.c's __fuse_copy_file_range (v6.18, v7.3): the request that falls back is
// sent with what the first left in the object, but for what others may have
// stored in it while the first waited, a reply's sizes, which it stores again
// (O21).
TEST(CarriersTest, AfterASendThatWaitedTheObjectIsAsItWas) {
  std::string wide = "48[FUSE_COPY_FILE_RANGE_64]";
  std::string narrow = "47[FUSE_COPY_FILE_RANGE]";
  std::string sent = "fuse_simple_request";
  EXPECT_THAT(
      CarrierRows(absl::StrCat(
          Completions(), Consumers(),
          SentTwice("fallback",
                    "args.opcode = FUSE_COPY_FILE_RANGE; "
                    "args.out_args[0].size = 8;"),
          SentTwice("reply_kept", "args.opcode = FUSE_COPY_FILE_RANGE;"))),
      UnorderedElementsAre(
          Derived("fallback#1", sent, wide, "56", "16"),
          Derived("fallback#2", sent, narrow, "56", "8", "opaque"),
          Derived("reply_kept#1", sent, wide, "56", "16"),
          Refused("reply_kept#2",
                  "out_args[0].size: a request had the object, and others may "
                  "store in it, in fs/fuse/fixture.c:fuse_copy_out_args: "
                  "`lastarg->size -= nbytes`",
                  narrow),
          Refused("fuse_dev_do_write",
                  "`fuse_copy_out_args(req->args, nbytes)` sends `req->args`, "
                  "which is not a local struct fuse_args or a parameter, to "
                  "fuse_copy_out_args, whose effect is not derived: "
                  "`&args->out_args[args->out_numargs - 1]` takes the address "
                  "of an element; `args->out_args` is used other than by an "
                  "index")));
}

// Each way other code may store in an object a request holds makes the slot it
// is of unknown after the send, or every slot (O21).
TEST(CarriersTest, AStoreByOthersIsWhatMayHaveChanged) {
  std::string narrow = "47[FUSE_COPY_FILE_RANGE]";
  auto after = [&](std::string_view others) {
    std::vector<std::string> found;
    for (std::string &row : CarrierRows(absl::StrCat(
             Completions(), others,
             SentTwice("again", "args.opcode = FUSE_COPY_FILE_RANGE;")))) {
      if (absl::StrContains(row, "again#2")) {
        found.push_back(std::move(row));
      }
    }
    return found;
  };
  auto changed = [&](std::string_view slot) {
    return testing::ElementsAre(testing::StartsWith(Refused(
        "again#2", absl::StrCat(slot,
                                ": a request had the object, and others may "
                                "store in it, in fs/fuse/fixture.c:"))));
  };
  auto kept = testing::ElementsAre(
      Derived("again#2", "fuse_simple_request", narrow, "56", "16", "opaque"));
  EXPECT_THAT(after(""), kept);
  EXPECT_THAT(after(Consumers()), changed("out_args[0].size"));
  // By a member of the request's object, or a pointer to one of its fields.
  EXPECT_THAT(after("void f(struct fuse_req *r) { r->args->in_numargs = 2; }"),
              changed("in_numargs"));
  EXPECT_THAT(after("void f(struct fuse_req *r) { r->args->noreply |= 1; }"),
              changed("noreply"));
  EXPECT_THAT(after("void f(struct fuse_req *r) { r->args->ext_idx++; }"),
              changed("ext_idx"));
  EXPECT_THAT(after("void sink(u8 *n);"
                    "void f(struct fuse_req *r) { sink(&r->args->ext_idx); }"),
              changed("ext_idx"));
  EXPECT_THAT(after("void f(struct fuse_req *r) { r->args->nodeid = 2; }"),
              kept);
  // By a whole element, the whole object, an element by a pointer that may be
  // to either array.
  EXPECT_THAT(after("void f(struct fuse_req *r, struct fuse_arg a) {"
                    "  r->args->out_args[0] = a; }"),
              changed("out_args[0].size"));
  EXPECT_THAT(after("void f(struct fuse_req *r, struct fuse_in_arg a) {"
                    "  r->args->in_args[0] = a; }"),
              changed("in_numargs"));
  EXPECT_THAT(after("void f(struct fuse_req *r, struct fuse_args a) {"
                    "  *r->args = a; }"),
              changed("in_numargs"));
  constexpr std::string_view kResize =
      "static void resize(struct fuse_arg *a) { a[1].size = 4; }";
  EXPECT_THAT(after(absl::StrCat(kResize,
                                 "void f(struct fuse_req *r) "
                                 "{ resize(r->args->out_args); }")),
              changed("in_numargs"));
  // dir.c's get_security_context: an element of a function's own.
  EXPECT_THAT(after(absl::StrCat(kResize,
                                 "void f(void) "
                                 "{ struct fuse_arg own = {};"
                                 "  resize(&own); }")),
              kept);
  EXPECT_THAT(after("static void f(struct fuse_args *a, struct fuse_req *r) {"
                    "  if (!a) a = r->args;"
                    "  a->in_numargs = 2; }"),
              changed("in_numargs"));
  // By a parameter that some call gives the request's object, itself given
  // one, or that anyone may call; not one that is only given a function's own.
  constexpr std::string_view kTwo =
      "static void two(struct fuse_args *a) { a->in_numargs = 2; }";
  EXPECT_THAT(after(absl::StrCat(kTwo,
                                 "void f(struct fuse_req *r) "
                                 "{ two(r->args); }")),
              changed("in_numargs"));
  EXPECT_THAT(
      after(absl::StrCat(kTwo,
                         "static void g(struct fuse_args *a) { two(a); }"
                         "void f(struct fuse_req *r) { g(r->args); }")),
      changed("in_numargs"));
  EXPECT_THAT(after(absl::StrCat(kTwo,
                                 "void (*const t)(struct fuse_args *) = "
                                 "two;")),
              changed("in_numargs"));
  EXPECT_THAT(
      after(absl::StrCat("void two(struct fuse_args *a) { a->in_numargs = 2; }",
                         "void also(struct fuse_args *a) "
                         "__attribute__((alias(\"two\")));")),
      changed("in_numargs"));
  EXPECT_THAT(after(absl::StrCat(kTwo,
                                 "void f(void) { struct fuse_args a = {};"
                                 " two(&a); }")),
              kept);
  // By a local pointer: what each of its stores gives it, and one whose
  // address is taken.
  EXPECT_THAT(after("void f(struct fuse_io_args *ia, struct fuse_req *r) {"
                    "  struct fuse_args *a = &ia->ap.args;"
                    "  if (!ia) a = r->args;"
                    "  a->in_numargs = 2; }"),
              changed("in_numargs"));
  EXPECT_THAT(after("void g(struct fuse_args **a);"
                    "void f(struct fuse_io_args *ia) {"
                    "  struct fuse_args *a = &ia->ap.args;"
                    "  g(&a);"
                    "  a->in_numargs = 2; }"),
              changed("in_numargs"));
  EXPECT_THAT(after("struct fuse_args *stray;"
                    "void f(void) { stray->in_numargs = 2; }"),
              changed("in_numargs"));
  EXPECT_THAT(after("void f(struct fuse_req *r, int n) {"
                    "  struct fuse_args *a = r->args;"
                    "  if (n) a = r->args;"
                    "  a->in_numargs = 2; }"),
              changed("in_numargs"));
  EXPECT_THAT(after("void f(struct fuse_req *r) {"
                    "  struct fuse_in_arg *a = &r->args->in_args[0];"
                    "  a->size = 2; }"),
              changed("in_numargs"));
  EXPECT_THAT(after("void f(struct fuse_req *r) {"
                    "  struct fuse_arg *a = &r->args->out_args[0];"
                    "  a += 1;"
                    "  a->size = 2; }"),
              changed("in_numargs"));
  // By a function that is not analysed, and one called without its argument.
  EXPECT_THAT(after("void f(struct fuse_req *r) "
                    "{ (__extension__ r->args->ext_idx) = 2; }"),
              changed("ext_idx"));
  EXPECT_THAT(after("static void two(a) struct fuse_args *a; "
                    "{ a->in_numargs = 2; }"
                    "void f(void) { two(); }"),
              changed("in_numargs"));
  // By what the analysis cannot see into: a pointer of another type, a
  // function with no body, assembly.
  EXPECT_THAT(after("void f(struct fuse_req *r) "
                    "{ memset(r->args, 0, sizeof(*r->args)); }"),
              changed("in_numargs"));
  EXPECT_THAT(after("void f(struct fuse_req *r) { unknown_fill(r->args); }"),
              changed("in_numargs"));
  EXPECT_THAT(after("void f(struct fuse_req *r) "
                    "{ asm(\"\" : : \"r\"(r->args) : \"memory\"); }"),
              changed("in_numargs"));
  EXPECT_THAT(after("void f(struct fuse_req *r) "
                    "{ asm(\"\" : \"+m\"(r->args->ext_idx)); }"),
              changed("ext_idx"));
  EXPECT_THAT(after("void f(struct fuse_req *r, int n) "
                    "{ asm(\"\" : \"+m\"(*r->args) : \"r\"(n)); }"),
              changed("in_numargs"));
  // By another member of a union that keeps a pointer to it.
  constexpr std::string_view kUnion =
      "union either { struct fuse_args *a; void *v; };";
  EXPECT_THAT(after(absl::StrCat(kUnion,
                                 "void f(struct fuse_req *r) {"
                                 "  union either u;"
                                 "  u.a = r->args;"
                                 "  memset(u.v, 0, 8); }")),
              changed("in_numargs"));
  EXPECT_THAT(after(absl::StrCat(kUnion,
                                 "void take(union either u);"
                                 "void f(struct fuse_req *r) {"
                                 "  take((union either){ .a = r->args }); }")),
              changed("in_numargs"));
  for (std::string_view element : {"fuse_in_arg", "fuse_arg"}) {
    EXPECT_THAT(
        after(absl::StrCat("union either { struct ", element,
                           " *a; void *v; };"
                           "void f(union either *u) { memset(u->v, 0, 8); }")),
        changed("in_numargs"));
  }
  // dev.c's fuse_copy_folios: what would hold the request's object, which is
  // in nothing; and a struct that holds none.
  EXPECT_THAT(after(absl::StrCat(
                  "void f(struct fuse_req *r) { struct fuse_args_pages *ap = ",
                  ContainerOf("r->args", "typeof(*ap)", "args"),
                  "; ap->num_folios = 1; ap->args.in_numargs = 2; }")),
              kept);
  EXPECT_THAT(after("struct plain { int n; };"
                    "void f(struct fuse_req *r) {"
                    "  struct plain *p = ({ (struct plain *)"
                    "      ((void *)(r->args) - 0); });"
                    "  p->n = 1; }"),
              changed("in_numargs"));
  // What stores nothing.
  EXPECT_THAT(after("int f(struct fuse_req *r) {"
                    "  (void)r->args; (void)sizeof(r->args->in_numargs = 2);"
                    "  kfree(r->args);"
                    "  return !r->args; }"),
              kept);
}

// ioctl.c's fuse_do_ioctl (v7.3), sent again when the reply asks for it: the
// object is in a struct, the sizes are variables given another value each time,
// and the last page flag is left as it was. $0 is before the send.
constexpr char kRetried[] = R"(
struct fuse_ioctl_in {
  u64 fh; u32 flags; u32 cmd; u64 arg; u32 in_size; u32 out_size;
};
struct fuse_ioctl_out { int result; u32 flags; u32 in_iovs; u32 out_iovs; };
size_t iov_length(unsigned n);
static long fuse_send_ioctl(struct fuse_mount *fm, struct fuse_args *args,
                            struct fuse_ioctl_out *outarg) {
  args->out_args[0].size = sizeof(*outarg);
  args->out_args[0].value = outarg;
  return fuse_simple_request(fm, args);
}
long fuse_do_ioctl(struct fuse_mount *fm, unsigned cmd, unsigned flags) {
  struct fuse_ioctl_in inarg = { .fh = 1, .cmd = cmd, .flags = flags };
  struct fuse_ioctl_out outarg;
  unsigned in_iovs = 1, out_iovs = 1;
  size_t in_size, out_size;
  long transferred;
  struct fuse_args_pages ap = {};
retry:
  inarg.in_size = in_size = iov_length(in_iovs);
  inarg.out_size = out_size = iov_length(out_iovs);
  out_size = out_size > 4096 ? out_size : 4096;
  ap.args.opcode = FUSE_IOCTL;
  ap.args.nodeid = 1;
  ap.args.in_numargs = 1;
  ap.args.in_args[0].size = sizeof(inarg);
  ap.args.in_args[0].value = &inarg;
  if (in_size) {
    ap.args.in_numargs++;
    ap.args.in_args[1].size = in_size;
    ap.args.in_pages = 1;
  }
  ap.args.out_numargs = 2;
  ap.args.out_args[1].size = out_size;
  ap.args.out_pages = 1;
  ap.args.out_argvar = 1;
  $0
  transferred = fuse_send_ioctl(fm, &ap.args, &outarg);
  if (transferred < 0)
    return transferred;
  if (outarg.flags & 4) {
    if (!(flags & 2))
      return -5;
    in_iovs = outarg.in_iovs;
    out_iovs = outarg.out_iovs;
    goto retry;
  }
  return outarg.result;
}
)";

std::vector<std::string> RetriedRows(std::string_view before,
                                     std::string_view others = "") {
  return CarrierRows(absl::StrCat(Completions(), Consumers(), others,
                                  absl::Substitute(kRetried, before)));
}

std::string RetriedRow(std::string_view in, std::string_view guard,
                       bool in_pages) {
  return Derived("fuse_do_ioctl#1", "fuse_send_ioctl", "39[FUSE_IOCTL]", in,
                 "16[sizeof(*outarg)];any[out_size]", guard,
                 PagedFlags(in_pages, true, true, false));
}

// A size that is a variable's is the field's that was given the variable at its
// last store (O11, O20), a condition on the variable is one on that field
// (O10), and a request sent again carries what the first one left (O21): so the
// third shape, whose one argument the kernel copies from the pages, is one of a
// request that is sent again.
TEST(CarriersTest, ARequestSentAgainWithOtherSizesIsFollowed) {
  constexpr std::string_view kIn = "32[sizeof(inarg)]";
  std::vector<std::string> rows = RetriedRows("");
  std::erase_if(rows, [](const std::string &row) {
    return absl::StrContains(row, "fuse_dev_do_write");
  });
  EXPECT_THAT(
      rows,
      UnorderedElementsAre(
          RetriedRow(kIn, "!(arg0.fuse_ioctl_in.in_size) && opaque", false),
          RetriedRow(
              absl::StrCat(kIn, ";bytes[len == arg0.fuse_ioctl_in.in_size]"),
              "opaque", true),
          RetriedRow(kIn, "!(arg0.fuse_ioctl_in.in_size) && opaque", true)));
}

// The size is not the field's when either was stored in between, and the
// condition is not one on the field when it was of another value.
TEST(CarriersTest, ASizeThatIsNoLongerTheFieldsIsRefused) {
  auto guards = [&](std::string_view before) {
    absl::btree_set<std::string> found;
    for (const std::string &row : RetriedRows(before)) {
      size_t at = row.find(" | guard=");
      if (absl::StrContains(row, "in=32[sizeof(inarg)] | ")) {
        found.insert(row.substr(at));
      }
      if (absl::StrContains(row, "in_args[1].size")) {
        found.insert("the size is refused");
      }
    }
    return found;
  };
  EXPECT_THAT(
      guards("in_size = 1;"),
      testing::Contains(" | guard=!(arg0.fuse_ioctl_in.in_size) && opaque"));
  EXPECT_THAT(guards("inarg.in_size = 1;"),
              testing::ElementsAre(" | guard=opaque", "the size is refused"));
  EXPECT_THAT(guards("inarg.in_size++;"),
              testing::Contains("the size is refused"));
  EXPECT_THAT(guards("inarg.fh = 1;"),
              testing::Not(testing::Contains("the size is refused")));
}

// What others may store in an object a request holds in another struct: by the
// request's pointer, or by what they reach from it (O21).
TEST(CarriersTest, AStoreByOthersInAStructIsWhatMayHaveChanged) {
  auto refused = [&](std::string_view others, std::string_view slot) {
    std::string start = Refused(
        "fuse_do_ioctl#1",
        absl::StrCat(slot,
                     ": a request had the object, and others may store in it"));
    return absl::c_any_of(RetriedRows("", others), [&](const std::string &row) {
      return absl::StartsWith(row, start);
    });
  };
  std::string holder = ContainerOf("r->args", "struct fuse_args_pages", "args");
  EXPECT_FALSE(refused("", "noreply"));
  EXPECT_TRUE(refused("void f(struct fuse_req *r) { r->args->noreply = 1; }",
                      "noreply"));
  EXPECT_FALSE(
      refused("void f(struct fuse_req *r) { r->args->end = 0; }", "noreply"));
  // A pointer to one of two parameters, or to one twice.
  auto of_two = [&](std::string_view second) {
    return refused(
        absl::StrCat("struct fuse_args_pages *other(void);"
                     "static void sets(struct fuse_args_pages *a,"
                     " struct fuse_args_pages *b, int n) {"
                     " struct fuse_args_pages *p = a; if (n) p = ",
                     second,
                     "; p->args.noreply = 1; }"
                     "void f(void) { struct fuse_args_pages own = {};"
                     " sets(&own, &own, 1); }"),
        "noreply");
  };
  EXPECT_FALSE(of_two("a + 1"));
  EXPECT_TRUE(of_two("*(struct fuse_args_pages **)0; p = other(); p = b"));
  EXPECT_TRUE(of_two("b"));
  EXPECT_TRUE(refused(absl::StrCat("void f(struct fuse_req *r) {"
                                   " struct fuse_args_pages *ap = ",
                                   holder, "; ap->args.noreply = 1; }"),
                      "noreply"));
  EXPECT_FALSE(refused(absl::StrCat("void f(struct fuse_req *r) {"
                                    " struct fuse_args_pages *ap = ",
                                    holder, "; ap->num_folios = 1; }"),
                       "noreply"));
  constexpr std::string_view kSets =
      "static void sets(struct fuse_args_pages *p) { p->args.noreply = 1; }";
  EXPECT_TRUE(refused(
      absl::StrCat(kSets, "void f(struct fuse_req *r) { sets(", holder, "); }"),
      "noreply"));
  EXPECT_FALSE(refused(absl::StrCat(kSets,
                                    "void f(void) {"
                                    " struct fuse_args_pages own = {};"
                                    " sets(&own); }"),
                       "noreply"));
  // A completion, which the transport calls with the request's object.
  EXPECT_TRUE(refused(
      absl::StrCat("static void end(struct fuse_args *args, int error) {"
                   " struct fuse_args_pages *ap = ",
                   ContainerOf("args", "typeof(*ap)", "args"),
                   "; ap->args.noreply = 1; }"
                   "void (*const kEnd)(struct fuse_args *, int) = end;"),
      "noreply"));
  // A struct that a function makes, and what follows it (dev.c's
  // fuse_retrieve), a pointer to another's memory, and one a function gives.
  auto by = [&](std::string_view given, std::string_view then) {
    return refused(
        absl::StrCat("void *kzalloc(size_t size, unsigned flags);"
                     "void take(void *p); struct fuse_args_pages *other(void);"
                     "void f(struct fuse_req *r, size_t size, void *p) {"
                     " struct fuse_args_pages *ap; ap = ",
                     given, "; ap->args.noreply = 1; ", then, " }"),
        "noreply");
  };
  EXPECT_FALSE(by("0", ""));
  EXPECT_FALSE(by("kzalloc(size, 0)", "take(ap + 1);"));
  EXPECT_FALSE(by("({ void *q = kzalloc(size, 0); q; })", ""));
  EXPECT_FALSE(by("(struct fuse_args_pages *)p", "take(1 + ap);"));
  EXPECT_TRUE(by("other()", ""));
  EXPECT_TRUE(by("(struct fuse_args_pages *)r->args", ""));
  // By a statement expression, a comma, a conditional or an assignment.
  std::string found = ContainerOf("r->args", "struct fuse_args_pages", "args");
  EXPECT_TRUE(by(absl::StrCat("({ size++; ", found, "; })"), ""));
  EXPECT_TRUE(by(absl::StrCat("(size++, ", found, ")"), ""));
  EXPECT_TRUE(by(absl::StrCat("size ? ", found, " : 0"), ""));
  EXPECT_TRUE(by("size ? other() : 0", ""));
  EXPECT_TRUE(by("kzalloc(size, 0)", "(++ap)->args.noreply = 1;"));
  EXPECT_TRUE(by(found, "(ap = other())->args.noreply = 1;"));
  EXPECT_TRUE(
      refused("struct fuse_args_pages *stray;"
              "void f(void) { stray->args.noreply = 1; }",
              "noreply"));
  // A pointer to such a struct that is kept is never the function's own.
  EXPECT_FALSE(
      refused("void f(struct fuse_args_pages **from) {"
              " struct fuse_args_pages *ap = *from;"
              " ap->args.noreply = 1; }",
              "noreply"));
}

// The funnel member that waits holds the object and the request at once, until
// it returns: a store, or the post-funnel stage, between the send and its
// sleep is of a request the row does not tell (O7).
TEST(CarriersTest, AWaitingMemberThatStoresOnceItSentIsRefused) {
  std::string code(kPrelude);
  std::vector<std::string> rows;
  SliceOptions options = KernelStages();
  auto add = [&](std::string_view function, std::string_view after,
                 bool derived) {
    std::string member = absl::StrCat(function, "_send");
    absl::SubstituteAndAppend(&code, R"(
long $0_send(struct fuse_mount *fm, struct fuse_args *args) {
  struct fuse_req req;
  fuse_args_to_req(&req, args);
  $1
  return args->opcode;
}
long $0(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_LOOKUP;
  return $0_send(fm, &args);
}
)",
                              function, after);
    std::string site = absl::StrCat(function, "#1");
    std::string op = "1[FUSE_LOOKUP]";
    rows.push_back(
        derived
            ? Derived(site, member, op, "-", "-", "-", kDefaultFlags, "none")
            : Refused(site,
                      "the funnel member that waits for the reply "
                      "may store in the object after it sent it",
                      op));
    options.synchronous.insert(std::move(member));
  };
  add("reads", "(void)args->noreply;", true);
  add("stores", "args->opcode = FUSE_GETATTR;", false);
  add("by_a_callee", "fuse_set_zero_arg0(args);", false);
  add("adjusts", "fuse_adjust_compat(fm->fc, args);", false);
  std::vector<SourceFile> files = {{.name = "fs/fuse/fixture.c", .code = code}};
  EXPECT_THAT(RowsOfSources(files, options),
              absl_testing::IsOkAndHolds(UnorderedElementsAreArray(rows)));
}

// An object whose first send does not wait is not known after it, whatever is
// stored since (O7); one in another struct is as any other after one that waits
// (O21).
TEST(CarriersTest, AnObjectIsUnknownAfterASendThatDoesNotWait) {
  std::string changed =
      ": a send hands the object to the request, which may change it";
  EXPECT_THAT(
      CarrierRows(R"(
int fuse_simple_background(struct fuse_mount *fm, struct fuse_args *args) {
  struct fuse_req req;
  fuse_args_to_req(&req, args);
  return 0;
}
long held(struct fuse_mount *fm) {
  struct fuse_args_pages ap = {};
  ap.args.opcode = FUSE_READ;
  fuse_simple_request(fm, &ap.args);
  ap.args.opcode = FUSE_READ;
  return fuse_simple_request(fm, &ap.args);
}
long not_waited_for(struct fuse_mount *fm) {
  struct fuse_args args = {};
  args.opcode = FUSE_READ;
  fuse_simple_background(fm, &args);
  args.opcode = FUSE_READ;
  return fuse_simple_request(fm, &args);
})"),
      UnorderedElementsAre(
          Derived("held#1", "fuse_simple_request", "15[FUSE_READ]", "-", "-"),
          Derived("held#2", "fuse_simple_request", "15[FUSE_READ]", "-", "-"),
          Refused("not_waited_for#1",
                  "the request outlives the call: no funnel member that waits "
                  "for the reply sends it",
                  "15[FUSE_READ]"),
          Refused("not_waited_for#2", absl::StrCat("opcode", changed))));
}

}  // namespace
}  // namespace dcfs
