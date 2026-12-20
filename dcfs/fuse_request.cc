// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fuse_request.h"

#include <linux/capability.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/backing.h"
#include "dcfs/capability_set.h"
#include "dcfs/credentials.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/proc_status.h"
#include "dcfs/ret_check.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "fuse_lowlevel.h"

namespace dcfs {

namespace {

// The status of a fuse_reply_*() call, whose `error_number` is the negated
// return. The kernel's write of a reply fails with ENOENT when the connection
// was aborted, or no request it read has the reply's unique id
// (fs/fuse/dev.c:2217 and :2258, Linux v6.18, `fuse_dev_do_write`); libfuse
// passes it on as "interrupted" (lib/fuse_lowlevel.c:247, libfuse 3.18.2,
// `fuse_write_msg_dev`), its reading: the kernel waits out an interrupted
// request the daemon has read (fs/fuse/dev.c:581-585, `request_wait_answer`).
// It is no failure of dcfs, so it is not marked as produced by it (the handler
// logs only what ProducedByDcfs says), but why the kernel stopped waiting is
// open (F605), so it is logged below ERROR.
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

size_t AppendDirEntries(fuse_req_t req, char *buf, size_t bufsize,
                        std::span<const FuseDirEntry> entries) {
  size_t used = 0;
  for (const FuseDirEntry &entry : entries) {
    size_t remaining = bufsize - used;
    // fuse_add_direntry() returns the space this entry needs without
    // writing it if that exceeds `remaining` (it checks buf == nullptr ||
    // needed > bufsize internally), so a single call both measures and
    // writes each entry.
    size_t needed =
        fuse_add_direntry(req, buf == nullptr ? nullptr : buf + used, remaining,
                          entry.name.c_str(), &entry.stbuf, entry.off);
    if (needed > remaining) break;
    used += needed;
  }
  return used;
}

size_t AppendDirEntriesPlus(fuse_req_t req, char *buf, size_t bufsize,
                            std::span<const FuseDirEntryPlus> entries) {
  size_t used = 0;
  for (const FuseDirEntryPlus &entry : entries) {
    size_t remaining = bufsize - used;
    size_t needed = fuse_add_direntry_plus(
        req, buf == nullptr ? nullptr : buf + used, remaining,
        entry.name.c_str(), &entry.entry, entry.off);
    if (needed > remaining) break;
    used += needed;
  }
  return used;
}

FuseRequest::FuseRequest(fuse_req_t req) : req_(std::move(req)) {}

FuseRequest::~FuseRequest() {
  if (!req_) return;
  // Every op method is expected to reply before returning (see
  // ReplyFailureAndLogIfNotOk); reaching here means one didn't. FuseRequest
  // only wraps the raw req_, not which op or inode it was for, so that
  // context can't be logged here -- replying ECOMM at least keeps the
  // kernel from waiting on a request that will never get a normal reply.
  LOG(ERROR) << "Replying to FuseRequest in destructor";
  absl::Status st = ReplyErrno(ECOMM);
  LOG_IF(ERROR, !st.ok()) << "Failed to send reply: " << st;
}

absl::Status FuseRequest::SendBody(std::span<const char> body,
                                   std::string_view what) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  // libfuse frames it (fuse_out_header, error 0, one writev) and sends it
  // as it sends fuse_reply_entry's and the others' bodies: they all end in
  // send_reply (lib/fuse_lowlevel.c, libfuse 3.18.2). The body is built by
  // fuse_wire, whose bytes fuse_wire_differential_test compares with those.
  absl::Status st = ReplyOutcomeToStatus(
      -fuse_reply_buf(*req_, body.data(), body.size()), what);
  req_ = std::nullopt;
  return st;
}

absl::Status FuseRequest::ReplyEntry(fuse_ino_t nodeid, uint64_t generation,
                                     const struct stat &attr,
                                     absl::Duration attr_timeout,
                                     absl::Duration entry_timeout) {
  return SendBody(EncodeEntry({.nodeid = nodeid,
                               .generation = generation,
                               .attr = attr,
                               .entry_timeout = entry_timeout,
                               .attr_timeout = attr_timeout}),
                  "fuse_reply_buf (entry)");
}

absl::Status FuseRequest::ReplyNegativeEntry(absl::Duration entry_timeout) {
  return SendBody(EncodeEntry({.entry_timeout = entry_timeout}),
                  "fuse_reply_buf (negative entry)");
}

absl::Status FuseRequest::ReplyAttr(const struct stat &attr,
                                    absl::Duration attr_timeout) {
  return SendBody(EncodeAttr(attr, attr_timeout),
                  "fuse_reply_buf (attributes)");
}

absl::Status FuseRequest::ReplyReadlink(std::string_view target) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  // fuse_reply_readlink() wants a NUL-terminated C string; `target` is not
  // guaranteed to be one.
  std::string target_str(target);
  absl::Status st = ReplyOutcomeToStatus(
      -fuse_reply_readlink(*req_, target_str.c_str()), "fuse_reply_readlink");
  req_ = std::nullopt;
  return st;
}

namespace {

// The open reply `fi` stands for: its handle, and its backing id when it
// names one (libfuse's fill_open: FOPEN_PASSTHROUGH for a positive id). The
// other open flags of a fuse_file_info (direct_io, keep_cache, cache_readdir,
// nonseekable, noflush, parallel_direct_writes) become FOPEN_* bits in
// libfuse and none is carried by OpenReply, because no caller sets one:
// DirCacheFS sets fh, backing_id and keep_cache = 0, and Opendir replies the
// fuse_file_info libfuse zeroed before it passed it on
// (lib/fuse_lowlevel.c:_do_opendir). A caller that did set one would lose it
// silently, so that is refused, until the types change (F440 slice b) and
// the question cannot be asked.
absl::StatusOr<OpenReply> ToOpenReply(const fuse_file_info &fi) {
  RET_CHECK(!fi.direct_io && !fi.keep_cache && !fi.cache_readdir &&
            !fi.nonseekable && !fi.noflush && !fi.parallel_direct_writes)
      << "an open flag OpenReply does not carry";
  OpenReply open{.fh = fi.fh};
  if (fi.backing_id > 0) open.backing_id = fi.backing_id;
  return open;
}

// `param` as an entry. Its timeouts are doubles of seconds, which dcfs
// fills only with zero and infinity (absl::ToDoubleSeconds of
// kKernelCacheTimeout or a writer's zero), which absl::Seconds turns back
// exactly.
EntryReply ToEntryReply(const fuse_entry_param &param) {
  return {.nodeid = param.ino,
          .generation = param.generation,
          .attr = param.attr,
          .entry_timeout = absl::Seconds(param.entry_timeout),
          .attr_timeout = absl::Seconds(param.attr_timeout)};
}

}  // namespace

absl::Status FuseRequest::ReplyOpen(const fuse_file_info &fi) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  ASSIGN_OR_RETURN(OpenReply open, ToOpenReply(fi));
  return SendBody(EncodeOpen(open), "fuse_reply_buf (open)");
}

absl::Status FuseRequest::ReplyCreate(const fuse_entry_param &entry,
                                      const fuse_file_info &fi) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  ASSIGN_OR_RETURN(OpenReply open, ToOpenReply(fi));
  return SendBody(EncodeCreate(ToEntryReply(entry), open),
                  "fuse_reply_buf (create)");
}

absl::Status FuseRequest::ReplyWrite(size_t count) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  absl::Status st =
      ReplyOutcomeToStatus(-fuse_reply_write(*req_, count), "fuse_reply_write");
  req_ = std::nullopt;
  return st;
}

absl::Status FuseRequest::ReplyLseek(off_t offset) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  absl::Status st = ReplyOutcomeToStatus(-fuse_reply_lseek(*req_, offset),
                                         "fuse_reply_lseek");
  req_ = std::nullopt;
  return st;
}

absl::Status FuseRequest::ReplyIoctl(int result, std::string_view buf) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  // A negative result is the caller's errno, as ReplyErrno's (errno_sent).
  if (result < 0) errno_sent_ = -result;
  absl::Status st = ReplyOutcomeToStatus(
      -fuse_reply_ioctl(*req_, result, buf.data(), buf.size()),
      "fuse_reply_ioctl");
  req_ = std::nullopt;
  return st;
}

absl::Status FuseRequest::PassthroughClose(int backing_id) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  // fuse_passthrough_close() passes the underlying ioctl()'s return straight
  // through, so a negative result here means -1 with errno set, not -errno.
  if (fuse_passthrough_close(*req_, backing_id) < 0) {
    return ErrnoToStatus(errno, "fuse_passthrough_close");
  }
  return absl::OkStatus();
}

namespace {

// The thread that sent the request `ctx` describes, or nullopt for the pid 0
// the kernel sends for a caller outside the pid namespace dcfs mounted in
// (fuse_request_init's pid_nr_ns, fs/fuse/req.c:13 (Linux v7.3-rc7)), which
// names no process.
std::optional<pid_t> CallerPid(const fuse_ctx &ctx) {
  if (ctx.pid == 0) return std::nullopt;
  return ctx.pid;
}

// Which of `wanted` `proc`, the status of thread `pid`, shows for `uid`, the
// request's. /proc shows the task's objective credentials, and its
// capabilities in its own user namespace. They are the caller's only where
// they are the ones the request came with (a kernel caller acting with
// overridden credentials, nfsd for a client, shows its own fsuid there, not
// the request's), and count only in dcfs's user namespace, which is the init
// user namespace (main.cc refuses to start in any other), where capable()
// and, for an inode of any ids, kernel/capability.c:capable_wrt_inode_uidgid
// (Linux v7.3-rc7) ask for them. The namespace is looked up
// only for a nonempty answer.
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

// Whether `proc` shows CAP_FSETID for `uid` (CapabilitiesShown), as
// setattr_should_drop_suidgid's capable(CAP_FSETID) asks for it (fs/attr.c:75
// (Linux v7.3-rc7)).
absl::StatusOr<bool> CapFsetidShown(const ProcDir &proc_dir,
                                    const absl::StatusOr<ProcCredentials> &proc,
                                    pid_t pid, uid_t uid) {
  CapabilitySet fsetid;
  fsetid.Add(CAP_FSETID);
  ASSIGN_OR_RETURN(CapabilitySet shown,
                   CapabilitiesShown(proc_dir, proc, pid, uid, fsetid));
  return shown.Has(CAP_FSETID);
}

// Whether `proc` shows CAP_FSETID for `uid` in a user namespace of its own,
// not dcfs's, that maps the inode's owner and group: what
// capable_wrt_inode_uidgid (kernel/capability.c:490-497 (Linux v7.3-rc7))
// counts beyond the init namespace's capability (CapFsetidShown). A caller in
// dcfs's own namespace is false here: the answer for that namespace comes from
// CapFsetidShown for a chown or an access ACL's set, which
// SetCapFsetidWrtInode asks first, and from
// the kernel's FATTR_KILL_SUIDGID for a truncate or write.
absl::StatusOr<bool> NamespacedCapFsetidShownOver(
    const ProcDir &proc_dir, const absl::StatusOr<ProcCredentials> &proc,
    pid_t pid, uid_t uid, uid_t file_uid, gid_t file_gid) {
  RETURN_IF_ERROR(proc.status());
  if (proc->fsuid != uid) return false;
  if (!proc->cap_effective.Has(CAP_FSETID)) return false;
  ASSIGN_OR_RETURN(bool shared, proc_dir.SharesMyUserNamespace(pid));
  if (shared) return false;
  return proc_dir.MapsUidAndGid(pid, file_uid, file_gid);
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
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  const fuse_ctx *ctx = fuse_req_ctx(*req_);
  Credentials caller{
      .uid = ctx->uid, .gid = ctx->gid, .groups = {}, .umask = ctx->umask};
  std::optional<pid_t> pid = CallerPid(*ctx);
  if (!pid.has_value()) {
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
  // Root's calls keep every capability (backing.cc's AsCaller): it asks for
  // none, which spares it the lookup of the namespace, unless `root_too`.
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
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  // Its one caller reads only for a caller /proc showed CAP_SYS_ADMIN for
  // (DirCacheFS::StopBacking), which a pid-0 caller never is
  // (CallerWithItsCapabilities vouches for none of its capabilities).
  std::optional<pid_t> pid = CallerPid(*fuse_req_ctx(*req_));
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

absl::StatusOr<bool> FuseRequest::CallerCapFsetid(
    const ProcDir &proc_dir,
    std::optional<std::pair<uid_t, gid_t>> over_owner_group) const {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  // The request carries no capabilities (fuse_ctx has the ids, the pid and
  // the umask), so only /proc can vouch for CAP_FSETID; a kernel that sent
  // its own verdict would make this exact (docs/plan/notes/kernel-patches.md,
  // row 4).
  const fuse_ctx *ctx = fuse_req_ctx(*req_);
  std::optional<pid_t> pid = CallerPid(*ctx);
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
          ? NamespacedCapFsetidShownOver(proc_dir, proc, *pid, ctx->uid,
                                         over_owner_group->first,
                                         over_owner_group->second)
          : CapFsetidShown(proc_dir, proc, *pid, ctx->uid);
  if (shown.ok()) return *shown;
  // Rate limited: one per request while it lasts.
  LOG_EVERY_N_SEC(WARNING, 60)
      << "pid " << *pid << ": CAP_FSETID unverifiable (" << shown.status()
      << "); taken as absent";
  return false;
}

absl::Status FuseRequest::ReplyErrno(int errnum) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  errno_sent_ = errnum;
  absl::Status st =
      ReplyOutcomeToStatus(-fuse_reply_err(*req_, errnum), "fuse_reply_err");
  req_ = std::nullopt;
  return st;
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
  if (!req_.has_value()) return;
  absl::Status reply_s = ReplyFailure(status);
  // The same policy as above: a reply the kernel no longer waits for
  // (ReplyOutcomeToStatus) is not produced by dcfs.
  LOG_IF(ERROR, ProducedByDcfs(reply_s))
      << "Failed to reply with failure: " << reply_s;
}

absl::Status FuseRequest::ReplyBuf(std::string_view buf) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  absl::Status st = ReplyOutcomeToStatus(
      -fuse_reply_buf(*req_, buf.data(), buf.size()), "fuse_reply_buf");
  req_ = std::nullopt;
  return st;
}

absl::Status FuseRequest::ReplyXattrSize(size_t size) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  absl::Status st =
      ReplyOutcomeToStatus(-fuse_reply_xattr(*req_, size), "fuse_reply_xattr");
  req_ = std::nullopt;
  return st;
}

absl::Status FuseRequest::ReplyDirs(std::span<FuseDirEntry> entries,
                                    size_t maxsize) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  absl::FixedArray<char> buf(maxsize);
  size_t used = AppendDirEntries(*req_, buf.data(), buf.size(), entries);
  return ReplyBuf(std::string_view(buf.data(), used));
}

absl::Status FuseRequest::ReplyDirsPlus(std::span<FuseDirEntryPlus> entries,
                                        size_t maxsize) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  absl::FixedArray<char> buf(maxsize);
  size_t used = AppendDirEntriesPlus(*req_, buf.data(), buf.size(), entries);
  return ReplyBuf(std::string_view(buf.data(), used));
}

absl::Status FuseRequest::ReplyStatfs(const struct statvfs &stbuf) {
  RET_CHECK(req_.has_value()) << "FuseRequest already replied";
  absl::Status st = ReplyOutcomeToStatus(-fuse_reply_statfs(*req_, &stbuf),
                                         "fuse_reply_statfs");
  req_ = std::nullopt;
  return st;
}

void FuseRequest::ReplyNone() {
  if (!req_.has_value()) {
    LOG(ERROR) << "FuseRequest already replied: no second fuse_reply_none";
    return;
  }
  fuse_reply_none(*req_);
  req_ = std::nullopt;
}

}  // namespace dcfs
