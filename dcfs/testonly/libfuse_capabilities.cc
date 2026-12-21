// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/libfuse_capabilities.h"

#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/status.h"
#include "fuse_lowlevel.h"

namespace dcfs {
namespace {

// Requests `flag`, which dcfs cannot serve the mount without: running
// without one would enforce permissions, or clear setuid and setgid,
// differently from the backing filesystem. Every supported kernel offers
// all three (protocol 7.26, 7.12 and 7.33); a refusal, which the golden
// tests' session reports, was DirCacheFS::Init's when libfuse answered
// INIT.
absl::Status Require(struct fuse_conn_info &conn, uint64_t flag,
                     std::string_view name) {
  if (!fuse_set_feature_flag(&conn, flag)) {
    return FailedPreconditionErrorBuilder()
           << "The kernel does not offer " << name
           << ", which dcfs requires; refusing to mount";
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<bool> RequestCapabilities(struct fuse_conn_info &conn,
                                         uint32_t max_backing_stack_depth) {
  // fuse_set_feature_flag() only actually sets the flag (and returns true)
  // when the kernel's capable_ext says it supports it, so every one of
  // these is a no-op rather than a hard failure on an older kernel.
  fuse_set_feature_flag(&conn, FUSE_CAP_EXPORT_SUPPORT);
  fuse_set_feature_flag(&conn, FUSE_CAP_READDIRPLUS);
  // The kernel then picks READDIR or READDIRPLUS per listing
  // (fs/fuse/readdir.c:fuse_use_readdirplus, Linux v7.3-rc7). libfuse 3.18.2
  // turns it on by default only when its ops table fills readdir and
  // readdirplus (lib/fuse_lowlevel.c:_do_init's LL_SET_DEFAULT); dcfs asks
  // for it here, not through the ops it fills, which shrink to INIT and
  // DESTROY once dcfs dispatches the rest itself (F440, slice d). The INIT
  // goldens (fuse_wire_differential_test, with that table) pin the reply.
  fuse_set_feature_flag(&conn, FUSE_CAP_READDIRPLUS_AUTO);
  fuse_set_feature_flag(&conn, FUSE_CAP_CACHE_SYMLINKS);
  // fuse_set_feature_flag() only sets want_ext (and returns true) when the
  // kernel's capable_ext -- from the FUSE_INIT request -- has the flag: the
  // kernel offered passthrough, which is not yet a grant. It decides on
  // dcfs's reply, the declared stack depth included, and says so only in
  // the first backing registration (RegisterBackingFile).
  bool passthrough = fuse_set_feature_flag(&conn, FUSE_CAP_PASSTHROUGH);
  // Ioctls on directories (FS_IOC_GETFLAGS and friends: chattr/lsattr of a
  // directory); without it libfuse answers them ENOTTY itself.
  fuse_set_feature_flag(&conn, FUSE_CAP_IOCTL_DIR);
  // Unset, not left alone: libfuse's do_init() turns it on by default
  // whenever the kernel offers it. With it the kernel folds O_TRUNC into
  // the OPEN, which Open() would have to apply; without it the kernel
  // strips O_TRUNC and sends a SETATTR(size=0) after the open
  // (fs/fuse/file.c:fuse_file_open, fs/namei.c:handle_truncate, Linux
  // v7.3-rc7), which Setattr's write-through of FUSE_SET_ATTR_SIZE already
  // does right.
  fuse_unset_feature_flag(&conn, FUSE_CAP_ATOMIC_O_TRUNC);
  // Unset for the same reason (do_init() turns it on by default whenever
  // the kernel offers it: LL_SET_DEFAULT(1, FUSE_CAP_OVER_IO_URING)), and
  // this one is not optional: with FUSE_URING_ENABLE=1 in the environment
  // or -o io_uring (which --fuse_opt would pass through), libfuse would
  // then serve requests from one io_uring queue thread per CPU, calling
  // these handlers concurrently. dcfs is single-threaded by design: its
  // state (the open-file maps, open_for_write_, the SQLite connection, the
  // fill guards) has no locking (audit-races F4). libfuse checks this after
  // Init() returns, so unsetting it here is enough.
  fuse_unset_feature_flag(&conn, FUSE_CAP_OVER_IO_URING);
  // No spliced reads of /dev/fuse: SessionLoop's interruption-point drain
  // (dcfs/session_loop.h) queues a message it read ahead, and a spliced one
  // lives in libfuse's per-thread pipe, which the next read reuses.
  fuse_unset_feature_flag(&conn, FUSE_CAP_SPLICE_READ);
  conn.max_backing_stack_depth = max_backing_stack_depth;

  // POSIX ACLs: without it the kernel checks permissions
  // (default_permissions) against the mode bits alone, so a named ACL entry
  // would be ignored; with it the kernel fetches the ACLs by GETXATTR
  // (answered from the cache) and enforces them, leaving their sync with
  // the mode and their inheritance to the backing filesystem.
  RETURN_IF_ERROR(Require(conn, FUSE_CAP_POSIX_ACL, "FUSE_CAP_POSIX_ACL"));
  // DONT_MASK, for that inheritance: the umask must not be applied where
  // the parent has a default ACL, so the kernel sends the mode unmasked
  // with the caller's umask, and the backing syscall runs with it
  // (backing.cc's AsCaller), as a local create would.
  RETURN_IF_ERROR(Require(conn, FUSE_CAP_DONT_MASK, "FUSE_CAP_DONT_MASK"));
  // HANDLE_KILLPRIV_V2: dcfs removes setuid and setgid on a write, a
  // truncate and a chown by the backing filesystem's rule (docs/design.md,
  // "Caller credentials"). Without it the kernel re-derives the mode by its
  // pre-6.2 rule (fs/fuse/dir.c:fuse_setattr) and leaves SB_NOSEC off
  // (fs/fuse/inode.c:process_init_reply, Linux v7.3-rc7), so every
  // passthrough write first asks for security.capability
  // (docs/plan/notes/passthrough-write-cost-17.2c.md).
  RETURN_IF_ERROR(Require(conn, FUSE_CAP_HANDLE_KILLPRIV_V2,
                          "FUSE_CAP_HANDLE_KILLPRIV_V2"));
  return passthrough;
}

}  // namespace dcfs
