// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the tests of the analysis (analysis.h) share: the C their fixtures
// stand on, and the rows they expect.
#ifndef TOOLS_FUSE_EXTRACT_ANALYSIS_FIXTURE_H_
#define TOOLS_FUSE_EXTRACT_ANALYSIS_FIXTURE_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/fuse_extract/analysis.h"

namespace dcfs {

// fs/fuse/args.h and the pieces of fuse_i.h, dev.c and req.c the rows depend
// on, with the names and shapes the kernel has (v7.3-rc7), without macros:
// a fixture's local is FUSE_ARGS's expansion, `struct fuse_args args = {}`.
inline constexpr char kPrelude[] = R"(
typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned char u8;
typedef unsigned long size_t;
typedef _Bool bool;
struct fuse_in_arg { unsigned size; const void *value; };
struct fuse_arg { unsigned size; void *value; };
struct fuse_args {
  u64 nodeid; u32 opcode; u32 uid; u32 gid; u32 pid;
  u8 in_numargs; u8 out_numargs; u8 ext_idx;
  bool force:1; bool noreply:1; bool nocreds:1; bool in_pages:1;
  bool out_pages:1; bool user_pages:1; bool out_argvar:1;
  bool page_zeroing:1; bool page_replace:1; bool may_block:1;
  bool is_ext:1; bool is_pinned:1; bool invalidate_vmap:1;
  bool abort_on_kill:1; bool zero_copy:1;
  struct fuse_in_arg in_args[4];
  struct fuse_arg out_args[2];
  void (*end)(struct fuse_args *args, int error);
  void *vmap_base;
};
struct fuse_conn {
  unsigned minor; unsigned setxattr_ext:1; int max_stack_depth;
};
struct fuse_mount { struct fuse_conn *fc; };
struct fuse_req { struct fuse_args *args; };
struct qstr {
  union { struct { u32 hash; u32 len; }; u64 hash_len; };
  const unsigned char *name;
};
struct dentry { struct qstr d_name; };
enum { FUSE_LOOKUP = 1, FUSE_GETATTR = 3, FUSE_SETATTR = 4, FUSE_UNLINK = 10,
       FUSE_OPEN = 14, FUSE_SETXATTR = 21, FUSE_OPENDIR = 27, FUSE_CREATE = 35,
       FUSE_IOCTL = 39, FUSE_COPY_FILE_RANGE = 47,
       FUSE_COPY_FILE_RANGE_64 = 48 };
enum { FUSE_COMPAT_SETXATTR_IN_SIZE = 8 };
struct fuse_zero_header {};
static inline void fuse_set_zero_arg0(struct fuse_args *args) {
  args->in_args[0].size = sizeof(struct fuse_zero_header);
  args->in_args[0].value = 0;
}
static void fuse_adjust_compat(struct fuse_conn *fc, struct fuse_args *args) {
  if (fc->minor < 9) {
    switch (args->opcode) {
      case FUSE_GETATTR:
      case FUSE_SETATTR: args->out_args[0].size = 56; break;
    }
  }
  if (fc->minor < 12) {
    switch (args->opcode) {
      case FUSE_CREATE: args->in_args[0].size = 16; break;
    }
  }
}
static void fuse_args_to_req(struct fuse_req *req, struct fuse_args *args) {
  req->args = args;
}
long __fuse_simple_request(struct fuse_mount *fm, struct fuse_args *args) {
  struct fuse_req req;
  fuse_adjust_compat(fm->fc, args);
  fuse_args_to_req(&req, args);
  return 0;
}
static inline long fuse_simple_request(struct fuse_mount *fm,
                                       struct fuse_args *args) {
  return __fuse_simple_request(fm, args);
}
void *memset(void *, int, unsigned long);
unsigned long strlen(const char *);
void unknown_fill(struct fuse_args *args);
struct fuse_getattr_in { u64 a; u64 b; };
struct fuse_attr_out { char b[104]; };
)";

inline constexpr char kDefaultFlags[] =
    "flags=in_pages:0,out_pages:0,out_argvar:0,is_ext:0,ext_idx:0,noreply:0,"
    "page_zeroing:0,page_replace:0";

// The derived row of `site`, `FUNC#N`, of the fixture's file.
std::string Derived(std::string_view site, std::string_view via,
                    std::string_view op, std::string_view in,
                    std::string_view out, std::string_view guard = "-",
                    std::string_view flags = kDefaultFlags,
                    std::string_view compat = "adjusted");

// A shape Derived would give, at a site another of whose shapes is refused:
// a site is derived whole or not at all, so the shape is a refusal that
// keeps its text.
std::string WhollyRefused(std::string_view site, std::string_view via,
                          std::string_view op, std::string_view in,
                          std::string_view out, std::string_view guard = "-",
                          std::string_view flags = kDefaultFlags);

std::string Refused(std::string_view site, std::string_view why,
                    std::string_view op = "");

// The kernel's one post-funnel stage (fs/fuse/dev.c), and the prelude's
// funnel member that waits for the reply (v6.12's __fuse_simple_request).
SliceOptions KernelStages();

// The rows of the files, each after the prelude. Ends the test when Clang
// cannot parse them.
std::vector<std::string> RowsOfFiles(std::vector<SourceFile> files);

// The rows of `code` after the prelude, which has no row of its own: it has
// no local struct fuse_args and sends nothing from a non-parameter.
std::vector<std::string> RowsOf(std::string_view code);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_ANALYSIS_FIXTURE_H_
