// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lent by fusewire: step 7 deletes this file. Build nothing new on it.
#include "dcfs/fuse_request.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

#include "absl/container/fixed_array.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/credentials.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"

namespace dcfs {

namespace {

// The status of a failed write of a reply, of errno `error_number`. ENOENT: the
// connection was aborted, or no request read has the reply's unique id
// (fs/fuse/dev.c:fuse_dev_do_write, Linux v6.18); not an interrupt, which the
// kernel waits out once the request is read (request_wait_answer). No failure
// of dcfs's (ProducedByDcfs), but why the kernel stopped waiting is open
// (F605), so it is logged below ERROR.
// Pinned: FuseDeviceFactsTest.AReplyWithNoPendingRequestFailsWithEnoent
// Pinned: FusectlFactsTest.AnAbortedConnectionTakesNoReplyAndReadsEnodev
// Pinned: KernelFactsFuseInterruptTest.ADeadlySignalAfterAHarmlessOneQueuesNothingNew
absl::Status ReplyOutcomeToStatus(int error_number, std::string_view message) {
  if (error_number != ENOENT) {
    return ProducedErrnoToStatus(error_number, message);
  }
  LOG(WARNING) << "The kernel no longer waits for the reply (" << message
               << "): the connection was aborted, or no request it read has "
                  "this id";
  return ErrnoToStatus(error_number, message);
}

}  // namespace

// Out of line, so that each vtable is emitted here alone (-Wweak-vtables).
ReplySink::~ReplySink() = default;

void ReplySink::NotTaken(const absl::Status &error) {
  int errnum = StatusToErrno(error);
  if (errnum != ENOENT && errnum != EINVAL) not_taken_.Update(error);
}
RequestHandler::~RequestHandler() = default;

size_t AppendDirEntries(std::span<char> buf,
                        std::span<const FuseDirEntry> entries) {
  DirentWriter writer(buf);
  for (const FuseDirEntry &entry : entries) {
    if (!writer.Add(entry.name, entry.stbuf.st_ino, entry.stbuf.st_mode,
                    static_cast<uint64_t>(entry.off))) {
      break;
    }
  }
  return writer.size();
}

size_t AppendDirEntriesPlus(std::span<char> buf,
                            std::span<const FuseDirEntryPlus> entries) {
  DirentWriter writer(buf);
  for (const FuseDirEntryPlus &entry : entries) {
    if (!writer.AddPlus(entry.name, entry.entry,
                        static_cast<uint64_t>(entry.off))) {
      break;
    }
  }
  return writer.size();
}

namespace {

// The umask `body` carries: MKNOD's, MKDIR's, CREATE's and TMPFILE's
// (fuse_*_in.umask), the one source of a caller's umask; 0 for any other
// request, as libfuse 3.18.2's fuse_req_ctx had it (lib/fuse_lowlevel.c:
// _do_mknod and the others set ctx.umask, nothing else does).
uint32_t UmaskOf(const RequestBody &body) {
  if (const auto *r = std::get_if<MknodRequest>(&body)) return r->umask;
  if (const auto *r = std::get_if<MkdirRequest>(&body)) return r->umask;
  if (const auto *r = std::get_if<CreateRequest>(&body)) return r->umask;
  if (const auto *r = std::get_if<TmpfileRequest>(&body)) return r->umask;
  return 0;
}

// A copy's reply width; none for any other request.
std::optional<CopyWidth> CopyWidthOf(const RequestBody &body) {
  if (const auto *r = std::get_if<CopyFileRangeRequest>(&body)) {
    return r->width;
  }
  return std::nullopt;
}

// `bytes` as one part of a write.
template <typename Bytes>
struct iovec Part(const Bytes &bytes) {
  // writev(2) reads the parts; struct iovec has no const member.
  return {.iov_base = const_cast<char *>(bytes.data()),
          .iov_len = bytes.size()};
}

}  // namespace

FuseRequest::FuseRequest(ReplySink &sink, const DecodedRequest &request)
    : sink_(sink),
      header_(request.header),
      caller_(request.header, UmaskOf(request.body)),
      copy_width_(CopyWidthOf(request.body)) {}

FuseRequest::~FuseRequest() {
  if (replied_) return;
  // Every op method is expected to reply before returning (see
  // ReplyFailureAndLogIfNotOk); reaching here means one didn't. FuseRequest
  // only wraps the request, not which op or inode it was for, so that
  // context can't be logged here -- replying ECOMM at least keeps the
  // kernel from waiting on a request that will never get a normal reply.
  LOG(ERROR) << "Replying to FuseRequest in destructor";
  absl::Status st = ReplyErrno(ECOMM);
  LOG_IF(ERROR, !st.ok()) << "Failed to send reply: " << st;
}

absl::Status FuseRequest::Send(std::span<const struct iovec> parts,
                               std::string_view what) {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  replied_ = true;
  absl::Status written = sink_.Write(parts);
  if (!written.ok()) {
    sink_.NotTaken(written);
    written = ReplyOutcomeToStatus(StatusToErrno(written), what);
  }
  return written;
}

absl::Status FuseRequest::SendBody(std::span<const char> body,
                                   std::string_view what) {
  // The header, then the body, by one writev, as libfuse 3.18.2 framed
  // every reply (lib/fuse_lowlevel.c:send_reply); the body is fuse_wire's.
  WireBytes<kFuseOutHeaderSize> header =
      EncodeReplyHeader(header_.unique, static_cast<uint32_t>(body.size()));
  std::array<struct iovec, 2> parts = {Part(header), Part(body)};
  return Send(body.empty() ? std::span(parts).first(1) : std::span(parts),
              what);
}

absl::Status FuseRequest::SendError(ReplyError error) {
  errno_sent_ = error.errnum();
  // An errno beyond the kernel's range became ERANGE (ReplyError), as
  // libfuse's fuse_reply_err sent it.
  WireBytes<kFuseOutHeaderSize> reply = EncodeErrorReply(header_.unique, error);
  std::array<struct iovec, 1> parts = {Part(reply)};
  return Send(parts, "error reply");
}

absl::Status FuseRequest::ReplyEntry(const EntryReply &entry) {
  return SendBody(EncodeEntry(entry), "reply (entry)");
}

absl::Status FuseRequest::ReplyNegativeEntry(absl::Duration entry_timeout) {
  return SendBody(EncodeEntry({.entry_timeout = entry_timeout,
                               .attr_timeout = absl::ZeroDuration()}),
                  "reply (negative entry)");
}

absl::Status FuseRequest::ReplyAttr(const struct stat &attr,
                                    absl::Duration attr_timeout) {
  return SendBody(EncodeAttr(attr, attr_timeout), "reply (attributes)");
}

absl::Status FuseRequest::ReplyReadlink(std::string_view target) {
  // The body is the target's bytes, without a NUL, as fuse_reply_readlink
  // sent them (a symlink's target has no NUL inside).
  return SendBody(target, "reply (readlink)");
}

absl::Status FuseRequest::ReplyOpen(const OpenReply &open) {
  return SendBody(EncodeOpen(open), "reply (open)");
}

absl::Status FuseRequest::ReplyCreate(const EntryReply &entry,
                                      const OpenReply &open) {
  return SendBody(EncodeCreate(entry, open), "reply (create)");
}

absl::Status FuseRequest::ReplyWrite(size_t count) {
  // What libfuse 3.18.2's fuse_reply_write sent: COPY_FILE_RANGE_64's
  // 64-bit count, or fuse_write_out's 32 bits (lib/fuse_lowlevel.c), which
  // hold a WRITE's count (at most max_write) and a narrow copy's (clamped
  // by the decoder: kNarrowCopyLimit).
  if (copy_width_.has_value()) {
    return SendBody(EncodeCopied(*copy_width_, count), "reply (copied)");
  }
  return SendBody(EncodeWritten(static_cast<uint32_t>(count)),
                  "reply (written)");
}

absl::Status FuseRequest::ReplyLseek(off_t offset) {
  return SendBody(EncodeLseek(offset), "reply (lseek)");
}

absl::Status FuseRequest::ReplyIoctl(int result, std::string_view buf) {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  // A negative result is the caller's errno, as ReplyErrno's (errno_sent).
  if (result < 0) errno_sent_ = -result;
  return SendBody(EncodeIoctl(result, buf), "reply (ioctl)");
}

absl::StatusOr<Credentials> FuseRequest::Caller(const ProcDir &proc) const {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  return caller_.ReadCredentials(proc);
}

absl::StatusOr<Credentials> FuseRequest::CallerWithItsCapabilities(
    const ProcDir &proc) const {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  return caller_.ReadCredentialsWithRootsCapabilities(proc);
}

absl::Status FuseRequest::ReadCallerMemory(uint64_t address,
                                           std::span<char> out) const {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  return caller_.ReadMemory(address, out);
}

absl::StatusOr<bool> FuseRequest::CallerHasCapFsetid(
    const ProcDir &proc) const {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  return caller_.HasCapFsetid(proc);
}

absl::StatusOr<bool> FuseRequest::CallerHasNamespacedCapFsetidOver(
    const ProcDir &proc, uid_t file_uid, gid_t file_gid) const {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  return caller_.HasNamespacedCapFsetidOver(proc, file_uid, file_gid);
}

absl::Status FuseRequest::ReplyErrno(int errnum) {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  // 0 is no error: it is the success of every op with no body (unlink, rmdir,
  // rename, setxattr, flush, release, fsync, access, ...), sent as a reply
  // with an empty body, never as an error reply (fuse_wire's
  // ReplyError::IfError has none for 0), and the same bytes as libfuse's
  // fuse_reply_err(req, 0) (lib/fuse_lowlevel.c:send_reply, 3.18.2).
  std::optional<ReplyError> error = ReplyError::IfError(errnum);
  if (!error.has_value()) return SendBody({}, "reply (success)");
  return SendError(*error);
}

absl::Status FuseRequest::ReplyUnsupported() {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  return SendError(ReplyError::Of<ENOSYS>());
}

absl::Status FuseRequest::ReplyFailure(const absl::Status &status) {
  RET_CHECK(!status.ok()) << "ReplyFailure called with an ok status";
  int errnum = StatusToErrno(status);
  // A non-ok status must never turn into a "success" (0) errno reply.
  if (errnum == 0) errnum = EIO;
  return ReplyErrno(errnum);
}

void FuseRequest::ReplyFailureAndLogIfNotOk(const absl::Status &status) {
  if (status.ok()) return;
  // The outermost caller of a request: the one place that logs its failure
  // (docs/style.md 1.7), with all the context the call chain added. At
  // ERROR if dcfs produced the error; an errno forwarded from the backing
  // filesystem (ENOENT, EEXIST, ...) is the answer to the request, not a
  // failure of dcfs, and an interrupted request (dcfs/interruption_point.h)
  // is no error either: `--v=2` shows the replies (Serve's LogRequest).
  if (ProducedByDcfs(status)) LOG(ERROR) << status;
  // A failed success reply used the request up (the status is the failure
  // of that reply, logged above): there is nothing left to reply to.
  if (replied_) return;
  absl::Status reply_s = ReplyFailure(status);
  // The same policy as above: a reply the kernel no longer waits for
  // (ReplyOutcomeToStatus) is not produced by dcfs.
  LOG_IF(ERROR, ProducedByDcfs(reply_s))
      << "Failed to reply with failure: " << reply_s;
}

absl::Status FuseRequest::ReplyBuf(std::string_view buf) {
  return SendBody(buf, "reply");
}

absl::Status FuseRequest::ReplyXattrSize(size_t size) {
  // fuse_getxattr_out.size is 32 bits, as fuse_reply_xattr's is: an xattr's
  // size is at most 64 KiB (XATTR_SIZE_MAX).
  return SendBody(EncodeXattrSize(static_cast<uint32_t>(size)),
                  "reply (xattr size)");
}

absl::Status FuseRequest::ReplyDirs(std::span<FuseDirEntry> entries,
                                    size_t maxsize) {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  absl::FixedArray<char> buf(maxsize);
  size_t used = AppendDirEntries(buf, entries);
  return ReplyBuf(std::string_view(buf.data(), used));
}

absl::Status FuseRequest::ReplyDirsPlus(std::span<FuseDirEntryPlus> entries,
                                        size_t maxsize) {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  absl::FixedArray<char> buf(maxsize);
  size_t used = AppendDirEntriesPlus(buf, entries);
  return ReplyBuf(std::string_view(buf.data(), used));
}

absl::Status FuseRequest::ReplyStatfs(const struct statvfs &stbuf) {
  return SendBody(EncodeStatfs(stbuf), "reply (statfs)");
}

void FuseRequest::ReplyNone() {
  if (replied_) {
    LOG(ERROR) << "FuseRequest already replied: no second ReplyNone";
    return;
  }
  // Nothing is written: the kernel waits for no reply to a FORGET
  // (AwaitsReply), as libfuse's fuse_reply_none wrote none.
  replied_ = true;
}

}  // namespace dcfs
