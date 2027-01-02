// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests that change what is recorded of one object: SETATTR, SETXATTR,
// REMOVEXATTR and IOCTL.

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>  // FS_IOC_*, RENAME_*
#include <linux/fuse.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/dir_cache_fs_internal.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_holds.h"
#include "dcfs/forwarded_ioctls.h"
#include "dcfs/fuse_request.h"
#include "dcfs/held.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"

namespace dcfs {

namespace {

// Whether the flags that a FS_IOC_SETFLAGS was sent, `wanted`, change `fd`'s
// FS_CASEFOLD_FL.
absl::StatusOr<bool> ChangesCasefold(const FileDescriptor &fd,
                                     std::string_view wanted)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(std::string current,
                   IoctlFd(fd, FS_IOC_GETFLAGS, "", sizeof(int)));
  return ((InodeFlagsIn(wanted) ^ InodeFlagsIn(current)) & FS_CASEFOLD_FL) != 0;
}

// After an ioctl set the flags of `fd`, `id`'s, or failed to, under `mutation`;
// `ioctl_flags` are the request's. If another change overlaps, which may be of
// the flags too, they are unknown.
void LearnFlagsSet(Context &ctx, Request &request, const Mutation &mutation,
                   InodeId id, const FileDescriptor &fd,
                   unsigned int ioctl_flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if ((ioctl_flags & FUSE_IOCTL_DIR) == 0) return;
  ctx.keeps_atime.erase(id);
  LearnAtimeFlag(ctx, request, id, fd, [&] { return mutation.Owns(id); });
}

constexpr std::string_view kAclAccessXattrs[] = {kAclAccessXattr};

// The side-effect xattrs a Setattr of `update` may change: the access ACL
// for a chmod, and on NFS for a chown, by which the server may change its list.
std::span<const std::string_view> XattrsChangedBySetattr(
    const BackingFilesystem &filesystem, const AttrUpdate &update) {
  if (update.request.changes.mode ||
      (filesystem.nfs4_acls && (RunsAChown(update) || update.kill_priv))) {
    return kAclAccessXattrs;
  }
  return {};
}

// ... and those it can only remove: security.capability for a chown, a truncate
// or a write's removal.
std::span<const std::string_view> XattrsRemovedBySetattr(
    const AttrUpdate &update) {
  if (RunsAChown(update) || update.request.changes.size ||
      update.remove_capability) {
    return kXattrsRemovedByWrite;
  }
  return {};
}

// The side-effect xattrs that a forwarded ioctl `cmd` may change.
std::span<const std::string_view> XattrsChangedByIoctl(
    const BackingFilesystem &filesystem, unsigned int cmd) {
  if (cmd == FS_IOC_SETFLAGS) return filesystem.xattrs_of_flags;
  return {};
}

}  // namespace

absl::StatusOr<StatFields> DirCacheFS::OwnerNow(Request &request, InodeId id,
                                                const CachedAttr &row) {
  if (row.valid) return row.st;
  ASSIGN_OR_RETURN(ReplyAttr now,
                   FreshAttr(request, id, ReplyAttr{.attr = row}));
  return now.attr.st;
}

void DirCacheFS::NoteXattrRemoved(InodeId id, std::string_view name) {
  Held<BackingFile> file = open_files_.FileOf(id);
  if (name != kCapabilityXattr || file == nullptr || file->writable_refs == 0) {
    return;
  }
  file->capability_removed = true;
}

namespace {

// Whether `after`, the times read after a set that failed, still has the ctime
// of `before`: what an inode takes, it takes with a new ctime (fs/attr.c:
// setattr_copy, Linux v6.18), so then it took nothing. False too where that is
// not known. Read, not pinned: a time that the backing took from a set that
// failed would lose to dcfs's later one; no fault of ours makes it do so.
bool SameCtime(absl::optional_ref<const StatxTimeSet> after,
               absl::optional_ref<const StatxTimeSet> before) {
  // No row's ctime is InfinitePast.
  constexpr StatxTimeSet kNotKnown = {.atime = absl::InfinitePast(),
                                      .mtime = absl::InfinitePast(),
                                      .ctime = absl::InfinitePast()};
  return before.has_value() && after.value_or(kNotKnown).ctime == before->ctime;
}

// Whether `update` sets an access time, explicitly or to now.
bool SetsAtime(const AttrUpdate &update) {
  return update.request.changes.atime || update.request.changes.atime_now;
}

bool SetsMtime(const AttrUpdate &update) {
  return update.request.changes.mtime || update.request.changes.mtime_now;
}

// Whether `update` is a truncate that carries FATTR_KILL_SUIDGID.
// Not where the server decides: the NFS client leaves the bits to it, and a
// Linux one keeps them at a truncate (fs/nfs/inode.c:nfs_setattr,
// fs/nfsd/vfs.c:nfsd_sanitize_attrs, Linux v6.18; nfs_acl_test).
// Pinned: NfsFactsTest.ATruncateKeepsSetuidOnTheServer
bool TruncateKillsSuidgid(const BackingFilesystem &filesystem,
                          const AttrUpdate &update) {
  if (filesystem.checks_the_requester) return false;
  return update.request.changes.size && update.request.changes.kill_suidgid;
}

// Whether `request`, which sets a size, is made as a truncate(2). Else it is an
// ftruncate(2), which moves the mtime of a size that stays too: one with a
// handle, nfsd's, with an mtime of now (fs/nfsd/vfs.c:__nfsd_setattr, Linux
// v6.18), and one to 0 of an open file, maybe an O_TRUNC's. Not where the
// server decides (`filesystem_checks_caller`), which is asked as the caller.
// Pinned: NfsFactsTest.AWriterWhoIsNotTheOwnerTruncatesAndSetsTheMtimeToNow
// Pinned: NameCallsFactsTest.AnFtruncateToTheSizeThatAFileHasSetsItsMtime
// Read, not pinned: if an O_TRUNC came before its OPEN or said a size, it would
// leave the times of a file that has that size (per_open_flags_test, through
// dcfs, would then fail).
bool IsTruncateByPath(const SetattrRequest &request,
                      bool filesystem_checks_caller, bool is_open) {
  if (!request.changes.size || request.fh.has_value()) return false;
  if (filesystem_checks_caller) return true;
  return !request.changes.mtime_now && (request.size != 0 || !is_open);
}

// The write descriptor that `file`, if it is open, has for an ftruncate(2),
// which `request` is if it sets a size and says a handle.
absl::optional_ref<const FileDescriptor> WriterFor(
    const SetattrRequest &request, const BackingFile *absl_nullable file) {
  if (!request.changes.size || !request.fh.has_value() || file == nullptr ||
      !file->write_fd.has_value()) {
    return std::nullopt;
  }
  return *file->write_fd;
}

// A SETATTR that removes privilege (AttrUpdate::kill_priv) clears what
// the caller's write would, which depends on CAP_FSETID in the caller's own
// user namespace too: setgid stays for a holder over the inode's owner and
// group, as natively (docs/design.md, "Caller credentials"). An
// unverifiable caller is taken as lacking it, the safe side, and `proc` is
// the daemon's /proc. `st` is the
// owner and group read before (cached, or fresh for a removed object);
// SetAttrFd decides on a fresh read of the group, so a backing chown in between
// could make them disagree, which only keeps or clears setgid by the older ids,
// as the kernel's own check races a chown.
absl::Status SetCapFsetidOverInode(const FuseRequest &req, const ProcDir &proc,
                                   const AttrUpdate &update,
                                   const StatFields &st, Credentials &caller) {
  if (!update.kill_priv) return absl::OkStatus();
  ASSIGN_OR_RETURN(
      caller.cap_fsetid_over_inode,
      req.CallerHasNamespacedCapFsetidOver(proc, st.st_uid, st.st_gid));
  return absl::OkStatus();
}

// Fills Credentials::cap_fsetid_wrt_inode: whether the caller holds
// CAP_FSETID over an inode of owner and group `st`, in the init user
// namespace or in its own one that maps them, as the kernel's
// capable_wrt_inode_uidgid asks (docs/design.md, "Caller credentials"). An
// unverifiable caller and `st` are taken as for SetCapFsetidOverInode.
absl::Status SetCapFsetidWrtInode(const FuseRequest &req, const ProcDir &proc,
                                  const StatFields &st, Credentials &caller) {
  ASSIGN_OR_RETURN(caller.cap_fsetid_wrt_inode, req.CallerHasCapFsetid(proc));
  if (caller.cap_fsetid_wrt_inode) return absl::OkStatus();
  ASSIGN_OR_RETURN(
      caller.cap_fsetid_wrt_inode,
      req.CallerHasNamespacedCapFsetidOver(proc, st.st_uid, st.st_gid));
  return absl::OkStatus();
}

// What SetAttr asks of `req`'s caller for a chmod
// (NamespacedCapabilitiesOver), of `proc`. Refers to both.
auto InItsOwnNamespace(const FuseRequest &req ABSL_ATTRIBUTE_LIFETIME_BOUND,
                       const ProcDir &proc ABSL_ATTRIBUTE_LIFETIME_BOUND) {
  return [&req, &proc](uid_t uid, gid_t gid) {
    return req.CallerModeCapabilitiesOver(proc, uid, gid);
  };
}

// A SETATTR that runs a chown (RunsAChown) runs it with CAP_FSETID
// exactly where the caller holds it over the inode, as a native chown asks
// (fs/attr.c:setattr_should_drop_sgid (Linux v7.3-rc7)), and root's without
// CAP_FOWNER where it is shown to hold none over the inode: a caller of another
// uid runs with its own anyway, but root's has the daemon's for what the kernel
// asked before it sent the request, and it does not ask this. Unknown is taken
// as held here (F3193): where dcfs runs in a pid namespace of its own, that is
// every root outside it, the machine's too.
// Pinned: SetidFactsTest.ARootChownOfNothingClearsSetuidAndSetgidByTheGroupRule
// Pinned: SetidFactsTest.AChownOfNothingAtBobsFsuidWithCapFsetidKeepsSetgid
absl::Status SetCapabilitiesForChown(const FuseRequest &req,
                                     const ProcDir &proc,
                                     const AttrUpdate &update,
                                     const StatFields &st,
                                     Credentials &caller) {
  if (!RunsAChown(update)) return absl::OkStatus();
  caller.lacks_cap_fowner =
      caller.uid == 0 &&
      req.CallerIsShownWithout(proc, CAP_FOWNER, st.st_uid, st.st_gid);
  return SetCapFsetidWrtInode(req, proc, st, caller);
}

}  // namespace

// A setxattr of the access ACL runs with CAP_FSETID exactly where the caller
// holds it over the inode, as a native one asks: the backing filesystem
// clears setgid for a caller outside the file's group without it
// (fs/posix_acl.c:posix_acl_update_mode (Linux v7.3-rc7);
// SetXattr). The FUSE side's own verdict,
// FUSE_SETXATTR_ACL_KILL_SGID, needs FUSE_SETXATTR_EXT, which libfuse 3.18.2
// would not hand over (lib/fuse_lowlevel.c:_do_setxattr; kernel_facts_test's
// FuseAclFactsTest). No other xattr's set changes the mode.
// Pinned: SetidFactsTest.AnAccessAclClearsSetgidOutsideTheGroupWithoutCapFsetid
// Pinned: SetidFactsTest.ANamespacedCapFsetidNeedsBothIdsMapped
absl::Status DirCacheFS::SetCapFsetidForAcl(Request &request,
                                            const FuseRequest &req, InodeId id,
                                            const CachedAttr &row,
                                            Credentials &caller) {
  ASSIGN_OR_RETURN(StatFields now, OwnerNow(request, id, row));
  return SetCapFsetidWrtInode(req, opts_.proc_dir, now, caller);
}

absl::Status DirCacheFS::Setattr(Request &state, FuseRequest &req, InodeId id,
                                 const SetattrRequest &request) {
  if (IsStub(id)) return RefuseStub(req, id, "setattr");
  Held<BackingFile> file = open_files_.FileOf(id);
  AttrUpdate update{
      .request = request,
      .filesystem_checks_caller = ctx_.filesystem.checks_the_requester,
      .truncates_by_path =
          IsTruncateByPath(request, ctx_.filesystem.checks_the_requester,
                           /*is_open=*/file != nullptr),
      .writer = WriterFor(request, file.get())};
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  // Whether the REMOVEXATTR of security.capability came right before this
  // SETATTR (BackingFile::capability_removed): consumed by this SETATTR,
  // whatever it sets.
  bool capability_removed =
      file != nullptr && std::exchange(file->capability_removed, false);
  // A SETATTR that sets nothing is a chown(path, -1, -1) or the kernel's
  // privilege removal before a write (fuse_setattr drops the mode under
  // FUSE_CAP_HANDLE_KILLPRIV_V2, fs/fuse/dir.c:2340-2342 (Linux v7.3-rc7)),
  // which always comes while the file is open for writing; then only the
  // caller's system call tells them apart (docs/design.md, "Caller
  // credentials").
  // Pinned: CapabilityRemovalFactsTest.AChangeGoesOnIfTheRemovalIsNotSupported
  bool write_removal = SetsNothing(update) && holds_.IsWriting(id) &&
                       !req.CallerIsShownInAChownOfNobodyNew(opts_.proc_dir);
  if (write_removal) {
    // Only a write's removal right after the kernel's of security.capability
    // may come from a writer holding CAP_FSETID, whose bits stay.
    // docs/design.md ("Caller credentials", "Setuid and setgid on writes") says
    // why.
    bool keeps_bits = false;
    if (capability_removed) {
      ASSIGN_OR_RETURN(keeps_bits, req.CallerHasCapFsetid(opts_.proc_dir));
    }
    // Any other is a writer's without CAP_FSETID: setuid and setgid go as its
    // write would take them, not by a chown, which a non-owner may not make.
    update.kill_priv = !keeps_bits;
    update.remove_capability = true;
  }
  // A truncate carries FATTR_KILL_SUIDGID (AttrChanges::kill_suidgid)
  // exactly when the caller lacks CAP_FSETID, the kernel's own
  // capable(CAP_FSETID) (fuse_do_setattr, fs/fuse/dir.c:2241-2243 (Linux
  // v7.3-rc7)): then setuid and setgid go as that caller's write would take
  // them, whatever its uid, by the truncate itself (backing.cc:
  // TruncateClearsSuidgid).
  // Pinned: FuseRequestFactsTest.ATruncateCarriesKillSuidgidOnlyWithoutCapFsetid
  if (TruncateKillsSuidgid(ctx_.filesystem, update)) update.kill_priv = true;
  if (auto it = removed_.Find(id); it != removed_.end()) {
    return SetattrRemoved(state, req, id, it->second, update, caller);
  }

  // Confirm this nodeid still has a row before changing anything (a
  // missing row is a stale nodeid: ESTALE, see RequireAttr). Which handle the
  // request says is not looked at: identity here is by inode, and SetAttr
  // reopens the inode by its file handle for whatever access each change needs,
  // but for an ftruncate(2) where there is a write descriptor (WriterFor).
  ASSIGN_OR_RETURN(CachedAttr current, RequireAttr(id));
  if (update.kill_priv || RunsAChown(update)) {
    ASSIGN_OR_RETURN(StatFields now, OwnerNow(state, id, current));
    RETURN_IF_ERROR(
        SetCapFsetidOverInode(req, opts_.proc_dir, update, now, caller));
    RETURN_IF_ERROR(
        SetCapabilitiesForChown(req, opts_.proc_dir, update, now, caller));
  }

  // Phase 1 of the write-through rule (see backing.cc's file comment):
  // mark the cached attributes, and the xattrs the backing filesystem
  // changes as a side effect, unknown before the syscall(s) below, so a
  // crash before phase 3 leaves "unknown" -- repopulated on the next
  // access -- rather than ever reporting stale data as current.
  std::vector<std::string_view> read_back;
  const SideEffectXattrs side_effects{
      .changed = XattrsChangedBySetattr(ctx_.filesystem, update),
      .removed = XattrsRemovedBySetattr(update),
      .forgotten = &read_back};
  // An explicit access time on a directory or symlink replaces the stamp
  // dcfs keeps in the cache for it, earlier or not: phase 1 drops it with
  // the attributes it makes unknown (BeginAtimeSet), so that whatever phase
  // 3 does (it may roll back), the next record of the attributes is the
  // backing filesystem's (a kept stamp would win over an earlier explicit
  // time: kKeepStamp). Where the backing did not take the time (the syscall
  // never ran, or failed and left the inode alone), RestoreStamp puts it back.
  ASSIGN_OR_RETURN(Mutation mutation,
                   SetsAtime(update) ? BeginAtimeSet(ctx_, id, side_effects)
                                     : BeginAttrChange(ctx_, id, side_effects));
  // This may be a chown. (Nobody learns of the owner from here to its end:
  // LetSourceStamp.)
  ctx_.owner_is_mapped.erase(id);

  // Phase 2: the syscall(s) themselves.
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status set_status = SetAttr(ctx_, state, mutation, caller, id, update,
                                    InItsOwnNamespace(req, opts_.proc_dir));
  // Model: AttrChangeSyscall.
  MutationReturned(mutation, set_status, /*journaled=*/false);
  if (!set_status.ok()) {
    mutation.End();
    RestoreStampUnlessTaken(state, id, update, current);
    return AfterFailedSet(state, id, std::move(set_status));
  }
  if (SetsMtime(update)) NamesChanged({id});

  // Phase 3, at most one transaction (row F1513; AttrChangePhase3), then
  // the reply; a failure is logged, never replied (audit-races F7).
  struct statx stx =
      AttrChangePhase3(state, mutation, id, OpenFdOf(id), read_back, "Setattr");
  return ReplyAfterSet(state, req, id, stx);
}

absl::Status DirCacheFS::ReplyAfterSet(Request &request, FuseRequest &req,
                                       InodeId id, const struct statx &stx) {
  absl::StatusOr<EntryReply> entry = EntryAfterPhase2(request, id, stx);
  if (!entry.ok()) return DropAfterChange(id, "Setattr", entry.status());
  return req.ReplyAttr(entry->attr, entry->attr_timeout);
}

absl::Status DirCacheFS::DropAfterChange(InodeId id, std::string_view op,
                                         absl::Status status) const {
  DropKernelAttrs(std::to_array({id}), op);
  return status;
}

void DirCacheFS::RestoreStamp(InodeId id, const AttrUpdate &update,
                              const CachedAttr &before) {
  if (!SetsAtime(update) || !before.times.has_value()) return;
  NoteBestEffort("restore of the access-time stamp after a failed set",
                 RestoreAtimeStamp(ctx_, id, before.times->atime));
}

void DirCacheFS::RestoreStampUnlessTaken(Request &request, InodeId id,
                                         const AttrUpdate &update,
                                         const CachedAttr &before) {
  if (!SetsAtime(update)) return;
  absl::StatusOr<struct statx> stx = StatNode(ctx_, request, id);
  NoteBestEffort("stat after a failed set of an access time", stx.status());
  if (stx.ok() && SameCtime(StatxTimes(*stx), before.times)) {
    RestoreStamp(id, update, before);
  }
}

absl::Status DirCacheFS::AfterFailedSet(Request &request, InodeId id,
                                        absl::Status set_status) {
  // Best effort: refresh right away rather than leaving the row "unknown"
  // until whatever the next access happens to be, but a failure here must
  // never shadow `set_status`, which is what actually gets reported.
  // (A side-effect xattr stays unknown, for its next reader.)
  NoteBestEffort("refresh after a failed set", RefreshAttrs(ctx_, request, id));
  return set_status;
}

absl::Status DirCacheFS::AfterFailedIoctl(Request &request, InodeId id,
                                          const FileDescriptor &fd,
                                          Mutation &mutation,
                                          absl::Status status) {
  bool has_row = !removed_.Contains(id);
  if (!has_row) return DropAfterChange(id, "Ioctl", std::move(status));
  // Best effort: a refresh, as a fill, after End().
  mutation.End();
  NoteBestEffort("refresh after a failed ioctl",
                 RefreshAttrsFromFd(ctx_, request, id, fd));
  return status;
}

absl::Status DirCacheFS::SetattrRemoved(Request &request, FuseRequest &req,
                                        InodeId id, RemovedFile &removed,
                                        const AttrUpdate &update,
                                        Credentials &caller) {
  // No phase 1 or 3: nothing about a removed object is cached, in the
  // database or in the record (whose every read goes to the descriptor) but
  // the access time the record keeps, so there is nothing to mark unknown or
  // record, and a crash loses nothing that could be stale (the record is in
  // memory only). The change still moves the fill guards of `id`.
  ASSIGN_OR_RETURN(ReplyAttr before, RequireAttrOrRemoved(request, id));
  RETURN_IF_ERROR(SetCapFsetidOverInode(req, opts_.proc_dir, update,
                                        before.attr.st, caller));
  RETURN_IF_ERROR(SetCapabilitiesForChown(req, opts_.proc_dir, update,
                                          before.attr.st, caller));
  InodeId ids[] = {id};
  Mutation mutation = BeginGuardsOnly(ctx_, ids);
  BackingCall(request, "SetAttrFd");
  absl::Status set = SetAttrFd(mutation, caller, *removed.fd, update,
                               InItsOwnNamespace(req, opts_.proc_dir));
  if (!set.ok()) {
    // A refused set leaves the time as it was: the stamp stays.
    absl::StatusOr<ReplyAttr> after = RequireAttrOrRemoved(request, id);
    LogIfFailed(after, "whether a failed set took the time: taken for yes");
    if (SetsAtime(update) &&
        !SameCtime(after.value_or(ReplyAttr{}).attr.times, before.attr.times)) {
      AnswerMark mark(ctx_.answers, id);
      removed.row.times = std::nullopt;
    }
    return DropAfterChange(id, "Setattr", std::move(set));
  }
  // The program's own time, or now: the source's is it.
  if (SetsAtime(update)) {
    AnswerMark mark(ctx_.answers, id);
    removed.row.times = std::nullopt;
  }
  absl::StatusOr<ReplyAttr> fresh = RequireAttrOrRemoved(request, id);
  absl::StatusOr<struct stat> st =
      fresh.ok() ? StatOf(*fresh) : absl::StatusOr<struct stat>(fresh.status());
  if (!st.ok()) return DropAfterChange(id, "Setattr", st.status());
  return req.ReplyAttr(*st, ReplyTimeoutFor(request, id, *fresh));
}

absl::StatusOr<Mutation> DirCacheFS::BeginChangeOfXattr(
    InodeId id, std::string_view name,
    std::vector<std::string_view> &read_back) {
  // A derived one has no record to forget, but what dcfs made of it does: the
  // attributes, and the ACL that the kernel checks.
  if (IsDerivedXattr(ctx_.filesystem, name)) {
    return BeginAttrChange(
        ctx_, id,
        {.changed = kAclAccessXattrs, .removed = {}, .forgotten = &read_back});
  }
  if (auto other = OtherNameOfXattr(ctx_.filesystem, name)) {
    read_back.push_back(*other);
  }
  return BeginXattrChange(ctx_, id, name);
}

absl::Status DirCacheFS::Setxattr(Request &request, FuseRequest &req,
                                  InodeId id, std::string_view name,
                                  std::string_view value, int flags) {
  if (IsStub(id)) return RefuseStub(req, id, "setxattr");
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // A removed object (step 23.2; see Setattr): through its descriptor.
    ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
    // Only the access ACL's set needs the object's ids (its CAP_FSETID).
    if (name == kAclAccessXattr) {
      ASSIGN_OR_RETURN(ReplyAttr before, RequireAttrOrRemoved(request, id));
      absl::Status fsetid =
          SetCapFsetidForAcl(request, req, id, before.attr, caller);
      RETURN_IF_ERROR(fsetid);
    }
    InodeId ids[] = {id};
    Mutation mutation = BeginGuardsOnly(ctx_, ids);
    BackingCall(request, "SetXattrFd");
    absl::Status set =
        SetXattrFd(mutation, caller, *it->second.fd, name, value, flags);
    if (!set.ok()) return DropAfterChange(id, "Setxattr", std::move(set));
    // As below.
    DropKernelAttrs(std::to_array({id}), "Setxattr");
    return req.ReplyErrno(0);
  }
  // Missing row -> ESTALE; see RequireAttr().
  ASSIGN_OR_RETURN(CachedAttr current, RequireAttr(id));
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  absl::Status asked =
      name == kAclAccessXattr
          ? SetCapFsetidForAcl(request, req, id, current, caller)
          : absl::OkStatus();
  RETURN_IF_ERROR(asked);

  // Phase 1: mark this one xattr unknown, not the whole set (see
  // ForgetXattr), and the attributes (setxattr(2) bumps ctime).
  std::vector<std::string_view> read_back;
  ASSIGN_OR_RETURN(Mutation mutation, BeginChangeOfXattr(id, name, read_back));

  // Phase 2: the backing syscall, reusing this inode's shared backing fd
  // (see the BackingFile map) if one is already open. XATTR_CREATE/
  // XATTR_REPLACE in `flags`, and EPERM for "user." on a symlink or
  // special file, pass straight through from the real syscall.
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::StatusOr<XattrReadBack> stored = SetXattr(
      ctx_, request, mutation, caller, id, name, value, flags, OpenFdOf(id));
  // Model: AttrChangeSyscall.
  MutationReturned(mutation, stored.status(), /*journaled=*/true);
  if (!stored.ok()) {
    mutation.End();
    // `name` stays unknown (the syscall may or may not have changed it),
    // for the next reader to resolve; the attributes are refreshed as a
    // best effort, as Setattr does on its own phase-2 failure.
    NoteBestEffort("refresh after a failed setxattr",
                   RefreshAttrsOf(request, id));
    return stored.status();
  }

  // Phase 3, one transaction (row F1513; AttrChangePhase3): what the
  // backing filesystem actually stored, read back right after the set --
  // not `value`, which it may have stored differently or not at all (see
  // XattrReadBack) -- and the ctime (and, for an ACL, mode) change
  // setxattr(2) causes (phase 1 marked the attributes unknown for it,
  // above). If the read-back failed, `name` stays unknown. Also left
  // unknown if another mutation of `id` overlapped this one.
  NoteXattrReadFailure("Setxattr", id, name, stored->status());
  AttrChangePhase3(
      request, mutation, id, std::nullopt, read_back, "Setxattr", [&] {
        if (!stored->ok()) return absl::OkStatus();
        return RecordPhase3Xattr(ctx_, mutation, id, name, **stored);
      });
  // Read, not pinned: nothing rests on it
  // The kernel marks the ctime stale without moving the attr_version
  // (fs/fuse/xattr.c:fuse_setxattr's fuse_update_ctime, Linux v7.3-rc7), and
  // an ACL may change the mode: dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change).
  DropKernelAttrs(std::to_array({id}), "Setxattr");
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Removexattr(Request &request, FuseRequest &req,
                                     InodeId id, std::string_view name) {
  if (IsStub(id)) return RefuseStub(req, id, "removexattr");
  // Of a caller without CAP_SETFCAP, or in a chown, this is no removexattr(2)
  // but the kernel's own, before a change that may yet be refused, as a
  // non-owner's chown of a setuid file is. Answered so, the kernel sends that
  // change, which takes the capability with it.
  // Pinned: CapabilityRemovalFactsTest.AChangeGoesOnIfTheRemovalIsNotSupported
  // Pinned: CapabilityRemovalFactsTest.ARemovexattrComesFromAHolderOfCapSetfcap
  if (name == kCapabilityXattr &&
      (req.CallerIsShownWithoutAnywhere(opts_.proc_dir, CAP_SETFCAP) ||
       req.CallerIsShownInAChownOfNobodyNew(opts_.proc_dir))) {
    RETURN_IF_ERROR(RequireAttrOrRemoved(request, id).status());
    NoteXattrRemoved(id, name);
    return req.ReplyErrno(EOPNOTSUPP);
  }
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // A removed object (step 23.2; see Setattr): through its descriptor.
    ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
    InodeId ids[] = {id};
    Mutation mutation = BeginGuardsOnly(ctx_, ids);
    BackingCall(request, "RemoveXattrFd");
    absl::Status gone = RemoveXattrFd(mutation, caller, *it->second.fd, name);
    if (!gone.ok()) return DropAfterChange(id, "Removexattr", std::move(gone));
    NoteXattrRemoved(id, name);
    // As Setxattr's.
    DropKernelAttrs(std::to_array({id}), "Removexattr");
    return req.ReplyErrno(0);
  }
  // Missing row -> ESTALE; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(id).status());
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));

  // Phase 1, as Setxattr.
  std::vector<std::string_view> read_back;
  ASSIGN_OR_RETURN(Mutation mutation, BeginChangeOfXattr(id, name, read_back));

  // Phase 2: ENODATA (already removed, or never existed) passes straight
  // through from the real syscall.
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status remove_status =
      RemoveXattr(ctx_, request, mutation, caller, id, name, OpenFdOf(id));
  // Model: AttrChangeSyscall.
  MutationReturned(mutation, remove_status, /*journaled=*/true);
  if (!remove_status.ok()) {
    mutation.End();
    // As Setxattr: `name` stays unknown.
    NoteBestEffort("refresh after a failed removexattr",
                   RefreshAttrsOf(request, id));
    return absl::StatusBuilder(std::move(remove_status));
  }
  NoteXattrRemoved(id, name);

  // Phase 3, one transaction (row F1513; AttrChangePhase3): `name` absent
  // and the attributes (removexattr(2) bumps ctime), unless another
  // mutation of `id` overlapped this one: then they stay unknown. Failures
  // are logged, never replied (audit-races F7).
  AttrChangePhase3(
      request, mutation, id, std::nullopt, read_back, "Removexattr", [&] {
        return RecordPhase3Xattr(ctx_, mutation, id, name, std::nullopt);
      });
  // As Setxattr's.
  DropKernelAttrs(std::to_array({id}), "Removexattr");
  return req.ReplyErrno(0);
}

namespace {

// The Mutation of the set that the ioctl `cmd` makes of `id`: of its
// attributes, its flags being no part of the cache, and of the xattrs that go
// with them. A `removed` object has no record: it moves the guards alone.
absl::StatusOr<Mutation> BeginIoctlSet(Context &ctx, InodeId id, bool removed,
                                       unsigned int cmd) {
  InodeId ids[] = {id};
  if (removed) return BeginGuardsOnly(ctx, ids);
  return BeginAttrChange(
      ctx, id,
      {.changed = XattrsChangedByIoctl(ctx.filesystem, cmd), .removed = {}});
}

// How many bytes of its output, of `size`, the ioctl `cmd` writes that reads an
// object. The kernel copies to the caller as many as a reply has
// (fs/fuse/ioctl.c:fuse_do_ioctl, Linux v6.18), and the caller's buffer may end
// behind what its filesystem writes. FS_IOC_GETVERSION's number says a long,
// and each filesystem writes an int (fs/ext4/ioctl.c:__ext4_ioctl,
// fs/xfs/xfs_ioctl.c:xfs_file_ioctl, fs/btrfs/ioctl.c:btrfs_ioctl_getversion,
// Linux v6.18).
// Pinned: TrimLabelFactsTest.AnIoctlWritesItsTypeAndAVersionIsAnInt
size_t ReadByIoctl(unsigned int cmd, size_t size) {
  return cmd == FS_IOC_GETVERSION ? std::min(size, sizeof(int)) : size;
}

}  // namespace

absl::Status DirCacheFS::Ioctl(Request &request, FuseRequest &req, InodeId id,
                               unsigned int cmd, uint64_t arg,
                               unsigned int flags, std::string_view in,
                               size_t out_size) {
  if (IsStub(id)) return RefuseStub(req, id, "ioctl", ENOTTY);
  const ForwardedIoctl *forwarded = nullptr;
  for (const ForwardedIoctl &f : kForwardedIoctls) {
    if (f.cmd == cmd) forwarded = &f;
  }
  // Not forwarded, or from a 32-bit caller whose argument layout differs
  // (the kernel only converts the fileattr ones, which arrive native).
  if (forwarded == nullptr ||
      ((flags & FUSE_IOCTL_COMPAT) && !forwarded->same_in_compat)) {
    return req.ReplyErrno(ENOTTY);
  }

  // A real descriptor on the object: its shared backing fd if it is open
  // (a FS_IOC_GETVERSION on a file the caller opened, or the private open
  // FUSE makes for the fileattr ioctls), the removed record's (reopened),
  // or a fresh one by handle, opened as root (open_by_handle_at needs
  // CAP_DAC_READ_SEARCH) before a set switches to the caller; never a path
  // (docs/rules/design/fds-never-paths.md). Read-only is enough for every
  // command forwarded: the kernel checked a fileattr set's rights before
  // sending it (fileattr_set_prepare), and a label set's write access is to
  // the mount (mnt_want_write_file), not the descriptor.
  std::optional<FileDescriptor> opened;
  HeldFd shared = OpenFdOf(id);
  if (shared == nullptr) {
    if (auto it = removed_.Find(id); it != removed_.end()) {
      BackingCall(request, "ReopenFd");
      ASSIGN_OR_RETURN(
          opened, ReopenFd(*it->second.fd, O_RDONLY | O_NONBLOCK | O_NOCTTY));
    } else {
      RETURN_IF_ERROR(RequireAttr(id).status());
      ASSIGN_OR_RETURN(opened, OpenNode(ctx_, request, id,
                                        O_RDONLY | O_NONBLOCK | O_NOCTTY));
    }
  }
  const FileDescriptor &fd = opened.has_value() ? *opened : *shared;

  if (forwarded->effect == IoctlEffect::kReadsObject) {
    BackingCall(request, "IoctlFd");
    ASSIGN_OR_RETURN(std::string out, IoctlFd(fd, cmd, in, out_size));
    out.resize(ReadByIoctl(cmd, out.size()));
    return req.ReplyIoctl(0, out);
  }
  if (forwarded->effect == IoctlEffect::kStopsFilesystem) {
    return StopBacking(request, req, fd, arg);
  }
  if (forwarded->effect == IoctlEffect::kAddressesFilesystem) {
    // As the caller, with the capabilities /proc shows for it, root's
    // included (FilesystemIoctlFd), so that the backing's own
    // checks answer as natively: CAP_SYS_ADMIN, the mount's write access for
    // a label set, its limits on the range and the label's length.
    ASSIGN_OR_RETURN(Credentials caller,
                     req.CallerWithItsCapabilities(opts_.proc_dir));
    BackingCall(request, "IoctlFd");
    ASSIGN_OR_RETURN(IoctlAnswer answer,
                     FilesystemIoctlFd(caller, fd, cmd, in, out_size));
    // A failure's errno with the buffer as the filesystem left it, where it
    // wrote into the caller's own input (btrfs writes FITRIM's range back
    // after a failed trim; fs/fuse/ioctl.c:fuse_do_ioctl copies a reply's
    // bytes out before it returns its result). Unchanged, or output-only, it
    // goes back empty: natively an early refusal copies nothing out, and
    // dcfs's zeros would overwrite the caller's buffer.
    // Pinned: FuseRequestFactsTest.IoctlCopiesReplyBytesOutEvenOnError
    if (answer.result != 0 &&
        (in.size() < out_size || answer.out == in.substr(0, out_size))) {
      answer.out.clear();
    }
    RETURN_IF_ERROR(req.ReplyIoctl(answer.result, answer.out));
    // Replied already: the failure is returned for the request's log and its
    // end (fuse_dispatch.cc's Serve), not to be sent again.
    if (answer.result != 0) return ErrnoToStatus(-answer.result, "ioctl");
    return absl::OkStatus();
  }
  // Step 23.7 (review M1): chattr +F (FS_CASEFOLD_FL) makes an empty
  // directory case-insensitive on an ext4 with the casefold feature, and
  // dcfs's cache, whose names are bytes, would then answer lookups the
  // backing filesystem answers differently (Phase 16 refuses such
  // directories). So a SETFLAGS that changes that flag is refused,
  // EOPNOTSUPP (what a filesystem without casefold answers); the current
  // flags come from the backing file. FSSETXATTR cannot change it: its
  // xflags have no casefold bit, and the VFS keeps the other flags.
  if (cmd == FS_IOC_SETFLAGS) {
    BackingCall(request, "IoctlFd");
    ASSIGN_OR_RETURN(bool casefold, ChangesCasefold(fd, in));
    if (casefold) return req.ReplyErrno(EOPNOTSUPP);
  }
  // The set goes as the caller: the backing filesystem's own checks on the
  // caller's capabilities (ext4's journal-data flag, xfs's setuid on
  // FS_IOC_FSSETXATTR) must not see the daemon's. A FS_IOC_SETFLAGS reads
  // root's own capabilities too, for its CAP_SYS_RESOURCE alone
  // (FlagsSetFd); whether FS_IOC_FSSETXATTR should do the same for
  // CAP_FSETID is undecided (F1471: overlayfs forwards it with its mounter's
  // credentials, fs/overlayfs/inode.c:ovl_fileattr_set (Linux v7.3-rc7)).
  // Read, not pinned: nothing rests on it while F1471 is undecided.
  bool sets_flags = cmd == FS_IOC_SETFLAGS;
  ASSIGN_OR_RETURN(Credentials caller,
                   sets_flags ? req.CallerWithItsCapabilities(opts_.proc_dir)
                              : req.Caller(opts_.proc_dir));
  // A set changes the inode's flags and its ctime, and a FS_IOC_SETFLAGS maybe
  // xattrs.
  const bool removed = removed_.Contains(id);
  ASSIGN_OR_RETURN(Mutation mutation, BeginIoctlSet(ctx_, id, removed, cmd));
  BackingCall(request, "IoctlFd");
  if (!removed) ctx_.events->MutationSyscallStarting(ctx_);
  absl::StatusOr<std::string> out =
      sets_flags ? FlagsSetFd(mutation, caller, fd, in, out_size)
                 : IoctlFd(mutation, caller, fd, cmd, in, out_size);
  // Model: AttrChangeSyscall (none for a removed object).
  if (!removed) MutationReturned(mutation, out.status(), /*journaled=*/false);
  LearnFlagsSet(ctx_, request, mutation, id, fd, flags);
  if (!out.ok()) {
    return AfterFailedIoctl(request, id, fd, mutation, out.status());
  }
  if (!removed) {
    // Phase 3, one transaction (row F1513; AttrChangePhase3): the
    // attributes, read through `fd`. Failures are logged, never replied.
    AttrChangePhase3(request, mutation, id, fd,
                     XattrsChangedByIoctl(ctx_.filesystem, cmd), "Ioctl",
                     [] { return absl::OkStatus(); });
  }
  // The kernel keeps the attributes it cached of `id` after a fileattr set
  // (fs/fuse/ioctl.c:fuse_fileattr_set (Linux v7.3-rc7)), so a stat(2) right
  // after would show the ctime, and on xfs the setuid and setgid bits, from
  // before it. They are dropped before the reply, so that the caller's
  // ioctl(2) returns only once its next stat(2) asks dcfs (removed object
  // or not: the kernel's inode is the same).
  // Pinned: FuseInvalInodeFactsTest.AFileAttributeSetKeepsTheAttributes
  DropKernelAttrs(std::to_array({id}), "Ioctl");
  return req.ReplyIoctl(0, *out);
}

absl::Status DirCacheFS::StopBacking(Request &request, FuseRequest &req,
                                     const FileDescriptor &fd, uint64_t arg) {
  ASSIGN_OR_RETURN(Credentials caller,
                   req.CallerWithItsCapabilities(opts_.proc_dir));
  // The flag, read where the caller's pointer points (FUSE sends no input:
  // the command is _IOR; kernel_facts_test.cc:FuseShutdownFactsTest), and
  // only for a caller that holds CAP_SYS_ADMIN, as the backing checks it
  // before it reads the flag (kernel_facts_shutdown_test.cc). Any other
  // caller's flag goes down unread, as a null pointer, and the backing
  // answers EPERM: a read may fault in a page of a filesystem that never
  // answers, and dcfs serves on one thread. The caller waits in the ioctl,
  // so its memory is the call's.
  std::optional<uint32_t> sent;
  if (caller.capabilities.Has(CAP_SYS_ADMIN)) {
    std::array<char, sizeof(uint32_t)> flag{};
    absl::Status read = req.ReadCallerMemory(arg, flag);
    // A kernel without CONFIG_CROSS_MEMORY_ATTACH has no process_vm_readv:
    // dcfs cannot read the flag, so it does not forward the ioctl, and
    // answers what it answered before it forwarded it, ENOTTY.
    if (StatusToErrno(read) == ENOSYS) {
      if (!no_process_vm_readv_logged_.exchange(true,
                                                std::memory_order_relaxed)) {
        LOG(WARNING) << "FS_IOC_SHUTDOWN answered ENOTTY: this kernel has no "
                        "process_vm_readv(2) (CONFIG_CROSS_MEMORY_ATTACH), "
                        "with which dcfs reads the caller's flag; logged once "
                        "per run";
      }
      return req.ReplyErrno(ENOTTY);
    }
    // A memory that cannot be read at all (no such task, or a security
    // module refuses dcfs's ptrace access to it) replies that error (russ,
    // 2026-12-19). A flag the caller could not read itself (nothing mapped
    // there, a page it may not read, a flag that runs off its memory) goes
    // down as a null pointer, whose answer is the backing filesystem's own
    // for a bad pointer, and stops nothing (StopFilesystemFd).
    if (!absl::IsOutOfRange(read)) {
      RETURN_IF_ERROR(read);
      sent = std::bit_cast<uint32_t>(flag);
    }
  }
  BackingCall(request, "StopFilesystemFd");
  ASSIGN_OR_RETURN(int result, StopFilesystemFd(caller, fd, sent));
  // No bytes: natively nothing is written to the caller's u32
  // (fs/fuse/ioctl.c:fuse_do_ioctl copies only what the reply carries).
  // Pinned: FuseShutdownFactsTest.TheServerGetsOnlyThePointerAndReadsTheFlagThere
  RETURN_IF_ERROR(req.ReplyIoctl(result, ""));
  // Replied already: the failure is returned for the request's log and its
  // end (fuse_dispatch.cc's Serve), not to be sent again.
  if (result != 0) return ErrnoToStatus(-result, "ioctl");
  // A null pointer never stops (StopFilesystemFd), so a success had a flag.
  RET_CHECK(sent.has_value()) << "a stop with no flag succeeded";
  ctx_.events->BackingStopped(ctx_, *sent);
  LOG(WARNING) << "FS_IOC_SHUTDOWN (flag " << *sent
               << ") stopped the backing filesystem: dcfs serves what it has "
                  "cached and fails what reaches the backing until it is "
                  "unmounted, the backing filesystem mounted again and dcfs "
                  "started again";
  return absl::OkStatus();
}

}  // namespace dcfs
