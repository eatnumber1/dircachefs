// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FUSE_REQUEST_H_
#define DCFS_FUSE_REQUEST_H_

#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 18)

#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/backing.h"
#include "dcfs/credentials.h"
#include "dcfs/proc_status.h"
#include "dcfs/status.h"
#include "fuse_lowlevel.h"

namespace dcfs {

// A directory entry to hand to FuseRequest::ReplyDirs.
struct FuseDirEntry {
  std::string name;
  struct stat stbuf;
  off_t off;
};

// A directory entry (with a full fuse_entry_param, as used by readdirplus)
// to hand to FuseRequest::ReplyDirsPlus.
struct FuseDirEntryPlus {
  std::string name;
  fuse_entry_param entry;
  off_t off;
};

// Fills `buf` (`bufsize` bytes) with as many `entries`, in order, as fit,
// stopping before the first entry that would not fit -- matching
// fuse_add_direntry()'s convention of returning the space an entry would
// need without writing it if that space exceeds what remains. Returns the
// number of bytes written to `buf`.
//
// `req` is passed through to fuse_add_direntry() unused (libfuse ignores it
// there) and may be null, which is what makes this function testable
// without a live request.
size_t AppendDirEntries(fuse_req_t req, char *buf, size_t bufsize,
                        std::span<const FuseDirEntry> entries);

// As AppendDirEntries, but for readdirplus via fuse_add_direntry_plus().
size_t AppendDirEntriesPlus(fuse_req_t req, char *buf, size_t bufsize,
                            std::span<const FuseDirEntryPlus> entries);

// A FuseRequest is a wrapper around fuse_req_t that RAII owns replying to the
// request: exactly one Reply* method must be called before it is destroyed,
// and each Reply* method consumes the request -- after any Reply* call the
// object is spent and calling another Reply* method is a bug (caught by
// RET_CHECK).
class FuseRequest {
 public:
  // Transfers responsibility to this FuseRequest for replying.
  explicit FuseRequest(fuse_req_t req);
  ~FuseRequest();

  // Neither copied nor moved: each lives in the libfuse callback that
  // serves its request (fuse_ops.cc), which is what makes "replied by the
  // time it is destroyed" checkable.
  FuseRequest(FuseRequest &&) = delete;
  FuseRequest(const FuseRequest &) = delete;
  FuseRequest &operator=(FuseRequest &&) = delete;
  FuseRequest &operator=(const FuseRequest &) = delete;

  // The caller's filesystem identity: the uid/gid the kernel sent with the
  // request (fuse_req_ctx), and the calling thread's supplementary groups
  // (ProcDir::ReadCredentials through `proc`, the daemon's /proc, from
  // <tid>/task/<tid>/status -- the kernel does not send them). If they cannot
  // be read (the caller already exited) or the request names no thread (a
  // caller in a pid namespace the daemon cannot see, for which the kernel sends
  // pid 0), the result has NO supplementary groups: never more than the caller
  // has, at worst a spurious EACCES for access granted only through one of
  // them; likewise for its capabilities (Credentials::capabilities). Does not
  // consume the request; must be called before a Reply*.
  absl::StatusOr<Credentials> Caller(const ProcDir &proc) const;

  // Caller, with root's capabilities read from /proc too, as any other
  // caller's are (Caller asks for none of root's: its calls keep the
  // daemon's), for FilesystemIoctlFd, whose one check is the
  // caller's capability. Where /proc cannot vouch, none. Does not consume
  // the request; must be called before a Reply*.
  absl::StatusOr<Credentials> CallerWithItsCapabilities(
      const ProcDir &proc) const;

  // Whether the caller holds CAP_FSETID, as far as /proc can vouch for it:
  // its status file shows the capability for the request's uid, and its
  // user namespace is dcfs's (ProcDir::SharesMyUserNamespace through `proc`,
  // which needs ptrace access to the caller). Anything else, unreadable
  // included (logged), is false: the safe side for what it decides, a write's
  // removal of setuid and setgid (DirCacheFS::Setattr), and whether a chown
  // or an access ACL's set runs with CAP_FSETID
  // (Credentials::cap_fsetid_wrt_inode). Does not consume
  // the request; must be called before a Reply*.
  absl::StatusOr<bool> CallerHasCapFsetid(const ProcDir &proc) const;

  // Whether the caller holds CAP_FSETID in a user namespace of its own, not
  // dcfs's, that maps an inode's owner `file_uid` and group `file_gid`: what
  // the kernel's capable_wrt_inode_uidgid counts beyond CallerHasCapFsetid's
  // init-namespace capability, as `proc` shows it. False for a caller in dcfs's
  // namespace, one outside its pid namespace, or an unreadable /proc (logged,
  // the safe side). Does not consume the request; must be called before a
  // Reply*.
  absl::StatusOr<bool> CallerHasNamespacedCapFsetidOver(const ProcDir &proc,
                                                        uid_t file_uid,
                                                        gid_t file_gid) const;

  // F1442: `out.size()` bytes at `address` in the memory of the requesting
  // thread, with syscalls::process_vm_readv (which reads only what the
  // thread may), for an ioctl whose argument FUSE sends as a pointer alone.
  // The thread waits for the reply (fs/fuse/dev.c:request_wait_answer, Linux
  // v7.3-rc7), so its memory is the call's. OUT_OF_RANGE where it does not
  // hold all of `out` there (EFAULT, a short count); else the read's error
  // (ESRCH, EPERM, ENOSYS). The request must name a thread (not pid 0).
  // Does not consume the request; must be called before a Reply*.
  absl::Status ReadCallerMemory(uint64_t address, std::span<char> out) const;

  // Fills in a fuse_entry_param from `attr` and replies with it.
  absl::Status ReplyEntry(fuse_ino_t nodeid, uint64_t generation,
                          const struct stat &attr, absl::Duration attr_timeout,
                          absl::Duration entry_timeout);

  // A negative lookup reply (ino 0): lets the kernel cache the fact that
  // the looked-up name does not exist for `entry_timeout`.
  absl::Status ReplyNegativeEntry(absl::Duration entry_timeout);

  absl::Status ReplyAttr(const struct stat &attr, absl::Duration attr_timeout);

  absl::Status ReplyReadlink(std::string_view target);

  absl::Status ReplyOpen(const fuse_file_info &fi);
  absl::Status ReplyCreate(const fuse_entry_param &entry,
                           const fuse_file_info &fi);
  absl::Status ReplyWrite(size_t count);
  // An lseek's resulting offset.
  absl::Status ReplyLseek(off_t offset);
  // An ioctl's result and its output buffer: `result` 0, or a negative
  // errno, which the kernel returns to the caller after copying the buffer
  // out (fs/fuse/ioctl.c:fuse_do_ioctl) and which errno_sent reports.
  absl::Status ReplyIoctl(int result, std::string_view buf);

  // Wraps fuse_passthrough_close(), undoing a registration
  // (DirCacheFS::RegisterBackingFile) that returned a positive backing id.
  // Unlike the Reply* methods this does not consume the request: a Reply*
  // call must still follow.
  absl::Status PassthroughClose(int backing_id);

  absl::Status ReplyBuf(std::string_view buf);
  // Used when the caller (getxattr/listxattr) passed size 0: replies with
  // just the size the value/list would need.
  absl::Status ReplyXattrSize(size_t size);
  absl::Status ReplyStatfs(const struct statvfs &stbuf);

  absl::Status ReplyDirs(std::span<FuseDirEntry> entries, size_t maxsize);
  absl::Status ReplyDirsPlus(std::span<FuseDirEntryPlus> entries,
                             size_t maxsize);

  // A "successful failure" response, e.g. ENOENT, where we succeeded in
  // performing an operation that correctly produces an error code.
  absl::Status ReplyErrno(int errnum);

  // The errno of the reply sent so far: what ReplyErrno (or ReplyFailure)
  // sent, or ReplyIoctl's negative result; 0 if none was (a successful
  // reply, or none yet: see replied()).
  int errno_sent() const { return errno_sent_; }
  // Whether a Reply* method has been called.
  bool replied() const { return !req_.has_value(); }

  // A true failure response, e.g. db connection lost. We failed to do what
  // the user asked for.
  //
  // Must be called with a non-ok status. Always replies with a non-zero
  // errno, even if StatusToErrno(status) would (incorrectly) map to 0.
  absl::Status ReplyFailure(const absl::Status &status);

  // A reply that carries no result, used by ops (forget, forget_multi) that
  // must not send a normal reply at all. They have no reply to carry an error
  // in either, so a second reply (a bug) is refused and logged here.
  void ReplyNone();

  // Implementation detail -- helper for the trampolines in fuse_ops.cc: every
  // DirCacheFS::Xxx op method is expected to reply on its own (directly, or
  // via a stub's ReplyErrno) whenever it returns absl::OkStatus(); this is
  // the uniform trampoline glue that replies with the failure if (and only
  // if) the method returned a non-ok status without having replied itself.
  void ReplyFailureAndLogIfNotOk(const absl::Status &status);

 private:
  // CallerHasCapFsetid, or with `over_owner_group` set, the namespaced
  // variant over that owner and group; the one place either is logged.
  absl::StatusOr<bool> CallerCapFsetid(
      const ProcDir &proc,
      std::optional<std::pair<uid_t, gid_t>> over_owner_group) const;

  // Sends `body`, a reply's body as fuse_wire encodes it, framed and written
  // by libfuse (fuse_reply_buf), and spends the request. `what` names the
  // reply in the status of a failed send.
  absl::Status SendBody(std::span<const char> body, std::string_view what);

  // What `proc` says of `pid`, the thread that sent the request
  // (ProcDir::ReadCredentials), read at the first call and kept: Caller and
  // CallerHasCapFsetid answer from one read of one task, with no window
  // between two reads in which its tid could name another.
  const absl::StatusOr<ProcCredentials> &CallerProcCredentials(
      const ProcDir &proc, pid_t pid) const;

  // Caller and CallerWithItsCapabilities: `root_too` reads root's
  // capabilities as well.
  absl::StatusOr<Credentials> CallerShowing(const ProcDir &proc,
                                            bool root_too) const;

  std::optional<fuse_req_t> req_;
  int errno_sent_ = 0;
  mutable std::optional<absl::StatusOr<ProcCredentials>>
      caller_proc_credentials_;
};

}  // namespace dcfs

#endif  // DCFS_FUSE_REQUEST_H_
