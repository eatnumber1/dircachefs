// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lent by fusewire: step 7 deletes this file. Build nothing new on it.
#ifndef DCFS_FUSE_REQUEST_H_
#define DCFS_FUSE_REQUEST_H_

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

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/status.h"
#include "fusewire/caller.h"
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

  // Keeps `error`, with which a Write failed, if something may wait for what
  // was written; SessionLoop::Run then ends, and the connection with it. Not
  // ENOENT: nothing waits. Nor EINVAL: the kernel has ended the request with
  // EIO for its body, since the length is the sum of the parts and the error a
  // ReplyError. After another error a program may wait for ever: the kernel
  // finds the request only once it has read the header, which is ENOMEM where
  // that was swapped out (fs/fuse/dev.c:fuse_dev_do_write, Linux v7.3).
  // Pinned: FuseReplyFactsTest.AWrongBodyEndsTheRequestWithEio
  // Read, not pinned: no test can have the memory run out just there.
  void NotTaken(const absl::Status &error);
  // The first error that NotTaken kept.
  const absl::Status &not_taken() const { return not_taken_; }

 private:
  absl::Status not_taken_ = absl::OkStatus();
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

  // Who sent the request (fusewire/caller.h). Those that give a status fail
  // after a Reply*, when the thread has gone on; the others must be called
  // before it too. None consumes the request.
  absl::StatusOr<Credentials> Caller(const ProcDir &proc) const;
  absl::StatusOr<Credentials> CallerWithItsCapabilities(
      const ProcDir &proc) const;
  absl::StatusOr<bool> CallerHasCapFsetid(const ProcDir &proc) const;
  absl::StatusOr<bool> CallerHasNamespacedCapFsetidOver(const ProcDir &proc,
                                                        uid_t file_uid,
                                                        gid_t file_gid) const;
  absl::Status ReadCallerMemory(uint64_t address, std::span<char> out) const;
  uint32_t caller_thread() const { return caller_.thread(); }
  uid_t caller_uid() const { return caller_.uid(); }
  bool CallerIsShownAProgram(const ProcDir &proc) const {
    return caller_.IsShownAProgram(proc);
  }
  bool CallerIsShownWithout(const ProcDir &proc, int capability, uid_t file_uid,
                            gid_t file_gid) const {
    return caller_.IsShownWithout(proc, capability, file_uid, file_gid);
  }
  bool CallerIsShownWithoutAnywhere(const ProcDir &proc, int capability) const {
    return caller_.IsShownWithoutAnywhere(proc, capability);
  }
  bool CallerIsShownInAChownOfNobodyNew(const ProcDir &proc) const {
    return caller_.IsShownInAChownOfNobodyNew(proc);
  }
  CapabilitySet CallerModeCapabilitiesOver(const ProcDir &proc, uid_t file_uid,
                                           gid_t file_gid) const {
    return caller_.ModeCapabilitiesOver(proc, file_uid, file_gid);
  }
  uint32_t opcode() const { return header_.opcode; }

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
  // Sends `body`, a reply's body as fuse_wire encodes it, after its header
  // (EncodeReplyHeader), and spends the request. `what` names the reply in
  // the status of a failed send.
  absl::Status SendBody(std::span<const char> body, std::string_view what);
  // Sends the error reply of `error` and spends the request.
  absl::Status SendError(ReplyError error);
  // Writes `parts` to the sink and spends the request: the write's outcome
  // (ReplyOutcomeToStatus), `what` naming the reply.
  absl::Status Send(std::span<const struct iovec> parts, std::string_view what);

  ReplySink &sink_;
  RequestHeader header_;
  // With the umask that a MKNOD, MKDIR, CREATE or TMPFILE carries.
  fusewire::Caller caller_;
  // A copy's reply width (CopyFileRangeRequest::width); none for any other
  // request.
  std::optional<CopyWidth> copy_width_;
  bool replied_ = false;
  int errno_sent_ = 0;
};

}  // namespace dcfs

#endif  // DCFS_FUSE_REQUEST_H_
