// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef FUSEWIRE_FUSE_REQUEST_H_
#define FUSEWIRE_FUSE_REQUEST_H_

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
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
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/proc_status.h"
#include "bedrock/status.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/proc_dir.h"

namespace dcfs {

// Where replies and notifications go: /dev/fuse in the daemon
// (SessionLoop's DeviceReplySink), a capture in tests.
class ReplySink {
 public:
  ReplySink() = default;
  ReplySink(const ReplySink &) = delete;
  ReplySink &operator=(const ReplySink &) = delete;
  ReplySink(ReplySink &&) = delete;
  ReplySink &operator=(ReplySink &&) = delete;
  virtual ~ReplySink();

  // Writes one whole message, `parts` in order (a fuse_out_header first),
  // as one writev(2) of the device: OK, or the write's errno, which is the
  // kernel's answer (fs/fuse/dev.c:fuse_dev_do_write, Linux v7.3-rc7).
  // Pinned: FuseDeviceFactsTest.AReplyWithNoPendingRequestFailsWithEnoent
  virtual absl::Status Write(std::span<const struct iovec> parts) = 0;
};

// Serves a request SessionLoop decoded and hands on: every one but INIT and
// DESTROY, which SessionLoop answers (asking Init and running Destroy), and
// INTERRUPT, which SessionLoop keeps. Its reply goes to `sink`. Production:
// FuseDispatch (fuse_dispatch.h).
class RequestHandler {
 public:
  RequestHandler() = default;
  RequestHandler(const RequestHandler &) = delete;
  RequestHandler &operator=(const RequestHandler &) = delete;
  RequestHandler(RequestHandler &&) = delete;
  RequestHandler &operator=(RequestHandler &&) = delete;
  virtual ~RequestHandler();

  virtual void Serve(const DecodedRequest &request, ReplySink &sink) = 0;
  // Work of the daemon's own, which that request need not wait for:
  // SessionLoop calls it after each Serve, before the next message is served,
  // unless the session has ended. It does one piece, so that a request that
  // waits is not kept long; whether more is left, which the loop then calls it
  // for again as soon as no request waits.
  virtual bool AfterRequest() = 0;
  // Whether a request is to be served after every FORGET that the kernel had
  // queued before it. The kernel hands out both by turns
  // (fs/fuse/dev.c:fuse_dev_do_read).
  // Read, not pinned: if it handed out the FORGETs first, nothing would change.
  virtual bool ForgetsFirst() const = 0;
  // The reply to the kernel's INIT `offer` (of protocol 7.41 or later), or
  // why the INIT is refused, which SessionLoop answers EPROTO.
  virtual absl::StatusOr<InitChoice> Init(const InitOffer &offer) = 0;
  // The session's end: SessionLoop calls it at most once, on a DESTROY or
  // at the end of a session whose INIT was answered (SessionLoop::Finish).
  virtual void Destroy() = 0;
};

// A directory entry to hand to FuseRequest::ReplyDirs.
struct FuseDirEntry {
  std::string name;
  struct stat stbuf;
  off_t off;
};

// A directory entry (with a full entry, as used by readdirplus) to hand to
// FuseRequest::ReplyDirsPlus.
struct FuseDirEntryPlus {
  std::string name;
  EntryReply entry;
  off_t off;
};

// Fills `buf` with as many `entries`, in order, as fit,
// stopping before the first entry that would not fit, as fuse_wire's
// DirentWriter does. Returns the number of bytes written to `buf`.
size_t AppendDirEntries(std::span<char> buf,
                        std::span<const FuseDirEntry> entries);

// As AppendDirEntries, but for readdirplus.
size_t AppendDirEntriesPlus(std::span<char> buf,
                            std::span<const FuseDirEntryPlus> entries);

// A FuseRequest is a decoded request that RAII owns replying to it: exactly
// one Reply* method must be called before it is destroyed, and each Reply*
// method consumes the request -- after any Reply* call the object is spent
// and calling another Reply* method is a bug (caught by RET_CHECK).
class FuseRequest {
 public:
  // Transfers responsibility to this FuseRequest for replying to `request`,
  // through `sink`; both must outlive it. The caller is the header's uid,
  // gid and pid, and the umask that MKNOD, MKDIR, CREATE and TMPFILE carry
  // (0 for any other request, as libfuse 3.18.2's fuse_req_ctx had it).
  FuseRequest(ReplySink &sink, const DecodedRequest &request);
  ~FuseRequest();

  // Neither copied nor moved: each lives in the handler that serves its
  // request (fuse_dispatch.cc), which is what makes "replied by the time it
  // is destroyed" checkable.
  FuseRequest(FuseRequest &&) = delete;
  FuseRequest(const FuseRequest &) = delete;
  FuseRequest &operator=(FuseRequest &&) = delete;
  FuseRequest &operator=(const FuseRequest &) = delete;

  // The node the request is for: the directory, of one that names something.
  int64_t nodeid() const { return static_cast<int64_t>(header_.nodeid); }

  // The caller's filesystem identity: the uid/gid the kernel sent with the
  // request (its header), and the calling thread's supplementary groups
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
  // caller's are (Caller asks for none of root's but CAP_SYS_RESOURCE: its
  // calls keep the daemon's), for FilesystemIoctlFd, whose one check is the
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

  // The thread that sent the request, or 0: the header's pid (CallerPid).
  uint32_t caller_thread() const { return header_.pid; }
  uint32_t opcode() const { return header_.opcode; }

  // Whether `proc` shows that a thread of a program sent the request: no
  // kernel thread, as nfsd's are. False where it cannot say.
  bool CallerIsShownAProgram(const ProcDir &proc) const;

  // The filesystem uid that the request came with, in the init user namespace.
  uid_t caller_uid() const { return header_.uid; }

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

  // Whether `proc` shows that the caller holds `capability` nowhere that counts
  // over an inode of owner `file_uid` and group `file_gid`: not in dcfs's user
  // namespace, nor in one of its own that maps them (for CAP_FOWNER, the owner)
  // (NamespacedCapabilitiesShownOver). False, unlike those above,
  // wherever /proc does not show the request's own credentials: a caller in
  // another pid namespace, or a task acting with others', as overlayfs does
  // with its mounter's. False too where the caller's mount table lists an
  // overlayfs with an id map (Linux 7.3), or cannot be read: such an overlayfs
  // asks the caller about an owner it has mapped, lets it through, and sends
  // the caller's own task here, where the inode's owner is another.
  bool CallerIsShownWithout(const ProcDir &proc, int capability, uid_t file_uid,
                            gid_t file_gid) const;

  // Whether `proc` shows that the caller's effective set lacks `capability`,
  // whatever user namespace it is of. False where /proc does not show the
  // request's own credentials, as for CallerIsShownWithout.
  bool CallerIsShownWithoutAnywhere(const ProcDir &proc, int capability) const;

  // Whether `proc` shows that the request is of a chown(2), or one of its
  // family, that names neither an owner nor a group
  // (ProcDir::IsInAChownOfNobodyNew): what tells its SETATTR from the one that
  // the kernel sends before a write. False where `proc` cannot say (logged): a
  // caller outside dcfs's pid namespace, or one that a security module hides.
  // Does not consume the request; must be called before a Reply*, since the
  // caller leaves its call then.
  bool CallerIsShownInAChownOfNobodyNew(const ProcDir &proc) const;

  // CAP_FOWNER and CAP_FSETID, as far as the caller holds them in a user
  // namespace of its own, not dcfs's, that maps an inode's owner `file_uid`,
  // and for CAP_FSETID its group `file_gid`: for a chmod, what the kernel
  // counts beyond Caller()'s capabilities. None where /proc cannot say.
  CapabilitySet CallerModeCapabilitiesOver(const ProcDir &proc, uid_t file_uid,
                                           gid_t file_gid) const;

  // F1442: `out.size()` bytes at `address` in the memory of the requesting
  // thread, with syscalls::process_vm_readv (which reads only what the
  // thread may), for an ioctl whose argument FUSE sends as a pointer alone.
  // The thread waits for the reply (fs/fuse/dev.c:request_wait_answer, Linux
  // v7.3-rc7), so its memory is the call's. OUT_OF_RANGE where it does not
  // hold all of `out` there (EFAULT, a short count); else the read's error
  // (ESRCH, EPERM, ENOSYS). The request must name a thread (not pid 0).
  // Does not consume the request; must be called before a Reply*.
  // Pinned: FuseShutdownFactsTest.TheServerGetsOnlyThePointerAndReadsTheFlagThere
  absl::Status ReadCallerMemory(uint64_t address, std::span<char> out) const;

  // Replies with `entry`.
  absl::Status ReplyEntry(const EntryReply &entry);

  // A negative lookup reply (ino 0): lets the kernel cache the fact that
  // the looked-up name does not exist for `entry_timeout`.
  absl::Status ReplyNegativeEntry(absl::Duration entry_timeout);

  absl::Status ReplyAttr(const struct stat &attr, absl::Duration attr_timeout);

  absl::Status ReplyReadlink(std::string_view target);

  absl::Status ReplyOpen(const OpenReply &open);
  absl::Status ReplyCreate(const EntryReply &entry, const OpenReply &open);
  // WRITE's reply, or a copy's: COPY_FILE_RANGE's 32-bit count or
  // COPY_FILE_RANGE_64's, as the request this answers is
  // (CopyFileRangeRequest::width).
  absl::Status ReplyWrite(size_t count);
  // An lseek's resulting offset.
  absl::Status ReplyLseek(off_t offset);
  // An ioctl's result and its output buffer: `result` 0, or a negative
  // errno, which the kernel returns to the caller after copying the buffer
  // out (fs/fuse/ioctl.c:fuse_do_ioctl) and which errno_sent reports.
  // Pinned: FuseReplyFactsTest.AnIoctlsErrorComesWithItsBytes
  absl::Status ReplyIoctl(int result, std::string_view buf);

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
  // ENOSYS, for an opcode that dcfs does not serve: the kernel asks no more for
  // it. ReplyErrno never sends it (ReplyError::IfError).
  absl::Status ReplyUnsupported();

  // The errno of the reply sent so far: what ReplyErrno (or ReplyFailure)
  // sent, or ReplyIoctl's negative result; 0 if none was (a successful
  // reply, or none yet: see replied()).
  int errno_sent() const { return errno_sent_; }
  // Whether a Reply* method has been called.
  bool replied() const { return replied_; }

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

  // Implementation detail -- helper for the handlers in fuse_dispatch.cc: every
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

  // Sends `body`, a reply's body as fuse_wire encodes it, after its header
  // (EncodeReplyHeader), and spends the request. `what` names the reply in
  // the status of a failed send.
  absl::Status SendBody(std::span<const char> body, std::string_view what);
  // Sends the error reply of `error` and spends the request.
  absl::Status SendError(ReplyError error);
  // Writes `parts` to the sink and spends the request: the write's outcome
  // (ReplyOutcomeToStatus), `what` naming the reply.
  absl::Status Send(std::span<const struct iovec> parts, std::string_view what);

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

  ReplySink &sink_;
  RequestHeader header_;
  // The umask the request carries (MKNOD, MKDIR, CREATE, TMPFILE), else 0.
  uint32_t umask_ = 0;
  // A copy's reply width (CopyFileRangeRequest::width); none for any other
  // request.
  std::optional<CopyWidth> copy_width_;
  bool replied_ = false;
  int errno_sent_ = 0;
  mutable std::optional<absl::StatusOr<ProcCredentials>>
      caller_proc_credentials_;
};

}  // namespace dcfs

#endif  // FUSEWIRE_FUSE_REQUEST_H_
