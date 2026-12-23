// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the tests of the analysis share for objects that are in a struct: the
// structs, and the functions that fill one (analysis_fixture.h has the rest).
#ifndef TOOLS_FUSE_EXTRACT_CARRIERS_FIXTURE_H_
#define TOOLS_FUSE_EXTRACT_CARRIERS_FIXTURE_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// The structs of fuse_i.h that hold a struct fuse_args (v7.3-rc7), and the
// functions of file.c that fill one.
inline constexpr char kCarriers[] = R"(
enum { FUSE_READLINK = 5, FUSE_READ = 15, FUSE_WRITE = 16, FUSE_READDIR = 28 };
enum { FUSE_COMPAT_WRITE_IN_SIZE = 24 };
struct folio;
struct fuse_folio_desc { unsigned length; unsigned offset; };
struct fuse_args_pages {
  struct fuse_args args;
  struct folio **folios;
  struct fuse_folio_desc *descs;
  unsigned num_folios;
};
struct fuse_read_in {
  u64 fh; u64 offset; u32 size; u32 read_flags; u64 lock_owner; u32 flags;
  u32 padding;
};
struct fuse_write_in {
  u64 fh; u64 offset; u32 size; u32 write_flags; u64 lock_owner; u32 flags;
  u32 padding;
};
struct fuse_write_out { u32 size; u32 padding; };
struct fuse_io_args {
  union {
    struct { struct fuse_read_in in; u64 attr_ver; } read;
    struct {
      struct fuse_write_in in; struct fuse_write_out out; bool folio_locked;
    } write;
  };
  struct fuse_args_pages ap;
  void *io;
  int counts[2];
};
void *kzalloc(size_t size, unsigned flags);
static inline struct folio **fuse_folios_alloc(unsigned nfolios, unsigned flags,
                                               struct fuse_folio_desc **desc) {
  struct folio **folios = kzalloc(nfolios * 16, flags);
  *desc = (void *)(folios + nfolios);
  return folios;
}
void fuse_read_args_fill(struct fuse_io_args *ia, u64 pos, size_t count,
                         int opcode) {
  struct fuse_args *args = &ia->ap.args;
  ia->read.in.fh = 1;
  ia->read.in.offset = pos;
  ia->read.in.size = count;
  ia->read.in.flags = 2;
  args->opcode = opcode;
  args->nodeid = 3;
  args->in_numargs = 1;
  args->in_args[0].size = sizeof(ia->read.in);
  args->in_args[0].value = &ia->read.in;
  args->out_argvar = 1;
  args->out_numargs = 1;
  args->out_args[0].size = count;
}
)";

inline constexpr std::string_view kReadIn = "40[sizeof(ia->read.in)]";
inline constexpr std::string_view kReadOut =
    "bytes[len == arg0.fuse_read_in.size]";

// The rows of `code` after the prelude and kCarriers.
std::vector<std::string> CarrierRows(std::string_view code);

// The rows of a function whose object, of the variable `object`, escapes.
std::vector<std::string> EscapedFrom(std::string_view function,
                                     std::string_view object,
                                     std::string_view why);

// The `flags=` field of a row with these set.
std::string PagedFlags(bool in, bool out, bool argvar, bool zeroing);

// `container_of(pointer, type, member)` as the kernel's macro expands
// (include/linux/container_of.h): the struct `type` whose `member` is at
// `pointer`.
std::string ContainerOf(std::string_view pointer, std::string_view type,
                        std::string_view member);

// One request of a local struct `ia`, with `between` before the send.
std::string HeldRequest(std::string_view function, std::string_view between);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_CARRIERS_FIXTURE_H_
