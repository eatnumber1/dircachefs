// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/heap_fixture.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/substitute.h"
#include "tools/fuse_extract/analysis_fixture.h"
#include "tools/fuse_extract/carriers_fixture.h"

namespace dcfs {
namespace {

// alloc_hooks of v6.18 and v7.3.
std::string AllocHooks(std::string_view allocation) {
  return absl::Substitute(
      "({ ({ typeof($0) _res; if (mem_alloc_profiling_enabled()) { "
      "struct alloc_tag *_old; _old = alloc_tag_save(0); _res = $0; "
      "alloc_tag_restore(0, _old); } else _res = $0; _res; }); })",
      allocation);
}

// What those call, and a funnel member that does not wait for the reply (dev.c,
// fuse_simple_background). $0 is container_of.
constexpr char kHeap[] = R"(
struct alloc_tag;
struct alloc_tag *alloc_tag_save(struct alloc_tag *tag);
void alloc_tag_restore(struct alloc_tag *tag, struct alloc_tag *old);
int mem_alloc_profiling_enabled(void);
void *kmalloc_noprof(size_t size, unsigned flags);
static inline void *kzalloc_noprof(size_t size, unsigned flags) {
  return kmalloc_noprof(size, flags | 0x100);
}
typedef struct {} kmalloc_token_t;
static inline void *_kzalloc_noprof(size_t size, unsigned flags,
                                    kmalloc_token_t token) {
  return kmalloc_noprof(size, flags | 0x100);
}
static inline size_t size_mul(size_t a, size_t b) { return a * b; }
void kfree(const void *p);
int fuse_simple_background(struct fuse_mount *fm, struct fuse_args *args,
                           unsigned flags) {
  struct fuse_req *req = kmalloc_noprof(sizeof(*req), flags);
  if (!req)
    return -12;
  fuse_args_to_req(req, args);
  return 0;
}
struct fuse_init_in { u32 major; u32 minor; u32 flags; };
struct fuse_init_out { u32 major; u32 minor; u32 flags; };
struct fuse_init_args {
  struct fuse_args args;
  struct fuse_init_in in;
  struct fuse_init_out out;
  struct fuse_mount *fm;
};
enum { FUSE_INIT = 26 };
static void process_init_limits(struct fuse_conn *fc,
                                struct fuse_init_out *arg) {
  if (arg->minor > 12)
    fc->minor = arg->minor;
}
static void process_init_reply(struct fuse_args *args, int error) {
  struct fuse_init_args *ia = $0;
  struct fuse_init_out *arg = &ia->out;
  process_init_limits(ia->fm->fc, arg);
  ia->fm->fc->minor = error ? 0 : arg->minor;
  kfree(ia);
}
)";

// file.c's fuse_io_alloc and fuse_direct_io (v7.3): a pointer given a new
// object each turn, and NULL between, by a helper that frees it when it cannot
// finish it; sent by a member that waits or one that does not. $0 is
// kzalloc_obj, $1 container_of.
constexpr char kDirectIo[] = R"(
static struct fuse_io_args *fuse_io_alloc(void *io, unsigned nfolios) {
  struct fuse_io_args *ia;
  ia = $0;
  if (ia) {
    ia->io = io;
    ia->ap.folios = fuse_folios_alloc(nfolios, 0xcc0, &ia->ap.descs);
    if (!ia->ap.folios) {
      kfree(ia);
      ia = 0;
    }
  }
  return ia;
}
static void fuse_io_free(struct fuse_io_args *ia) {
  kfree(ia->ap.folios);
  kfree(ia);
}
static void fuse_aio_complete_req(struct fuse_args *args, int err) {
  struct fuse_io_args *ia = $1;
  (void)ia->io;
  fuse_io_free(ia);
}
static long fuse_async_req_send(struct fuse_mount *fm, struct fuse_io_args *ia,
                                size_t num) {
  long err;
  ia->ap.args.end = fuse_aio_complete_req;
  err = fuse_simple_background(fm, &ia->ap.args, 0xcc0);
  if (err)
    fuse_aio_complete_req(&ia->ap.args, err);
  return num;
}
static long fuse_send_read(struct fuse_mount *fm, struct fuse_io_args *ia,
                           u64 pos, size_t count, int async) {
  fuse_read_args_fill(ia, pos, count, FUSE_READ);
  ia->read.in.read_flags |= 2;
  if (async)
    return fuse_async_req_send(fm, ia, count);
  return fuse_simple_request(fm, &ia->ap.args);
}
)";

}  // namespace

std::string Kzalloc(std::string_view size, std::string_view flags) {
  return absl::Substitute(
      "({ struct alloc_tag *_old = alloc_tag_save(0); "
      "typeof(kzalloc_noprof($0, $1)) _res = kzalloc_noprof($0, $1); "
      "alloc_tag_restore(0, _old); _res; })",
      size, flags);
}

std::string KzallocOf618(std::string_view size, std::string_view flags) {
  return AllocHooks(absl::Substitute("kzalloc_noprof($0, $1)", size, flags));
}

std::string KzallocObj(std::string_view object, std::string_view flags) {
  std::string allocation = AllocHooks(absl::Substitute(
      "_kzalloc_noprof(__obj_size, $0, ((kmalloc_token_t){}))", flags));
  return absl::Substitute(
      "({ const size_t __obj_size = size_mul(sizeof(typeof($0)), 1); "
      "(typeof($0) *)$1; })",
      object, allocation);
}

std::string Zeroed() { return Kzalloc("sizeof(*ia)", "0"); }

std::string HeapSource(std::string_view code) {
  return absl::StrCat(
      kCarriers,
      absl::Substitute(kHeap, ContainerOf("args", "typeof(*ia)", "args")),
      code);
}

std::vector<std::string> HeapRows(std::string_view code) {
  return RowsOf(HeapSource(code));
}

std::string DirectIo() {
  return absl::Substitute(kDirectIo, KzallocObj("*ia", "0xcc0"),
                          ContainerOf("args", "typeof(*ia)", "ap.args"));
}

}  // namespace dcfs
