// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/fuse_request.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <linux/capability.h>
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
#include <utility>
#include <variant>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/proc_status.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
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
      umask_(UmaskOf(request.body)),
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

namespace {

// The thread that sent the request `header` heads (fuse_in_header.pid is
// the calling thread's id), or nullopt for the pid 0 the kernel sends for a
// caller outside the pid namespace dcfs mounted in (fuse_request_init's
// pid_nr_ns, fs/fuse/req.c:13 (Linux v7.3-rc7)), which names no process.
// Pinned: KernelFactsFuseInterruptTest.ACallerOutsideTheServersPidNamespaceHasPidZero
std::optional<pid_t> CallerPid(const RequestHeader &header) {
  if (header.pid == 0) return std::nullopt;
  return static_cast<pid_t>(header.pid);
}

// Which of `wanted` `proc`, the status of thread `pid`, shows for `uid`, the
// request's: the task's own, which are not the request's where a kernel caller
// overrides its credentials (nfsd's fsuid there is not its client's). They
// count only in dcfs's user namespace, the init one (main.cc refuses any
// other), where capable() and, for an inode of any ids, kernel/capability.c:
// capable_wrt_inode_uidgid (Linux v7.3-rc7) ask for them. The namespace is
// looked up only for a nonempty answer.
// Pinned: StatusFactsTest.AStatusShowsUidsGroupsAndCapabilities
// Pinned: SetidFactsTest.ANamespacedCapFsetidNeedsBothIdsMapped
absl::StatusOr<CapabilitySet> CapabilitiesShown(
    const ProcDir &proc_dir, const absl::StatusOr<ProcCredentials> &proc,
    pid_t pid, uid_t uid, CapabilitySet wanted) {
  RETURN_IF_ERROR(proc.status());
  if (proc->fsuid != uid) return CapabilitySet();
  CapabilitySet shown = CapabilitySet::FromKernel(
      proc->cap_effective.ToKernel() & wanted.ToKernel());
  if (shown.ToKernel() == 0) return shown;
  ASSIGN_OR_RETURN(bool shared, proc_dir.SharesMyUserNamespace(pid));
  if (!shared) return CapabilitySet();
  return shown;
}

// Whether `proc` shows that `uid`, the request's, lacks CAP_SYS_RESOURCE
// (CapabilitiesShown). Not where it shows another's credentials, or cannot be
// read (Credentials::lacks_cap_sys_resource).
bool IsShownWithoutCapSysResource(const ProcDir &proc_dir,
                                  const absl::StatusOr<ProcCredentials> &proc,
                                  pid_t pid, uid_t uid) {
  if (!proc.ok() || proc->fsuid != uid) return false;
  CapabilitySet wanted;
  wanted.Add(CAP_SYS_RESOURCE);
  absl::StatusOr<CapabilitySet> shown =
      CapabilitiesShown(proc_dir, proc, pid, uid, wanted);
  if (shown.ok()) return !shown->Has(CAP_SYS_RESOURCE);
  // Rate limited: one per request while it lasts.
  LOG_EVERY_N_SEC(WARNING, 60)
      << "pid " << pid << ": CAP_SYS_RESOURCE unverifiable (" << shown.status()
      << "); taken as held";
  return false;
}

// Whether `proc` shows CAP_FSETID for `uid` (CapabilitiesShown), as
// setattr_should_drop_suidgid's capable(CAP_FSETID) asks for it (fs/attr.c:75
// (Linux v7.3-rc7)).
// Pinned: SetidFactsTest.AChangeClearsSetidBitsByTheCallersCapFsetid
absl::StatusOr<bool> CapFsetidShown(const ProcDir &proc_dir,
                                    const absl::StatusOr<ProcCredentials> &proc,
                                    pid_t pid, uid_t uid) {
  CapabilitySet fsetid;
  fsetid.Add(CAP_FSETID);
  ASSIGN_OR_RETURN(CapabilitySet shown,
                   CapabilitiesShown(proc_dir, proc, pid, uid, fsetid));
  return shown.Has(CAP_FSETID);
}

// Which of `wanted` `proc` shows for `uid` in a user namespace of its own,
// not dcfs's, that maps the inode's owner, and for any but CAP_FOWNER its group
// too: what fs/inode.c:inode_owner_or_capable and kernel/capability.c:
// capable_wrt_inode_uidgid (Linux v7.3-rc7) count beyond the init namespace's.
// None for a caller in dcfs's own namespace, whose answer comes from Caller()
// for a chmod, from CapFsetidShown for a chown or an access ACL's set
// (SetCapFsetidWrtInode asks it first), and from the kernel's
// FATTR_KILL_SUIDGID for a truncate or write.
// Pinned: SetidFactsTest.ANamespacedCapFownerNeedsTheOwnerMapped
// Pinned: SetidFactsTest.ANamespacedCapFsetidNeedsBothIdsMapped
absl::StatusOr<CapabilitySet> NamespacedCapabilitiesShownOver(
    const ProcDir &proc_dir, const absl::StatusOr<ProcCredentials> &proc,
    pid_t pid, uid_t uid, CapabilitySet wanted, uid_t file_uid,
    gid_t file_gid) {
  RETURN_IF_ERROR(proc.status());
  if (proc->fsuid != uid) return CapabilitySet();
  CapabilitySet shown = CapabilitySet::FromKernel(
      proc->cap_effective.ToKernel() & wanted.ToKernel());
  if (shown.ToKernel() == 0) return shown;
  ASSIGN_OR_RETURN(bool shared, proc_dir.SharesMyUserNamespace(pid));
  if (shared) return CapabilitySet();
  ASSIGN_OR_RETURN(bool maps_owner, proc_dir.MapsUid(pid, file_uid));
  if (!maps_owner) return CapabilitySet();
  ASSIGN_OR_RETURN(bool maps_group, proc_dir.MapsGid(pid, file_gid));
  if (maps_group) return shown;
  CapabilitySet of_the_owner_alone;
  if (shown.Has(CAP_FOWNER)) of_the_owner_alone.Add(CAP_FOWNER);
  return of_the_owner_alone;
}

absl::StatusOr<bool> NamespacedCapFsetidShownOver(
    const ProcDir &proc_dir, const absl::StatusOr<ProcCredentials> &proc,
    pid_t pid, uid_t uid, uid_t file_uid, gid_t file_gid) {
  CapabilitySet fsetid;
  fsetid.Add(CAP_FSETID);
  ASSIGN_OR_RETURN(CapabilitySet shown,
                   NamespacedCapabilitiesShownOver(proc_dir, proc, pid, uid,
                                                   fsetid, file_uid, file_gid));
  return shown.Has(CAP_FSETID);
}

}  // namespace

const absl::StatusOr<ProcCredentials> &FuseRequest::CallerProcCredentials(
    const ProcDir &proc, pid_t pid) const {
  if (!caller_proc_credentials_.has_value()) {
    caller_proc_credentials_ = proc.ReadCredentials(pid);
  }
  return *caller_proc_credentials_;
}

absl::StatusOr<Credentials> FuseRequest::Caller(const ProcDir &proc_dir) const {
  return CallerShowing(proc_dir, /*root_too=*/false);
}

absl::StatusOr<Credentials> FuseRequest::CallerWithItsCapabilities(
    const ProcDir &proc_dir) const {
  return CallerShowing(proc_dir, /*root_too=*/true);
}

absl::StatusOr<Credentials> FuseRequest::CallerShowing(const ProcDir &proc_dir,
                                                       bool root_too) const {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  Credentials caller{.uid = header_.uid,
                     .gid = header_.gid,
                     .groups = {},
                     .umask = static_cast<mode_t>(umask_),
                     .capabilities = {}};
  std::optional<pid_t> pid = CallerPid(header_);
  if (!pid.has_value()) {
    caller.groups_unknown = true;
    // Rate limited: one per request while it lasts.
    LOG_EVERY_N_SEC(WARNING, 60)
        << "A caller outside dcfs's pid namespace: no supplementary groups "
           "known; using none";
    return caller;
  }
  // A caller that already exited has no /proc entry any more.
  const absl::StatusOr<ProcCredentials> &proc =
      CallerProcCredentials(proc_dir, *pid);
  if (proc.ok()) caller.groups = proc->groups;
  caller.groups_unknown = !proc.ok() || proc->fsuid != caller.uid;
  // Root's calls keep every capability but CAP_SYS_RESOURCE (as_caller.h's
  // AsCaller): it asks for no other, unless `root_too`.
  if (caller.uid == 0) {
    caller.lacks_cap_sys_resource =
        IsShownWithoutCapSysResource(proc_dir, proc, *pid, caller.uid);
  }
  absl::StatusOr<CapabilitySet> capabilities = CapabilitiesShown(
      proc_dir, proc, *pid, caller.uid,
      caller.uid == 0 && !root_too ? CapabilitySet() : kEveryCapability);
  if (!capabilities.ok()) {
    // Rate limited: one per request while it lasts.
    LOG_EVERY_N_SEC(WARNING, 60)
        << "pid " << *pid << ": "
        << (proc.ok() ? "capabilities unverifiable ("
                      : "supplementary groups unreadable (")
        << capabilities.status() << "); using none";
    return caller;
  }
  caller.capabilities = *capabilities;
  return caller;
}

absl::Status FuseRequest::ReadCallerMemory(uint64_t address,
                                           std::span<char> out) const {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  // Its one caller reads only for a caller /proc showed CAP_SYS_ADMIN for
  // (DirCacheFS::StopBacking), which a pid-0 caller never is
  // (CallerWithItsCapabilities vouches for none of its capabilities).
  std::optional<pid_t> pid = CallerPid(header_);
  RET_CHECK(pid.has_value()) << "no thread to read: pid 0";
  absl::StatusOr<size_t> n = syscalls::process_vm_readv(*pid, out, address);
  if (!n.ok() && StatusToErrno(n.status()) == EFAULT) {
    return OutOfRangeErrorBuilder() << "nothing readable at " << address
                                    << " in thread " << *pid << "'s memory";
  }
  RETURN_IF_ERROR(n.status());
  if (*n != out.size()) {
    return OutOfRangeErrorBuilder()
           << "only " << *n << " of " << out.size() << " bytes readable at "
           << address << " in thread " << *pid << "'s memory";
  }
  return absl::OkStatus();
}

absl::StatusOr<bool> FuseRequest::CallerHasCapFsetid(
    const ProcDir &proc) const {
  return CallerCapFsetid(proc, std::nullopt);
}

absl::StatusOr<bool> FuseRequest::CallerHasNamespacedCapFsetidOver(
    const ProcDir &proc, uid_t file_uid, gid_t file_gid) const {
  return CallerCapFsetid(proc, std::make_pair(file_uid, file_gid));
}

bool FuseRequest::CallerIsShownAProgram(const ProcDir &proc) const {
  std::optional<pid_t> pid = CallerPid(header_);
  if (!pid.has_value()) return false;
  absl::StatusOr<bool> kernel_thread = proc.IsKernelThread(*pid);
  return kernel_thread.ok() && !*kernel_thread;
}

bool FuseRequest::CallerIsShownWithout(const ProcDir &proc_dir, int capability,
                                       uid_t file_uid, gid_t file_gid) const {
  std::optional<pid_t> pid = CallerPid(header_);
  // Caller() has logged both of these.
  if (!pid.has_value()) return false;
  const absl::StatusOr<ProcCredentials> &proc =
      CallerProcCredentials(proc_dir, *pid);
  if (!proc.ok() || proc->fsuid != header_.uid) return false;
  CapabilitySet wanted;
  wanted.Add(capability);
  absl::StatusOr<CapabilitySet> shown =
      CapabilitiesShown(proc_dir, proc, *pid, header_.uid, wanted);
  if (shown.ok() && !shown->Has(capability)) {
    shown = NamespacedCapabilitiesShownOver(proc_dir, proc, *pid, header_.uid,
                                            wanted, file_uid, file_gid);
  }
  if (shown.ok() && shown->Has(capability)) return false;
  absl::StatusOr<bool> through_overlay =
      shown.ok() ? proc_dir.SeesAnIdmappedOverlay(*pid) : shown.status();
  if (through_overlay.ok()) return !*through_overlay;
  // Rate limited: one per request while it lasts.
  LOG_EVERY_N_SEC(WARNING, 60)
      << "pid " << *pid << ": capability " << capability << " unverifiable ("
      << through_overlay.status() << "); taken as held";
  return false;
}

bool FuseRequest::CallerIsShownWithoutAnywhere(const ProcDir &proc_dir,
                                               int capability) const {
  std::optional<pid_t> pid = CallerPid(header_);
  // Caller() has logged both of these.
  if (!pid.has_value()) return false;
  const absl::StatusOr<ProcCredentials> &proc =
      CallerProcCredentials(proc_dir, *pid);
  return proc.ok() && proc->fsuid == header_.uid &&
         !proc->cap_effective.Has(capability);
}

bool FuseRequest::CallerIsShownInAChownOfNobodyNew(const ProcDir &proc) const {
  std::optional<pid_t> pid = CallerPid(header_);
  // Caller() has logged this.
  if (!pid.has_value()) return false;
  absl::StatusOr<bool> chown = proc.IsInAChownOfNobodyNew(*pid);
  if (chown.ok()) return *chown;
  // Rate limited: one per request while it lasts.
  LOG_EVERY_N_SEC(WARNING, 60)
      << "pid " << *pid << ": its system call is not shown (" << chown.status()
      << "); a chown of nobody new is taken for a write";
  return false;
}

CapabilitySet FuseRequest::CallerModeCapabilitiesOver(const ProcDir &proc_dir,
                                                      uid_t file_uid,
                                                      gid_t file_gid) const {
  std::optional<pid_t> pid = CallerPid(header_);
  // Uid 0's calls keep every capability (as_caller.h's AsCaller). Caller() has
  // logged a caller without a pid.
  if (header_.uid == 0 || !pid.has_value()) return {};
  CapabilitySet wanted;
  wanted.Add(CAP_FOWNER);
  wanted.Add(CAP_FSETID);
  absl::StatusOr<CapabilitySet> shown = NamespacedCapabilitiesShownOver(
      proc_dir, CallerProcCredentials(proc_dir, *pid), *pid, header_.uid,
      wanted, file_uid, file_gid);
  if (shown.ok()) return *std::move(shown);
  // Rate limited: one per request while it lasts.
  LOG_EVERY_N_SEC(WARNING, 60)
      << "pid " << *pid
      << ": the caller's capabilities over the file's owner are "
         "unverifiable ("
      << shown.status() << "); taken as absent";
  return {};
}

absl::StatusOr<bool> FuseRequest::CallerCapFsetid(
    const ProcDir &proc_dir,
    std::optional<std::pair<uid_t, gid_t>> over_owner_group) const {
  RET_CHECK(!replied_) << "FuseRequest already replied";
  // The request carries no capabilities (its header has the ids and the
  // pid), so only /proc can vouch for CAP_FSETID; a kernel that sent its own
  // verdict would make this exact (docs/plan/notes/kernel-patches.md, row 4).
  std::optional<pid_t> pid = CallerPid(header_);
  if (!pid.has_value()) {
    // Rate limited: one per request while it lasts.
    LOG_EVERY_N_SEC(WARNING, 60)
        << "A caller outside dcfs's pid namespace: CAP_FSETID unverifiable; "
           "taken as absent";
    return false;
  }
  const absl::StatusOr<ProcCredentials> &proc =
      CallerProcCredentials(proc_dir, *pid);
  absl::StatusOr<bool> shown =
      over_owner_group.has_value()
          ? NamespacedCapFsetidShownOver(proc_dir, proc, *pid, header_.uid,
                                         over_owner_group->first,
                                         over_owner_group->second)
          : CapFsetidShown(proc_dir, proc, *pid, header_.uid);
  if (shown.ok()) return *shown;
  // Rate limited: one per request while it lasts.
  LOG_EVERY_N_SEC(WARNING, 60)
      << "pid " << *pid << ": CAP_FSETID unverifiable (" << shown.status()
      << "); taken as absent";
  return false;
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
