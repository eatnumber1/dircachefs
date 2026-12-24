// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The analysis (analysis.h) on objects whose pointer is kept in memory, by a
// field or a list, between the stores that make a request of one and its send
// (O23 of the design note): the kernel's patterns, and the near misses that
// must still refuse.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/substitute.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/analysis_fixture.h"
#include "tools/fuse_extract/carriers_fixture.h"
#include "tools/fuse_extract/heap_fixture.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kReadAheadFlags =
    "flags=in_pages:0,out_pages:1,out_argvar:1,is_ext:0,ext_idx:0,noreply:0,"
    "page_zeroing:1,page_replace:1";
constexpr std::string_view kReadOp = "15[FUSE_READ]";
constexpr std::string_view kWriteOp = "16[FUSE_WRITE]";

// file.c's fuse_handle_readahead and fuse_readahead (v7.3): iomap calls the
// first for each folio, and it keeps the object in a struct of the second's
// from one call to the next.
constexpr char kReadAhead[] = R"(
struct fuse_fill_read_data { struct fuse_io_args *ia; unsigned nr_bytes; };
void iomap_readahead(struct fuse_fill_read_data *data);
u64 fuse_get_attr_version(struct fuse_conn *fc) { return fc->minor; }
static bool fuse_folios_need_send(struct fuse_args_pages *ap, unsigned len) {
  return ap->num_folios >= 4 || len > 4096;
}
static void fuse_send_readpages(struct fuse_mount *fm, struct fuse_io_args *ia,
                                size_t count, int async) {
  struct fuse_args_pages *ap = &ia->ap;
  long err;
  ap->args.out_pages = 1;
  ap->args.page_zeroing = 1;
  ap->args.page_replace = 1;
  fuse_read_args_fill(ia, 0, count, FUSE_READ);
  ia->read.attr_ver = fuse_get_attr_version(fm->fc);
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
int fuse_handle_readahead(struct fuse_mount *fm, struct folio *folio,
                          struct fuse_fill_read_data *data, unsigned len) {
  struct fuse_io_args *ia = data->ia;
  struct fuse_args_pages *ap;
  if (ia && fuse_folios_need_send(&ia->ap, len)) {
    fuse_send_readpages(fm, ia, data->nr_bytes, 1);
    data->nr_bytes = 0;
    data->ia = 0;
    ia = 0;
  }
  if (!ia) {
    data->ia = fuse_io_alloc(0, 4);
    if (!data->ia)
      return -12;
    ia = data->ia;
  }
  ap = &ia->ap;
  ap->folios[ap->num_folios] = folio;
  ap->descs[ap->num_folios].length = len;
  data->nr_bytes += len;
  ap->num_folios++;
  return 0;
}
void fuse_readahead(struct fuse_mount *fm, int async) {
  struct fuse_fill_read_data data = {};
  iomap_readahead(&data);
  if (data.ia)
    fuse_send_readpages(fm, data.ia, data.nr_bytes, async);
}
)";

// What stands in the place of each piece of a fixture's code.
using Edits = std::vector<std::pair<std::string_view, std::string_view>>;

// The rows of `code` after `edits`, and `others` after it.
std::vector<std::string> RowsWith(std::string code, std::string_view others,
                                  const Edits &edits) {
  for (const auto &[from, to] : edits) {
    EXPECT_THAT(code, HasSubstr(from));
    code = absl::StrReplaceAll(code, {{from, to}});
  }
  return HeapRows(absl::StrCat(code, others));
}

// Those of `rows` that are of the site `site`, of the fixture's file.
std::vector<std::string> SiteOf(std::vector<std::string> rows,
                                std::string_view site) {
  std::erase_if(rows, [&](const std::string &row) {
    return !absl::StrContains(row, absl::StrCat("fixture.c:", site, " "));
  });
  return rows;
}

// The rows of a site that is refused whole, for `why` among others.
testing::Matcher<std::vector<std::string>> IsRefused(std::string_view why) {
  return AllOf(Each(HasSubstr(" not derived: ")),
               Contains(HasSubstr(std::string(why))));
}

std::vector<std::string> ReadAheadRows(const Edits &edits = {}) {
  return RowsWith(absl::StrCat(DirectIo(), kReadAhead), "", edits);
}

TEST(KeptTest, AnObjectAFieldKeepsIsFollowed) {
  auto row = [](std::string_view site, std::string_view compat) {
    return Derived(site, "fuse_send_readpages", kReadOp, kReadIn, kReadOut,
                   "opaque", kReadAheadFlags, compat);
  };
  EXPECT_THAT(ReadAheadRows(),
              UnorderedElementsAre(row("fuse_handle_readahead#1", "none"),
                                   row("fuse_handle_readahead#1", "adjusted"),
                                   row("fuse_readahead#1", "none"),
                                   row("fuse_readahead#1", "adjusted")));
}

// file.c's writeback (v7.3; v6.12's puts the object in a tree and on another's
// list too): the object is filled by the function that allocates it, but for
// the size of its data, kept in a struct, put on a list, and sent by whoever
// takes it off, which gives it that size, and sends it again when there was no
// memory for its request. $0 is container_of from an entry of the list, $1 from
// the object of a request, $2 an allocation.
constexpr char kWriteBack[] = R"(
struct list_head { struct list_head *next, *prev; };
struct fuse_inode { struct list_head queued_writes; long writectr; u64 size; };
struct fuse_writepage_args {
  struct fuse_io_args ia;
  struct list_head queue_entry;
  struct fuse_inode *inode;
};
struct fuse_fill_wb_data {
  struct fuse_writepage_args *wpa; unsigned nr_bytes;
};
void spin_lock(void *lock);
void spin_unlock(void *lock);
void wake_up(void *queue);
static inline void list_add_tail(struct list_head *entry,
                                 struct list_head *head) {
  struct list_head *prev = head->prev;
  head->prev = entry;
  entry->next = head;
  entry->prev = prev;
  prev->next = entry;
}
static inline void list_del_init(struct list_head *entry) {
  entry->next->prev = entry->prev;
  entry->prev->next = entry->next;
  entry->next = entry;
  entry->prev = entry;
}
static void fuse_write_args_fill(struct fuse_io_args *ia, struct fuse_mount *fm,
                                 u64 pos, size_t count) {
  struct fuse_args *args = &ia->ap.args;
  ia->write.in.fh = 1;
  ia->write.in.offset = pos;
  ia->write.in.size = count;
  args->opcode = FUSE_WRITE;
  args->nodeid = 3;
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
static void fuse_writepage_free(struct fuse_writepage_args *wpa) {
  struct fuse_args_pages *ap = &wpa->ia.ap;
  kfree(ap->folios);
  kfree(wpa);
}
static void fuse_writepage_finish(struct fuse_writepage_args *wpa) {
  struct fuse_args_pages *ap = &wpa->ia.ap;
  unsigned i;
  for (i = 0; i < ap->num_folios; i++)
    wake_up(ap->folios[i]);
}
static void fuse_send_writepage(struct fuse_mount *fm,
                                struct fuse_writepage_args *wpa, u64 size) {
  struct fuse_inode *fi = wpa->inode;
  struct fuse_args_pages *ap = &wpa->ia.ap;
  struct fuse_write_in *inarg = &wpa->ia.write.in;
  struct fuse_args *args = &ap->args;
  u64 data_size = 0;
  unsigned i;
  int err;
  for (i = 0; i < ap->num_folios; i++)
    data_size += ap->descs[i].length;
  fi->writectr++;
  if (inarg->offset + data_size <= size)
    inarg->size = data_size;
  else if (inarg->offset < size)
    inarg->size = size - inarg->offset;
  else
    goto out_free;
  args->in_args[1].size = inarg->size;
  args->force = 1;
  args->nocreds = 1;
  err = fuse_simple_background(fm, args, 0x20);
  if (err == -12) {
    spin_unlock(fi);
    err = fuse_simple_background(fm, args, 0xc40);
    spin_lock(fi);
  }
  if (err)
    goto out_free;
  return;
out_free:
  fi->writectr--;
  fuse_writepage_finish(wpa);
  spin_unlock(fi);
  fuse_writepage_free(wpa);
  spin_lock(fi);
}
void fuse_flush_writepages(struct fuse_mount *fm, struct fuse_inode *fi) {
  struct fuse_writepage_args *wpa;
  while (fi->writectr >= 0 && fi->queued_writes.next != &fi->queued_writes) {
    wpa = $0;
    list_del_init(&wpa->queue_entry);
    fuse_send_writepage(fm, wpa, fi->size);
  }
}
static void fuse_writepage_end(struct fuse_args *args, int error) {
  struct fuse_writepage_args *wpa = $1;
  struct fuse_inode *fi = wpa->inode;
  spin_lock(fi);
  fi->writectr--;
  fuse_writepage_finish(wpa);
  spin_unlock(fi);
  fuse_writepage_free(wpa);
}
static struct fuse_writepage_args *fuse_writepage_args_alloc(void) {
  struct fuse_writepage_args *wpa;
  struct fuse_args_pages *ap;
  wpa = $2;
  if (wpa) {
    ap = &wpa->ia.ap;
    ap->num_folios = 0;
    ap->folios = fuse_folios_alloc(1, 0xc40, &ap->descs);
    if (!ap->folios) {
      kfree(wpa);
      wpa = 0;
    }
  }
  return wpa;
}
static struct fuse_writepage_args *fuse_writepage_args_setup(
    struct fuse_mount *fm, struct fuse_inode *fi, u64 pos) {
  struct fuse_writepage_args *wpa;
  struct fuse_args_pages *ap;
  wpa = fuse_writepage_args_alloc();
  if (!wpa)
    return 0;
  fuse_write_args_fill(&wpa->ia, fm, pos, 0);
  wpa->ia.write.in.write_flags |= 1;
  wpa->inode = fi;
  ap = &wpa->ia.ap;
  ap->args.in_pages = 1;
  ap->args.end = fuse_writepage_end;
  return wpa;
}
static void fuse_writepages_send(struct fuse_mount *fm, struct fuse_inode *fi,
                                 struct fuse_fill_wb_data *data) {
  struct fuse_writepage_args *wpa = data->wpa;
  spin_lock(fi);
  list_add_tail(&wpa->queue_entry, &fi->queued_writes);
  fuse_flush_writepages(fm, fi);
  spin_unlock(fi);
}
long fuse_iomap_writeback_range(struct fuse_mount *fm, struct fuse_inode *fi,
                                struct fuse_fill_wb_data *data,
                                struct folio *folio, u64 pos, unsigned len) {
  struct fuse_writepage_args *wpa = data->wpa;
  struct fuse_args_pages *ap = &wpa->ia.ap;
  if (wpa && (ap->num_folios == 4 || data->nr_bytes > 4096)) {
    fuse_writepages_send(fm, fi, data);
    data->wpa = 0;
    data->nr_bytes = 0;
  }
  if (data->wpa == 0) {
    wpa = fuse_writepage_args_setup(fm, fi, pos);
    if (!wpa)
      return -12;
    ap = &wpa->ia.ap;
  }
  ap->folios[ap->num_folios] = folio;
  ap->descs[ap->num_folios].length = len;
  data->nr_bytes += len;
  ap->num_folios++;
  if (!data->wpa)
    data->wpa = wpa;
  return len;
}
)";

std::string WriteBackCode() {
  return absl::Substitute(
      kWriteBack,
      ContainerOf("fi->queued_writes.next", "struct fuse_writepage_args",
                  "queue_entry"),
      ContainerOf("args", "typeof(*wpa)", "ia.ap.args"),
      KzallocObj("*wpa", "0xc40"));
}

std::vector<std::string> WriteBackRows(std::string_view others = "",
                                       const Edits &edits = {}) {
  return RowsWith(WriteBackCode(), others, edits);
}

std::string WriteBackRow(std::string_view in, std::string_view guard) {
  return Derived("fuse_flush_writepages#1", "fuse_send_writepage", kWriteOp,
                 absl::StrCat(in, ";bytes[len == arg0.fuse_write_in.size]"),
                 "8[sizeof(ia->write.out)]", guard,
                 PagedFlags(true, false, false, false), "none");
}

TEST(KeptTest, AnObjectTakenOffAListIsTheOnePutOnIt) {
  EXPECT_THAT(
      WriteBackRows(),
      UnorderedElementsAre(WriteBackRow("24[FUSE_COMPAT_WRITE_IN_SIZE]",
                                        "fuse_conn.minor < 9 && opaque"),
                           WriteBackRow("40[sizeof(ia->write.in)]",
                                        "!(fuse_conn.minor < 9) && opaque")));
}

// v6.12's and v6.18's completions are given the mount before the object.
TEST(KeptTest, ACompletionIsGivenItsObjectWhereItsTypeSays) {
  std::string code = absl::StrReplaceAll(
      absl::StrCat(kPrelude, HeapSource(WriteBackCode())),
      {{"(struct fuse_args *args, int error)",
        "(struct fuse_mount *mount, struct fuse_args *args, int error)"}});
  std::vector<SourceFile> files = {
      {.name = "fs/fuse/fixture.c", .code = std::move(code)}};
  EXPECT_THAT(*RowsOfSources(files, KernelStages()),
              ::testing::UnorderedElementsAreArray(WriteBackRows()));
}

// file.c's writeback of v6.12: the object is in a tree too, and one that writes
// a page another one writes already waits on that one's list, for its
// completion to send. The struct that is in the tree is reached from the
// request's object.
TEST(KeptTest, AnObjectOnAnothersListIsSentByItsCompletion) {
  std::vector<std::string> rows = WriteBackRows(
      R"(
bool fuse_writepage_add(struct fuse_writepage_args *new_wpa) {
  struct fuse_writepage_args *tmp;
  struct fuse_writepage_args *old_wpa;
  struct fuse_args_pages *new_ap = &new_wpa->ia.ap;
  new_ap->num_folios = 1;
  old_wpa = fuse_find_writeback(new_wpa->inode);
  if (!old_wpa)
    return 1;
  for (tmp = old_wpa->next; tmp; tmp = tmp->next) {
    if (tmp->ia.write.in.offset == new_wpa->ia.write.in.offset)
      break;
  }
  if (!tmp) {
    new_wpa->next = old_wpa->next;
    old_wpa->next = new_wpa;
  }
  if (tmp)
    fuse_writepage_free(new_wpa);
  return 0;
}
long fuse_writepages_fill(struct fuse_mount *fm, struct fuse_inode *fi,
                          struct fuse_fill_wb_data *data) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  if (!wpa)
    return -12;
  if (fuse_writepage_add(wpa))
    data->wpa = wpa;
  return 0;
}
)",
      {{"  struct list_head queue_entry;\n",
        "  struct list_head queue_entry;\n  struct list_head tree;\n"
        "  struct fuse_writepage_args *next;\n"},
       {"static void fuse_write_args_fill(",
        "static struct fuse_writepage_args *fuse_find_writeback("
        "struct fuse_inode *fi) {\n"
        "  struct fuse_writepage_args *wpa = ({ (struct fuse_writepage_args *)"
        "((void *)(fi->queued_writes.prev) - "
        "__builtin_offsetof(struct fuse_writepage_args, tree)); });\n"
        "  return fi->writectr ? wpa : 0;\n}\n"
        "static void fuse_write_args_fill("},
       {"  struct fuse_inode *fi = wpa->inode;\n  spin_lock(fi);\n",
        "  struct fuse_inode *fi = wpa->inode;\n  spin_lock(fi);\n"
        "  list_del_init(&wpa->tree);\n"
        "  while (wpa->next) {\n"
        "    struct fuse_mount *fm = 0;\n"
        "    struct fuse_write_in *inarg = &wpa->ia.write.in;\n"
        "    struct fuse_writepage_args *next = wpa->next;\n"
        "    wpa->next = next->next;\n"
        "    next->next = 0;\n"
        "    list_add_tail(&next->tree, &fi->queued_writes);\n"
        "    fuse_send_writepage(fm, next, inarg->offset + inarg->size);\n"
        "  }\n"}});
  std::vector<std::string> expected;
  for (std::string_view site :
       {"fuse_flush_writepages#1", "fuse_writepage_end#1"}) {
    using InAndGuard = std::pair<std::string_view, std::string_view>;
    for (const auto &[in, guard] :
         {InAndGuard("24[FUSE_COMPAT_WRITE_IN_SIZE]",
                     "fuse_conn.minor < 9 && opaque"),
          InAndGuard("40[sizeof(ia->write.in)]",
                     "!(fuse_conn.minor < 9) && opaque")}) {
      expected.push_back(
          Derived(site, "fuse_send_writepage", kWriteOp,
                  absl::StrCat(in, ";bytes[len == arg0.fuse_write_in.size]"),
                  "8[sizeof(ia->write.out)]", guard,
                  PagedFlags(true, false, false, false), "none"));
    }
  }
  EXPECT_THAT(rows, ::testing::UnorderedElementsAreArray(expected));
}

// file.c's fuse_file_put and fuse_prepare_release (v7.3): the object is in a
// union with the reply of an OPEN, all zero when it is made, and filled by the
// last close; whoever drops the last reference sends it. That the close came
// first is the kernel's counting, so what is sent may be the object as it was
// made, or with that reply's bytes in it, too. $0 is container_of from the
// object of a request, $1 an allocation.
constexpr char kRelease[] = R"(
enum { FUSE_RELEASE = 18, FUSE_RELEASEDIR = 29 };
struct fuse_open_out { u64 fh; u32 open_flags; int backing_id; };
struct fuse_release_in {
  u64 fh; u32 flags; u32 release_flags; u64 lock_owner;
};
struct fuse_release_args {
  struct fuse_args args;
  struct fuse_release_in inarg;
  void *inode;
};
union fuse_file_args {
  struct fuse_open_out open_outarg;
  struct fuse_release_args release_args;
};
struct fuse_file {
  struct fuse_mount *fm; union fuse_file_args *args; u64 fh; u32 open_flags;
  int count; bool flock;
};
int refcount_dec_and_test(int *count);
void iput(void *inode);
void *igrab(void *inode);
void wake_up(void *queue);
static struct fuse_file *fuse_file_alloc(struct fuse_mount *fm, bool release) {
  struct fuse_file *ff;
  ff = kzalloc_noprof(sizeof(*ff), 0);
  if (!ff)
    return 0;
  ff->fm = fm;
  if (release) {
    ff->args = $1;
    if (!ff->args) {
      kfree(ff);
      return 0;
    }
  }
  return ff;
}
void fuse_file_free(struct fuse_file *ff) {
  kfree(ff->args);
  kfree(ff);
}
static void fuse_release_end(struct fuse_args *args, int error) {
  struct fuse_release_args *ra = $0;
  iput(ra->inode);
  kfree(ra);
}
static void fuse_file_put(struct fuse_file *ff, bool sync) {
  if (refcount_dec_and_test(&ff->count)) {
    struct fuse_release_args *ra = &ff->args->release_args;
    struct fuse_args *args = (ra ? &ra->args : ((void *)0));
    if (!args) {
    } else if (args->opcode == FUSE_RELEASE && ff->fm->fc->minor) {
      fuse_release_end(args, 0);
    } else if (sync) {
      fuse_simple_request(ff->fm, args);
      fuse_release_end(args, 0);
    } else {
      args->end = fuse_release_end;
      if (fuse_simple_background(ff->fm, args, 0xcc0))
        fuse_release_end(args, -107);
    }
    kfree(ff);
  }
}
struct fuse_file *fuse_file_open(struct fuse_mount *fm, bool open) {
  struct fuse_file *ff;
  ff = fuse_file_alloc(fm, open);
  if (!ff)
    return 0;
  if (open) {
    struct fuse_open_out *outargp = &ff->args->open_outarg;
    struct fuse_args args = {};
    args.opcode = FUSE_OPEN;
    args.out_numargs = 1;
    args.out_args[0].size = sizeof(*outargp);
    args.out_args[0].value = outargp;
    if (!fuse_simple_request(fm, &args)) {
      ff->fh = outargp->fh;
      ff->open_flags = outargp->open_flags;
    } else {
      kfree(ff->args);
      ff->args = 0;
    }
  }
  return ff;
}
static void fuse_prepare_release(struct fuse_file *ff, unsigned flags,
                                 int opcode, bool sync) {
  struct fuse_release_args *ra = &ff->args->release_args;
  wake_up(ff);
  if (!ra)
    return;
  memset(ff->args, 0, sizeof(*ff->args));
  ra->inarg.fh = ff->fh;
  ra->inarg.flags = flags;
  ra->args.in_numargs = 1;
  ra->args.in_args[0].size = sizeof(struct fuse_release_in);
  ra->args.in_args[0].value = &ra->inarg;
  ra->args.opcode = opcode;
  ra->args.nodeid = 4;
  ra->args.force = 1;
  ra->args.nocreds = 1;
  ra->inode = sync ? 0 : igrab(ff);
}
void fuse_file_release(struct fuse_file *ff, unsigned open_flags, bool isdir) {
  struct fuse_release_args *ra = &ff->args->release_args;
  int opcode = isdir ? FUSE_RELEASEDIR : FUSE_RELEASE;
  fuse_prepare_release(ff, open_flags, opcode, 0);
  if (ra && ff->flock) {
    ra->inarg.release_flags |= 1;
    ra->inarg.lock_owner = 7;
  }
  fuse_file_put(ff, 0);
}
void fuse_sync_release(struct fuse_file *ff, unsigned flags) {
  fuse_prepare_release(ff, flags, FUSE_RELEASE, 1);
  fuse_file_put(ff, 1);
}
)";

std::string ReleaseCode() {
  return absl::Substitute(kRelease, ContainerOf("args", "typeof(*ra)", "args"),
                          KzallocObj("*ff->args", "0xcc0"));
}

std::vector<std::string> ReleaseRows(const Edits &edits = {}) {
  return RowsWith(ReleaseCode(), "", edits);
}

TEST(KeptTest, AnObjectSentByWhoeverDropsItLastIsFollowed) {
  constexpr std::string_view kIn = "24[sizeof(struct fuse_release_in)]";
  std::vector<std::string> rows = ReleaseRows();
  auto row = [](std::string_view site, std::string_view via,
                std::string_view opcode, std::string_view in,
                std::string_view compat) {
    return absl::StrCat("k fs/fuse/fixture.c:", site, " derived | via=", via,
                        " | ", opcode, " | in=", in, " | out=- | ",
                        kDefaultFlags, " | compat=", compat, " | guard=opaque");
  };
  std::vector<std::string> expected = {
      Derived("fuse_file_open#1", "fuse_simple_request", "14[FUSE_OPEN]", "-",
              "16[sizeof(*outargp)]")};
  for (std::string_view opcode :
       {"op=18[FUSE_RELEASE]", "op=29[FUSE_RELEASEDIR]"}) {
    expected.push_back(
        row("fuse_file_put#1", "fuse_simple_request", opcode, kIn, "adjusted"));
    expected.push_back(
        row("fuse_file_put#2", "fuse_simple_background", opcode, kIn, "none"));
  }
  constexpr std::string_view kUnfilled = "opcode=0[never stored]";
  expected.push_back(row("fuse_file_put#1", "fuse_simple_request", kUnfilled,
                         "-", "adjusted"));
  expected.push_back(
      row("fuse_file_put#2", "fuse_simple_background", kUnfilled, "-", "none"));
  for (std::string_view site :
       {"fuse_file_put#1 derived | via=fuse_simple_request | $0adjusted",
        "fuse_file_put#2 derived | via=fuse_simple_background | $0none"}) {
    expected.push_back(absl::StrCat(
        "k fs/fuse/fixture.c:",
        absl::Substitute(site,
                         "opcode=any[fuse_open_out.open_flags] | in=any | "
                         "out=any | flags=any | compat="),
        " | guard=opaque"));
  }
  EXPECT_THAT(rows, ::testing::UnorderedElementsAreArray(expected));
}

// What any function does to a kept object is a shape of every other that takes
// one: by a pointer of its own, and by one that it runs a callee on.
TEST(KeptTest, WhatOneFunctionStoresInAKeptObjectAnotherSends) {
  constexpr std::string_view kTaken = R"(
void relabel(struct fuse_fill_wb_data *data) {
  struct fuse_writepage_args *wpa = data->wpa;
  wpa->ia.ap.args.noreply = 1;
}
)";
  constexpr std::string_view kGiven = R"(
static void mark(struct fuse_writepage_args *wpa) {
  wpa->ia.ap.args.noreply = 1;
}
void relabel(struct fuse_fill_wb_data *data) { mark(data->wpa); }
)";
  for (std::string_view others : {kTaken, kGiven}) {
    std::vector<std::string> rows =
        SiteOf(WriteBackRows(others), "fuse_flush_writepages#1");
    EXPECT_THAT(rows, Each(HasSubstr(" derived | ")));
    EXPECT_THAT(rows, Contains(HasSubstr("noreply:1")));
    EXPECT_THAT(rows, Contains(HasSubstr("noreply:0")));
  }
  // Whoever runs between the stores of a kept object and its send may be the
  // one.
  std::string relabels = R"(
u64 fuse_get_attr_version(struct fuse_conn *fc) {
  extern struct fuse_fill_read_data *stray;
  struct fuse_io_args *ia = stray->ia;
  ia->ap.args.noreply = 1;
  return fc->minor;
}
)";
  std::vector<std::string> rows =
      SiteOf(ReadAheadRows({{"u64 fuse_get_attr_version(struct fuse_conn *fc) "
                             "{ return fc->minor; }",
                             relabels}}),
             "fuse_readahead#1");
  EXPECT_THAT(rows, Contains(HasSubstr("noreply:1")));
}

// The rows of the send of write-back's objects when another function has
// `statement`, and a pointer to one, `stray->wpa`.
std::vector<std::string> FlushedBeside(std::string_view statement) {
  return SiteOf(
      WriteBackRows(absl::StrCat(
          "struct fuse_fill_wb_data *stray;"
          "void *take(void *p); struct fuse_writepage_args *other(void);"
          "void look(struct fuse_write_in *in);"
          "struct fuse_writepage_args one;"
          "void f(int n) { ",
          statement, " }")),
      "fuse_flush_writepages#1");
}

// What the analysis cannot follow by the pointer of a kept object may do
// anything to it: every send of one is refused.
TEST(KeptTest, AKeptObjectOthersMayStoreInUnseenIsRefused) {
  EXPECT_THAT(
      FlushedBeside("(void)(stray->wpa ? 1 : 0); if (stray->wpa == 0) n++;"
                    "n = stray->wpa->ia.ap.args.opcode;"
                    "n = stray->wpa->inode->writectr;"
                    "stray->wpa->ia.ap.num_folios++;"
                    "struct fuse_writepage_args *same = n ? stray->wpa : 0;"
                    "stray->wpa = same;"),
      Each(HasSubstr(" derived | ")));
  EXPECT_THAT(FlushedBeside("stray->wpa->ia.ap.args.opcode = 3;"),
              IsRefused("may store in it"));
  EXPECT_THAT(FlushedBeside("struct fuse_args_pages own = {};"
                            "stray->wpa->ia.ap = own;"),
              IsRefused("may store in it"));
  EXPECT_THAT(FlushedBeside("take(stray->wpa);"),
              IsRefused("uses its pointer"));
  for (std::string_view part : {"ia", "ia.ap", "ia.ap.args"}) {
    EXPECT_THAT(
        FlushedBeside(absl::StrCat("typeof(stray->wpa->", part,
                                   ") *a = &stray->wpa->", part, "; take(a);")),
        IsRefused("the object is kept, and"))
        << part;
  }
  EXPECT_THAT(FlushedBeside("take(stray->wpa + 1);"),
              IsRefused("uses its pointer"));
  EXPECT_THAT(
      FlushedBeside("struct fuse_writepage_args own = {}; *stray->wpa = own;"),
      IsRefused("uses its pointer"));
  EXPECT_THAT(FlushedBeside("take(&stray->wpa->ia);"),
              IsRefused("takes its address"));
  EXPECT_THAT(FlushedBeside("(&stray->wpa->ia)->io = 0;"),
              IsRefused("takes its address"));
  EXPECT_THAT(FlushedBeside("extern void (*hook)(void *); hook(stray->wpa);"),
              IsRefused("uses its pointer"));
  EXPECT_THAT(FlushedBeside("extern void (*hook)(struct fuse_writepage_args *);"
                            " hook(stray->wpa);"),
              IsRefused("uses its pointer"));
  EXPECT_THAT(FlushedBeside("(void)__extension__ stray->wpa->ia.ap;"),
              IsRefused("may store in it"));
  EXPECT_THAT(FlushedBeside("struct fuse_writepage_args *w = stray->wpa++;"),
              IsRefused("the object is kept, and"));
  EXPECT_THAT(
      FlushedBeside("struct fuse_writepage_args *w; take(w = stray->wpa);"),
      IsRefused("the object is kept, and"));
  EXPECT_THAT(FlushedBeside("extern struct fuse_writepage_args *last;"
                            "take(last = stray->wpa);"),
              IsRefused("the object is kept, and"));
  EXPECT_THAT(FlushedBeside(
                  "int print(const char *text, ...); print(\"\", stray->wpa);"),
              IsRefused("uses its pointer"));
  EXPECT_THAT(
      FlushedBeside("struct fuse_writepage_args *w = stray->wpa;"
                    "w->inode = 0; unsigned v[2] = { [0 ... 1] = n++ };"),
      IsRefused("the object is kept, and"));
}

// Nor is what may store in the field that counts a size, or an object from
// anywhere but memory that is all zero.
TEST(KeptTest, AKeptObjectFromElsewhereIsRefused) {
  // Who has the address of the field that counts the payload may store there.
  EXPECT_THAT(FlushedBeside("look(&stray->wpa->ia.write.in);"),
              IsRefused("which counts it, is not in the first argument"));
  EXPECT_THAT(
      FlushedBeside("struct fuse_writepage_args *w = stray->wpa;"
                    "struct fuse_write_in *in = &w->ia.write.in; look(in);"),
      IsRefused("which counts it, is not in the first argument"));
  EXPECT_THAT(FlushedBeside("struct fuse_writepage_args *w = stray->wpa;"
                            "look(&(&w->ia)->write.in);"),
              IsRefused("the object is kept, and"));
  // Objects from anywhere else: not zeroed, a static one, another's.
  EXPECT_THAT(
      FlushedBeside("stray->wpa = kmalloc_noprof(sizeof(*stray->wpa), 0);"),
      IsRefused("the object is kept, and"));
  EXPECT_THAT(FlushedBeside("stray->wpa = &one;"),
              IsRefused("the object is kept, and"));
  EXPECT_THAT(FlushedBeside("stray->wpa = other();"),
              IsRefused("the object is kept, and"));
}

// By a function given it, or a part of it, that does the same; or by another
// pointer of the function's.
TEST(KeptTest, AKeptObjectACalleeMayStoreInIsRefused) {
  auto flushed = [](std::string_view others) {
    return SiteOf(WriteBackRows(others), "fuse_flush_writepages#1");
  };
  constexpr std::string_view kStray = "struct fuse_fill_wb_data *stray;";
  auto by_callee = [&](std::string_view callee, std::string_view use) {
    return flushed(absl::StrCat(kStray, "void take(void *p);", callee,
                                "void f(void) { ", use, " }"));
  };
  EXPECT_THAT(by_callee("static void mark(struct fuse_args_pages *ap) {"
                        " ap->args.opcode = 3; }",
                        "mark(&stray->wpa->ia.ap);"),
              Contains(HasSubstr("op=3 ")));
  EXPECT_THAT(by_callee("static void leaks(struct fuse_writepage_args *w) {"
                        " take(w); }",
                        "leaks(stray->wpa);"),
              IsRefused("passes it to leaks"));
  EXPECT_THAT(by_callee("static struct fuse_writepage_args *make(void) {"
                        " struct fuse_writepage_args *w ="
                        " fuse_writepage_args_alloc(); take(w); return w; }",
                        "stray->wpa = make();"),
              IsRefused("the object is kept, and"));
  // Two pointers of a function to one object, maybe: what one stores the other
  // sends. Its local's request is neither's.
  std::vector<std::string> both = WriteBackRows(absl::StrCat(kStray, R"(
void both(struct fuse_mount *fm, struct fuse_fill_wb_data *data) {
  struct fuse_writepage_args *a = stray->wpa;
  struct fuse_writepage_args *b = data->wpa;
  struct fuse_args own = {};
  a->ia.ap.args.opcode = 3;
  fuse_send_writepage(fm, b, 4096);
  own.opcode = FUSE_LOOKUP;
  fuse_simple_request(fm, &own);
}
)"));
  EXPECT_THAT(
      SiteOf(both, "both#1"),
      IsRefused("another pointer of the function may be to the object: `b` "
                "to that of `a`, and stores in it or gives it to a function"));
  EXPECT_THAT(SiteOf(both, "both#2"), Contains(HasSubstr(" derived | ")));
}

// What makes a new object may be given an old one: in its arguments, which are
// no part of what is made.
TEST(KeptTest, WhatAMakerIsGivenIsLookedAt) {
  auto flushed = [](std::string_view made) {
    return SiteOf(WriteBackRows(absl::StrCat(
                      "struct fuse_fill_wb_data *stray;"
                      "static void finish(struct fuse_writepage_args *w) {"
                      " w->ia.ap.args.opcode = 3; }"
                      "void f(struct fuse_mount *fm, struct fuse_inode *fi) {"
                      " struct fuse_writepage_args *wpa = ",
                      made, "; if (wpa) kfree(wpa); }")),
                  "fuse_flush_writepages#1");
  };
  EXPECT_THAT(flushed("fuse_writepage_args_setup(fm, fi, 0)"),
              Each(HasSubstr(" derived | ")));
  EXPECT_THAT(flushed("fuse_writepage_args_setup("
                      "(stray->wpa->ia.ap.args.opcode = 3, fm), fi, 0)"),
              IsRefused("may store in it"));
  EXPECT_THAT(flushed("fuse_writepage_args_setup("
                      "(finish(stray->wpa), fm), fi, 0)"),
              Contains(HasSubstr("op=3 ")));
}

// An object may be found by a pointer to a part of it too: what is not followed
// by that is of the whole.
TEST(KeptTest, WhatIsDoneByAPointerToAPartIsDoneToTheWhole) {
  auto sent = [](std::string_view use) {
    return SiteOf(
        HeapRows(absl::StrCat(
            "struct whole { struct fuse_io_args ia; int n; };"
            "struct wholes { struct whole *w; } *wholes;"
            "struct parts { struct fuse_io_args *ia; } *parts;"
            "void take(void *p);"
            "void make_whole(void) { struct whole *w = ",
            Kzalloc("sizeof(*w)", "0"),
            "; w->ia.ap.args.opcode = FUSE_LOOKUP; wholes->w = w; }"
            "void make_part(void) { struct fuse_io_args *ia = ",
            Zeroed(),
            "; ia->ap.args.opcode = FUSE_LOOKUP; parts->ia = ia; }"
            "void share(void) { struct whole *w = wholes->w;"
            " parts->ia = &w->ia; }"
            "void send(struct fuse_mount *fm) { struct whole *w = wholes->w;"
            " fuse_simple_request(fm, &w->ia.ap.args); }"
            "static void sets(struct fuse_io_args *ia) {"
            " ia->ap.args.opcode = 3; }"
            "void f(void) { ",
            use, " }")),
        "send#1");
  };
  EXPECT_THAT(sent("parts->ia->io = 0;"), Each(HasSubstr(" derived | ")));
  // A local's address is no pointer to a kept one.
  EXPECT_THAT(sent("struct fuse_io_args own = {}; sets(&own);"),
              Not(Contains(HasSubstr("op=3 "))));
  EXPECT_THAT(sent("sets(parts->ia);"), Contains(HasSubstr("op=3 ")));
  for (std::string_view use :
       {"parts->ia->ap.args.opcode = 3;", "take(parts->ia);",
        "struct fuse_io_args *ia = parts->ia; take(ia);"}) {
    EXPECT_THAT(sent(use), Each(HasSubstr(" not derived: "))) << use;
  }
  EXPECT_THAT(sent("struct whole own = {}; own.ia.ap.args.opcode = 3;"
                   "parts->ia = &own.ia;"),
              Each(HasSubstr(" not derived: ")));
  // Followed, it is one of the shapes the whole may have.
  EXPECT_THAT(
      sent("struct fuse_io_args *ia = parts->ia; ia->ap.args.opcode = 3;"),
      Contains(HasSubstr("op=3 ")));
}

// Two pointers of a function to objects of structs neither of which is in the
// other are to two objects; one that is given to a function that sends is as
// much its user as one by which it stores.
TEST(KeptTest, PointersToObjectsOfOtherStructsAreToOthers) {
  auto sent = [](std::string_view use) {
    return SiteOf(
        HeapRows(absl::StrCat(
            "struct left { struct fuse_args args; int n; };"
            "struct right { struct fuse_args args; int n; };"
            "struct both { struct left *l; struct right *r; } *kept;"
            "void make(void) { struct left *l = ",
            Kzalloc("sizeof(*l)", "0"),
            "; struct right *r = ", Kzalloc("sizeof(*r)", "0"),
            "; l->args.opcode = FUSE_LOOKUP; r->args.opcode = FUSE_OPEN;"
            " kept->l = l; kept->r = r; }"
            "static void again(struct fuse_mount *fm, struct left *l) {"
            " fuse_simple_background(fm, &l->args, 0); }"
            "void f(struct fuse_mount *fm) { struct left *l = kept->l; ",
            use, " fuse_simple_request(fm, &l->args); }")),
        "f#1");
  };
  testing::Matcher<std::vector<std::string>> refused =
      IsRefused("another pointer of the function may be to the object");
  EXPECT_THAT(
      sent("struct right *r = kept->r; r->args.noreply = 1;"),
      AllOf(Each(HasSubstr(" derived | ")), Each(HasSubstr("noreply:0"))));
  EXPECT_THAT(sent("kept->r->args.noreply = 1;"),
              Contains(HasSubstr("op=1[FUSE_LOOKUP]")));
  EXPECT_THAT(sent("struct left *same = kept->l; again(fm, same);"), refused);
  EXPECT_THAT(sent("struct fuse_args *part = &kept->l->args;"
                   " part->noreply = 1;"),
              refused);
}

// A maker that is given an object of another struct changes that one.
TEST(KeptTest, WhatAMakerDoesToAnotherObjectIsSeen) {
  auto sent = [](std::string_view between) {
    return SiteOf(
        HeapRows(absl::StrCat(
            "struct left { struct fuse_args args; int n; };"
            "struct right { struct fuse_args args; int n; };"
            "struct both { struct left *l; struct right *r; } *kept;"
            "static struct left *made(struct right *r) { struct left *l = ",
            Kzalloc("sizeof(*l)", "0"), "; ", between, " return l; }",
            "void make(void) { struct right *r = ", Kzalloc("sizeof(*r)", "0"),
            "; r->args.opcode = FUSE_OPEN; kept->r = r; }"
            // The rows of this one are made before the maker's caller is read.
            "void send(struct fuse_mount *fm) { struct right *r = kept->r;"
            " fuse_simple_request(fm, &r->args); }"
            "void f(void) { struct left *l = made(kept->r); kept->l = l; }")),
        "send#1");
  };
  EXPECT_THAT(sent("r->n = 1;"), Each(HasSubstr("op=14[FUSE_OPEN]")));
  EXPECT_THAT(sent("r->args.opcode = FUSE_LOOKUP;"),
              Contains(HasSubstr("op=1[FUSE_LOOKUP]")));
}

// The union's other member lies over what its size covers, and only a memset of
// the whole, to zero, by the pointer the object was reached by, clears it.
TEST(KeptTest, AUnionsOtherMemberIsBytesOfTheObject) {
  auto put = [](std::string_view from, std::string_view to) {
    return SiteOf(ReleaseRows({{from, to}}), "fuse_file_put#1");
  };
  // No field of that member is the opcode's very bytes.
  EXPECT_THAT(
      put("struct fuse_open_out { u64 fh; u32 open_flags; int backing_id; };",
          "struct fuse_open_out { u64 fh; u64 open_flags; };"),
      IsRefused("another member of its union may hold other bytes"));
  constexpr std::string_view kClear = "memset(ff->args, 0, sizeof(*ff->args));";
  EXPECT_THAT(put(kClear, "memset(ff->args, 1, sizeof(*ff->args));"),
              IsRefused("uses its pointer"));
  EXPECT_THAT(put(kClear, "memset(ff->args, 0, 8);"),
              IsRefused("uses its pointer"));
  EXPECT_THAT(put(kClear, "ff->args = 0;"),
              Contains(HasSubstr("op=18[FUSE_RELEASE] | in=24")));
  // What else uses the union's pointer, or stores in another member of it.
  auto with = [](std::string_view member, std::string_view code) {
    return SiteOf(
        ReleaseRows(
            {{"  struct fuse_open_out open_outarg;\n",
              absl::StrCat("  struct fuse_open_out open_outarg;\n", member)},
             {"void fuse_sync_release(",
              absl::StrCat(code, "\nvoid fuse_sync_release(")}}),
        "fuse_file_put#1");
  };
  std::vector<std::string> rows = SiteOf(ReleaseRows(), "fuse_file_put#1");
  for (std::string_view code :
       {"void f(struct fuse_file *ff) {"
        " ff->fh = ff->args->open_outarg.fh; }",
        "static u64 of(union fuse_file_args *u) { return u->open_outarg.fh; }"
        "void f(struct fuse_file *ff) { ff->fh = of(ff->args); }",
        "void f(struct fuse_file *ff) {"
        " struct fuse_release_args *ra = &ff->args->release_args;"
        " if (ra) memset(ff->args, 0, sizeof(*ff->args)); }"}) {
    EXPECT_THAT(with("", code), ::testing::UnorderedElementsAreArray(rows))
        << code;
  }
  EXPECT_THAT(with("",
                   "void fill(union fuse_file_args *u);"
                   "void f(struct fuse_file *ff) { fill(ff->args); }"),
              IsRefused("uses its pointer"));
  EXPECT_THAT(with("  u64 raw[2];\n",
                   "void f(struct fuse_file *ff) { ff->args->raw[1] = 1; }"),
              IsRefused("another member of its union may hold other bytes"));
  EXPECT_THAT(with("  struct { u64 a; void *b; } pair;\n",
                   "void f(struct fuse_file *ff) { ff->args->pair.b = ff; }"),
              IsRefused("another member of its union may hold other bytes"));
  // Cleared after the post-funnel stage, whose stores are not followed.
  EXPECT_THAT(put(kClear, absl::StrCat("fuse_adjust_compat(ff->fm->fc, "
                                       "&ra->args); ",
                                       kClear)),
              IsRefused("post-funnel stage"));
  // A memset of anything else is none of the object's.
  EXPECT_THAT(
      put(kClear,
          absl::StrCat(
              "memset(ff->fm, 0, 8); ", "memset(&flags, 0, sizeof(flags)); ",
              "{ struct fuse_file *same = ff; ", "memset(same, 0, 0); } ",
              "(void)sizeof(memset(ff->args, 0, 8)); ", kClear)),
      Contains(HasSubstr("op=18[FUSE_RELEASE] | in=24")));
  // After a send: that request may have it still, and one that is finished
  // left the post-funnel stage's stores.
  EXPECT_THAT(put("fuse_simple_background(ff->fm, args, 0xcc0))\n",
                  "fuse_simple_background(ff->fm, args, 0xcc0))\n"
                  "        memset(ff->args, 0, sizeof(*ff->args));\n"
                  "      if (sync)\n"),
              Contains(HasSubstr(" derived | ")));
  EXPECT_THAT(put("      fuse_simple_request(ff->fm, args);\n",
                  "      fuse_simple_request(ff->fm, args);\n"
                  "      memset(ff->args, 0, sizeof(*ff->args));\n"
                  "      fuse_simple_request(ff->fm, args);\n"),
              Contains(HasSubstr(" derived | ")));
}

// What only looks at a kept object, copies its pointer as what it is, or stores
// beside it, leaves every row of one as it was; code that only looks like more
// does too.
TEST(KeptTest, WhatStoresNothingInAKeptObjectChangesNothing) {
  constexpr std::string_view kHelpers = R"(
struct fuse_fill_wb_data *stray;
struct fuse_writepage_args *cached;
struct fuse_fill_wb_data none = { 0 };
struct small { int a; };
union neither { int n; struct small s; };
struct holds { union neither *u; };
struct range { void (*end)(struct fuse_args *, int); };
static void leaves(struct fuse_args *args, int error) { (void)error; }
static void ends(struct fuse_args *args) { args->end = leaves; }
static void note(struct fuse_writepage_args *w) { w->inode = 0; }
static unsigned count(struct fuse_args_pages *ap) { return ap->num_folios; }
static void requeue(struct fuse_args *args) {
  struct fuse_writepage_args *wpa = $0;
  stray->wpa = wpa;
}
)";
  std::string helpers = absl::Substitute(
      kHelpers, ContainerOf("args", "typeof(*wpa)", "ia.ap.args"));
  std::vector<std::string> rows =
      SiteOf(WriteBackRows(), "fuse_flush_writepages#1");
  for (std::string_view code : {
           "void f(void) { (void)stray->wpa; }",
           "void f(void) { stray->wpa; }",
           "void f(void) { ({ stray->wpa; 1; }); }",
           "void f(void) { struct fuse_fill_wb_data d = { stray->wpa }; }",
           "void f(void) { stray->wpa = cached; }",
           "struct fuse_writepage_args *f(void) { return stray->wpa; }",
           "void f(void) { struct fuse_writepage_args *w ="
           " (struct fuse_writepage_args *)stray->wpa; (void)w; }",
           "void f(void) { cached ="
           " (struct fuse_writepage_args *)stray->wpa; }",
           "void f(int n) { if (&stray->wpa->ia) n++; }",
           "void f(void) { struct fuse_args_pages *part;"
           " part = &stray->wpa->ia.ap; part->num_folios = 1; }",
           "void f(int n) { n = count(&stray->wpa->ia.ap); }",
           "void f(int n) { n = stray->wpa->ia.write.in.fh; }",
           "void f(void) { kfree(stray->wpa); }",
           "void f(void) { note(stray->wpa); }",
           // By a followed pointer, all of whose uses are such (IsIdle).
           "void f(void) { struct fuse_writepage_args *w = stray->wpa;"
           " w->inode = 0; w = 0; }",
           "void f(void) { struct fuse_writepage_args *w = stray->wpa;"
           " note(w); w->inode = 0; }",
           "void f(_Bool b) { b = stray->wpa; }",
           "typedef struct { struct fuse_args args; int n; } bare;"
           "struct { bare *b; } *bares;"
           "void f(void) { bare *b = kzalloc_noprof(sizeof(*b), 0);"
           " bares->b = b; }",
           // No kept object at all.
           "void f(struct holds *h, union neither *u) { h->u = u; u->n = 1; }",
           "void f(struct range *r) { r->end = leaves; }",
           "void f(void) { requeue(0); }",
       }) {
    EXPECT_THAT(SiteOf(WriteBackRows(absl::StrCat(helpers, code)),
                       "fuse_flush_writepages#1"),
                ::testing::UnorderedElementsAreArray(rows))
        << code;
  }
}

// A field of struct fuse_args that no rule names may be any of the object's
// (Initialise): so are the other member's bytes that lie over it.
TEST(KeptTest, AUnionsBytesOverAFieldNobodyKnowsAreAnyFields) {
  std::string code = absl::StrCat(kPrelude, HeapSource(ReleaseCode()));
  auto sent = [&](std::string_view fields) {
    std::vector<SourceFile> files = {
        {.name = "fs/fuse/fixture.c",
         .code = absl::StrReplaceAll(
             code, {{"u64 nodeid; u32 opcode; u32 uid;", fields}})}};
    return SiteOf(*RowsOfSources(files, KernelStages()), "fuse_file_put#1");
  };
  EXPECT_THAT(sent("u64 nodeid; u32 opcode; u32 uid;"),
              Contains(HasSubstr(" derived | ")));
  EXPECT_THAT(sent("u64 nodeid; u32 opcode; u32 fresh; u32 uid;"),
              IsRefused("another member of its union may hold other bytes"));
}

// The rows of the site `site` in `others`, code after the writeback's.
std::vector<std::string> SentIn(std::string_view others,
                                std::string_view site) {
  return SiteOf(
      WriteBackRows(absl::StrCat("struct fuse_fill_wb_data *stray;", others)),
      site);
}

// A function that is given a followed object, and only sends it, changes
// nothing of one; its variables are not its caller's.
TEST(KeptTest, AFunctionThatOnlySendsLeavesTheObjectAsItWas) {
  EXPECT_THAT(SentIn(R"(
static void again(struct fuse_mount *fm, struct fuse_writepage_args *w) {
  int err;
  err = fuse_simple_background(fm, &w->ia.ap.args, 0);
}
void f(struct fuse_mount *fm) {
  struct fuse_writepage_args *w = stray->wpa;
  again(fm, w);
}
)",
                     "fuse_flush_writepages#1"),
              Each(HasSubstr(" derived | ")));
}

// A pointer that may be given an object from memory or the function's own has
// the shapes of either.
TEST(KeptTest, APointerGivenOneOfTwoObjectsMayBeToEither) {
  auto sent = [](std::string_view given) {
    return SentIn(absl::StrCat(R"(
static struct fuse_writepage_args *made(void) {
  struct fuse_writepage_args *w = fuse_writepage_args_alloc();
  if (w)
    w->ia.ap.args.opcode = FUSE_OPEN;
  return w;
}
void either(struct fuse_mount *fm, int n) {
  struct fuse_writepage_args *own = made();
  )",
                               given, R"(
  fuse_simple_request(fm, &w->ia.ap.args);
}
)"),
                  "either#1");
  };
  for (std::string_view given :
       {"struct fuse_writepage_args *w = stray->wpa; if (n) w = own;",
        "struct fuse_writepage_args *w = own; if (n) w = stray->wpa;"}) {
    EXPECT_THAT(sent(given), Contains(HasSubstr("op=14[FUSE_OPEN]"))) << given;
  }
}

// What a function stores in its object by another pointer to it, one it reads
// from memory included, is not in the plan of the one it sends by.
TEST(KeptTest, AnotherNameOfTheObjectSentIsRefused) {
  auto sent_after = [](std::string_view code) {
    return SentIn(absl::StrCat(R"(
static void crop(struct fuse_writepage_args *w) { w->ia.write.in.size = 0; }
static void label(struct fuse_writepage_args *w) {
  w->ia.ap.args.opcode = 3;
}
void f(struct fuse_mount *fm, struct fuse_inode *fi, unsigned n) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  struct fuse_write_in *inarg;
  struct fuse_args *args;
  if (!wpa)
    return;
  stray->wpa = wpa;
  inarg = &wpa->ia.write.in;
  args = &wpa->ia.ap.args;
  inarg->size = n;
  args->in_args[1].size = inarg->size;
  )",
                               code, R"(
  fuse_simple_background(fm, args, 0);
}
)"),
                  "f#1");
  };
  testing::Matcher<std::vector<std::string>> refused =
      IsRefused("another pointer of the function may be to the object");
  // It only looks, or stores what counts nothing.
  EXPECT_THAT(sent_after("if (stray->wpa == wpa) n = stray->wpa->inode->size;"
                         "stray->wpa->inode = fi;"),
              Each(HasSubstr(" derived | ")));
  EXPECT_THAT(sent_after("stray->wpa->ia.ap.args.opcode = 3;"), refused);
  EXPECT_THAT(sent_after("extern void look(struct fuse_write_in *in);"
                         "look(&stray->wpa->ia.write.in);"),
              IsRefused("which counts it"));
  // The field that counts the payload, and one of its struct's address.
  EXPECT_THAT(sent_after("stray->wpa->ia.write.in.size = 0;"), refused);
  EXPECT_THAT(sent_after("struct fuse_writepage_args *same = stray->wpa;"
                         "same->ia.write.in.size = 0;"),
              refused);
  EXPECT_THAT(sent_after("struct fuse_writepage_args *same = stray->wpa;"
                         "crop(same);"),
              refused);
  EXPECT_THAT(sent_after("label(stray->wpa);"),
              IsRefused("may be to the object: `label(stray->wpa)` "
                        "to that of `wpa`, and"));
  EXPECT_THAT(sent_after("struct fuse_args_pages *part = &stray->wpa->ia.ap;"
                         "part->args.opcode = 3;"),
              refused);
}

// A function that is given the object, or gives it back, is as much its user as
// the one that sends it, though it does nothing by that pointer itself.
TEST(KeptTest, AnotherNameWhereTheObjectIsOnlyPassedOnIsRefused) {
  auto sent_by = [](std::string_view helpers, std::string_view between) {
    return SentIn(absl::StrCat(helpers, R"(
void f(struct fuse_mount *fm, struct fuse_inode *fi,
       struct fuse_fill_wb_data *data) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  if (!wpa)
    return;
  data->wpa = wpa;
  )",
                               between, R"(
  fuse_simple_background(fm, &wpa->ia.ap.args, 0);
}
)"),
                  "f#1");
  };
  testing::Matcher<std::vector<std::string>> refused =
      IsRefused("another pointer of the function may be to the object");
  EXPECT_THAT(sent_by(R"(
static void mark(struct fuse_writepage_args *wpa,
                 struct fuse_fill_wb_data *data) {
  if (wpa->inode)
    data->wpa->ia.ap.args.opcode = 3;
}
)",
                      "mark(wpa, data);"),
              refused);
  EXPECT_THAT(sent_by(R"(
static void mark(struct fuse_args_pages *ap, struct fuse_fill_wb_data *data) {
  struct fuse_writepage_args *same = data->wpa;
  if (ap->num_folios)
    same->ia.ap.args.opcode = 3;
}
)",
                      "mark(&wpa->ia.ap, data);"),
              refused);
  // file.c's fuse_writepage_need_send and fuse_pages_realloc (v6.12): what they
  // store by the other name is in no struct that is sent.
  EXPECT_THAT(sent_by(R"(
static bool grow(struct fuse_fill_wb_data *data) {
  struct fuse_args_pages *ap = &data->wpa->ia.ap;
  ap->num_folios = 2;
  return ap->folios != 0;
}
static bool need_send(struct fuse_args_pages *ap,
                      struct fuse_fill_wb_data *data) {
  data->wpa->ia.ap.num_folios = 1;
  return ap->num_folios == data->nr_bytes && !grow(data);
}
)",
                      "if (need_send(&wpa->ia.ap, data)) return;"),
              Contains(HasSubstr("op=16[FUSE_WRITE]")));
  // A function that makes the object, and its caller.
  EXPECT_THAT(SentIn(R"(
static struct fuse_writepage_args *make(struct fuse_mount *fm,
                                        struct fuse_inode *fi) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  if (!wpa)
    return 0;
  stray->wpa = wpa;
  stray->wpa->ia.ap.args.opcode = 3;
  return wpa;
}
void f(struct fuse_mount *fm, struct fuse_inode *fi) {
  struct fuse_writepage_args *wpa = make(fm, fi);
  if (!wpa)
    return;
  fuse_simple_background(fm, &wpa->ia.ap.args, 0);
}
)",
                     "f#1"),
              Each(HasSubstr(" not derived: ")));
}

// A pointer may lie over the field that counts a size, in a union: a store of
// it by another name is one of that field.
TEST(KeptTest, APointerOverTheCountingFieldCounts) {
  std::vector<std::string> rows = WriteBackRows(
      R"(
void f(struct fuse_mount *fm, struct fuse_inode *fi,
       struct fuse_fill_wb_data *data, unsigned n) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  if (!wpa)
    return;
  data->wpa = wpa;
  wpa->own.size = n;
  wpa->ia.ap.args.in_args[0].size = sizeof(wpa->own);
  wpa->ia.ap.args.in_args[0].value = &wpa->own;
  wpa->ia.ap.args.in_args[1].size = wpa->own.size;
  data->wpa->cookie = 0;
  fuse_simple_background(fm, &wpa->ia.ap.args, 0);
}
)",
      {{"  struct list_head queue_entry;\n",
        "  struct list_head queue_entry;\n"
        "  union { struct fuse_write_in own; void *cookie; };\n"}});
  EXPECT_THAT(
      SiteOf(rows, "f#1"),
      IsRefused("another pointer of the function may be to the object"));
}

// A value a parameter gives a kept object is what each call gives it; where a
// function may be called with any, or by a name that is another's, any.
TEST(KeptTest, AParameterInAKeptObjectIsWhatEachCallGives) {
  constexpr std::string_view kStart = R"(
struct fuse_fill_wb_data *stray;
$0void start(int op) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_alloc();
  if (!wpa)
    return;
  wpa->ia.ap.args.opcode = op;
  stray->wpa = wpa;
}
void first(void) { start(FUSE_READ); }
void sends(struct fuse_mount *fm) {
  struct fuse_writepage_args *wpa = stray->wpa;
  fuse_simple_request(fm, &wpa->ia.ap.args);
}
)";
  auto sent = [&](std::string_view linkage, std::string_view others) {
    return SiteOf(
        WriteBackRows(absl::StrCat(absl::Substitute(kStart, linkage), others)),
        "sends#1");
  };
  EXPECT_THAT(sent("", ""),
              AllOf(Contains(HasSubstr("op=15[FUSE_READ]")),
                    Not(Contains(HasSubstr("a value of its own")))));
  EXPECT_THAT(sent("", "void (*hook)(int) = start;"),
              IsRefused("a value of its own"));
  EXPECT_THAT(sent("", "void again(int op) __attribute__((alias(\"start\")));"),
              IsRefused("a value of its own"));
  // A function of another unit with that name is another.
  std::vector<std::string> rows =
      RowsOfFiles({{.name = "fs/fuse/fixture.c",
                    .code = HeapSource(absl::StrCat(
                        WriteBackCode(), absl::Substitute(kStart, "static ")))},
                   {.name = "fs/fuse/other.c",
                    .code = "static void start(int op) { (void)op; }"
                            "void other(void) { start(9); }"}});
  EXPECT_THAT(SiteOf(rows, "sends#1"),
              AllOf(Contains(HasSubstr("op=15[FUSE_READ]")),
                    Not(Contains(HasSubstr("op=9")))));
}

// A completion is run with the objects of the requests that name it: what it
// stores in one, and gives others its pointer, is what they find.
TEST(KeptTest, WhatACompletionKeepsOthersFind) {
  // The rows of `second`, which takes off a list what the completion `requeue`,
  // of the request of `first`, may have put there.
  auto taken_after = [](std::string_view requeue) {
    return SentIn(
        absl::StrCat("struct list_head again;", requeue, R"(
void first(struct fuse_mount *fm) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_alloc();
  if (!wpa)
    return;
  wpa->ia.ap.args.opcode = FUSE_READ;
  wpa->ia.ap.args.end = requeue;
  fuse_simple_background(fm, &wpa->ia.ap.args, 0);
}
void second(struct fuse_mount *fm) {
  struct fuse_writepage_args *wpa = )",
                     ContainerOf("again.next", "struct fuse_writepage_args",
                                 "queue_entry"),
                     R"(;
  wpa->ia.ap.args.end = fuse_writepage_end;
  fuse_simple_background(fm, &wpa->ia.ap.args, 0);
}
)"),
        "second#1");
  };
  std::string wpa =
      absl::StrCat("struct fuse_writepage_args *wpa = ",
                   ContainerOf("args", "typeof(*wpa)", "ia.ap.args"), ";");
  auto taken = [&](std::string_view stores) {
    return taken_after(
        absl::StrCat("static void requeue(struct fuse_args *args, int error) {",
                     wpa, stores, "}"));
  };
  constexpr std::string_view kPutBack =
      "list_add_tail(&wpa->queue_entry, &again);";
  EXPECT_THAT(
      taken(absl::StrCat("wpa->ia.ap.args.noreply = 1;", kPutBack)),
      Contains(AllOf(HasSubstr("op=15[FUSE_READ]"), HasSubstr("noreply:1"))));
  // By a function that it gives the object to, and has no such pointer itself.
  EXPECT_THAT(
      taken_after(absl::StrCat(
          "static void put_back(struct fuse_args *args) {", wpa, kPutBack,
          "} static void requeue(struct fuse_args *args, int error) {"
          " put_back(args); }")),
      Contains(HasSubstr("op=15[FUSE_READ]")));
  // Of none, or of one that says no completion the analysis knows.
  EXPECT_THAT(
      taken_after(absl::StrCat(
          "static void requeue(struct fuse_args *args, int error) {", wpa,
          kPutBack, "}",
          "static void other(struct fuse_args *args, int error) {", wpa,
          "wpa->ia.ap.args.noreply = 1; }",
          "void unsent(struct fuse_args *args) { args->end = other; }")),
      Each(Not(HasSubstr("noreply:1"))));
  EXPECT_THAT(
      taken_after(absl::StrCat(
          "static void requeue(struct fuse_args *args, int error) {", wpa,
          kPutBack, "}",
          "void (*table[2])(struct fuse_args *, int);"
          "void any(struct fuse_mount *fm) {"
          " struct fuse_writepage_args *wpa = fuse_writepage_args_alloc();"
          " if (!wpa) return;"
          " wpa->ia.ap.args.opcode = FUSE_OPEN;"
          " wpa->ia.ap.args.end = table[0];"
          " fuse_simple_background(fm, &wpa->ia.ap.args, 0); }")),
      Contains(HasSubstr("op=14[FUSE_OPEN]")));
  // A request with none gives its object to none.
  EXPECT_THAT(
      taken_after(absl::StrCat(
          "static void requeue(struct fuse_args *args, int error) {", wpa,
          kPutBack, "}",
          "void plain(struct fuse_mount *fm) {"
          " struct fuse_writepage_args *wpa = fuse_writepage_args_alloc();"
          " if (!wpa) return;"
          " wpa->ia.ap.args.opcode = FUSE_OPEN; wpa->ia.ap.args.end = 0;"
          " fuse_simple_background(fm, &wpa->ia.ap.args, 0); }")),
      Not(Contains(HasSubstr("op=14[FUSE_OPEN]"))));
  // By another symbol it may be called with any object.
  EXPECT_THAT(
      taken_after(absl::StrCat(
          "void requeue(struct fuse_args *args, int error) {", wpa, kPutBack,
          "} void again_by(struct fuse_args *args, int error)"
          " __attribute__((alias(\"requeue\")));")),
      IsRefused("the object is kept, and"));
  // One that sends the object again.
  EXPECT_THAT(taken("fuse_simple_background(0, args, 0);"),
              Each(HasSubstr(" derived | ")));
  // One that does what is not followed may have done anything.
  EXPECT_THAT(taken(absl::StrCat("void take(void *p); take(wpa);", kPutBack)),
              IsRefused("the object is kept, and"));
  // As may what calls it by a pointer, or another it calls.
  constexpr std::string_view kStores =
      "static void put_back(struct fuse_writepage_args *wpa) {"
      " stray->wpa = wpa; }";
  EXPECT_THAT(SentIn("static void put_back(struct fuse_writepage_args *wpa) {"
                     " wpa->inode = 0; }"
                     "void (*hook)(struct fuse_writepage_args *) = put_back;",
                     "fuse_flush_writepages#1"),
              IsRefused("the object is kept, and"));
  EXPECT_THAT(SentIn("static void put_back(struct fuse_writepage_args *wpa) {"
                     " wpa->ia.ap.args.opcode = 3; }"
                     "void (*hook)(struct fuse_writepage_args *) = put_back;",
                     "fuse_flush_writepages#1"),
              IsRefused("the object is kept, and"));
  EXPECT_THAT(SentIn(absl::StrCat(kStores, R"(
void (*hook)(struct fuse_writepage_args *wpa) = put_back;
)"),
                     "fuse_flush_writepages#1"),
              IsRefused("the object is kept, and"));
  EXPECT_THAT(
      SentIn(absl::StrCat("static void put_back(struct fuse_args *args) {", wpa,
                          "stray->wpa = wpa; }"
                          "static void passes(struct fuse_args *args) {"
                          " put_back(args); }"
                          "void (*hook)(struct fuse_args *args) = passes;"),
             "fuse_flush_writepages#1"),
      IsRefused("the object is kept, and"));
}

// An object that a request has, and that was never kept, is none of those that
// are found in memory: who takes it from the request may keep any.
TEST(KeptTest, AnObjectFoundFromItsRequestIsRefused) {
  auto flushed = [](std::string_view inner, std::string_view helper) {
    return SentIn(
        absl::StrCat(helper, "void f(struct fuse_req *req) {", inner, "}"),
        "fuse_flush_writepages#1");
  };
  std::string wpa =
      absl::StrCat("struct fuse_writepage_args *wpa = ",
                   ContainerOf("req->args", "typeof(*wpa)", "ia.ap.args"), ";");
  EXPECT_THAT(flushed(absl::StrCat(wpa, "stray->wpa = wpa;"), ""),
              IsRefused("found from a request"));
  std::string helper =
      absl::StrCat("static void put_back(struct fuse_args *args) {",
                   "struct fuse_writepage_args *wpa = ",
                   ContainerOf("args", "typeof(*wpa)", "ia.ap.args"),
                   "; stray->wpa = wpa; }");
  EXPECT_THAT(flushed("put_back(req->args);", helper),
              IsRefused("found from a request"));
  EXPECT_THAT(
      flushed("struct fuse_args *args = req->args; put_back(args);", helper),
      IsRefused("found from a request"));
}

// Between two sends of a kept object others may have it, once the first has
// come back: it was not sent, or it is gone.
TEST(KeptTest, OthersMayStoreInAnObjectWhoseSendFailed) {
  auto twice = [](std::string_view test, std::string_view between) {
    return SentIn(absl::StrCat(R"(
void (*hook)(void);
void look(int *p);
void mark(void) {
  struct fuse_writepage_args *wpa = stray->wpa;
  wpa->ia.ap.args.noreply = 1;
}
static void note(struct fuse_writepage_args *wpa) { wpa->inode = 0; }
static void indirect(void) { hook(); }
void twice(struct fuse_mount *fm, struct fuse_inode *fi, int n) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  int err;
  if (!wpa)
    return;
  stray->wpa = wpa;
  err = fuse_simple_background(fm, &wpa->ia.ap.args, 0);
  )",
                               test, " { ", between, R"(
    err = fuse_simple_background(fm, &wpa->ia.ap.args, 1);
  }
}
)"),
                  "twice#2");
  };
  constexpr std::string_view kNoMemory = "if (err == -12)";
  for (std::string_view between : {"mark();", "hook();"}) {
    EXPECT_THAT(twice(kNoMemory, between), Contains(HasSubstr("noreply:1")))
        << between;
  }
  // The member returns a constant where it has sent nothing, and another where
  // it has.
  for (std::string_view test : {"if (err == -12)", "if (err)"}) {
    EXPECT_THAT(twice(test, ""), AllOf(Each(HasSubstr(" derived | ")),
                                       Each(HasSubstr("noreply:0"))))
        << test;
  }
  // A function that is given the object, or runs others, in between.
  EXPECT_THAT(twice(kNoMemory, "note(wpa);"), Each(HasSubstr(" derived | ")));
  EXPECT_THAT(twice(kNoMemory, "indirect();"),
              Contains(HasSubstr("noreply:1")));
  // What the send returned does not say that no request has the object.
  for (std::string_view test :
       {"if (!err)", "if (err != -12)", "err = -12; if (err == -12)",
        "err = fm->fc->minor; if (err == -12)", "err = n; if (err == -12)",
        "int same = err; if (same == -12)", "look(&err); if (err == -12)",
        "if (err == -12L)", "switch (err) case -12:"}) {
    EXPECT_THAT(twice(test, ""),
                IsRefused("a send hands the object to the request"))
        << test;
  }
}

// One of two objects that reach a point may be kept, and the other not: a call
// in between may change the first alone.
TEST(KeptTest, OthersMayStoreInAnObjectThatIsKeptOnAPath) {
  EXPECT_THAT(SentIn(R"(
void mark(void) {
  struct fuse_writepage_args *wpa = stray->wpa;
  wpa->ia.ap.args.noreply = 1;
}
void either(struct fuse_mount *fm, struct fuse_inode *fi, int n) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  if (!wpa)
    return;
  if (n)
    stray->wpa = wpa;
  mark();
  fuse_simple_request(fm, &wpa->ia.ap.args);
}
)",
                     "either#1"),
              AllOf(Contains(HasSubstr("noreply:1")),
                    Contains(HasSubstr("noreply:0"))));
}

// A function between that returns what the member did says as much.
TEST(KeptTest, WhatAFunctionReturnsOfASendIsWhatTheSendGave) {
  auto again = [](std::string_view returned) {
    return SentIn(absl::StrCat(R"(
static int once(struct fuse_mount *fm, struct fuse_writepage_args *wpa, int n) {
  int err;
  err = fuse_simple_background(fm, &wpa->ia.ap.args, 0);
  return )",
                               returned, R"(;
}
void twice(struct fuse_mount *fm, struct fuse_inode *fi, int n) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  int err;
  if (!wpa)
    return;
  err = once(fm, wpa, n);
  if (err == -12)
    err = fuse_simple_background(fm, &wpa->ia.ap.args, 1);
}
)"),
                  "twice#2");
  };
  EXPECT_THAT(again("err"), Each(HasSubstr(" derived | ")));
  EXPECT_THAT(again("n"), IsRefused("a send hands the object to the request"));
}

// An object a member waited for is its function's again, and others' too.
TEST(KeptTest, OthersMayStoreInAnObjectOnceItsRequestIsFinished) {
  EXPECT_THAT(SentIn(R"(
void mark(void) {
  struct fuse_writepage_args *wpa = stray->wpa;
  wpa->ia.ap.args.noreply = 1;
}
void waited(struct fuse_mount *fm, struct fuse_inode *fi) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  if (!wpa)
    return;
  stray->wpa = wpa;
  fuse_simple_request(fm, &wpa->ia.ap.args);
  mark();
  fuse_simple_request(fm, &wpa->ia.ap.args);
}
)",
                     "waited#2"),
              Contains(HasSubstr("noreply:1")));
}

// While a request has an object that others may take from memory, they may
// store in it, unless its completion frees it: who did would race with that.
TEST(KeptTest, AKeptObjectItsCompletionLeavesIsNotSentInTheBackground) {
  auto sent = [](std::string_view kept, std::string_view after = "") {
    return SentIn(absl::StrCat(R"(
void take(void *p);
static void leaves(struct fuse_args *args, int error) { (void)error; }
static void leaks(struct fuse_args *args, int error) { take(args); }
void f(struct fuse_mount *fm, struct fuse_inode *fi) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  if (!wpa)
    return;
  )",
                               kept, R"(
  fuse_simple_background(fm, &wpa->ia.ap.args, 0);
  )",
                               after, "}"),
                  "f#1");
  };
  EXPECT_THAT(sent("wpa->ia.ap.args.end = leaves;"),
              Each(HasSubstr(" derived | ")));
  EXPECT_THAT(sent("wpa->ia.ap.args.end = leaves; stray->wpa = wpa;"),
              IsRefused("its completion does not free it"));
  EXPECT_THAT(sent("wpa->ia.ap.args.end = 0; stray->wpa = wpa;"),
              IsRefused("its completion does not free it"));
  // One that is not followed is not known to free any.
  EXPECT_THAT(sent("wpa->ia.ap.args.end = leaks; stray->wpa = wpa;"),
              Each(HasSubstr(" not derived: ")));
  // Kept by what is no store alone.
  EXPECT_THAT(sent("struct fuse_writepage_args *same;"
                   "same = stray->wpa = wpa;"),
              Each(HasSubstr(" not derived: ")));
  // Kept in a variable that is given another: what is done by that is done to
  // any object kept.
  EXPECT_THAT(sent("struct fuse_writepage_args *same = wpa; same = 0;"),
              Each(HasSubstr(" derived | ")));
  EXPECT_THAT(sent("struct fuse_writepage_args *same = wpa;"
                   "struct fuse_writepage_args **at = &same; (void)at;"),
              Each(HasSubstr(" not derived: ")));
  EXPECT_THAT(sent("struct fuse_writepage_args *same = wpa;"
                   "same->ia.ap.args.opcode = 3; same = 0;"),
              Each(HasSubstr(" not derived: ")));
  EXPECT_THAT(sent("stray->wpa = (0, wpa);"),
              Each(HasSubstr(" not derived: ")));
  // Kept only once a request has it.
  EXPECT_THAT(sent("", "stray->wpa = wpa;"), Each(HasSubstr(" not derived: ")));
  // Another once the request has it, by a pointer that is not the function's.
  constexpr std::string_view kKept = "stray->wpa = wpa;";
  EXPECT_THAT(sent(kKept), Each(HasSubstr(" derived | ")));
  EXPECT_THAT(sent(kKept, "wpa->ia.ap.args.end = leaves;"),
              Each(HasSubstr(" not derived: ")));
  // One that a member waits for is the function's own again.
  EXPECT_THAT(SentIn(R"(
void f(struct fuse_mount *fm, struct fuse_inode *fi) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  if (!wpa)
    return;
  wpa->ia.ap.args.end = 0;
  stray->wpa = wpa;
  fuse_simple_request(fm, &wpa->ia.ap.args);
}
)",
                     "g#1"),
              Each(HasSubstr(" derived | ")));
}

// An object of a kept struct that is in another struct, in an array or no
// function's own is reached by pointers the analysis does not know as one's.
TEST(KeptTest, AKeptStructInWhatIsNotRecognisedIsRefused) {
  auto flushed = [](std::string_view others) {
    return SentIn(others, "fuse_flush_writepages#1");
  };
  constexpr std::string_view kHolder =
      "struct holder { int n; struct fuse_writepage_args w; };"
      "struct slots { struct fuse_writepage_args w[2]; };";
  EXPECT_THAT(flushed(kHolder), Each(HasSubstr(" derived | ")));
  for (std::string_view uses :
       {"void f(struct holder *h) { h->w.ia.ap.args.opcode = 3; }",
        "void f(struct holder *h, struct fuse_inode *fi) {"
        " list_add_tail(&h->w.queue_entry, &fi->queued_writes); }",
        "void f(struct slots *s, struct fuse_inode *fi) {"
        " list_add_tail(&s->w[1].queue_entry, &fi->queued_writes); }",
        "struct fuse_writepage_args one;"
        "void f(struct fuse_inode *fi) {"
        " list_add_tail(&one.queue_entry, &fi->queued_writes); }",
        "struct fuse_writepage_args many[2];"
        "void f(struct fuse_inode *fi) {"
        " list_add_tail(&many[1].queue_entry, &fi->queued_writes); }",
        // A function's own, which has no pointer to it.
        "void f(struct fuse_inode *fi) {"
        " struct fuse_writepage_args one = {}; one.ia.ap.args.opcode = 3;"
        " list_add_tail(&one.queue_entry, &fi->queued_writes); }",
        "struct fuse_writepage_args one;"
        "struct fuse_fill_wb_data data = { &one };",
        "union two { struct fuse_writepage_args w; int n; };"
        "void f(struct fuse_inode *fi) { union two own = {};"
        " own.w.ia.ap.args.opcode = 3;"
        " list_add_tail(&own.w.queue_entry, &fi->queued_writes); }",
        "void f(struct fuse_inode *fi) { list_add_tail("
        "&((struct fuse_writepage_args){}).queue_entry, &fi->queued_writes);"
        " }",
        // Another member of a union than the one its pointer is taken for.
        "union two { struct fuse_writepage_args w;"
        " struct { int n; struct fuse_writepage_args w; } other; };"
        "void f(union two *u) { stray->wpa = &u->other.w; }"}) {
    EXPECT_THAT(flushed(absl::StrCat(kHolder, uses)),
                IsRefused("the object is kept, and"))
        << uses;
  }
}

// The value of an element of a kept object is an address beside it, and who
// loads it may store there what counts a size.
TEST(KeptTest, AValueLoadedFromAKeptObjectIsAPointerBesideIt) {
  for (std::string_view code :
       {"$0stray->wpa->ia.ap.args.in_args[0].value$1",
        "struct fuse_writepage_args *w = stray->wpa;"
        " $0w->ia.ap.args.in_args[0].value$1",
        "struct fuse_args *a = &stray->wpa->ia.ap.args;"
        " $0a->in_args[0].value$1",
        "struct fuse_in_arg e = stray->wpa->ia.ap.args.in_args[0];"
        " $0e.value$1",
        "struct fuse_args_pages copy = stray->wpa->ia.ap;"
        " $0copy.args.in_args[0].value$1",
        "struct fuse_writepage_args copy = *stray->wpa;"
        " $0copy.ia.ap.args.in_args[0].value$1",
        "$0value_of(&stray->wpa->ia.ap.args)$1"}) {
    std::string store =
        absl::Substitute(code, "((struct fuse_write_in *)", ")->size = 0;");
    EXPECT_THAT(
        SentIn(absl::StrCat("static const void *value_of(struct fuse_args *a) {"
                            " return a->in_args[0].value; }"
                            "void f(void) { ",
                            store, " }"),
               "fuse_flush_writepages#1"),
        Each(HasSubstr(" not derived: ")))
        << store;
  }
}

// A size read back from the field that counts it is that field's until a store
// may change the field, and only when the field holds it whole.
TEST(KeptTest, ASizeReadBesideTheObjectIsItsFieldsUntilAStore) {
  auto sent = [](std::string_view size, std::string_view then) {
    return SentIn(absl::StrCat(R"(
void f(struct fuse_mount *fm, struct fuse_inode *fi, unsigned n) {
  struct fuse_writepage_args *wpa = fuse_writepage_args_setup(fm, fi, 0);
  struct fuse_writepage_args *other = fuse_writepage_args_setup(fm, fi, 0);
  if (!wpa)
    return;
  wpa->ia.write.in.size = n;
  wpa->ia.ap.args.in_args[1].size = )",
                               size, ";", then, R"(
  fuse_simple_background(fm, &wpa->ia.ap.args, 0);
}
)"),
                  "f#1");
  };
  constexpr std::string_view kSize = "wpa->ia.write.in.size";
  EXPECT_THAT(sent(kSize, "wpa->ia.ap.args.in_args[0].value = wpa;"),
              Each(HasSubstr(" not derived: ")));
  EXPECT_THAT(sent(kSize, "wpa->ia.write.in.offset = 1;"),
              AllOf(Each(HasSubstr(" derived | ")),
                    Each(HasSubstr("len == arg0.fuse_write_in.size"))));
  for (std::string_view store :
       {"wpa->ia.write.in.size = 0;", "wpa->ia.write.in.size++;",
        "wpa->ia.write.in = (struct fuse_write_in){};"}) {
    EXPECT_THAT(sent(kSize, store), IsRefused("which counts it")) << store;
  }
  // The object's own field, and another object's.
  EXPECT_THAT(sent("wpa->ia.ap.args.opcode", ""),
              Each(HasSubstr(" not derived: ")));
  EXPECT_THAT(sent("other->ia.write.in.size", ""),
              Each(HasSubstr(" not derived: ")));
  // 64 bits in a size of 32, and a signed field.
  EXPECT_THAT(sent("wpa->ia.write.in.offset", ""),
              Each(HasSubstr(" not derived: ")));
  EXPECT_THAT(sent("wpa->inode->writectr", ""),
              Each(HasSubstr(" not derived: ")));
}

}  // namespace
}  // namespace dcfs
