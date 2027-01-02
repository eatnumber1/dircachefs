// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dir_cache_fs.h"

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>  // FS_IOC_*, RENAME_*
#include <linux/fuse.h>
#include <linux/stat.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cstdint>
#include <cstring>  // strerrorname_np
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/attributes.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/log/vlog_is_on.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/clock_reading.h"
#include "bedrock/credentials.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/proc_status.h"
#include "bedrock/ret_check.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/cache_mark.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_holds.h"
#include "dcfs/forwarded_ioctls.h"
#include "dcfs/fuse_init_policy.h"
#include "dcfs/fuse_request.h"
#include "dcfs/held.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_names.h"
#include "dcfs/inline_io.h"
#include "dcfs/interruption_point.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/listing_part.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mount_options.h"
#include "dcfs/mounts_below.h"
#include "dcfs/nfs4_acl.h"
#include "dcfs/open_files.h"
#include "dcfs/periodic_sync.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "dcfs/rename_plan.h"
#include "dcfs/sorted_keys.h"
#include "dcfs/time_convert.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/proc_dir.h"
#include "ringwork/co.h"
#include "ringwork/status_macros.h"

namespace dcfs {

namespace {

// libfuse's FUSE_BACKING_STACKED_OVER (include/fuse_common.h, libfuse
// 3.18.2): a backing that is itself one layer over another.
constexpr int kBackingStackedOver = 1;

// Steps the lifetime table `table` with `input` and returns its effects.
// Step refuses an input only while a hold it asked for (OpenHold) is not
// answered, and DirCacheFS asks for none yet: the table holds only the
// counts (dir_cache_fs.h, lookups_). A refusal is a broken invariant,
// logged, and changes nothing.
DaemonLifetimes::Effects StepLifetime(DaemonLifetimes &table,
                                      DaemonLifetimes::Input input) {
  absl::StatusOr<DaemonLifetimes::Effects> stepped =
      table.Step(std::move(input));
  if (stepped.ok()) return *std::move(stepped);
  LOG(ERROR) << "lifetime table: " << stepped.status();
  return DaemonLifetimes::Effects{};
}

// The inode flags (FS_*_FL) of `bytes`, what a FS_IOC_GETFLAGS answered or a
// FS_IOC_SETFLAGS was sent: the int the kernel reads and writes there, any
// byte that is missing taken as zero.
int InodeFlagsIn(std::string_view bytes) {
  std::array<char, sizeof(int)> raw{};
  absl::c_copy(bytes.substr(0, raw.size()), raw.begin());
  return std::bit_cast<int>(raw);
}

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

// A refresh made only on the way out of a failed operation, whose own error
// is what gets replied: a failure of it is logged here, where it is consumed
// (docs/style.md 1.7), at --v=1. NotFound: the row is gone, nothing to
// record.
void NoteBestEffort(std::string_view what, const absl::Status &status) {
  if (status.ok() || absl::IsNotFound(status)) return;
  VLOG(1) << what << " failed too: " << status;
}

// --- Side-effect xattrs ------------------------------------------------------
//
// The one place that lists the xattrs a backing filesystem changes as a
// side effect of an operation other than setxattr/removexattr. Phase 1 of
// each such operation marks them unknown (BeginAttrChange), and its
// phase 3 reads them back (AttrChangePhase3),
// exactly as it does the attributes the operation changes; but for one the
// operation can only remove (SideEffectXattrs's `removed`), whose
// absent record phase 1 keeps and phase 3 does not read back.
//
//  - system.posix_acl_access: any chmod of a file with an access ACL
//    rewrites the ACL to match the new mode (posix_acl_chmod,
//    fs/posix_acl.c:611: ext4, xfs, btrfs), for a SETATTR's mode. The
//    chmod dcfs makes for kill_priv (SetAttr) changes setuid and
//    setgid alone, which the ACL does not hold (__posix_acl_chmod_masq takes
//    the owner, group and other bits, fs/posix_acl.c:516-559), so it
//    rewrites the ACL as it was (an ACL left as it was is pinned; what a
//    rewrite of other mode bits writes is read, not pinned: nothing rests
//    on it, as phase 1 of any SETATTR marks the ACL unknown and phase 3
//    reads it back). system.posix_acl_default is never touched by a chmod,
//    which is read too: nothing rests on it.
//  - btrfs.compression: a FS_IOC_SETFLAGS on btrfs sets or removes it, for
//    any flags (BackingFilesystem::xattrs_of_flags).
//  - security.capability: removed by chown/chgrp (even chown(-1, -1);
//    chown_common's ATTR_KILL_PRIV, fs/open.c:816-818) and truncate
//    (do_truncate, fs/open.c:57) and by any write, fallocate or
//    copy_file_range (file_remove_privs, fs/inode.c:2406), and never added
//    by any of them (test/qemu/guest/kernel_facts_test.cc:
//    SetidFactsTest.NoChangeGivesAFileACapability). So a record of it held
//    absent stays absent across them, unforgotten (Product's ruling,
//    2026-12-14, in place of russ's "Drop it, after checking passthrough
//    paths", which the nfsd path below rules out): phase 3 of a fallocate or
//    copy_file_range into a file open for writing then has nothing to
//    record. A present or unknown one is forgotten and read back: the
//    kernel removes it through the mount first for its own syscalls
//    (fs/attr.c:setattr_prepare's REMOVEXATTR, ahead of the SETATTR,
//    write, fallocate or copy_file_range; FuseRequestFactsTest.
//    AChangeRemovesTheCapabilityThroughTheMountFirst), unless the FUSE
//    inode is S_NOSEC (SB_NOSEC comes with FUSE_CAP_HANDLE_KILLPRIV_V2;
//    set once a check found nothing, cleared by an attribute refresh or a
//    security.* setxattr through the mount), which only a capability set
//    behind dcfs's back escapes; but an nfsd truncate
//    is a SETATTR of the size with no ATTR_KILL_PRIV
//    (fs/nfsd/vfs.c:__nfsd_setattr), whose ftruncate of the backing file
//    removes it there alone
//    (formal/known_bugs/cap_kept_present_over_truncate). The nfsd truncate
//    is read, not pinned: only that known bug rests on it. (All Linux
//    v7.3-rc7.)
// Pinned: SetidFactsTest.AChmodOfTheSetidBitsAloneLeavesTheAccessAclAsItWas, SetidFactsTest.NoChangeGivesAFileACapability, SetidFactsTest.AWriteRemovesAFileCapabilityWhoeverWrites, FuseRequestFactsTest.AChangeRemovesTheCapabilityThroughTheMountFirst, CapabilityRemovalFactsTest.ANonOwnersChownSendsTheRemovalAndTheChange
//
// A shared writable mapping that outlives its open (row F3014) reaches the
// backing file with no request: its stores change the data and the times,
// and its MADV_REMOVE also the set-id bits and security.capability, nothing
// else (test/qemu/guest/kernel_facts_mapping_test.cc); so a written file's
// attributes and capability stay unknown until the kernel's last FORGET
// (its written hold: ReconcileWritten, MayBePunched).
//
// Not covered (not verified, and not something dcfs changes itself): LSM
// relabeling, security.evm/security.ima rewrites (IMA appraisal rewrites
// security.ima at the last writer's close, which a mapping's munmap can be,
// and EVM's HMAC security.evm at a mode change, which a mapping's
// MADV_REMOVE makes; neither is in a test kernel). So a written file's
// last release, whose read of the xattr set comes before the backing
// file's last writer close, may record a security.ima that IMA rewrites
// after it: out of scope as the rest.
constexpr std::string_view kAclAccessXattr = "system.posix_acl_access";
constexpr std::string_view kXattrsRemovedByWrite[] = {kCapabilityXattr};
// Both ACLs' names begin so.
constexpr std::string_view kAclXattrPrefix = "system.posix_acl_";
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

// How long the kernel may keep a name, a missing name or attributes dcfs
// replied: forever (russ, 2026-10-17). Every change comes through dcfs,
// which drops what it changes before it replies (formal/kcache.tla,
// MC_kcache.cfg); what may change unseen gets 0 (AttrTimeoutFor,
// ReplyTimeoutFor, StubEntry). libfuse sends ULONG_MAX s and 999999999 ns,
// which the kernel never reaches (kernel_facts_test.cc's
// TheLongestTimeoutHasNotEndedAtTheNextWalk); a finite count near 2^64
// would not do. docs/design.md, "The kernel's cache timeouts", cites the
// sources.
constexpr absl::Duration kKernelCacheTimeout = absl::InfiniteDuration();

// The symbolic name of `err` ("EBUSY"), for log lines.
std::string ErrnoName(int err) {
  const char *name = strerrorname_np(err);
  return name != nullptr ? name : absl::StrCat("errno ", err);
}

}  // namespace

size_t DirCacheFS::DefaultMaxHeldFds(rlim_t soft_limit) {
  constexpr rlim_t kMinReserve = 16 * 1024;
  constexpr rlim_t kMaxReserve = 64 * 1024;
  const rlim_t reserve =
      std::max(kMinReserve, std::min(kMaxReserve, soft_limit / 2));
  return soft_limit > reserve ? static_cast<size_t>(soft_limit - reserve) : 0;
}

namespace {

// Options::max_held_fds, or the default for the soft descriptor limit, and
// where it came from (for the log).
std::pair<size_t, std::string> MaxHeldFds(const DirCacheFS::Options &opts) {
  if (opts.max_held_fds.has_value()) {
    return {*opts.max_held_fds, "Options::max_held_fds"};
  }
  absl::StatusOr<struct rlimit> limit = syscalls::getrlimit(RLIMIT_NOFILE);
  if (!limit.ok()) {
    return {0, absl::StrCat("getrlimit failed: ", limit.status().ToString())};
  }
  return {DirCacheFS::DefaultMaxHeldFds(limit->rlim_cur),
          absl::StrCat("the soft RLIMIT_NOFILE of ", limit->rlim_cur)};
}

// The reply of a create (create, mknod, mkdir, symlink) whose backing
// syscall succeeded and whose probe found the object, but which cannot be
// completed: its new row could not be recorded, or (Create) the open could
// not be set up, e.g. with the cache database's disk full. The object
// exists (the probe saw it), so the reply is EEXIST, which is true now.
// Invariant: no reply may leave the kernel
// believing a name absent that the backing filesystem has. Before a create
// the kernel looked the name up and holds the negative answer, which never
// expires (kKernelCacheTimeout); on a create's error it keeps it (it would
// answer ENOENT for the new file), except on EEXIST, where it drops it
// (fuse_invalidate_entry, fs/fuse/dir.c, Linux 6.6). The next lookup then
// asks dcfs, which resolves the name, unknown since phase 1, from the
// backing filesystem (step 11.4).
//
// An errno dcfs chose (ProducedErrnoToStatus): the reply handler logs it at
// ERROR, with `why`, once (docs/style.md 1.7).
// Pinned: FuseAbsentNameFactsTest.EexistMakesTheKernelAskAgainAndEnospcDoesNot
absl::Status CreatedButNotCompleted(InodeId parent, std::string_view name,
                                    const absl::Status &why) {
  return absl::StatusBuilder(ProducedErrnoToStatus(
             EEXIST,
             "Could not complete a create that reached the backing "
             "filesystem (replying EEXIST, so that the kernel forgets the "
             "name's negative entry)"))
         << "for " << EscapeBytes(name) << " in directory " << parent
         << ", after " << why;
}

}  // namespace

DirCacheFS::DirCacheFS(Context &ctx, const Options &opts, absl::Time started)
    : ctx_(ctx),
      opts_(opts),
      holds_(ctx),
      dead_connections_(ctx),
      periodic_sync_(ctx, started),
      spinups_(started),
      lookups_(MaxHeldFds(opts).first),
      removed_(ctx),
      deletes_(ctx),
      written_(MaxHeldFds(opts).first) {
  ctx_.written = &written_;
  ctx_.lookup_counts = &lookups_.Counts();
  size_t max_held_fds = written_.max_held();
  std::string source = MaxHeldFds(opts).second;
  if (max_held_fds == 0) {
    // See design.md "mmap after close" (held-fd workaround).
    LOG(WARNING) << "holding no descriptors on written files (from " << source
                 << "): the last FORGET of a file written during this run "
                    "will record its attributes unknown and durably dirty "
                    "instead of re-reading them, and the next access "
                    "re-reads them from the backing disk (raise the "
                    "descriptor limit past 16384 to hold some)";
  } else {
    LOG(INFO) << "holding at most " << max_held_fds
              << " descriptors on written files until their last FORGET "
                 "(from "
              << source << ")";
  }
}

DirCacheFS::~DirCacheFS() {
  // The descriptors the tables hold, closed in key order (EraseInOrder). A
  // Destroy that ran has emptied removed_ and pins_ already.
  removed_.EraseInOrder();  // No mark: no answer outlives a destructor.
  EraseInOrder(pins_);
  open_files_.Clear();
  if (ctx_.written == &written_) ctx_.written = nullptr;
  if (ctx_.lookup_counts == &lookups_.Counts()) ctx_.lookup_counts = nullptr;
}

absl::StatusOr<InitChoice> DirCacheFS::Init(const InitOffer &offer) {
  // dcfs makes no permission checks: the kernel makes them from the
  // attributes dcfs reports, but only under default_permissions. Without it
  // every caller could do anything the daemon (root) can. SessionLoop
  // refuses the INIT on an error.
  const std::vector<std::string> &options = opts_.mount_options;
  if (!HasDefaultPermissions(options)) {
    return FailedPreconditionErrorBuilder()
           << "The mount options (" << absl::StrJoin(options, ",") << ") lack "
           << kDefaultPermissions
           << ", which dcfs requires: the kernel would leave permission "
              "checks to dcfs, which makes none; refusing to mount";
  }

  // The backing's own stack depth, never compared with the kernel's limit:
  // one it refuses leaves passthrough off, and the EPERM of every backing
  // open reaches MakeBackingFile's backing_id 0 as ELOOP does
  // (docs/design.md, "The stack depth dcfs declares"). A depth not known
  // exactly declares at least what dcfs declared before F169.
  const StackDepth &backing = opts_.backing_stack_depth;
  auto declared = static_cast<uint32_t>(
      backing.exact ? backing.at_least
                    : std::max(backing.at_least, kBackingStackedOver));
  // A page is a few KiB, so 32 bits hold its size.
  auto page_size = static_cast<uint32_t>(syscalls::page_size());
  // The clone keeps the rule for access times that it had at the start.
  // Pinned: CloneFactsTest.ARemountsAccessTimeRuleDoesNotReachTheClone
  bool acls = HasPosixAcls(ctx_);
  ASSIGN_OR_RETURN(
      InitChoice choice,
      ChooseInit(offer, declared, page_size,
                 ctx_.atime == AtimePolicy::kNever ? SymlinkRereads::kKernel
                                                   : SymlinkRereads::kDcfs,
                 acls ? PosixAcls::kKernel : PosixAcls::kNobody,
                 // On NFS a file that dcfs still has open is not gone with its
                 // name, and a rename over it is two requests to the server.
                 ctx_.filesystem.removal_renames_held_files
                     ? CloseOrder::kKept
                     : CloseOrder::kMayBePassed));
  // ChooseInit names a stack depth exactly when it grants passthrough.
  bool passthrough = choice.limits.max_stack_depth != 0;

  // A kernel without passthrough is a missing capability with a fallback.
  // The kernel's flag names (include/uapi/linux/fuse.h).
  // Read, not pinned: nothing rests on it
  LOG(LEVEL(passthrough ? absl::LogSeverity::kInfo
                        : absl::LogSeverity::kWarning))
      << "FUSE kernel protocol " << offer.major << "." << offer.minor
      << "; FUSE_PASSTHROUGH "
      << (passthrough ? "granted" : "NOT granted (not offered)")
      << ", backing stack depth " << backing << " declared as " << declared
      << "; FUSE_POSIX_ACL "
      << (acls ? "granted" : "NOT granted (the source's mount has no ACLs)")
      << "; FUSE_DONT_MASK and FUSE_HANDLE_KILLPRIV_V2 granted"
      << "; FUSE_ATOMIC_O_TRUNC, FUSE_OVER_IO_URING and FUSE_SPLICE_READ "
         "intentionally not granted";
  return choice;
}

void DirCacheFS::Destroy(Request &request) {
  // Files still open (SIGTERM, a lazy unmount). The kernel sends no more
  // requests, and passthrough reads and writes go on without the daemon, so
  // each file a program has open keeps its attributes unknown and its
  // held_inodes row (KeepHolds), for the next start.
  // Invariant: holds_ and written_ keep every hold that is not
  // ended here until KeepHolds, below, has recorded it, so that what
  // records an attribute
  // or reinstates a row meanwhile (ForgetEveryRecord's RecordNamedRemoved)
  // sees each file still held: unknown, and with its hold's row.
  for (InodeId id : open_files_.Ids()) {
    if (open_files_.FileOf(id)->writable_refs > 0) {
      // Still open for writing, through the dead mount too: its writes end
      // here for this run (a guard event: formal/dcfs_steps.tla,
      // BeginShutdown's fm.seq), and KeepHolds below makes its written
      // hold an open's beside its mutation's row (StopKeepsF): the stop is
      // not clean (FinishRun), and the next start forgets the
      // file's attributes and capability (RecoverDirty), which the dead
      // mount's writes may change on the backing alone (DestroyWriting; no
      // phase 1 of the capability here: known_bugs/stop_clears_writer_row
      // is what the kept row protects against).
      EndWriting(AnswerMark(ctx_.answers, id), id, /*stored=*/true);
    }
  }
  // The written files the kernel still held (it sends no FORGETs at unmount):
  // each ends its hold here if nothing can store to it any more. One a
  // mapping may still store to keeps its written hold, its attributes and
  // capability unknown, and is not read; the stop is clean all the same (a
  // mapping changes nothing else dcfs records), and the next start decides
  // (StartRun; formal/dcfs_steps.tla, StopEndsHold, StopKeepsF; design.md,
  // "mmap after close").
  EndPassthrough();
  EndOpensNoProgramHas(request);
  EndHoldsNothingCanStoreTo(request);
  RetryRefusedDeletes(request);
  ForgetEveryRecord(request);
  KeepHolds();
  // holds_ stays as it is: an unmarked hold (KeepHolds tried its row again)
  // keeps FinishRun from recording the stop clean. The kernel holds no nodeid
  // now. No effects: the table holds no written file or record yet
  // (dir_cache_fs.h, lookups_).
  StepLifetime(lookups_, DaemonLifetimes::Destroyed{});
  std::vector<InodeId> generations = SortedKeys(ctx_.held_generations);
  AnswerMark of_generations(ctx_.answers, generations);
  for (InodeId id : generations) {
    ForgetHeldGeneration(ctx_, of_generations, id);
  }
  EraseInOrder(pins_);
  std::vector<InodeId> written;
  written_.ForEach([&](InodeId id, bool /*holds*/) { written.push_back(id); });
  written_.Clear(AnswerMark(ctx_.answers, written));
  LeaveHiddenNames(request);
  // The lifetime model's Destroy (formal/lifetime.tla).
  // The sets this object keeps for the running mount (holds_,
  // placeholders_, bad_time_warned_) go with it: DESTROY is the last request
  // (nothing between it and the destructor reads them: CheckDestroyed reads
  // only Bookkeeping).
  ctx_.events->Destroyed(ctx_);
}

void DirCacheFS::EndPassthrough() { open_files_.EndPassthrough(); }

void DirCacheFS::HearWriteError(Request &request, InodeId id,
                                const FileDescriptor &fd, bool last) {
  RecordWriteError(id, UnheardWriteError(ctx_, request, fd), last);
}

void DirCacheFS::RecordWriteError(InodeId id, const absl::Status &unheard,
                                  bool last) {
  if (unheard.ok()) return;
  int error = StatusToErrno(unheard);
  if (removed_.Contains(id)) {
    // (Its last open leaves nobody to tell.)
    if (!last) NoteWriteError(ctx_, id, error);
    return;
  }
  absl::Status marked = MarkSyncFailed(ctx_, id, error);
  LOG(WARNING) << "data of inode " << id << " was not written: " << unheard
               << "; its row: " << marked;
}

bool DirCacheFS::SaysNoOpenFile(InodeId id, const absl::StatusOr<bool> &none) {
  WarnUncached(ctx_, id, none.status(),
               "could not ask at the stop who has the file open, left held for "
               "the next start");
  return none.ok() && *none;
}

bool DirCacheFS::NoProgramHasOpen(Request &request, InodeId id,
                                  BackingFile &file) {
  bool writes = file.writable_refs > 0;
  if (mount_gone_) {
    if (writes) HearWriteError(request, id, file.fd, /*last=*/true);
    return true;
  }
  // The lease counts a program's open only where the kernel opened the
  // backing file for it (passthrough), and a mapping's only with no stacking
  // (EndHoldsNothingCanStoreTo).
  if (!file.passthrough_ended || opts_.backing_stack_depth != StackDepth{}) {
    return false;
  }
  BackingCall(request, "ReopenFd");
  absl::StatusOr<FileDescriptor> path_fd =
      ReopenFd(file.fd, O_PATH | O_CLOEXEC);
  if (!path_fd.ok()) {
    LOG(WARNING) << "Destroy: could not reopen inode " << id
                 << ", left held for the next start: " << path_fd.status();
    return false;
  }
  // A program that still writes may be told of a failure (HearWriteError) up to
  // its close. The open file that asks whether there is one is there before the
  // shared descriptor is asked, so between them they hear each: an open file
  // hears what fails after its open, whoever was told (lib/errseq.c:
  // errseq_check_and_advance, Linux v6.12, v6.18).
  BackingCall(request, "OpenToAsk");
  absl::StatusOr<FileDescriptor> reader = OpenToAsk(*path_fd);
  if (writes) HearWriteError(request, id, file.fd, /*last=*/true);
  // What else of dcfs's own counts as an open file of it: the shared
  // descriptors (the registration has ended: EndPassthrough). An OpenFile's
  // own_fd, if a declined READ made one, keeps the file held.
  file.DropWriterState();
  file.fd = *std::move(path_fd);
  BackingCall(request, "NoOpenFileLeft");
  if (!SaysNoOpenFile(id, reader.ok()
                              ? NoOpenFileBeside(*reader)
                              : absl::StatusOr<bool>(reader.status()))) {
    return false;
  }
  if (writes) HearWriteError(request, id, *reader, /*last=*/true);
  return true;
}

void DirCacheFS::EndOpensNoProgramHas(Request &request) {
  // (Where the answer may wait for a server, no close is made either: each
  // file stays as it is, for KeepHolds.)
  std::vector<InodeId> counted = open_files_.Ids();
  if (counted.empty() || !ctx_.filesystem.inode_answers_from_memory) return;
  size_t unowned = 0;
  for (InodeId id : counted) {
    if (ctx_.dead_held.contains(id)) continue;
    Held<BackingFile> held = open_files_.FileOf(id);
    BackingFile &file = *held;
    if (!NoProgramHasOpen(request, id, file)) continue;
    ++unowned;
    struct statx released{};
    AnswerMark mark(ctx_.answers, id);
    EndLastOpen(
        request, mark, id, file.fd, /*writes=*/file.writable_refs > 0,
        /*xattrs=*/false, /*still_last=*/[] { return true; }, released);
    // A failed one leaves the file held: KeepHolds sees to its row.
    if (holds_.Holds(id)) continue;
    HoldUntilForget(request, mark, id, file.fd);
    // Closes the shared descriptor, before the stop's statx: a writable one's
    // end gives back what xfs preallocated past the file's end.
    held.LetGo();
    open_files_.Erase(id);
  }
  open_files_.DropOpensOfNoFile();
  LOG(INFO) << "shutdown: " << unowned << " of " << counted.size()
            << " files counted as open have no program that has them open";
}

void DirCacheFS::EndHoldsNothingCanStoreTo(Request &request) {
  std::vector<InodeId> ended;
  size_t written = written_.entries();
  // Over a stacking filesystem a mapping has the file below open, not the one
  // asked about (fs/overlayfs/file.c:ovl_mmap; kernel_facts_lease_test,
  // OverAnOverlayfsAMappingIsNotCounted), nor, on 6.12, this mount
  // (ovl_open_realfile's path is overlayfs's): every file stays held. So it
  // does where the answers may wait for a server.
  // Pinned: LeaseFactsTest.OverAnOverlayfsAMappingIsNotCounted
  bool tells = opts_.backing_stack_depth == StackDepth{} &&
               ctx_.filesystem.inode_answers_from_memory;
  std::vector<InodeId> files;
  if (tells) {
    written_.ForEach([&](InodeId id, bool /*holds*/) { files.push_back(id); });
  }
  for (InodeId id : files) {
    // One still open here is held for its open (KeepHolds); one kept for a dead
    // connection, until that has gone.
    if (holds_.Holds(id) || ctx_.dead_held.contains(id)) continue;
    absl::optional_ref<const FileDescriptor> held = written_.HeldOf(id);
    if (!held.has_value()) continue;
    if (mount_gone_) {
      ended.push_back(id);
      continue;
    }
    BackingCall(request, "NoOpenFileLeft");
    if (SaysNoOpenFile(id, NoOpenFileLeft(*held))) ended.push_back(id);
  }
  absl::c_sort(ended);
  ReconcileWritten(request, ended);
  // (A failed record leaves its files in written_: ReconcileWritten.)
  LOG(INFO) << "shutdown: recorded " << written - written_.entries() << " of "
            << written
            << " files written in this run, which no program can change any "
               "more; the others stay held for the next start";
}

void DirCacheFS::KeepHolds() {
  // A hold for reading has its row by FileHolds::Reconcile's rule; one open for
  // writing has its written hold (BeginWrites), or none if a reconcile
  // ended it, and now wants an open's, which the stop's clear keeps with
  // its mutation's row (formal/dcfs_steps.tla, DestroyWriting, StopKeepsF).
  for (InodeId id : open_files_.Ids()) {
    // A writer's, at DestroyWriting's durability: durable unless its
    // mutation's row is known durable already (FSetSync).
    bool writer = open_files_.FileOf(id)->writable_refs > 0;
    AnswerMark mark(ctx_.answers, id);
    absl::Status marked = writer ? MarkHeld(ctx_, id,
                                            ctx_.dirty.durable.contains(id)
                                                ? sqlite3::Durability::kNormal
                                                : sqlite3::Durability::kSync)
                                 : holds_.Reconcile(mark, id);
    // A writer whose row could not be written keeps the stop from being
    // clean instead (as FileHolds::Reconcile's reader does; FinishRun): the
    // dead mount may write it, and its mutation's row, which only an unclean
    // stop's next start forgets, is all that tells that start so.
    if (writer && !marked.ok()) holds_.NoteUnmarked(mark, id);
    if (!marked.ok()) {
      LOG(ERROR) << "Destroy: could not record that inode " << id
                 << " stays open on the dead mount: " << marked;
    }
  }
}

void DirCacheFS::ReconcileUnmarked() {
  // (Asked here, as it is at every request's end.)
  if (holds_.AnyUnmarked()) {
    if (absl::Status failed = holds_.WriteUnmarked(); !failed.ok()) {
      NoteBestEffort("writing the row of a hold again", failed);
      return;
    }
  }
  RemakeMark();
}

void DirCacheFS::RemakeMark() {
  if (ctx_.mark == nullptr || !ctx_.mark->IsMissing()) return;
  // A dead mount's programs may still read what the start could not know of
  // (formal/known_bugs/full_cache_mark_with_dead_reader).
  if (holds_.AnyUnmarked() || dead_connections_.Tracked()) return;
  // The rows first: with the mark there, a power loss that took them would
  // leave nothing to say that they are missing.
  absl::Status made = MakeCacheDurable(ctx_);
  if (made.ok()) made = ctx_.mark->Make();
  if (!made.ok()) {
    LOG_EVERY_N_SEC(WARNING, 60)
        << "the cache cannot say yet that every open file is recorded (each "
           "request tries again): "
        << made;
    return;
  }
  LOG(INFO) << "every open file is recorded in the cache again";
}

void DirCacheFS::KeepForDeadConnections(Request &request,
                                        std::vector<DeadConnection> connections,
                                        const FileDescriptor &fusectl) {
  if (connections.empty()) {
    EndPriorHiddenNames(request);
    return;
  }
  dead_connections_.Track(std::move(connections), fusectl,
                          HasPriorHiddenNames());
}

void DirCacheFS::NoteOwnConnection(uint32_t number) {
  dead_connections_.NoteOwnConnection(number);
  if (ctx_.hidden_files.has_value()) ctx_.hidden_files->SetConnection(number);
}

void DirCacheFS::CheckDeadConnections(Request &request) {
  if (!dead_connections_.TheLastHasGone()) return;
  EndPriorHiddenNames(request);
  if (absl::Status synced = EndUnseenReads(ctx_, request); !synced.ok()) {
    LOG_EVERY_N_SEC(WARNING, 60)
        << "every file stays unknown to the cache (each request tries again): "
        << synced;
    return;
  }
  dead_connections_.LetGo(request, [this](InodeId id) {
    return holds_.Holds(id) || written_.Contains(id);
  });
}

absl::StatusOr<CachedAttr> DirCacheFS::RequireAttr(InodeId id) {
  if (IsStub(id)) {
    // A stub's row (the reads that list it need its type and number);
    // every op that would change it refuses it before getting here.
    absl::StatusOr<SubvolumeRow> stub = GetSubvolume(ctx_, id);
    if (!stub.ok() && absl::IsNotFound(stub.status())) {
      return ErrnoToStatus(ESTALE, absl::StrCat("No boundary stub for nodeid ",
                                                static_cast<uint64_t>(id)));
    }
    if (!stub.ok()) return stub.status();
    return stub->attr;
  }
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
  if (!attr.ok() && absl::IsNotFound(attr.status()) && id != kRootInode) {
    // The kernel is still holding a nodeid we no longer have a row for
    // (e.g. its backing inode number was recycled and the old row
    // invalidated, or -- as with DirCacheFS::Open's second, LOOKUP_REVAL
    // retry after the first FUSE OPEN on a stale nodeid already replied
    // ESTALE and dropped the row -- a stale nodeid the kernel is about to
    // forget anyway): that is what ESTALE means to the kernel, not ENOENT.
    attr = ErrnoToStatus(ESTALE, absl::StrCat("No cached row for nodeid ", id));
  }
  return attr;
}

ReplyAttr DirCacheFS::WithStatxLogged(InodeId id, CachedAttr attr,
                                      const struct statx &stx) {
  ReplyAttr out = WithStatx(attr, stx);
  LogBadTimes(id, out);
  return out;
}

void DirCacheFS::LogBadTimes(InodeId id, const ReplyAttr &reply) {
  if (!reply.raw_times.has_value()) return;
  // Only an inode the kernel holds a lookup of is recorded: its last FORGET
  // erases the record. A reply that gives the kernel its first lookup comes
  // after this, so the first warning of an inode may be repeated once.
  if (bad_time_warned_.contains(id)) return;
  // Recorded only once logged: an inode whose warning the daemon's limit held
  // back is named at a later stat.
  if (!MayWarnUncached(ctx_)) return;
  if (lookups_.Counted(id).has_value()) bad_time_warned_.insert(id);
  LOG(WARNING) << "inode " << id
               << ": the backing reports a time that is no time (a "
                  "nanosecond field of a second or more): "
               << FormatRawTimes(*reply.raw_times)
               << "; caching nothing of it (a reply carries it as reported)";
}

void DirCacheFS::LogUncachedReply(std::string_view op,
                                  const absl::Status &status) {
  if (!IsPhase3Failure(status) || !MayWarnUncached(ctx_)) return;
  LogPhase3Failure(op, status);
}

void DirCacheFS::LogUnread(InodeId id, const absl::Status &unread) {
  if (CarriedErrno(unread) == ESTALE || !MayWarnUnread(ctx_)) return;
  LOG(WARNING) << "inode " << id
               << ": its attributes could not be read again; answered with "
                  "what dcfs had: "
               << unread;
}

absl::StatusOr<ReplyAttr> DirCacheFS::RequireAttrOrRemoved(Request &request,
                                                           InodeId id) {
  auto it = removed_.Find(id);
  if (it == removed_.end()) {
    ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(id));
    return ReplyAttr{.attr = attr};
  }
  InlineIo io;
  co::Request<absl::StatusOr<ReplyAttr>> run(
      io, ReadRemovedAttr(request, id, it->second));
  return AnswerAtOnce(io, run);
}

co::Co<absl::StatusOr<ReplyAttr>> DirCacheFS::ReadRemovedAttr(
    Request &request, InodeId id, const RemovedFile &removed) {
  CO_ASSIGN_OR_RETURN(struct statx stx,
                      co_await CoStatFd(ctx_, request, *removed.fd));
  ReplyAttr reply = WithStatxLogged(id, removed.row, stx);
  reply.attr.valid = true;
  co_return reply;
}

absl::Status DirCacheFS::ReplyEntry(Request &request, FuseRequest &req,
                                    EntryReply entry) {
  RET_CHECK_NE(entry.nodeid, 0u);
  // (The directory of each request that is replied with an entry.)
  entry.entry_timeout = NameTimeoutIn(request, req.nodeid(), entry);
  if (entry.entry_timeout == absl::ZeroDuration() &&
      lookups_.Counted(static_cast<InodeId>(entry.nodeid)).has_value()) {
    request.kernel_has_name = true;
  }
  // A nodeid given its row back in this request answers from the row from
  // this reply on (its lifetime line says so).
  SettleReinstated(request);
  absl::Cleanup settle = [&] {
    SettlePlaceholder(static_cast<InodeId>(entry.nodeid));
  };
  RETURN_IF_ERROR(req.ReplyEntry(entry));
  CountLookup(static_cast<InodeId>(entry.nodeid));
  NoteLifetime(static_cast<InodeId>(entry.nodeid), LifetimeStep::kLookup);
  return absl::OkStatus();
}

std::optional<FileDescriptor> DirCacheFS::HoldForRemoval(Request &request,
                                                         InodeId id) {
  if (ctx_.filesystem.removal_renames_held_files) {
    written_.LoseName(id);
    return std::nullopt;
  }
  if (!lookups_.Counted(id).has_value()) return std::nullopt;
  absl::StatusOr<FileDescriptor> fd =
      OpenNode(ctx_, request, id, O_PATH | O_NOFOLLOW);
  if (!fd.ok()) {
    LOG(WARNING) << "inode " << id << " is about to be removed but cannot "
                 << "be held for the kernel's remaining references to it, "
                 << "which will get ESTALE: " << fd.status();
    return std::nullopt;
  }
  return *std::move(fd);
}

std::optional<FileLosingName> DirCacheFS::BeforeRemoval(InodeId directory,
                                                        InodeId id) {
  if (!ctx_.hidden_files.has_value()) return std::nullopt;
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  absl::StatusOr<CachedAttr> directory_row = GetAttr(ctx_, directory);
  if (row.ok() && directory_row.ok()) {
    return FileLosingName{.id = id,
                          .before = *std::move(row),
                          .directory = *std::move(directory_row),
                          .is_open = HasOpenFiles(id)};
  }
  // A rename to a new name replaces nothing.
  if (!absl::IsNotFound(row.status())) {
    LOG(WARNING) << "could not read the rows of inode " << id
                 << ", which may be about to lose a name, and of its directory "
                 << directory << ": " << row.status() << ", "
                 << directory_row.status();
  }
  return std::nullopt;
}

void DirCacheFS::HoldByHiddenName(Request &request,
                                  const HiddenFiles &hidden_files,
                                  const FileLosingName &file,
                                  std::optional<FileDescriptor> &held) {
  std::vector<NameInDirectory> names =
      hidden_files.NamesOf(file.before.backing_ino);
  if (names.empty() || !lookups_.Counted(file.id).has_value()) return;
  absl::StatusOr<FileDescriptor> fd = OpenHidden(ctx_, request, names.front());
  if (fd.ok()) {
    held = *std::move(fd);
  } else {
    LOG(WARNING) << "removed inode " << file.id
                 << " cannot be held for the kernel's remaining references to "
                    "it, which will get ESTALE: "
                 << fd.status();
  }
}

absl::Status DirCacheFS::PrepareNames(
    Request &request, std::initializer_list<NameToChange> names) {
  for (const NameToChange &name : names) {
    InodeId directory = name.directory;
    // Missing row -> ESTALE; see RequireAttr().
    RETURN_IF_ERROR(RequireAttr(directory).status());
    RETURN_IF_ERROR(SettleNamesIn(ctx_, request, directory));
    if (!ctx_.hidden_files.has_value()) continue;
    HiddenFiles &hidden_files = *ctx_.hidden_files;
    for (const HiddenFiles::HiddenName &hidden :
         hidden_files.WaitingIn(directory)) {
      RemoveHiddenName(request, hidden_files, hidden);
    }
    RETURN_IF_ERROR(GiveWay(request, hidden_files, name));
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::GiveWay(Request &request, HiddenFiles &hidden_files,
                                 const NameToChange &name) {
  if (!MayBeHiddenName(name.name)) return absl::OkStatus();
  NameInDirectory made = {.directory = name.directory,
                          .name = std::string(name.name)};
  for (const HiddenFiles::HiddenName &hidden : hidden_files.Names()) {
    if (hidden.name == made) {
      return ChangeHiddenName(
          request, hidden_files, hidden,
          DiskRef<absl::Status(const Mutation &)>(
              [&](const Mutation &mutation)
                  ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                    return MoveHiddenTo(ctx_, request, mutation, hidden_files,
                                        hidden, name.directory);
                  }));
    }
  }
  return absl::OkStatus();
}

void DirCacheFS::NamesChanged(std::initializer_list<InodeId> directories) {
  if (!ctx_.hidden_files.has_value()) return;
  for (InodeId directory : directories) ctx_.hidden_files->DropTime(directory);
}

absl::Status DirCacheFS::RemoveName(
    Request &request, const Mutation &mutation, const Credentials &caller,
    InodeId parent, std::string_view name, InodeId child, bool is_dir,
    absl::optional_ref<const FileLosingName> file,
    std::optional<FileDescriptor> &held) {
  auto unlink = [&](int flags) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return UnlessDone(
        ctx_, request, parent, name,
        UnlinkAt(ctx_, request, mutation, caller, parent, name, flags));
  };
  if (is_dir) {
    return RemoveDirectory(
        request, parent, file,
        DiskRef<absl::Status()>(
            [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
              return unlink(AT_REMOVEDIR);
            }));
  }
  if (!ctx_.hidden_files.has_value() || !file.has_value()) {
    return unlink(0);
  }
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  if (MayUnlinkPlainly(hidden_files, parent, name, file->before, child)) {
    return unlink(0);
  }
  hidden_files.BeginChange();
  absl::Cleanup end = [&hidden_files] { hidden_files.EndChange(); };
  ASSIGN_OR_RETURN(bool hidden, HideAt(ctx_, request, mutation, hidden_files,
                                       caller, parent, name, *file));
  if (!hidden) return unlink(0);
  HoldByHiddenName(request, hidden_files, *file, held);
  return absl::OkStatus();
}

absl::Status DirCacheFS::RemoveDirectory(
    Request &request, InodeId parent,
    absl::optional_ref<const FileLosingName> directory,
    DiskRef<absl::Status()> remove) {
  if (!ctx_.hidden_files.has_value()) return remove();
  if (!directory.has_value()) {
    AllAnswerMark every(ctx_.fills);
    return remove();
  }
  Mutation number =
      BeginGuardsOnly(ctx_, {{GuardOfNumber(directory->before.backing_ino)}});
  absl::Status removed = remove();
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  // A server may say either of a rename over it.
  if (CarriedErrno(removed) == ENOTEMPTY || CarriedErrno(removed) == EEXIST) {
    absl::StatusOr<bool> emptied =
        EmptyOfHiddenNames(request, hidden_files, parent, *directory);
    LogIfFailed(emptied.status(),
                "taking the hidden names of removed files out of a directory");
    if (!emptied.value_or(false)) return removed;
    removed = remove();
  }
  if (!removed.ok()) return removed;
  std::vector<InodeId> files = hidden_files.EndSuspicion(
      hidden_files.MarkSuspected(ctx_.answers, directory->id), directory->id);
  // What a fill read while they were suspect may have had the client's name.
  // (The directory has the mutation that removed it.)
  BeginGuardsOnly(ctx_, files).End();
  // Else each run would leave a note of every directory that it removed.
  absl::StatusOr<AttrAndHandle> row = GetAttrAndHandle(ctx_, directory->id);
  LogIfFailed(
      row.ok() ? hidden_files.ForgetDirectory(row->handle) : row.status(),
      "forgetting the note of a removed directory");
  return removed;
}

absl::StatusOr<bool> DirCacheFS::EmptyOfHiddenNames(
    Request &request, HiddenFiles &hidden_files, InodeId parent,
    const FileLosingName &directory) {
  ASSIGN_OR_RETURN(std::optional<std::vector<HiddenFiles::HiddenName>> names,
                   OnlyHiddenNamesIn(ctx_, request, directory.id));
  if (!names.has_value()) return false;
  hidden_files.BeginChange();
  absl::Cleanup end = [&hidden_files] { hidden_files.EndChange(); };
  // The directories' rows are unknown for the removal already.
  DropKernelAttrs(std::to_array({parent, directory.id}),
                  "the move of hidden names");
  RETURN_IF_ERROR(
      KeepTimeOf(ctx_, request, hidden_files, directory.id, directory.before));
  RETURN_IF_ERROR(
      KeepTimeOf(ctx_, request, hidden_files, parent, directory.directory));
  std::vector<HiddenFiles::HiddenName> waiting =
      hidden_files.WaitingIn(directory.id);
  // Those that no program needs first, whatever becomes of the others.
  absl::c_stable_partition(*names, [&](const HiddenFiles::HiddenName &name) {
    return absl::c_linear_search(waiting, name);
  });
  for (const HiddenFiles::HiddenName &hidden : *names) {
    ASSIGN_OR_RETURN(
        Mutation mutation,
        BeginHiddenNameChange(ctx_, /*directories=*/{}, hidden.ino));
    absl::Cleanup end_mutation = [&mutation] { mutation.End(); };
    DropKernelAttrs(mutation.Ids(), "the move of a hidden name");
    absl::Status changed =
        absl::c_linear_search(waiting, hidden)
            ? RemoveHiddenAt(ctx_, request, mutation, hidden_files, hidden.ino,
                             hidden.name)
            : MoveHiddenTo(ctx_, request, mutation, hidden_files, hidden,
                           parent);
    AskForNameOfClient(directory.id, mutation.Ids());
    RETURN_IF_ERROR(changed);
  }
  return true;
}

absl::Status DirCacheFS::RenameName(
    Request &request, const Mutation &mutation, const Credentials &caller,
    const RenamedNames &names, unsigned int flags, const RenamePlan &plan,
    absl::optional_ref<const FileLosingName> dst,
    std::optional<FileDescriptor> &held_dst) {
  auto rename = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return UnlessDone(
        ctx_, request, names.parent, names.name,
        RenameAt(ctx_, request, mutation, caller, names.parent, names.name,
                 names.newparent, names.newname, flags));
  };
  // NFS refuses each flag.
  if (!ctx_.hidden_files.has_value() || flags != 0 || !plan.replaced) {
    return rename();
  }
  // It may be a directory.
  if (!dst.has_value()) {
    return RemoveDirectory(request, names.newparent, std::nullopt,
                           DiskRef<absl::Status()>(rename));
  }
  absl::Cleanup ask = [&] {
    AskForNameOfClient(names.newparent, std::to_array({dst->id}));
  };
  if (S_ISDIR(dst->before.st.st_mode)) {
    return RemoveDirectory(request, names.newparent, dst,
                           DiskRef<absl::Status()>(rename));
  }
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  hidden_files.BeginChange();
  absl::Cleanup end = [&hidden_files] { hidden_files.EndChange(); };
  RETURN_IF_ERROR(
      ReplaceAt(ctx_, request, mutation, hidden_files, caller, names, *dst));
  HoldByHiddenName(request, hidden_files, *dst, held_dst);
  return absl::OkStatus();
}

void DirCacheFS::AskForNameOfClient(InodeId directory,
                                    std::span<const InodeId> files) {
  if (!ctx_.hidden_files.has_value()) return;
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  bool is_kept = hidden_files.ClientMayHaveKeptOne();
  // A name that is still to be given back moves the times of both once it is.
  const std::optional<HiddenFiles::Unreturned> &taken =
      hidden_files.unreturned();
  bool is_taken = taken.has_value() && taken->name.directory == directory;
  if (!is_kept && !is_taken) return;
  std::vector<InodeId> suspected(files.begin(), files.end());
  suspected.push_back(directory);
  AnswerMark mark(ctx_.answers, suspected);
  hidden_files.Suspect(mark, directory, files);
  // The client's name may be where a waiting reading has been already.
  ctx_.interrupted_readings.Drop(directory);
  LogIfFailed(MarkDirComplete(ctx_, directory, false),
              "having a directory listed again that may have a name of the NFS "
              "client's");
  DropKernelAttrs(std::to_array({directory}), "a removal");
  DropKernelAttrs(files, "a removal");
}

void DirCacheFS::RemoveHiddenNames(Request &request, uint64_t ino) {
  if (!ctx_.hidden_files.has_value()) return;
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  for (NameInDirectory &name : hidden_files.NamesOf(ino)) {
    HiddenFiles::HiddenName hidden = {.ino = ino, .name = std::move(name)};
    if (!hidden_files.IsPrior(hidden)) {
      RemoveHiddenName(request, hidden_files, hidden);
    }
  }
}

void DirCacheFS::RemoveHiddenName(Request &request, HiddenFiles &hidden_files,
                                  const HiddenFiles::HiddenName &hidden) {
  absl::Status removed = TryRemoveHiddenName(request, hidden_files, hidden);
  if (removed.ok()) return;
  hidden_files.Wait(hidden.ino, hidden.name);
  LOG(WARNING) << "could not remove " << EscapeBytes(hidden.name.name)
               << " in directory " << hidden.name.directory
               << ", which keeps a removed file: " << removed;
}

absl::Status DirCacheFS::TryRemoveHiddenName(
    Request &request, HiddenFiles &hidden_files,
    const HiddenFiles::HiddenName &hidden) {
  return ChangeHiddenName(
      request, hidden_files, hidden,
      DiskRef<absl::Status(const Mutation &)>(
          [&](const Mutation &mutation)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                return RemoveHiddenAt(ctx_, request, mutation, hidden_files,
                                      hidden.ino, hidden.name);
              }));
}

absl::Status DirCacheFS::ChangeHiddenName(
    Request &request, HiddenFiles &hidden_files,
    const HiddenFiles::HiddenName &hidden,
    DiskRef<absl::Status(const Mutation &)> change) {
  // It may be the only name of a file that is to have its own back.
  RETURN_IF_ERROR(SettleTakenName(ctx_, request, hidden_files));
  InodeId directory = hidden.name.directory;
  ASSIGN_OR_RETURN(CachedAttr before, GetAttr(ctx_, directory));
  InodeId directories[] = {directory};
  ASSIGN_OR_RETURN(Mutation mutation,
                   BeginHiddenNameChange(ctx_, directories, hidden.ino));
  hidden_files.BeginChange();
  absl::Cleanup end = [&] {
    hidden_files.EndChange();
    mutation.End();
  };
  // Before the server is asked: a program of a dead mount hears of no later
  // change.
  DropKernelAttrs(mutation.Ids(), "the change of a hidden name");
  RETURN_IF_ERROR(KeepTimeOf(ctx_, request, hidden_files, directory, before));
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status changed = change(mutation);
  AskForNameOfClient(directory, mutation.Ids());
  MutationReturned(mutation, changed, /*journaled=*/true);
  return changed;
}

absl::Status DirCacheFS::CacheFailure() const {
  return ctx_.db.StorageFailure();
}

bool DirCacheFS::HasPriorHiddenNames() const {
  return ctx_.hidden_files.has_value() && ctx_.hidden_files->HasPrior();
}

void DirCacheFS::EndPriorHiddenNames(Request &request) {
  if (!ctx_.hidden_files.has_value()) return;
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  for (const HiddenFiles::HiddenName &hidden : hidden_files.EndPrior()) {
    absl::StatusOr<bool> shown = HasShownName(ctx_, request, hidden);
    // One that cannot be asked of waits too.
    LogIfFailed(shown.status(), "asking for the names of a removed file");
    if (shown.value_or(true)) {
      hidden_files.Wait(hidden.ino, hidden.name);
    } else {
      RemoveHiddenName(request, hidden_files, hidden);
    }
  }
}

void DirCacheFS::LeaveHiddenNames(Request &request) {
  if (!ctx_.hidden_files.has_value()) return;
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  if (mount_gone_) {
    // What dcfs itself has open the client would give a name of its own. A
    // delete that was refused, or a removal that nobody could read, may have a
    // descriptor yet, until dcfs has ended (row F3214).
    open_files_.Clear();
    for (const HiddenFiles::HiddenName &hidden : hidden_files.Names()) {
      if (!hidden_files.IsPrior(hidden)) {
        RemoveHiddenName(request, hidden_files, hidden);
      }
    }
  }
  for (InodeId directory : hidden_files.DirectoriesWithTimes()) {
    NoteBestEffort("giving a directory its modification time back at the stop",
                   StatNode(ctx_, request, directory).status());
  }
  if (!hidden_files.Names().empty()) return;
  LogIfFailed(hidden_files.ForgetDirectories(),
              "forgetting the notes of hidden names");
}

absl::Status DirCacheFS::RetireRemoved(Request &request, InodeId id,
                                       HeldFd &held) {
  RET_CHECK(!HasOpenFiles(id))
      << "retiring inode " << id << " with an open file";
  Removal removal{.id = id};
  // Over the removal of its hidden names too (RetiredInMemory): the sets are
  // then as they stay.
  AnswerMark mark(ctx_.answers, id);
  RETURN_IF_ERROR(DeleteRemovedRow(id, removal));
  RetiredInMemory(mark, request, id, removal.retired_row, std::move(held));
  return absl::OkStatus();
}

absl::Status DirCacheFS::DeleteRemovedRow(InodeId id, Removal &removal) {
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  if (!row.ok() && !absl::IsNotFound(row.status())) return row.status();
  // Model: for a stale handle, the identity model's stale reopen, which
  // makes the row go next (formal/IdentTrace.tla's T_IdResolve), as OpenNode
  // sends it right before ForgetStale: only once the delete has happened
  // (it may be refused alone, a step of phase 3, and the row then stays),
  // and before the "gone" line its InodeForgotten writes.
  auto stale_resolve = [&] {
    if (!removal.stale || !row.ok()) return;
    ctx_.events->IdentityResolved(
        ctx_, id,
        {.outcome = IdentityCheck::Outcome::kStaleHandle,
         .row_ino = row->backing_ino,
         .row_gen = row->backing_gen,
         .row_btime_known = row->btime.has_value(),
         .row_btime_sec = BtimeOrZero(*row).tv_sec,
         .row_btime_nsec = BtimeOrZero(*row).tv_nsec});
  };
  // Already gone is fine, as in ForgetRemoved: nothing else can be relying
  // on the row.
  if (absl::Status deleted = DeleteInode(ctx_, id, stale_resolve);
      !deleted.ok() && !absl::IsNotFound(deleted)) {
    return deleted;
  }
  removal.retired = true;
  if (row.ok()) removal.retired_row = *std::move(row);
  return absl::OkStatus();
}

void DirCacheFS::RetiredInMemory(const AnswerMark &mark, Request &request,
                                 InodeId id,
                                 const std::optional<CachedAttr> &row,
                                 HeldFd held) {
  // An unnamed file that was never linked goes this way too.
  tmpfiles_.erase(id);
  // The delete that was refused has worked: a retry would delete the row that
  // a link may give the file back.
  deletes_.Drop(id);
  // Its held descriptor would keep the unlinked file's space allocated
  // (design.md "mmap after close"); the removed record, if any, holds one.
  written_.Take(mark, id);
  // A row that was already gone (invalidated meanwhile) leaves nothing to
  // answer from.
  if (!row.has_value()) return;
  if (held != nullptr && lookups_.Counted(id).has_value()) {
    removed_.Keep(mark, id, RemovedFile{.row = *row, .fd = std::move(held)});
    return;
  }
  NoteHeldGeneration(ctx_, mark, id, row->fuse_gen);
  // The NFS client gives a file that is open a name of its own instead of
  // removing it.
  held = HeldFd();
  RemoveHiddenNames(request, row->backing_ino);
}

void DirCacheFS::ReadAttrs(Request &request, InodeId id,
                           absl::optional_ref<const FileDescriptor> fd,
                           std::string_view op, std::vector<AttrsRead> &reads) {
  absl::StatusOr<struct statx> stx = ReadPhase3Attrs(ctx_, request, id, fd);
  if (!stx.ok()) {
    LogPhase3Failure(op, stx.status());
    return;
  }
  reads.push_back({.id = id, .stx = *stx});
}

absl::Status DirCacheFS::RecordAttrs(const Mutation &mutation,
                                     std::span<const AttrsRead> reads,
                                     std::string_view op) {
  for (const AttrsRead &read : reads) {
    RETURN_IF_ERROR(Phase3Step(ctx_, op, [&] {
      return RecordPhase3Attrs(ctx_, mutation, read.id, read.stx);
    }));
  }
  return absl::OkStatus();
}

namespace {

// A removed object's attributes read through `fd`, a descriptor on it
// (ReadRemoval's: an open's, or the one held across the removal).
absl::StatusOr<RemovedRead> ReadThrough(Context &ctx, Request &request,
                                        InodeId id, const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(struct statx stx, ReadPhase3Attrs(ctx, request, id, fd));
  return RemovedRead{.stx = stx};
}

}  // namespace

uint32_t DirCacheFS::MostLinksAfterRemoval(InodeId id) const {
  constexpr uint32_t kAny = std::numeric_limits<uint32_t>::max();
  if (!ctx_.hidden_files.has_value()) return kAny;
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  LogPhase3Failure("a removal", row.status());
  if (!row.ok() || row->st.st_nlink == 0) return kAny;
  return static_cast<uint32_t>(row->st.st_nlink - 1);
}

bool DirCacheFS::HasNoName(InodeId id) const {
  if (!ctx_.hidden_files.has_value()) return false;
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  return row.ok() && row->st.st_nlink == 0;
}

bool DirCacheFS::ReadRemoved(Request &request, Removal &removal, InodeId parent,
                             bool is_dir, std::string_view op,
                             uint32_t most_links) {
  // A directory has exactly one link that matters here and no open-file
  // state in dcfs (Opendir keeps nothing), so the backing rmdir removed it
  // for good; its (necessarily empty) children cascade away with it. Below a
  // mountpoint name a native program may have put another at the name just
  // before, so it is read as a file is: its link count is 0 only if it is gone.
  // Pinned: HeldDescriptorFactsTest.OnlyARemovedDirectorysLinkCountIsZero
  if (is_dir && !ctx_.mountpoints.Below(parent)) {
    removal.fate = Removal::Fate::kRetire;
    return true;
  }
  // While dcfs has the file open, that fd is the reliable way to stat it
  // (the kernel and NFS clients may keep using the nodeid, and passthrough
  // keeps the backing file alive), and the row stays.
  HeldFd open_fd = OpenFdOf(removal.id);
  bool open = open_fd != nullptr;
  // Else the descriptor held across the removal still reaches the object,
  // whether or not links remain; else its handle, unless it is gone.
  absl::optional_ref<const FileDescriptor> fd =
      open ? absl::optional_ref<const FileDescriptor>(*open_fd)
           : absl::optional_ref<const FileDescriptor>(removal.held);
  absl::StatusOr<RemovedRead> read =
      fd.has_value() ? ReadThrough(ctx_, request, removal.id, *fd)
                     : ReadRemovedAttrs(ctx_, request, removal.id);
  if (read.ok() && read->stx.has_value()) {
    read->stx->stx_nlink = std::min(read->stx->stx_nlink, most_links);
  }
  if (read.ok()) {
    // Not open with no link left: gone but for a held descriptor (or
    // something outside dcfs pins the inode, but nothing reaches it through
    // dcfs any more). The row is retired.
    if (!open && read->stx.has_value() && read->stx->stx_nlink == 0) {
      removal.fate = Removal::Fate::kRetire;
      return true;
    }
    // An open object: the attributes kept unknown while its link count is 0
    // (WriteAttrs), the row kept until its last release.
    if (read->stx.has_value()) {
      removal.fate = Removal::Fate::kAttrs;
      removal.stx = *read->stx;
      return true;
    }
    removal.stale = read->stale;
  } else {
    LogPhase3Failure(op, read.status());
  }
  return false;
}

void DirCacheFS::ReadRemoval(Request &request, Removal &removal, InodeId parent,
                             bool is_dir, std::string_view op) {
  if (ReadRemoved(request, removal, parent, is_dir, op,
                  MostLinksAfterRemoval(removal.id))) {
    return;
  }
  // A directory's count is not of its names. A leftover row is harmless.
  if (is_dir) return;
  // Not read: its handle no longer decodes, which says nothing by itself
  // (xfs and btrfs answer ESTALE for an inode they cannot read), or the read
  // failed. The removal took one link all the same, and the row's count is
  // never below the object's (schema.sql, inodes.nlink): with one or none
  // left on it the object is gone, or lives on only through dcfs's open.
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, removal.id);
  // A row that cannot be read stays: a leftover one is harmless.
  LogPhase3Failure(op, row.status());
  bool last = row.ok() && row->st.st_nlink <= 1;
  removal.fate = last && OpenFdOf(removal.id) == nullptr
                     ? Removal::Fate::kRetire
                     : Removal::Fate::kCountOff;
}

absl::Status DirCacheFS::RecordRemoval(const Mutation &mutation,
                                       Removal &removal, std::string_view op) {
  switch (removal.fate) {
    case Removal::Fate::kRetire:
      return Phase3Step(ctx_, op,
                        [&] { return DeleteRemovedRow(removal.id, removal); });
    case Removal::Fate::kAttrs:
      return Phase3Step(ctx_, op, [&] {
        return RecordPhase3Attrs(ctx_, mutation, removal.id, removal.stx);
      });
    case Removal::Fate::kCountOff:
      return Phase3Step(ctx_, op,
                        [&] { return CountLinkOff(ctx_, removal.id); });
    case Removal::Fate::kNothing:
      return absl::OkStatus();
  }
  return absl::OkStatus();
}

void DirCacheFS::SettleRemoval(AnswerMark mark, Request &request,
                               Removal &removal, bool recorded) {
  // `mark` lasts over the calls on the source in here. The deletion of a
  // retired object has committed: its record is kept first, so that at each
  // of them the nodeid has its row or its record, and the sets are as they
  // stay.
  if (removal.fate == Removal::Fate::kRetire && recorded && removal.retired) {
    RetiredInMemory(mark, request, removal.id, removal.retired_row,
                    HeldFd(std::move(removal.held)));
    RetryRefusedDeletes(request);
    return;
  }
  // Before this one is noted, so that it waits for the next removal.
  RetryRefusedDeletes(request);
  if (removal.fate == Removal::Fate::kNothing && removal.held.has_value()) {
    deletes_.NoteUnread(removal.id, *std::move(removal.held));
    return;
  }
  if (removal.fate != Removal::Fate::kRetire) return;
  deletes_.NoteRefused(removal.id, HeldFd(std::move(removal.held)));
}

void DirCacheFS::RetryRefusedDeletes(Request &request) {
  deletes_.Retry(
      request, [this](InodeId id) { return HasOpenFiles(id); },
      PendingDeletes::Retire(
          [this, &request](InodeId id, HeldFd &held)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                return RetireRemoved(request, id, held);
              }));
}

namespace {

// Whether a LOOKUP answers from what dcfs knows though the attributes could not
// be read, for `unread`: not where the object is gone (ESTALE, unless it only
// may be: a placeholder's parent whose rename the cache could not record), nor
// for the two errors at which the kernel keeps the name (fs/fuse/dir.c:
// fuse_dentry_revalidate).
// Pinned: FuseRevalidateFactsTest.AFailedLookupDetachesWhatIsMountedOnTheName
bool AnswersThoughUnread(const absl::Status &unread) {
  int err = StatusToErrno(unread);
  if (err == ESTALE) return MayBeGone(unread);
  return err != EINTR && err != ENOMEM;
}

}  // namespace

absl::StatusOr<EntryReply> DirCacheFS::StubEntry(Request &request, InodeId id) {
  absl::StatusOr<SubvolumeRow> stub = GetSubvolume(ctx_, id);
  if (!stub.ok() && absl::IsNotFound(stub.status())) {
    // A listing found it gone: its pin, which would still answer
    // (kernel_facts_btrfs_subvol_test's B7), goes with it
    // (formal/subvol_pins.tla, UnlistedNotServed).
    pins_.erase(id);
    placeholders_.erase(id);
    return ErrnoToStatus(ESTALE, absl::StrCat("No boundary stub for nodeid ",
                                              static_cast<uint64_t>(id)));
  }
  RETURN_IF_ERROR(stub.status());
  // A snapshot's placeholder is no subvolume, and its handle never reopens
  // (kernel_facts_btrfs_subvol_test's B9), so nothing pins it.
  ReplyAttr reply;
  if (IsMadePlaceholder(id)) {
    ASSIGN_OR_RETURN(reply, PlaceholderAttr(request, *stub));
  } else if (IsPlaceholderStub(id)) {
    // An automount point, or a case-insensitive or encrypted directory: as its
    // directory's listing read it. To ask again is a request to the server,
    // which may be away, or a read of the disk, for a directory that is there
    // to be mounted over. A change of it shows at the next listing. Its owner
    // is of SOURCE's id mapping, and is read again if that changes
    // (cache::ForgetEveryOwner).
    reply = ReplyAttr{.attr = stub->attr};
    reply.attr.valid = true;
  } else {
    ASSIGN_OR_RETURN(struct statx root, PinnedRootStat(request, *stub));
    // A root time that is no time is replied as the row's, as the probe
    // that recorded the row keeps it (russ, 2026-12-01, option (a) of row
    // F1357; SetRefused).
    reply = WithStatxLogged(id, stub->attr, root);
    reply.raw_times.reset();
    // Its row keeps no access time of dcfs's (kSqlPutSubvolume), which never
    // lists it.
    if (std::optional<StatxTimeSet> times = StatxTimes(root)) {
      reply.attr.times = times;
    }
  }
  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(id);
  entry.generation = stub->attr.fuse_gen;
  ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
  entry.attr_timeout = kKernelCacheTimeout;
  entry.entry_timeout = kKernelCacheTimeout;
  // Writes inside a subvolume never reach dcfs: the kernel asks again at
  // each stat, which the pin answers from memory (formal/subvol_pins.tla,
  // AttrsLive).
  if (IsSubvolumeStub(id)) entry.attr_timeout = absl::ZeroDuration();
  // Each walk of a made placeholder's name looks it up again (fs/fuse/dir.c:
  // fuse_dentry_revalidate), which makes a new one (PlaceholderAttr).
  // Pinned: FuseTimeoutFactsTest.AZeroEntryTimeoutAsksOnEveryWalk
  if (IsMadePlaceholder(id)) {
    entry.attr_timeout = absl::ZeroDuration();
    entry.entry_timeout = absl::ZeroDuration();
  }
  return entry;
}

bool DirCacheFS::IsMadePlaceholder(InodeId id) const {
  return IsPlaceholderStub(id) &&
         ctx_.filesystem.empty_subvolume_dir_ino.has_value();
}

absl::StatusOr<ReplyAttr> DirCacheFS::PlaceholderAttr(
    Request &request, const SubvolumeRow &stub) {
  bool remake = request.remaking_placeholder == stub.id;
  if (auto it = placeholders_.find(stub.id);
      !remake && it != placeholders_.end() && it->second.attr.valid) {
    return it->second;
  }
  // The parent is no stub: a stub refuses everything inside it.
  ASSIGN_OR_RETURN(CachedAttr parent_row, RequireAttr(stub.parent));
  absl::StatusOr<EntryReply> parent =
      EntryForAttr(request, stub.parent, parent_row, std::nullopt);
  absl::StatusOr<absl::Time> now = ctx_.now().ToStatusOr();
  const absl::Status &made = parent.ok() ? now.status() : parent.status();
  // Looked up after the parent was asked: nothing that points into the table
  // is held across a call of the backing.
  auto held = placeholders_.find(stub.id);
  // An error would have the kernel detach what is mounted on the one it holds
  // (EntryOfKnownDirectory).
  if (!made.ok() && held != placeholders_.end() && AnswersThoughUnread(made)) {
    LogUnread(stub.parent, made);
    return held->second;
  }
  RETURN_IF_ERROR(made);
  if (!remake && held != placeholders_.end()) {
    CachedAttr &kept = held->second.attr;
    kept.st.st_uid = parent->attr.st_uid;
    kept.st.st_gid = parent->attr.st_gid;
    kept.valid = true;
    return held->second;
  }
  // The row keeps the placeholder's nodeid (st_ino) and generation.
  ReplyAttr reply{.attr = stub.attr};
  CachedAttr &attr = reply.attr;
  attr.valid = true;
  // S_IFDIR | S_IRUGO | S_IWUSR | S_IXUGO (fs/btrfs/inode.c:new_simple_dir).
  // Pinned: SubvolFactsTest.APlaceholderIsMadeAnewAtEachInstantiation
  attr.st.st_mode = S_IFDIR | S_IRUSR | S_IRGRP | S_IROTH | S_IWUSR | S_IXUSR |
                    S_IXGRP | S_IXOTH;
  // fs/inode.c:inode_init_always_gfp, Linux v6.18.
  // Pinned: SubvolFactsTest.APlaceholderIsMadeAnewAtEachInstantiation
  attr.st.st_nlink = 1;
  attr.st.st_rdev = 0;
  attr.st.st_size = 0;
  attr.st.st_blocks = 0;
  // The superblock's block size (fs/stat.c:generic_fillattr), as the
  // parent's.
  // Pinned: SubvolFactsTest.APlaceholderIsMadeAnewAtEachInstantiation
  attr.st.st_blksize = parent->attr.st_blksize;
  attr.st.st_uid = parent->attr.st_uid;
  attr.st.st_gid = parent->attr.st_gid;
  attr.btime.reset();
  // btrfs copies the parent's atime field as it is, one that is no time
  // too: then the reply carries the three times as they are.
  if (absl::StatusOr<absl::Time> atime = FromTimespec(parent->attr.st_atim);
      atime.ok()) {
    attr.times = StatxTimeSet{.atime = *atime, .mtime = *now, .ctime = *now};
  } else {
    reply.raw_times = RawTimes{.atime = parent->attr.st_atim,
                               .mtime = absl::ToTimespec(*now),
                               .ctime = absl::ToTimespec(*now)};
  }
  if (remake) {
    request.remade_placeholder = reply;
  } else {
    placeholders_.emplace(stub.id, reply);
  }
  return reply;
}

absl::StatusOr<EntryReply> DirCacheFS::SubvolumeEntry(Request &request,
                                                      InodeId id) {
  ASSIGN_OR_RETURN(FoundSubvolume found, FindSubvolume(ctx_, request, id));
  EntryReply entry{};
  entry.nodeid = found.identity.nodeid;
  entry.generation = found.identity.generation;
  ASSIGN_OR_RETURN(entry.attr, StatOf(found.attr));
  // Never 0, as a stub's StubEntry is, whatever its times and wherever it is:
  // the kernel's reconnection of the decoded directory asks its attributes
  // (fs/exportfs/expfs.c:get_name, vfs_getattr_nosec, Linux v6.18) before it
  // lists the parent, which records the row StubEntry needs. That listing's
  // entry, or below a mountpoint name the lookup after it, replaces this
  // timeout with 0.
  // Pinned: PlainFuseHandlesTest.AForgottenDirectoryIsReconnectedToTheRoot
  entry.attr_timeout = kKernelCacheTimeout;
  entry.entry_timeout = kKernelCacheTimeout;
  return entry;
}

absl::StatusOr<struct statx> DirCacheFS::PinnedRootStat(
    Request &request, const SubvolumeRow &stub) {
  if (auto pin = pins_.find(stub.id); pin != pins_.end()) {
    // A deleted subvolume's pin would still answer (B7 of
    // kernel_facts_btrfs_subvol_test; formal/subvol_pins.tla,
    // DeadNotServed).
    absl::Status live = CheckPinLive(ctx_, request, stub, pin->second.handle);
    if (CarriedErrno(live) == ESTALE) pins_.erase(pin);
    RETURN_IF_ERROR(live);
    BackingCall(request, kPinnedRootCall);
    return StatFd(ctx_, request, pin->second.fd);
  }
  ASSIGN_OR_RETURN(PinnedRoot pinned, PinBoundary(ctx_, request, stub));
  // A mountpoint's is held no longer than this (formal/subvol_pins.tla,
  // MountpointsNeverPinned).
  if (ctx_.mountpoints.Covers(stub.id)) return pinned.stx;
  pins_.emplace(stub.id, Pin{.fd = std::move(pinned.fd),
                             .handle = std::move(pinned.handle)});
  return pinned.stx;
}

void DirCacheFS::SweepPins(Request &request) {
  if (pins_.empty()) return;
  // One point read: no row went since the last sweep, so no pin lost its.
  absl::StatusOr<int64_t> dropped = GetSubvolumeRowsDropped(ctx_);
  if (!dropped.ok()) {
    LOG(WARNING) << "could not read the dropped subvolume rows to sweep the "
                    "pins, which stay: "
                 << dropped.status();
    return;
  }
  if (*dropped == rows_dropped_at_sweep_) return;
  bool all_checked = true;
  for (InodeId id : SortedKeys(pins_)) {
    auto pin = pins_.find(id);
    if (absl::StatusOr<SubvolumeRow> row = GetSubvolume(ctx_, id);
        row.ok() || !absl::IsNotFound(row.status())) {
      all_checked = all_checked && row.ok();  // unreadable: ask again
      continue;
    }
    absl::StatusOr<bool> gone = PinGone(ctx_, request, pin->second.handle);
    if (!gone.ok()) {
      LOG(WARNING) << "could not check the pin of subvolume nodeid "
                   << static_cast<uint64_t>(id)
                   << " with no row: " << gone.status();
      all_checked = false;
      continue;
    }
    // A live subvolume's pin without a row stays, and is asked about again
    // at the next sweep: the subvolume may be deleted meanwhile.
    if (*gone) {
      pins_.erase(pin);
    } else {
      all_checked = false;
    }
  }
  if (all_checked) rows_dropped_at_sweep_ = *dropped;
}

bool DirCacheFS::RunDueSyncPoint(Request &request) {
  ClockReading now = ctx_.now();
  spinups_.Begins(now);
  // The pins are swept at each sync point, which comes with a request
  // (formal/subvol_pins.tla, Sweep).
  bool more = periodic_sync_.RunDueSyncPoint(
      request, now,
      DiskRef<void()>([this, &request]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                          kMayWaitForDisk) { SweepPins(request); }));
  if (now.ok()) {
    spinups_.Worked(ctx_.backing_calls.load(std::memory_order_relaxed), now);
  }
  return more;
}

absl::Status DirCacheFS::SyncNow(Request &request) {
  return periodic_sync_.SyncNow(request);
}

void DirCacheFS::SettlePlaceholder(InodeId id) {
  if (lookups_.Counted(id).has_value()) return;
  placeholders_.erase(id);
}

bool DirCacheFS::MeansAnotherObject(const ProtocolRequest &request) const {
  if (ctx_.held_generations.empty()) return false;
  if (request.op == Op::kLookup && request.name == ".") return false;
  return absl::c_any_of(std::array{request.ino, request.newparent},
                        [&](Ino id) {
                          auto held = ctx_.held_generations.find(id);
                          if (held == ctx_.held_generations.end()) return false;
                          // One with no row, or that cannot be read, gets its
                          // error as ever.
                          absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
                          return row.ok() && row->fuse_gen != held->second;
                        });
}

bool DirCacheFS::KernelHolds(const EntryReply &entry) const {
  auto id = static_cast<InodeId>(entry.nodeid);
  if (!lookups_.Counted(id).has_value()) return false;
  auto held = ctx_.held_generations.find(id);
  return held == ctx_.held_generations.end() ||
         held->second == entry.generation;
}

void DirCacheFS::CountLookup(InodeId id) {
  StepLifetime(lookups_, DaemonLifetimes::EntryReplied{.id = id});
  DropHeldGeneration(id);
}

void DirCacheFS::DropHeldGeneration(InodeId id) {
  if (!ctx_.held_generations.contains(id)) return;
  ForgetHeldGeneration(ctx_, AnswerMark(ctx_.answers, id), id);
}

std::optional<std::string> DirCacheFS::MountpointOf(
    const ProtocolRequest &request) const {
  const MountpointNames &mountpoints = ctx_.mountpoints;
  if (mountpoints.names.empty()) return std::nullopt;
  for (Ino id : {request.ino, request.newparent}) {
    if (auto it = mountpoints.ids.find(id); it != mountpoints.ids.end()) {
      return it->second.name;
    }
  }
  // The name itself, but its LOOKUP (served as any name's, EntryFor
  // answering): removed, renamed, or made again.
  if (request.ino == kRootInode && request.op != Op::kLookup &&
      mountpoints.names.contains(request.name)) {
    return std::string(request.name);
  }
  if (request.newparent == kRootInode &&
      mountpoints.names.contains(request.newname)) {
    return std::string(request.newname);
  }
  return std::nullopt;
}

absl::Status DirCacheFS::FollowOverflowIdsOfIdmappedSource() {
  absl::StatusOr<OverflowIds> now = opts_.proc_dir.ReadOverflowIds();
  if (!now.ok()) {
    LOG_EVERY_N_SEC(WARNING, 60)
        << "Could not read which ids a stat shows for an owner that SOURCE's "
           "mount does not map, taking them as they were: "
        << now.status();
    return absl::OkStatus();
  }
  if (*now == ctx_.overflow_ids) return absl::OkStatus();
  AllAnswerMark mark(ctx_.answers);
  RETURN_IF_ERROR(ChangeOverflowIds(ctx_, mark, *now))
      << "forgetting the owners read before kernel.overflowuid or "
         "kernel.overflowgid changed";
  for (InodeId id : SortedKeys(placeholders_)) {
    placeholders_.at(id).attr.valid = false;
  }
  return absl::OkStatus();
}

void DirCacheFS::LookAtSides(Request &state, const ProtocolRequest &request) {
  for (Ino ino : {request.ino, request.newparent}) {
    absl::Status looked = LookAtSide(ctx_, state, static_cast<InodeId>(ino));
    if (looked.ok()) continue;
    // (A rename that must know asks again.)
    LOG_EVERY_N_SEC(WARNING, 60)
        << "whether directory " << ino
        << " is below a name of mountpoints= is not known, so nothing of "
           "it is cached until a look finds it: "
        << looked;
  }
}

namespace {

// What a mountpoint shows of `st`, its directory's: whom it lets in, and its
// number. The rest is an empty directory's, whatever is in it (russ,
// 2026-12-18: "Empty dir, refuse changes"): two links, and its times the epoch,
// so that nobody takes them for the backing's.
// `Stat` is struct stat or a row's StatFields.
template <typename Stat>
Stat AsAnEmptyDirectory(const Stat &st) {
  Stat empty = {};
  empty.st_ino = st.st_ino;
  empty.st_mode = st.st_mode;
  empty.st_uid = st.st_uid;
  empty.st_gid = st.st_gid;
  empty.st_nlink = 2;
  return empty;
}

}  // namespace

absl::StatusOr<ino_t> DirCacheFS::MountpointIno(InodeId id) {
  // (A stub's is derived from its subvolume, as its nodeid.)
  if (IsStub(id)) return static_cast<ino_t>(id);
  ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  return row.backing_ino;
}

absl::StatusOr<EntryReply> DirCacheFS::MountpointEntry(Request &request,
                                                       InodeId id) {
  // Whom it lets in is the kernel's to check, by what the backing has
  // (default_permissions): of what is below it a program or a handle reaches
  // what it would on the backing.
  // Pinned: SearchedFuseHandlesTest.TheServersModeAndAclDecideWhoSearches
  // Pinned: NfsFactsTest.ADirectoryIsSearchedAsWhoSendsTheHandleOfWhatIsInIt
  EntryReply entry{};
  if (IsStub(id)) {
    ASSIGN_OR_RETURN(entry, StubEntry(request, id));
  } else {
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    ASSIGN_OR_RETURN(entry, EntryForAttr(request, id, row));
  }
  entry.attr = AsAnEmptyDirectory(entry.attr);
  entry.attr_timeout = absl::ZeroDuration();
  entry.entry_timeout = kKernelCacheTimeout;
  return entry;
}

absl::Status DirCacheFS::ServeMountpoint(Request &state, FuseRequest &req,
                                         const ProtocolRequest &request,
                                         std::string_view name,
                                         DiskRef<absl::Status()> handler) {
  // INFO, once per name per run (russ, 2026-12-18: "INFO, once per name per
  // run"): systemd's check that a mount point is empty, before it mounts
  // the bind, reaches dcfs at every boot, so the line says what is known,
  // not that the mount is missing.
  if (mountpoints_logged_.FirstTime(std::string(name))) {
    LOG(INFO) << "a request (" << request << ") reached mountpoint "
              << EscapeBytes(name)
              << " before anything was mounted over it; served an empty "
                 "directory, changes refused (systemd checks a mount point "
                 "this way before mounting over it; see dcfs(8), \"Binding "
                 "a raw directory over its name\"); later requests on it are "
                 "not logged";
  }
  InodeId id = static_cast<InodeId>(request.ino);
  switch (request.op) {
    // Their handlers answer a mountpoint themselves (an empty listing), or as
    // any directory that changes with no request (its xattrs, its ACL among
    // them, which the kernel checks), or read nothing of it (STATFS: its
    // filesystem's). ACCESS is denied as everywhere, and logged: none comes,
    // since Init() refuses a mount without default_permissions.
    case Op::kAccess:
    case Op::kOpendir:
    case Op::kReaddir:
    case Op::kReaddirplus:
    case Op::kReleasedir:
    case Op::kRelease:
    case Op::kGetxattr:
    case Op::kListxattr:
    case Op::kStatfs:
      return handler();
    case Op::kLookup: {
      // A child that the kernel holds, by the name it found it at. (If the
      // name leads to another object now, that one was not opened by handle.)
      if (std::optional<Ino> held = walks_.ChildAt(request.ino, request.name);
          held.has_value()) {
        ASSIGN_OR_RETURN(EntryReply entry, EntryBelow(state, id, request.name));
        // (An Ino, as a subvolume's nodeid is negative there.)
        if (held == static_cast<Ino>(entry.nodeid) && KernelHolds(entry)) {
          return ReplyEntry(state, req, entry);
        }
      }
      // Inside an empty directory: its "." and "..", nothing else.
      if (request.name == ".") {
        ASSIGN_OR_RETURN(EntryReply entry, MountpointEntry(state, id));
        return ReplyEntry(state, req, entry);
      }
      if (request.name == "..") {
        ASSIGN_OR_RETURN(EntryReply entry, EntryFor(state, kRootInode));
        return ReplyEntry(state, req, entry);
      }
      return req.ReplyErrno(ENOENT);
    }
    case Op::kGetattr: {
      ASSIGN_OR_RETURN(EntryReply entry, MountpointEntry(state, id));
      return req.ReplyAttr(entry.attr, entry.attr_timeout);
    }
    case Op::kReadlink:
      return req.ReplyErrno(EINVAL);
    case Op::kIoctl:
      return req.ReplyErrno(ENOTTY);
    case Op::kFsyncdir:
    case Op::kFsync:
    case Op::kFlush:
      return req.ReplyErrno(0);
    // A regular file's requests: none comes for a mountpoint, a directory.
    case Op::kOpen:
    case Op::kRead:
    case Op::kLseek:
    // The changes at or below it (russ, 2026-12-18: "Empty dir, refuse
    // changes"). EROFS: it cannot be changed here, which no permission
    // would allow either; EACCES would send the caller after its
    // permissions.
    case Op::kSetattr:
    case Op::kMknod:
    case Op::kMkdir:
    case Op::kUnlink:
    case Op::kRmdir:
    case Op::kSymlink:
    case Op::kRename:
    case Op::kLink:
    case Op::kLinkTmpfile:
    case Op::kWrite:
    case Op::kSetxattr:
    case Op::kRemovexattr:
    case Op::kCreate:
    case Op::kFallocate:
    case Op::kCopyFileRange:
    case Op::kTmpfile:
    // Never a request here: a FORGET has no reply and is not served through
    // this, and the others are no operation. Refused, as before each had a
    // name.
    case Op::kForget:
    case Op::kBatchForget:
    case Op::kOther:
    case Op::kCount:
      return req.ReplyErrno(EROFS);
  }
}

absl::Status DirCacheFS::RefuseStub(FuseRequest &req, InodeId id,
                                    std::string_view op, int err) {
  // A stub whose row is gone (its dentry relisted, or recovered) is a stale
  // nodeid like any other: ESTALE makes the kernel's path walk look the
  // name up again (LOOKUP_REVAL) and find what it is now (review L3).
  absl::StatusOr<SubvolumeRow> current = GetSubvolume(ctx_, id);
  if (!current.ok() && absl::IsNotFound(current.status())) {
    pins_.erase(id);  // as StubEntry's
    placeholders_.erase(id);
    return req.ReplyErrno(ESTALE);
  }
  if (stubs_logged_.FirstTime(id)) {
    const absl::StatusOr<SubvolumeRow> &stub = current;
    LOG(ERROR) << "refusing " << op << " on or inside the boundary stub "
               << (stub.ok() ? EscapeBytes(stub->name) : "(unreadable)")
               << " (nodeid " << static_cast<uint64_t>(id) << ", in directory "
               << (stub.ok() ? stub->parent : 0) << ") with " << ErrnoName(err)
               << ": a subvolume, a share the NFS client would mount there, or "
                  "a case-insensitive or encrypted directory, none of which "
                  "dcfs serves: mount it over the stub (see dcfs(8)); logged "
                  "once per stub";
  }
  return req.ReplyErrno(err);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryFor(
    Request &request, InodeId id,
    std::optional<InterruptionPoint> interruption_point) {
  if (ctx_.mountpoints.Covers(id)) return MountpointEntry(request, id);
  if (IsStub(id)) return StubEntry(request, id);
  ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(id));
  return EntryForAttr(request, id, attr, interruption_point);
}

absl::StatusOr<std::string> DirCacheFS::AclOf(Request &request, InodeId id) {
  if (auto it = removed_.Find(id); it != removed_.end()) {
    BackingCall(request, "ReadAclFd");
    return ReadAclFd(*it->second.fd);
  }
  absl::StatusOr<std::optional<std::string>> known =
      GetXattr(ctx_, id, kAclAccessXattr);
  if (known.ok() && known->has_value()) return *std::move(*known);
  // No row is one that was not asked for yet (XattrsOf in backing.cc).
  if (!known.ok() && !absl::IsNotFound(known.status())) return known.status();
  BackingCall(request, "RefreshXattr");
  HeldFd open = OpenFdOf(id);
  InlineIo io;
  co::Request<absl::StatusOr<std::optional<std::string>>> run(
      io, RefreshXattr(ctx_, request, id, kAclAccessXattr, open));
  ASSIGN_OR_RETURN(std::optional<std::string> read, AnswerAtOnce(io, run));
  return std::move(read).value_or("");
}

absl::StatusOr<Credentials> DirCacheFS::CallerTheKernelJudged(
    const FuseRequest &req) const {
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  // (Root's are empty: Credentials.)
  if (caller.groups_unknown && caller.uid != 0 &&
      !ctx_.filesystem.checks_the_requester) {
    caller.capabilities.Add(CAP_DAC_OVERRIDE);
  }
  return caller;
}

absl::Status DirCacheFS::AskAsCaller(Request &request, FuseRequest &req,
                                     InodeId id, int mode) {
  // (Root is the server's too: ServerSurelyLetsRead's precondition.)
  if (!ctx_.filesystem.checks_the_requester || req.caller_uid() == 0) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  if (auto it = removed_.Find(id); it != removed_.end()) {
    BackingCall(request, "AccessFdAs");
    return AccessFdAs(caller, *it->second.fd, mode);
  }
  // ESTALE of an object that has no row any more, not what the question says.
  RETURN_IF_ERROR(RequireAttr(id).status());
  return AccessAs(ctx_, request, caller, id, mode, OpenFdOf(id));
}

bool DirCacheFS::KernelSearchesRightly(Request &request, InodeId dir) {
  if (!ctx_.filesystem.checks_the_requester) return true;
  absl::StatusOr<CachedAttr> attr = RequireAttr(dir);
  if (!attr.ok() || !attr->valid) return false;
  absl::StatusOr<std::string> acl = "";
  if (ctx_.filesystem.nfs4_acls) acl = AclOf(request, dir);
  return acl.ok() && KernelSearchesAsServer(attr->st.st_uid, attr->st.st_gid,
                                            attr->st.st_mode, *acl);
}

absl::StatusOr<bool> DirCacheFS::RefusesTheWalk(Request &request,
                                                FuseRequest &req, InodeId dir,
                                                std::string_view name) {
  if (req.caller_uid() == 0 || KernelSearchesRightly(request, dir)) {
    return false;
  }
  absl::Status asked = AskAsCaller(request, req, dir, X_OK);
  if (asked.ok()) return false;
  // The server's call was interrupted, or the directory is gone.
  int error = StatusToErrno(asked);
  if (error == EINTR || error == ESTALE) return asked;
  // The kernel detaches every mount on a name that it holds, or below, at any
  // error of a LOOKUP but these two (docs/design.md, "Who gets in").
  // Pinned: FuseRevalidateFactsTest.AFailedLookupDetachesWhatIsMountedOnTheName
  absl::StatusOr<LookupResult> found =
      LookupOrPopulate(ctx_, request, dir, name);
  bool may_be_held =
      !found.ok() || (found->kind != LookupResult::Kind::kNegative &&
                      lookups_.Counted(found->id).has_value());
  if (!may_be_held) return asked;
  LOG_IF(WARNING, error != EACCES)
      << "could not ask the server about a walk through directory " << dir
      << ", answered with ENOMEM to keep the mounts below: " << asked;
  RETURN_IF_ERROR(req.ReplyErrno(ENOMEM));
  return true;
}

absl::Status DirCacheFS::AskToRead(Request &request, FuseRequest &req,
                                   InodeId id, const CachedAttr &attr) {
  if (!ctx_.filesystem.checks_the_requester || req.caller_uid() == 0) {
    return absl::OkStatus();
  }
  auto is_sure_with = [&](std::string_view acl) {
    return ServerSurelyLetsRead(req.caller_uid(), attr.st.st_uid,
                                attr.st.st_mode, acl);
  };
  // The ACL is read only if it may settle the question, and once read is known.
  // (Attributes that are marked unknown may be older than a chown.)
  if (attr.valid && is_sure_with("")) {
    absl::StatusOr<std::string> acl = AclOf(request, id);
    if (acl.ok() && is_sure_with(*acl)) return absl::OkStatus();
  }
  return AskAsCaller(request, req, id, R_OK);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryForAttr(
    Request &request, InodeId id, CachedAttr attr,
    std::optional<InterruptionPoint> interruption_point) {
  ASSIGN_OR_RETURN(
      ReplyAttr reply,
      FreshAttr(request, id, ReplyAttr{.attr = attr}, interruption_point));

  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(id);
  entry.generation = reply.attr.fuse_gen;
  ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
  entry.attr_timeout = ReplyTimeoutFor(request, id, reply);
  entry.entry_timeout = kKernelCacheTimeout;
  return entry;
}

absl::Duration DirCacheFS::ReplyTimeoutFor(Request &request, InodeId id,
                                           const ReplyAttr &reply) const {
  // A reply that carries times as the backing reported them, uncached, is
  // asked for again.
  if (reply.raw_times.has_value()) return absl::ZeroDuration();
  if (OwnerMayShowOtherwise(request, reply.attr)) return absl::ZeroDuration();
  // Whether the row records the attributes (a record can fail, or a mutation
  // overlap the read: CanFill) changes nothing here. They are what the
  // backing said at this reply, and the kernel's copy stays right until the
  // object changes: a change dcfs makes drops that copy after its phase 3,
  // recorded or not (DropKernelAttrs), and what changes with no request is
  // known from memory, not from the row (AttrTimeoutFor).
  return AttrTimeoutFor(id, reply.attr.st.st_mode);
}

bool DirCacheFS::OwnerMayShowOtherwise(Request &request,
                                       const CachedAttr &attr) const {
  // One that is mapped to the same id costs the same requests, and is answered
  // as rightly.
  if (!ctx_.mounts.source_is_idmapped()) return false;
  if (ctx_.overflow_ids.MayBeOf(attr.st.st_uid, attr.st.st_gid)) return true;
  // From the rows alone, which were read when the settings were those.
  if (request.first_backing_call.empty()) return false;
  // Read during this request, before or after a change of them in it.
  absl::StatusOr<OverflowIds> now = opts_.proc_dir.ReadOverflowIds();
  return !now.ok() || now->MayBeOf(attr.st.st_uid, attr.st.st_gid);
}

bool DirCacheFS::KernelMayWrite(InodeId id) const {
  // Kept for a dead connection: its dead mount's holders may write it
  // through a passthrough open or a mapping at any moment, with no request
  // (formal/dcfs_steps.tla, DeadWrite), as a written file's mapping may.
  return holds_.IsWriting(id) || written_.Contains(id) ||
         ctx_.dead_held.contains(id);
}

bool DirCacheFS::IsWrittenFile(InodeId id) const {
  // Context::written and Context::removed are written_ and removed_'s
  // identities (they point it there).
  return MayBePunched(ctx_, id);
}

bool DirCacheFS::ReleasedXattrsWanted(InodeId id) const {
  return IsWrittenFile(id) && !removed_.Contains(id);
}

void DirCacheFS::RecordReleasedXattrs(Request &request, InodeId id,
                                      const FileDescriptor &fd) {
  if (!ReleasedXattrsWanted(id)) return;
  CacheFill snapshot = BeginFill(ctx_);
  std::optional<std::vector<std::pair<std::string, std::string>>> xattrs =
      ReadReleasedXattrs(ctx_, request, id, fd);
  if (!xattrs.has_value()) return;
  absl::Status recorded = FillXattrs(ctx_, snapshot, id, *xattrs).status();
  if (!recorded.ok()) {
    LOG(WARNING) << "Release: could not record the xattrs of written inode "
                 << id << ", leaving them as they are: " << recorded;
  }
}

absl::optional_ref<const FileDescriptor> DirCacheFS::UnseenFdOf(
    InodeId id, const HeldFd &open) const {
  // Held: its opens' descriptor (unknown on read), whether or not it is
  // written.
  if (open != nullptr) return *open;
  return written_.HeldOf(id);
}

bool DirCacheFS::IsKnownOutside(InodeId id) const {
  if (!ctx_.MayLackSide()) return true;
  absl::StatusOr<bool> known = KnownOutside(ctx_, id);
  return known.ok() && *known;
}

absl::Duration DirCacheFS::NegativeTimeoutIn(Request &request, InodeId dir) {
  return IsNeverRecorded(ctx_, dir) || !KernelSearchesRightly(request, dir)
             ? absl::ZeroDuration()
             : kKernelCacheTimeout;
}

absl::Duration DirCacheFS::NameTimeoutIn(Request &request, InodeId dir,
                                         const EntryReply &entry) {
  return NameTimeoutIn(dir, entry, KernelSearchesRightly(request, dir));
}

absl::Duration DirCacheFS::NameTimeoutIn(InodeId dir, const EntryReply &entry,
                                         bool searched_rightly) const {
  if (!searched_rightly || IsNeverRecorded(ctx_, dir)) {
    return absl::ZeroDuration();
  }
  // A directory's name outside goes nowhere else; any other's a RENAME may
  // take below, with its timeout (fs/dcache.c:d_move), and its reply has none
  // to change that (formal/names_below.tla, KeptNamesTrue).
  // Pinned: FuseHandlesTest.ARenamedNameKeepsItsTimeout
  // The same of one that goes where a killed run's request may take it away.
  if (ctx_.hidden_files.has_value() && !ctx_.hidden_files->late().empty()) {
    return absl::ZeroDuration();
  }
  bool may_move = !S_ISDIR(entry.attr.st_mode) || ctx_.mountpoints.Below(dir);
  return ctx_.mountpoints.Guarded() && may_move ? absl::ZeroDuration()
                                                : entry.entry_timeout;
}

absl::Duration DirCacheFS::EntryTimeoutFor(std::string_view name) const {
  return MayHaveNameOfClient(ctx_, name) ? absl::ZeroDuration()
                                         : kKernelCacheTimeout;
}

absl::Duration DirCacheFS::AttrTimeoutFor(InodeId id, mode_t mode) const {
  // A store through a MAP_SHARED mapping (KernelMayWrite) changes the file
  // without invalidating the kernel's cache; a zero timeout makes it ask,
  // and dcfs answers from a descriptor it holds (audit-races F1b). A
  // removed object has left written_ but may still be mapped
  // (formal/kcache.tla's Zero).
  // What is not known to be outside every mountpoint name changes natively,
  // and the NFS client changes what is suspect as unseen. A dead mount's read
  // moves an access time in the same way.
  if (KernelMayWrite(id) || removed_.Contains(id) || !IsKnownOutside(id) ||
      IsSuspect(ctx_, id) || (ctx_.files_unseen && S_ISREG(mode))) {
    return absl::ZeroDuration();
  }
  // And, if the cache missed removals, whatever it has no attributes of.
  if (ctx_.hidden_files.has_value() &&
      ctx_.hidden_files->before().cache_missed_removals) {
    absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
    if (!row.ok() || !row->valid) return absl::ZeroDuration();
  }
  return kKernelCacheTimeout;
}

absl::Status DirCacheFS::RefreshAttrsOf(Request &request, InodeId id) {
  // Always the case for an inode open for writing (its attributes stay
  // unknown while the kernel may be writing to it): the fd is already open,
  // so this is one statx that touches no disk, not a reopen by handle.
  if (HeldFd fd = OpenFdOf(id); fd != nullptr) {
    return RefreshAttrsFromFd(ctx_, request, id, *fd);
  }
  return RefreshAttrs(ctx_, request, id);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryAfterPhase2(
    Request &request, InodeId id, const struct statx &fetched,
    absl::optional_ref<const struct statx> probed) {
  if (fetched.stx_mask != 0) {
    // What phase 3 read, whether or not it could record it.
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    ReplyAttr reply = WithStatxLogged(id, row, fetched);
    EntryReply entry{};
    entry.nodeid = static_cast<uint64_t>(id);
    entry.generation = reply.attr.fuse_gen;
    ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
    entry.attr_timeout = ReplyTimeoutFor(request, id, reply);
    entry.entry_timeout = kKernelCacheTimeout;
    return entry;
  }
  absl::StatusOr<EntryReply> entry = EntryFor(request, id);
  if (entry.ok()) return *entry;
  // Last resort: the row's last known attributes, marked unknown already
  // (phase 1), rather than failing an operation that happened. A new
  // object's are its probe's, which the row holds only if its times were
  // times: the probe is replied, as reported. A row with no times (inserted
  // from a statx whose times were not times, not filled since) has nothing
  // to reply: for now the read's error is returned (not logged here; the
  // caller replies it), never a stand-in time. That is interim: row F1358
  // replies the raw times, uncached (design.md, runtime invariant checks).
  ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  if (!probed.has_value() && !row.times.has_value()) return entry.status();
  // A time that is no time is warned about first: under the daemon's one
  // limit (MayWarnUncached) the line that names the inode and its values
  // goes before the cache's failure to record, which its own lines name.
  ReplyAttr reply = probed.has_value() ? WithStatxLogged(id, row, *probed)
                                       : ReplyAttr{.attr = row};
  LogUncachedReply("reply", entry.status());
  return EntryForThisReply(id, reply);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryForThisReply(
    InodeId id, const ReplyAttr &reply) {
  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(id);
  entry.generation = reply.attr.fuse_gen;
  ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
  entry.attr_timeout = absl::ZeroDuration();
  entry.entry_timeout = kKernelCacheTimeout;
  return entry;
}

absl::StatusOr<EntryReply> DirCacheFS::EntryOfKnownDirectory(
    InodeId id, const absl::Status &unread) {
  if (!AnswersThoughUnread(unread)) return unread;
  if (IsStub(id)) return unread;
  // (The name still leads to it: a LOOKUP changes no name, and takes one from
  // an object only with its row, which this then does not find.)
  ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  if (!S_ISDIR(row.st.st_mode) || !row.times.has_value()) return unread;
  LogUnread(id, unread);
  return LastKnownEntry(id, row);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryAtName(Request &request,
                                                   InodeId id) {
  if (IsStub(id) && ctx_.mountpoints.Covers(id)) {
    // To find a subvolume is to read more than its root, which what is mounted
    // on the name does not keep in memory, and an error would unmount that. The
    // kernel asks for the attributes before it uses them.
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    return LastKnownEntry(id, row);
  }
  absl::StatusOr<EntryReply> entry = EntryFor(request, id);
  if (entry.ok()) return entry;
  return EntryOfKnownDirectory(id, entry.status());
}

absl::StatusOr<EntryReply> DirCacheFS::LastKnownEntry(InodeId id,
                                                      CachedAttr row) const {
  if (ctx_.mountpoints.Covers(id)) {
    row.st = AsAnEmptyDirectory(row.st);
    row.times = {.atime = absl::UnixEpoch(),
                 .mtime = absl::UnixEpoch(),
                 .ctime = absl::UnixEpoch()};
  }
  return EntryForThisReply(id, ReplyAttr{.attr = row});
}

co::Co<absl::StatusOr<ReplyAttr>> DirCacheFS::ReadAttr(Request &request,
                                                       InodeId id,
                                                       ReplyAttr current) {
  // Model: a getattr's first step (GAFrom), refreshed.
  Scope scope(*ctx_.events, ctx_, &ProtocolEvents::GetattrBegin,
              &ProtocolEvents::GetattrEnd, id, false);
  absl::StatusOr<ReplyAttr> read =
      co_await ReadAttrOfSource(request, id, current);
  // One that was removed meanwhile has no row, and dcfs has a descriptor of it.
  if (auto it = removed_.Find(id); !read.ok() && it != removed_.end()) {
    read = co_await ReadRemovedAttr(request, id, it->second);
  }
  // The frame's result is its End's status.
  co_return scope.Finish(std::move(read));
}

co::Co<absl::StatusOr<ReplyAttr>> DirCacheFS::ReadAttrOfSource(
    Request &request, InodeId id, ReplyAttr current) {
  // The kernel may change it unseen: the row is unknown (`current` says
  // so, read with no syscall since) until its last release (a read
  // moves its access time: unknown on read) or its last FORGET (a write
  // through a mapping), so the backing is read and nothing is recorded
  // (formal/dcfs_atime.tla, HeldRead and WritingFill): through a
  // descriptor dcfs holds (UnseenFdOf), or past the cap by handle, which
  // would otherwise commit a record of unknown values at every request until
  // the FORGET.
  HeldFd open = OpenFdOf(id);
  absl::optional_ref<const FileDescriptor> held = UnseenFdOf(id, open);
  bool recorded =
      !held.has_value() && !MayStoreUnseen(ctx_, id, current.attr.st.st_mode);
  CO_ASSIGN_OR_RETURN(AttrsQuestion question,
                      BeginReadAttrs(ctx_, request, id, held));
  CacheFill snapshot = question.snapshot;
  absl::StatusOr<ReachedObject> answer = co_await AskAttrs(ctx_, question);
  absl::StatusOr<struct statx> read =
      EndReadAttrs(ctx_, request, std::move(question), std::move(answer));
  CO_ASSIGN_OR_RETURN(struct statx stx, std::move(read));
  if (held.has_value()) NoteHeldAttrsRead(ctx_, id, stx);
  if (recorded) {
    AnswerUnrecorded(ctx_, id, "attributes",
                     FillAttrsFromStatx(ctx_, id, snapshot, stx));
  }
  // The row itself (fuse_gen, identity) may have changed meanwhile, e.g.
  // an invalidation by the open's identity check: re-read it.
  CO_ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  co_return WithStatxLogged(id, row, stx);
}

absl::StatusOr<ReplyAttr> DirCacheFS::FreshAttr(
    Request &request, InodeId id, ReplyAttr current,
    std::optional<InterruptionPoint> interruption_point) {
  if (current.attr.valid) {
    // Model: a getattr's first step (GAFrom), served. Every caller read
    // `current` from the cache with no syscall since. A held file's row is
    // unknown (HeldUnknown), so a held one never returns here.
    Scope scope(*ctx_.events, ctx_, &ProtocolEvents::GetattrBegin,
                &ProtocolEvents::GetattrEnd, id, true);
    return current;
  }
  // The caller's interruption point, if it has one, before a backing read.
  if (interruption_point.has_value()) {
    RETURN_IF_ERROR(CheckInterrupted(ctx_, request, *interruption_point));
  }
  InlineIo io;
  co::Request<absl::StatusOr<ReplyAttr>> run(io,
                                             ReadAttr(request, id, current));
  return AnswerAtOnce(io, run);
}

absl::StatusOr<StatFields> DirCacheFS::OwnerNow(Request &request, InodeId id,
                                                const CachedAttr &row) {
  if (row.valid) return row.st;
  ASSIGN_OR_RETURN(ReplyAttr now,
                   FreshAttr(request, id, ReplyAttr{.attr = row}));
  return now.attr.st;
}

absl::Status DirCacheFS::BeginWriting(const AnswerMark &mark, InodeId id) {
  holds_.BeginWriting(mark, id);
  // A removed object has no row to mark (see Setattr); being in
  // holds_ still gives its attribute replies a zero timeout. But one that a
  // resolve gave its row back, which the settle could not read
  // (SettleReinstated), is marked: a sync point may have cleared the row that
  // ReinstateInode marked, and what is stored from here on is owed.
  bool removed = removed_.Contains(id);
  if (removed && !removed_.identities().Reinstated(id)) return absl::OkStatus();
  // Ends right away: for as long as the open lasts, holds_ (not an
  // in-flight mutation) is what keeps the attributes unknown (see
  // RefreshAttrs), and the kernel itself removes
  // security.capability through the mount before any write. The copy a
  // read-only open's hold keeps goes in the same phase 1 (FOpenW).
  absl::Status begun =
      BeginWrites(
          ctx_, id,
          SideEffectXattrs{.changed = kXattrsRemovedByWrite, .removed = {}})
          .status();
  if (removed) return absl::IsNotFound(begun) ? absl::OkStatus() : begun;
  RETURN_IF_ERROR(begun);
  // Its last FORGET looks at it again (see ReconcileWritten); the held
  // descriptor comes at its last close. Only once its phase 1 wrote the
  // written hold: a failed one leaves the open failed and nothing to hold
  // (written_ is what wants the row: FileHolds::Reconcile).
  written_.Add(mark, id);
  return absl::OkStatus();
}

void DirCacheFS::DropKernelAttrs(std::span<const InodeId> ids,
                                 std::string_view op) const {
  for (InodeId id : ids) {
    if (absl::Status dropped =
            ctx_.kernel_cache->DropAttributes(static_cast<uint64_t>(id));
        !dropped.ok()) {
      // A handler runs only after INIT, and an inode the kernel does not
      // hold is no failure (SessionLoop::DropAttributes). A connection aborted
      // (EINVAL) fails every later request too, and after any other error the
      // loop ends the connection, and with it what the kernel has kept. Any
      // failure is still an error dcfs produced, at ERROR, as a
      // failed reply is (FuseRequest::ReplyFailureAndLogIfNotOk).
      LOG(ERROR) << op << ": the drop of inode " << id
                 << "'s cached attributes failed with " << dropped
                 << "; the kernel may keep the old attributes unless the "
                    "connection was aborted";
    }
  }
}

void DirCacheFS::EndWriting(const AnswerMark &mark, InodeId id, bool stored) {
  EndWrites(ctx_, id);
  holds_.EndWriting(mark, id);
  if (stored) {
    NoteMutationRow(ctx_);
  } else if (!ctx_.dirty.any) {
    ctx_.dirty.some_left_out = true;
  }
}

void DirCacheFS::EndFailedWriter(const AnswerMark &mark, InodeId id,
                                 BackingFile &file) {
  EndWriting(mark, id, /*stored=*/true);
  file.DropWriterState();
}

void DirCacheFS::NoteXattrRemoved(InodeId id, std::string_view name) {
  Held<BackingFile> file = open_files_.FileOf(id);
  if (name != kCapabilityXattr || file == nullptr || file->writable_refs == 0) {
    return;
  }
  file->capability_removed = true;
}

namespace {

// Whether `status` is a read of an xattr that raced with a writer: ERANGE
// from a sizing and a read that disagree (getxattr(2)). An ordinary writer
// causes it, so it is not logged as an error.
bool IsXattrRace(const absl::Status &status) {
  return CarriedErrno(status) == ERANGE;
}

// Says, if verbose logging is on, that an xattr read raced a writer and
// stays unknown. A VLOG_IS_ON guard on LOG(INFO), not VLOG(1): the style
// check counts a VLOG as a const local (tools/style_checks_allow.txt).
void NoteXattrRace(std::string_view op, InodeId id, std::string_view name) {
  if (VLOG_IS_ON(1)) {
    LOG(INFO) << op << ": xattr " << EscapeBytes(name) << " of inode " << id
              << " changed while it was read, leaving it unknown";
  }
}

}  // namespace

namespace {

// Logs a side-effect xattr's read (or refresh) that failed, leaving it
// unknown: at ERROR, but for a race with a writer (NoteXattrRace) and a
// row gone (NotFound: invalidated meanwhile; nothing to record).
void NoteXattrReadFailure(std::string_view op, InodeId id,
                          std::string_view name, const absl::Status &status) {
  if (IsXattrRace(status)) {
    NoteXattrRace(op, id, name);
  } else if (!status.ok() && !absl::IsNotFound(status)) {
    LOG(ERROR) << op << ": could not read xattr " << EscapeBytes(name)
               << " of inode " << id << " back, leaving it unknown: " << status;
  }
}

// A side-effect xattr phase 3 read: its name, and its value (nullopt:
// absent).
struct XattrRead {
  std::string_view name;
  std::optional<std::string> value;
};

}  // namespace

struct statx DirCacheFS::AttrChangePhase3(
    Request &request, Mutation &mutation, InodeId id,
    absl::optional_ref<const FileDescriptor> fd,
    std::span<const std::string_view> xattrs, std::string_view op) {
  // Open for writing, with no side-effect xattr to read back: the
  // attributes are all phase 3 would record, and WriteAttrs keeps them
  // unknown while the open lasts (BeginWriting), so the record would store
  // values nothing reads as current. No transaction: the row is dirty since
  // phase 1 and stays unknown, as a crash right now would leave it
  // (formal/dcfs_atime.tla: FSetRecordsNothing). The statx is still made,
  // for the reply.
  if (xattrs.empty() && holds_.IsWriting(id)) {
    std::vector<AttrsRead> reads;
    ReadAttrs(request, id, fd, op, reads);
    mutation.End();
    if (reads.empty()) return {};
    return reads.front().stx;
  }
  return AttrChangePhase3(request, mutation, id, fd, xattrs, op,
                          [] { return absl::OkStatus(); });
}

struct statx DirCacheFS::AttrChangePhase3(
    Request &request, Mutation &mutation, InodeId id,
    absl::optional_ref<const FileDescriptor> fd,
    std::span<const std::string_view> xattrs, std::string_view op,
    absl::FunctionRef<absl::Status()> own) {
  // The reads, with the mutation in flight (the model's A_dstat).
  std::vector<AttrsRead> reads;
  ReadAttrs(request, id, fd, op, reads);
  std::vector<XattrRead> values;
  for (std::string_view name : xattrs) {
    absl::StatusOr<std::optional<std::string>> value =
        ReadPhase3Xattr(ctx_, request, id, name, fd);
    if (!value.ok()) {
      NoteXattrReadFailure(op, id, name, value.status());
      continue;
    }
    values.push_back({.name = name, .value = *std::move(value)});
  }
  // One transaction (the model's A3; A3Failed if it fails whole).
  absl::Status recorded = ctx_.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(Phase3Step(ctx_, op, own));
    RETURN_IF_ERROR(RecordAttrs(mutation, reads, op));
    for (const XattrRead &read : values) {
      RETURN_IF_ERROR(Phase3Step(ctx_, op, [&] {
        return RecordPhase3Xattr(ctx_, mutation, id, read.name, read.value);
      }));
    }
    return absl::OkStatus();
  });
  LogPhase3Failure(op, recorded);
  mutation.End();
  // Nothing read: stx_mask 0.
  if (reads.empty()) return {};
  return reads.front().stx;
}

void DirCacheFS::MutationReturned(const Mutation &mutation,
                                  const absl::Status &status, bool journaled) {
  ctx_.events->MutationSyscall(ctx_, status);
  if (!status.ok()) {
    DropKernelAttrs(mutation.Ids(), absl::StrCat("a change (", status, ")"));
    return;
  }
  // One that took a change since is not read-only from the start on.
  ctx_.source_read_only_at_start = false;
  if (journaled) NoteProof(ctx_, mutation);
}

void DirCacheFS::NoteBackingAccess(std::string_view what, absl::Time at) {
  // Infinite after InfinitePast's seconds, which are further back than an
  // absl::Duration reaches.
  absl::Duration idle =
      at - absl::FromUnixSeconds(last_backing_access_.exchange(
               absl::ToUnixSeconds(at), std::memory_order_relaxed));
  if (idle > kIdleThreshold && idle != absl::InfiniteDuration()) {
    LOG(INFO) << "first backing access after "
              << absl::FormatDuration(absl::Trunc(idle, absl::Seconds(1)))
              << " idle (" << what << ")";
  }
}

absl::Status DirCacheFS::AnswerToFailedMake(
    Request &request, const FuseRequest *absl_nullable asked_again,
    InodeId parent, std::string_view name, absl::Status failed,
    std::optional<InodeId> linked) {
  // First, for it makes an NFS client forget that the name was absent.
  bool made = MadeAllTheSame(request, parent, name, failed);
  absl::StatusOr<LookupResult> now = ReresolveName(request, parent, name);
  NoteBestEffort("resolving a name after a failure", now.status());
  RefreshAfterFailure(request, std::to_array({parent}));
  // Best effort, as Setattr: the op's own error is what gets replied.
  if (linked.has_value()) {
    NoteBestEffort("refresh after a failed link",
                   RefreshAttrsOf(request, *linked));
  }
  // One that could not be looked at may be there.
  bool absent = now.ok() && now->kind == LookupResult::Kind::kNegative;
  if (absent) return failed;
  absl::Status answer = asked_again == nullptr
                            ? failed
                            : AskedAgain(*asked_again, parent, name, failed);
  if (made && StatusToErrno(answer) != ESTALE) {
    // Nobody makes the call again.
    return CreatedButNotCompleted(parent, name, failed);
  }
  return answer;
}

absl::Status DirCacheFS::AskedAgain(const FuseRequest &req, InodeId parent,
                                    std::string_view name,
                                    absl::Status failed) {
  int error = StatusToErrno(failed);
  if (error == EEXIST || error == ENOENT) return failed;
  // Made again, it may succeed.
  if (StatusToErrno(AsTheSourceAnswers(failed)) == ESTALE) return failed;
  if (!req.CallerIsShownAProgram(opts_.proc_dir)) return failed;
  absl::Status again = ErrnoToStatus(
      ESTALE,
      absl::StrCat("Asks for the name again after: ", failed.ToString()));
  failed_make_ = {.thread = req.caller_thread(),
                  .opcode = req.opcode(),
                  .parent = parent,
                  .name = std::string(name),
                  .error = std::move(failed)};
  return again;
}

absl::Status DirCacheFS::AsTheSourceAnswers(absl::Status failed) const {
  if (!ctx_.filesystem.passes_on_a_stale_handle || !OfAStaleHandle(failed)) {
    return failed;
  }
  return ErrnoToStatus(ESTALE, failed.ToString());
}

std::optional<absl::Status> DirCacheFS::TakeFailedMake(
    const FuseRequest &req, const ProtocolRequest &request) {
  if (!failed_make_.has_value() ||
      failed_make_->thread != req.caller_thread()) {
    return std::nullopt;
  }
  // A LINK's nodeid is the directory of its new name.
  std::string_view name =
      req.opcode() == FUSE_LINK ? request.newname : request.name;
  bool names_it =
      req.nodeid() == failed_make_->parent && name == failed_make_->name;
  if (names_it &&
      (request.op == Op::kLookup || req.opcode() == failed_make_->opcode)) {
    absl::Status error = std::move(failed_make_->error);
    failed_make_.reset();
    return error;
  }
  // What a walk asks of the directories and symlinks on its way (Linux
  // v7.3-rc7): fs/fuse/dir.c:fuse_dentry_revalidate and fuse_lookup,
  // fuse_get_link, fuse_perm_getattr, and fs/fuse/acl.c:fuse_get_inode_acl.
  // No ACCESS: dcfs's mount has default_permissions (fuse_permission).
  // Pinned: FuseAbsentNameFactsTest.TheRepeatedWalkSendsFourKindsOfRequest
  bool of_a_walk = request.op == Op::kLookup || request.op == Op::kReadlink ||
                   request.op == Op::kGetattr || request.op == Op::kGetxattr;
  if (!of_a_walk) failed_make_.reset();
  return std::nullopt;
}

absl::StatusOr<NewChild> DirCacheFS::CreateChild(
    Request &request, InodeId parent, std::string_view name,
    DiskRef<absl::Status(const Mutation &mutation,
                         const FileDescriptor &parent_fd)>
        do_create,
    const FuseRequest *absl_nullable asked_again, bool open_for_write) {
  RETURN_IF_ERROR(PrepareNames(request, {{parent, name}}));

  // Phase 1: mark (parent, name) unknown before touching the backing
  // filesystem, so a crash between here and phase 3 leaves "unknown"
  // (resolved on the next lookup) rather than stale; every other name of
  // `parent` keeps its state. Also marks `parent`'s attributes unknown
  // (refreshed below).
  ASSIGN_OR_RETURN(Mutation mutation, BeginCreate(ctx_, parent, name));

  // Phase 2: the op-specific backing syscall, against a parent fd opened
  // once and shared with phase 3 below. On failure (EEXIST, ENOENT, ...)
  // `name` is re-resolved from the backing filesystem before the error is
  // returned, so phase 1's "unknown" doesn't linger on a name nothing else
  // is going to change -- e.g. a failed mkdir of an already-existing
  // directory must not leave that directory's own ".." unresolvable.
  ASSIGN_OR_RETURN(FileDescriptor parent_fd,
                   OpenNode(ctx_, request, parent, O_RDONLY | O_DIRECTORY));
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status created = do_create(mutation, parent_fd);
  // Model: CreateSyscall.
  MutationReturned(mutation, created, /*journaled=*/true);
  if (!created.ok()) {
    mutation.End();
    return AnswerToFailedMake(request, asked_again, parent, name,
                              std::move(created));
  }
  NamesChanged({parent});

  // Phase 3, one transaction (row F1513; RecordNewChild): the new
  // child and `parent`'s attributes, the dentry and the attributes only if
  // this mutation Owns `parent`. The object now exists, but the reply must
  // name it by a row, so a failure to record it is the one phase-3 failure
  // still replied: as EEXIST (CreatedButNotCompleted; the name stays
  // unknown, and the next lookup finds the object). A failure of the
  // parent's attributes alone is logged, not replied (audit-races F7).
  bool probed = false;
  absl::StatusOr<NewChild> child =
      RecordNewChild(ctx_, request, mutation, parent, parent_fd, name,
                     open_for_write, &probed);
  mutation.End();
  // The create changed `parent` (its modify fields, and its link count for
  // a directory), which the kernel marks stale without moving its
  // attr_version on a success, and not at all on an error reply
  // (fs/fuse/dir.c: create_new_entry, fuse_create_open, fuse_dir_changed,
  // Linux v7.3-rc7): dropped, after phase 3, success or not
  // (formal/kcache.tla's drop_after_change and error_paths).
  // Read, not pinned: nothing rests on it
  DropKernelAttrs(std::to_array({parent}), "create");
  if (!child.ok()) {
    // A probe that found the name gone again (ENOENT, before any statx saw
    // the object) is replied as it is: the kernel's negative entry is then
    // right, and EEXIST would not be true.
    if (!probed && CarriedErrno(child.status()) == ENOENT) {
      // An errno in it is the backing filesystem's (the probe), but not
      // recording a backing change that happened is dcfs's failure: marked,
      // so the handler logs it at ERROR.
      return MarkProducedByDcfs(absl::StatusBuilder(child.status())
                                << "while probing the new child");
    }
    // Any other failure leaves an object the backing has: EEXIST, the one
    // error reply on which the kernel drops its negative entry of the name
    // (fs/fuse/dir.c: create_new_entry, fuse_atomic_open, Linux v7.3-rc7;
    // formal/kcache.tla's create_error), so that its next lookup finds it.
    // Pinned: FuseAbsentNameFactsTest.EexistMakesTheKernelAskAgainAndEnospcDoesNot
    if (!probed) {
      return CreatedButNotCompleted(parent, name,
                                    absl::StatusBuilder(child.status())
                                        << "while probing the new child");
    }
    return CreatedButNotCompleted(parent, name, child.status());
  }
  return *std::move(child);
}

absl::Status DirCacheFS::Getattr(Request &request, FuseRequest &req,
                                 InodeId id) {
  if (removed_.Contains(id)) {
    ASSIGN_OR_RETURN(ReplyAttr reply, RequireAttrOrRemoved(request, id));
    ASSIGN_OR_RETURN(struct stat st, StatOf(reply));
    return req.ReplyAttr(st, ReplyTimeoutFor(request, id, reply));
  }
  // A placeholder made for a nodeid the kernel holds no counted lookup of
  // goes again (a pin stays).
  absl::Cleanup settle = [&] { SettlePlaceholder(id); };
  ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, id));
  return req.ReplyAttr(entry.attr, entry.attr_timeout);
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

absl::Status DirCacheFS::RecordObjectOfHandle(Request &request, InodeId id) {
  if (!IsDerivedNodeid(id) || removed_.Contains(id) ||
      !ctx_.filesystem.handle_format.has_value() ||
      !absl::IsNotFound(GetAttr(ctx_, id).status())) {
    return absl::OkStatus();
  }
  return RecordByNumber(ctx_, request, opts_.proc_dir, id);
}

absl::Status DirCacheFS::Lookup(Request &request, FuseRequest &req,
                                InodeId parent, std::string_view name) {
  if (name == "." && IsSubvolumeStub(parent)) {
    ASSIGN_OR_RETURN(EntryReply entry, SubvolumeEntry(request, parent));
    return ReplyEntry(request, req, entry);
  }
  if (name == ".") {
    RETURN_IF_ERROR(RecordObjectOfHandle(request, parent));
    ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, parent));
    return ReplyEntry(request, req, entry);
  }
  if (IsStub(parent)) {
    if (name != "..") return RefuseStub(req, parent, "lookup");
    // A subvolume's row is gone after a wipe: its ".." is found again from
    // its tree id (the kernel reconnecting a directory decoded from a
    // handle, fs/exportfs/expfs.c:reconnect_path).
    // Pinned: FuseHandlesTest.AForgottenDirectoryIsReconnectedToTheRoot
    if (IsSubvolumeStub(parent) &&
        absl::IsNotFound(GetSubvolume(ctx_, parent).status())) {
      ASSIGN_OR_RETURN(InodeId up, SubvolumeParent(ctx_, request, parent));
      ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, up));
      return ReplyEntry(request, req, entry);
    }
    RETURN_IF_ERROR(RequireAttr(parent).status());  // ESTALE if gone
    ASSIGN_OR_RETURN(SubvolumeRow stub, GetSubvolume(ctx_, parent));
    ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, stub.parent));
    return ReplyEntry(request, req, entry);
  }
  if (name == "..") {
    ASSIGN_OR_RETURN(InodeId up, ParentOf(ctx_, request, parent));
    ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, up));
    return ReplyEntry(request, req, entry);
  }

  ASSIGN_OR_RETURN(bool refused, RefusesTheWalk(request, req, parent, name));
  if (refused) return absl::OkStatus();
  ASSIGN_OR_RETURN(LookupResult result,
                   LookupOrPopulate(ctx_, request, parent, name));
  if (result.kind == LookupResult::Kind::kNegative) {
    return req.ReplyNegativeEntry(
        std::min(NegativeTimeoutIn(request, parent), EntryTimeoutFor(name)));
  }
  // LookupOrPopulate never returns kUnknown -- it always resolves to a
  // positive entry, a (possibly freshly-cached) negative one, or a refused
  // boundary with its stub (EntryFor answers a stub from its row).
  RET_CHECK_NE(result.kind, LookupResult::Kind::kUnknown);
  // A lookup of a placeholder's name makes a new one, as btrfs makes one at
  // each lookup that finds no dentry of it (PlaceholderAttr). It replaces
  // the one the kernel holds only once its reply reaches the kernel: a
  // failed lookup leaves the held one, as btrfs does.
  if (IsMadePlaceholder(result.id)) request.remaking_placeholder = result.id;
  // A mountpoint's name (the mount's path walk looks it up): its empty
  // directory (EntryFor).
  if (parent == kRootInode) {
    RETURN_IF_ERROR(NoteInRoot(ctx_, name, result.id));
  }
  ASSIGN_OR_RETURN(EntryReply entry, EntryAtName(request, result.id));
  entry.entry_timeout = std::min(entry.entry_timeout, EntryTimeoutFor(name));
  RETURN_IF_ERROR(ReplyEntry(request, req, entry));
  if (request.remade_placeholder.has_value()) {
    placeholders_.insert_or_assign(result.id, *request.remade_placeholder);
  }
  return absl::OkStatus();
}

namespace {

// Takes `n` of the kernel's lookups of `id` off `lookups`; returns whether
// that was its last one. Of the table's effects only these two are the
// counts': its Noted and ForgetWarnings are Forget's and ForgetMulti's own
// (NoteLifetime, bad_time_warned_) until they run on the table (row F2004,
// slice 1.3b), and with no written file or record in it (dir_cache_fs.h,
// lookups_) it gives no DropRecord or Reconcile.
bool DropLookups(DaemonLifetimes &lookups, InodeId id, uint64_t n) {
  bool last = false;
  for (const DaemonLifetimes::Effect &effect : StepLifetime(
           lookups, DaemonLifetimes::Forgot{.forget = {.id = id, .n = n}})) {
    if (const auto *undercount =
            std::get_if<DaemonLifetimes::LogUndercount>(&effect)) {
      // dcfs counted fewer lookups than the kernel holds: some reply that
      // handed out `id` was not counted. A removed record for it may then
      // go too early (its last references get ESTALE), never too late.
      LOG(ERROR) << "FORGET of " << undercount->n << " lookups of nodeid "
                 << undercount->id << ", but only " << undercount->counted
                 << " counted";
    } else if (std::holds_alternative<DaemonLifetimes::LastLookupGone>(
                   effect)) {
      last = true;
    }
  }
  return last;
}

// The record a written file's last FORGET makes, in the caller's transaction,
// its guard advanced before anything was read of it (AdvanceGuard;
// known_bugs/forget_not_a_guard_event): its dirty row an unseen store's
// unless it is `unchanged` (ReconcileWritten; known_bugs/
// forget_marks_nothing); then `fill`, what was read of it, if anything; then
// the end of its written hold. formal/dcfs_atime.tla, FForget.
absl::Status RecordWrittenForgotten(Context &ctx, InodeId id, bool unchanged,
                                    absl::FunctionRef<absl::Status()> fill) {
  if (!unchanged) RETURN_IF_ERROR(MarkUnseenStore(ctx, id));
  RETURN_IF_ERROR(fill());
  return EndWrittenHold(ctx, id);
}

// Those of `ids` that `written` has something of: an entry, or a lost name.
std::vector<InodeId> InWritten(const WrittenFiles &written,
                               std::span<const InodeId> ids) {
  std::vector<InodeId> in;
  absl::c_copy_if(ids, std::back_inserter(in), [&written](InodeId id) {
    return written.Contains(id) || written.LostAName(id);
  });
  return in;
}

}  // namespace

void DirCacheFS::ReconcileWritten(Request &request,
                                  std::span<const InodeId> ids) {
  // See design.md "mmap after close" (held-fd workaround), and
  // formal/dcfs_atime.tla, FForget (row F3014). The kernel forgot each of
  // `ids` (distinct: it forgets each once, and written_ holds each once), so
  // no mapping of it is left to store. A file that reads as its last release
  // read it (StoreFields) and has no capability is as the sync point that
  // cleared its row left it on the disk: no mark, and no start after a power
  // loss reads it. (A capability may have gone unseen all the same:
  // known_bugs/forget_trusts_store_fields; and one found absent after that
  // sync point may come back at a power loss, so none is recorded then:
  // MayRecordCapability.)

  // First each file alone, with no transaction open: it leaves written_;
  // its FORGET is a guard event (known_bugs/forget_not_a_guard_event); its
  // held descriptor's statx (no disk). Then one transaction for the batch,
  // at normal durability: each file's record, an unseen store's mark if a
  // sync point cleared its row since the open (MarkUnseenStore), and the
  // end of its written hold (EndWrittenHold).
  struct Forgotten {
    InodeId id;
    CacheFill snapshot;
    std::optional<struct statx> fresh;
    bool unchanged;
  };
  std::vector<Forgotten> forgotten;
  // Over each statx of a held descriptor too: a file that has left written_ has
  // its attributes unknown until the record, and nothing can store to it, so an
  // answer reads them from the source, as they stay.
  // A FORGET of any other file changes no set, and marks nothing: most are
  // such, in batches, and a mark of them all churns the clock's tables.
  std::vector<InodeId> in_written = InWritten(written_, ids);
  AnswerMark mark(ctx_.answers, in_written);
  for (InodeId id : in_written) {
    if (!written_.Contains(id)) {
      written_.Take(mark, id);  // Its LoseName, if any.
      continue;
    }
    std::optional<WrittenFiles::StoreFields> released = written_.ReleasedOf(id);
    std::optional<FileDescriptor> held = written_.Take(mark, id);
    AdvanceGuard(ctx_, id);
    absl::StatusOr<CachedAttr> cached = GetAttr(ctx_, id);
    if (!cached.ok()) {
      // NotFound: gone already (invalidated, or deleted with its last
      // link).
      if (!absl::IsNotFound(cached.status())) {
        LOG(ERROR) << "could not read the cached attributes of written "
                   << "inode " << id
                   << " to reconcile them: " << cached.status();
        // Its written hold stays, and with it its entry (as a failed
        // record's, below).
        written_.Add(mark, id);
      }
      continue;
    }
    std::optional<struct statx> fresh;
    CacheFill snapshot{};
    if (held.has_value()) {
      // The held descriptor is the object itself (it pins it: no recycled
      // inode number to check for), and the statx touches no disk.
      snapshot = BeginFill(ctx_);
      BackingCall(request, "StatFd");
      absl::StatusOr<struct statx> stx = StatFd(ctx_, request, *held);
      if (stx.ok()) {
        fresh = *stx;
      } else {
        LOG(WARNING) << "could not re-read the attributes of written inode "
                     << id << " through its held descriptor: " << stx.status();
      }
    }
    // Its last link went behind dcfs's back since its last close (dcfs's
    // own unlink retires the row and drops the held descriptor): nothing
    // reaches it any more, so the row goes, as the row-lifetime rule says.
    if (fresh.has_value() && fresh->stx_nlink == 0) {
      // A failed delete leaves the row and its written hold: the entry
      // stays with it, as a failed record's does (below).
      if (absl::Status deleted = ForgetRemoved(id); !deleted.ok()) {
        LogPhase3Failure("FORGET reconciliation", deleted);
        written_.Add(mark, id);
      }
      continue;
    }
    // A statx time that is no time is no answer, as the failed statx above
    // is: the attributes stay unknown, for the next access to re-read, as
    // they do with no held descriptor (past written_'s cap).
    if (fresh.has_value() && !StatxTimes(*fresh).has_value()) {
      // Logged as every reply path's is.
      LogBadTimes(id, WithStatx(*cached, *fresh));
      fresh = std::nullopt;
    }
    bool unchanged =
        fresh.has_value() && released.has_value() &&
        *released == WrittenFiles::StoreFields::Of(*fresh) &&
        absl::IsNotFound(GetXattr(ctx_, id, kCapabilityXattr).status());
    forgotten.push_back(Forgotten{.id = id,
                                  .snapshot = snapshot,
                                  .fresh = fresh,
                                  .unchanged = unchanged});
  }
  if (forgotten.empty()) return;
  absl::Status recorded = ctx_.db.Transaction([&]() -> absl::Status {
    for (const Forgotten &f : forgotten) {
      // The row is there: the loop above read it (GetAttr), and nothing
      // since deletes another inode's row (ForgetRemoved deletes only the
      // one it is given), on the loop's one thread.
      RETURN_IF_ERROR(RecordWrittenForgotten(
          ctx_, f.id, f.unchanged, [&]() -> absl::Status {
            if (!f.fresh.has_value()) return absl::OkStatus();
            return FillAttrsFromStatx(ctx_, f.id, f.snapshot, *f.fresh);
          }));
    }
    return absl::OkStatus();
  });
  if (!recorded.ok()) {
    // A failed commit (SQLITE_FULL, an I/O error): the written holds stay
    // (undone whole), and so does each entry in written_ (no descriptor),
    // as a failed last release keeps its hold: a later last FORGET records
    // again, or the next start's late close marks the row an unseen
    // store's (the conservative side). No lookup is left, which
    // formal/lifetime.tla's HeldOnlyWhileWritten does not allow: that
    // model has no database failures (formal/README.md).

    for (const Forgotten &f : forgotten) written_.Add(mark, f.id);
    LOG(ERROR) << "could not record the attributes of " << forgotten.size()
               << " written inode(s) forgotten by the kernel (the first "
               << forgotten.front().id
               << "), leaving them unknown: " << recorded;
  }
}

void DirCacheFS::Forget(Request &request, FuseRequest &req, InodeId id,
                        uint64_t nlookup) {
  // The last FORGET of a removed object closes its descriptor, which lets
  // the backing filesystem free it; that of a file written during this run
  // reconciles its attributes (see ReconcileWritten).
  // See design.md "mmap after close" (held-fd workaround).
  if (DropLookups(lookups_, id, nlookup)) {
    ForgetRemovedFile(request, id);
    placeholders_.erase(id);
    walks_.Forgot(static_cast<Ino>(id));
    const InodeId ids[] = {id};
    ReconcileWritten(request, ids);
    bad_time_warned_.erase(id);
    DropHeldGeneration(id);
    ctx_.keeps_atime.erase(id);
    ctx_.interrupted_readings.Drop(id);
    ctx_.owner_is_mapped.erase(id);
    spinups_.Forgot(static_cast<Ino>(id));
  }
  NoteLifetime(id, LifetimeStep::kForgot, nlookup);
  // forget/forget_multi have no error reply: fuse_reply_none is the only
  // valid one.
  req.ReplyNone();
}

void DirCacheFS::ForgetMulti(Request &request, FuseRequest &req,
                             std::span<const ForgetOne> forgets) {
  // The batch's written files are reconciled together: one transaction
  // (see ReconcileWritten).
  std::vector<InodeId> dropped;
  for (const ForgetOne &forget : forgets) {
    InodeId id = static_cast<InodeId>(forget.nodeid);
    if (DropLookups(lookups_, id, forget.nlookup)) {
      ForgetRemovedFile(request, id);
      placeholders_.erase(id);
      walks_.Forgot(static_cast<Ino>(id));
      dropped.push_back(id);
    }
  }
  ReconcileWritten(request, dropped);
  for (InodeId id : dropped) {
    bad_time_warned_.erase(id);
    DropHeldGeneration(id);
    ctx_.keeps_atime.erase(id);
    ctx_.interrupted_readings.Drop(id);
    ctx_.owner_is_mapped.erase(id);
    spinups_.Forgot(static_cast<Ino>(id));
  }
  for (const ForgetOne &forget : forgets) {
    NoteLifetime(static_cast<InodeId>(forget.nodeid),
                 LifetimeStep::kForgotInBatch, forget.nlookup);
  }
  req.ReplyNone();
}

co::Co<absl::StatusOr<std::string>> DirCacheFS::ReadTarget(Request &request,
                                                           InodeId id) {
  if (!removed_.Contains(id)) {
    absl::StatusOr<std::string> read = co_await ReadTargetByRow(request, id);
    // One that was removed meanwhile, with its row, is read as one that was
    // before, whatever the handle gave. That moves its access time too.
    if (!removed_.Contains(id)) {
      // That read of the source moved no access time (AskSymlink).
      if (read.ok()) StampAtime(request, id);
      co_return read;
    }
  }
  co_return co_await ReadSymlinkFd(ctx_, request,
                                   *removed_.Find(id)->second.fd);
}

co::Co<absl::StatusOr<std::string>> DirCacheFS::ReadTargetByRow(
    Request &request, InodeId id) {
  // Confirm this really is a symlink (rather than, say, a caller racing a
  // stale nodeid) before reading the backing filesystem.
  CO_ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  ReplyAttr reply = {.attr = row};
  if (!row.valid) {
    CO_ASSIGN_OR_RETURN(reply, co_await ReadAttr(request, id, reply));
  }
  if (!S_ISLNK(reply.attr.st.st_mode)) {
    co_return absl::InternalError(
        absl::StrCat("Readlink on non-symlink inode ", id));
  }

  CacheFill snapshot = BeginFill(ctx_);
  CO_ASSIGN_OR_RETURN(SymlinkQuestion question,
                      BeginReadSymlink(ctx_, request, id));
  SymlinkAnswer answer = co_await AskSymlink(ctx_, question);
  absl::StatusOr<std::string> read =
      EndReadSymlink(ctx_, request, std::move(question), std::move(answer));
  CO_ASSIGN_OR_RETURN(std::string target, std::move(read));
  AnswerUnrecorded(ctx_, id, "symlink target",
                   FillSymlink(ctx_, snapshot, id, target).status());
  co_return target;
}

absl::Status DirCacheFS::Readlink(Request &request, FuseRequest &req,
                                  InodeId id) {
  if (IsStub(id)) return RefuseStub(req, id, "readlink");
  // What the cache has is answered without a coroutine, whose frame costs an
  // allocation.
  if (!removed_.Contains(id)) {
    absl::StatusOr<CachedTarget> cached = CachedReadlink(ctx_, id);
    if (cached.ok()) {
      request.times_of_answer = cached->times;
      // Served from the cache: the access time is stamped there.
      StampAtime(request, id);
      return req.ReplyReadlink(cached->target);
    }
    if (!absl::IsNotFound(cached.status())) return cached.status();
  }
  InlineIo io;
  co::Request<absl::StatusOr<std::string>> run(io, ReadTarget(request, id));
  ASSIGN_OR_RETURN(std::string target, AnswerAtOnce(io, run));
  return req.ReplyReadlink(target);
}

absl::Status DirCacheFS::Mknod(Request &request, FuseRequest &req,
                               InodeId parent, std::string_view name,
                               mode_t mode, dev_t rdev) {
  if (IsStub(parent)) return RefuseStub(req, parent, "mknod");
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  // bind(2) of a Unix socket does not make its call again.
  // Pinned: FuseAbsentNameFactsTest.AFailedBindIsNotRepeatedAndLeavesTheNameAbsent
  bool repeats = !S_ISSOCK(mode);
  ASSIGN_OR_RETURN(
      NewChild child,
      CreateChild(
          request, parent, name,
          DiskRef<absl::Status(const Mutation &, const FileDescriptor &)>(
              [&](const Mutation &mutation, const FileDescriptor &parent_fd)
                  ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                    return MknodAt(ctx_, request, mutation, caller, parent_fd,
                                   name, mode, rdev);
                  }),
          repeats ? &req : nullptr));
  // The object exists: a refresh that fails falls back to its probe's
  // attributes rather than failing the create, and a reply that still
  // cannot be made is EEXIST (CreatedButNotCompleted).
  absl::StatusOr<EntryReply> entry =
      EntryAfterPhase2(request, child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    return CreatedButNotCompleted(parent, name, entry.status());
  }
  return ReplyEntry(request, req, *entry);
}

absl::Status DirCacheFS::Mkdir(Request &request, FuseRequest &req,
                               InodeId parent, std::string_view name,
                               mode_t mode) {
  if (IsStub(parent)) return RefuseStub(req, parent, "mkdir");
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  ASSIGN_OR_RETURN(
      NewChild child,
      CreateChild(
          request, parent, name,
          DiskRef<absl::Status(const Mutation &, const FileDescriptor &)>(
              [&](const Mutation &mutation, const FileDescriptor &parent_fd)
                  ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                    return MkdirAt(ctx_, request, mutation, caller, parent_fd,
                                   name, mode);
                  }),
          &req));
  // The object exists: a refresh that fails falls back to its probe's
  // attributes rather than failing the create, and a reply that still
  // cannot be made is EEXIST (CreatedButNotCompleted).
  absl::StatusOr<EntryReply> entry =
      EntryAfterPhase2(request, child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    return CreatedButNotCompleted(parent, name, entry.status());
  }
  return ReplyEntry(request, req, *entry);
}

// Unlink, Rmdir and Rename never call fuse_lowlevel_notify_inval_entry():
// the kernel itself drops its dentries for every name these ops touch
// (d_delete/d_move on success), and picks up the changed nlink/ctime of the
// inodes involved from the attributes our subsequent LOOKUP/GETATTR replies
// carry. Under the exclusive-access model nothing else can have changed
// those names behind the kernel's back, so there is nothing left for dcfs
// to invalidate in the kernel.

absl::Status DirCacheFS::Unlink(Request &request, FuseRequest &req,
                                InodeId parent, std::string_view name) {
  return RemoveChild(request, req, parent, name, /*is_dir=*/false);
}

absl::Status DirCacheFS::Rmdir(Request &request, FuseRequest &req,
                               InodeId parent, std::string_view name) {
  return RemoveChild(request, req, parent, name, /*is_dir=*/true);
}

absl::Status DirCacheFS::RemoveChild(Request &request, FuseRequest &req,
                                     InodeId parent, std::string_view name,
                                     bool is_dir) {
  if (IsStub(parent)) {
    return RefuseStub(req, parent, is_dir ? "rmdir" : "unlink");
  }
  RETURN_IF_ERROR(PrepareNames(request, {{parent, name}}));
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));

  // The child's id is needed for phase 3 (its row's fate depends on its
  // remaining link count), so an uncached name is resolved first. Phase 1
  // marks it unknown, and the unlinkat removes the same object: only a
  // change of the parent's entries changes what the name holds, and every
  // one takes the parent's lock, which the kernel holds from before it sent
  // this request until the reply (Linux v7.3-rc7 fs/namei.c:
  // filename_unlinkat's and filename_rmdir's start_dirop). Phase 1 refuses
  // nothing (the invariant checker's no-phase-1-refusal).
  // Pinned: FuseDirectoryLockFactsTest.NoOtherChangeIsSentBeforeTheReply
  // Pinned: PassthroughRightsFactsTest.NoOtherChangeIsSentWhileRmdirWaits
  ASSIGN_OR_RETURN(LookupResult child,
                   LookupOrPopulate(ctx_, request, parent, name));
  // Model: UnlinkPhase1's ENOENT branch, if not found.
  ctx_.events->NameResolved(ctx_, parent, name,
                            child.kind != LookupResult::Kind::kNegative);
  if (child.kind == LookupResult::Kind::kNegative) {
    return req.ReplyErrno(ENOENT);
  }
  // A boundary stub: EBUSY, as for removing a mount point (review L2).
  if (child.kind == LookupResult::Kind::kRefused) {
    return RefuseStub(req, child.id, is_dir ? "rmdir" : "unlink", EBUSY);
  }
  RET_CHECK_EQ(child.kind, LookupResult::Kind::kFound);
  std::vector<std::string> names = {std::string(name)};
  std::optional<FileLosingName> before = BeforeRemoval(parent, child.id);

  // Phase 1: mark (parent, name) unknown and mark the attributes that are
  // about to change (the parent's mtime/ctime/nlink, the child's
  // nlink/ctime) unknown, in one transaction.
  ASSIGN_OR_RETURN(Mutation mutation,
                   BeginRemove(ctx_, parent, name, child.id));
  // The kernel will keep asking about the child if something still refers
  // to it (a working directory, an O_PATH descriptor); once removed, it is
  // reachable only through a descriptor taken now.
  std::optional<FileDescriptor> held = HoldForRemoval(request, child.id);

  // Phase 2: the backing unlinkat (RemoveName). On failure (ENOTEMPTY, EBUSY,
  // ...) the error is returned as is, after a best-effort re-resolve (see
  // ReresolveAfterFailure).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status unlinked = RemoveName(request, mutation, caller, parent, name,
                                     child.id, is_dir, before, held);
  AskForNameOfClient(parent, std::to_array({child.id}));
  // Model: UnlinkSyscall.
  MutationReturned(mutation, unlinked, /*journaled=*/true);
  if (!unlinked.ok()) {
    mutation.End();
    absl::Status answer = AnswerToFailedChange(
        request, std::move(unlinked),
        {{.directory = parent, .name = name, .is = child}});
    ReresolveAfterFailure(request, parent, names);
    RefreshAfterFailure(request, std::to_array({parent}));
    return answer;
  }
  NamesChanged({parent, child.id});

  // Phase 3, one transaction (row F1513; see Removal). The unlink has
  // happened: from here on each failure is logged and leaves what it did
  // not record unknown, never replied (audit-races F7). The reads first,
  // with the mutation in flight: the parent's statx (the model's U_dstat),
  // then what the child's row becomes. Then the name absent, the parent's
  // attributes and the child's fate, each only if no other mutation of its
  // object overlapped this one (Mutation::Owns; else it stays unknown).
  constexpr std::string_view kOp = "Unlink/Rmdir";
  std::vector<AttrsRead> reads;
  ReadAttrs(request, parent, std::nullopt, kOp, reads);
  bool was_held = held.has_value();
  Removal removal{.id = child.id, .held = std::move(held)};
  ReadRemoval(request, removal, parent, is_dir, kOp);
  AnswerMark mark(ctx_.answers, child.id);
  absl::Status recorded = ctx_.db.Transaction([&]() -> absl::Status {
    if (mutation.Owns(parent)) {
      RETURN_IF_ERROR(Phase3Step(
          ctx_, kOp, [&] { return SetNegative(ctx_, parent, name); }));
    }
    RETURN_IF_ERROR(RecordAttrs(mutation, reads, kOp));
    return RecordRemoval(mutation, removal, kOp);
  });
  LogPhase3Failure(kOp, recorded);
  mutation.End();
  SettleRemoval(std::move(mark), request, removal, recorded.ok());
  NoteRemoved(request, child.id, was_held);
  // The kernel marks the parent's modify fields stale without moving its
  // attr_version (fs/fuse/dir.c: fuse_unlink, fuse_dir_changed, Linux
  // v7.3-rc7): both dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change).
  // Read, not pinned: nothing rests on it
  DropKernelAttrs(std::to_array({parent, child.id}), kOp);
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Symlink(Request &request, FuseRequest &req,
                                 std::string_view link, InodeId parent,
                                 std::string_view name) {
  if (IsStub(parent)) return RefuseStub(req, parent, "symlink");
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  ASSIGN_OR_RETURN(
      NewChild child,
      CreateChild(
          request, parent, name,
          DiskRef<absl::Status(const Mutation &, const FileDescriptor &)>(
              [&](const Mutation &mutation, const FileDescriptor &parent_fd)
                  ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                    return SymlinkAt(ctx_, request, mutation, caller, parent_fd,
                                     name, link);
                  }),
          &req));
  // The object exists: a refresh that fails falls back to its probe's
  // attributes rather than failing the create, and a reply that still
  // cannot be made is EEXIST (CreatedButNotCompleted).
  absl::StatusOr<EntryReply> entry =
      EntryAfterPhase2(request, child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    return CreatedButNotCompleted(parent, name, entry.status());
  }
  return ReplyEntry(request, req, *entry);
}

namespace {

// Phase 3 of a rename for its old name, `name` in `parent`, which holds
// `old_name` after; `dst` is the object the new name held.
absl::Status RecordOldName(Context &ctx, std::string_view op, InodeId parent,
                           std::string_view name, RenamePlan::OldName old_name,
                           InodeId dst) {
  if (old_name == RenamePlan::OldName::kNothing) {
    return Phase3Step(ctx, op, [&] { return SetNegative(ctx, parent, name); });
  }
  if (old_name == RenamePlan::OldName::kDestination) {
    return Phase3Step(ctx, op,
                      [&] { return LinkDentry(ctx, parent, name, dst); });
  }
  // It stays unknown, as phase 1 left it (the model's WhiteoutEntry).
  return absl::OkStatus();
}

// The names that `src` and an exchanged `dst` were opened by moved with them.
void NoteRenamed(Context &ctx, InodeId src, InodeId dst, const RenamePlan &plan,
                 const NameInDirectory &from, const NameInDirectory &to) {
  if (!ctx.hidden_files.has_value() || plan.does_nothing) return;
  ctx.hidden_files->Renamed(src, from, to);
  if (plan.old_name == RenamePlan::OldName::kDestination) {
    ctx.hidden_files->Renamed(dst, to, from);
  }
}

}  // namespace

namespace {

// NoteNamedInLateDirectory of each object that a rename moves.
absl::Status NoteMovedToLateDirectory(Context &ctx, InodeId parent,
                                      InodeId newparent, InodeId src,
                                      const RenamePlan &plan) {
  RETURN_IF_ERROR(NoteNamedInLateDirectory(ctx, newparent, src));
  if (!plan.displaced.has_value() || plan.replaced) return absl::OkStatus();
  return NoteNamedInLateDirectory(ctx, parent, *plan.displaced);
}

}  // namespace

std::vector<InodeId> DirCacheFS::MovedAcross(InodeId parent, InodeId newparent,
                                             InodeId src,
                                             const RenamePlan &plan) const {
  const MountpointNames &mountpoints = ctx_.mountpoints;
  // (With both below too: what is not known of one may be that it is not.)
  if (parent == newparent ||
      (!mountpoints.Below(parent) && !mountpoints.Below(newparent))) {
    return {};
  }
  std::vector<InodeId> moved = {src};
  if (plan.displaced.has_value() && !plan.replaced) {
    moved.push_back(*plan.displaced);
  }
  return moved;
}

absl::StatusOr<bool> DirCacheFS::TakesDirectoryAcross(Request &request,
                                                      InodeId parent,
                                                      InodeId newparent,
                                                      InodeId src,
                                                      const RenamePlan &plan) {
  MountpointNames &mountpoints = ctx_.mountpoints;
  if (!mountpoints.Guarded() || parent == newparent) return false;
  ASSIGN_OR_RETURN(CachedAttr moved, RequireAttr(src));
  bool directory = S_ISDIR(moved.st.st_mode);
  if (plan.displaced.has_value() && !plan.replaced) {
    ASSIGN_OR_RETURN(CachedAttr exchanged, RequireAttr(*plan.displaced));
    directory = directory || S_ISDIR(exchanged.st.st_mode);
  }
  if (!directory) return false;
  for (InodeId dir : {parent, newparent}) {
    // A look at it failed: now it must be known.
    if (!mountpoints.unsettled.contains(dir)) continue;
    RETURN_IF_ERROR(LookAtSide(ctx_, request, dir));
  }
  return mountpoints.Below(parent) != mountpoints.Below(newparent);
}

void DirCacheFS::RecordRename(Request &request, const RenameCall &rename,
                              const RenamePlan &plan,
                              std::optional<FileDescriptor> held_dst,
                              Mutation &mutation) {
  // The rename has happened: from here on each failure is logged and
  // leaves what it did not record unknown, never replied (audit-races F7).
  // Phase 3, one transaction (row F1513; see Removal): the reads first,
  // with the mutation in flight (both parents' statx, the model's R_dstat
  // and R_estat; src's; an exchanged dst's; a replaced dst's fate), then
  // the dentries as they now are and what was read, each under Owns of its
  // object. A moved directory's cached subtree hangs off its unchanged id.
  // src and dst are what the names held when renameat2 ran (the kernel's
  // lock: Rename), whatever other links the objects have.
  constexpr std::string_view kOp = "Rename";
  std::vector<AttrsRead> reads;
  for (InodeId id : plan.read_again.Span()) {
    ReadAttrs(request, id, std::nullopt, kOp, reads);
  }
  bool dst_was_held = held_dst.has_value();
  Removal removal{.id = rename.dst, .held = std::move(held_dst)};
  if (plan.replaced) {
    // As in Unlink: a replaced directory can only have been empty, and is
    // gone for good, but where native programs change names too.
    if (absl::StatusOr<CachedAttr> dst_attr = RequireAttr(rename.dst);
        !dst_attr.ok()) {
      LogPhase3Failure(kOp, dst_attr.status());
    } else {
      ReadRemoval(request, removal, rename.newparent,
                  S_ISDIR(dst_attr->st.st_mode), kOp);
    }
  }
  InodeId replaced[] = {rename.dst};
  AnswerMark mark(ctx_.answers,
                  std::span(replaced).first(plan.replaced ? 1 : 0));
  absl::Status recorded = ctx_.db.Transaction([&]() -> absl::Status {
    if (mutation.Owns(rename.newparent)) {
      RETURN_IF_ERROR(Phase3Step(ctx_, kOp, [&] {
        return LinkDentry(ctx_, rename.newparent, rename.newname, rename.src);
      }));
    }
    if (mutation.Owns(rename.parent)) {
      RETURN_IF_ERROR(RecordOldName(ctx_, kOp, rename.parent, rename.name,
                                    plan.old_name, rename.dst));
    }
    RETURN_IF_ERROR(RecordAttrs(mutation, reads, kOp));
    return RecordRemoval(mutation, removal, kOp);
  });
  LogPhase3Failure(kOp, recorded);
  mutation.End();
  SettleRemoval(std::move(mark), request, removal, recorded.ok());
  if (plan.replaced) {
    NoteRemoved(request, rename.dst, dst_was_held);
  }
}

void DirCacheFS::RecordCrossing(Request &request, const RenameCall &rename,
                                const RenamePlan &plan,
                                std::optional<FileDescriptor> held_dst,
                                Mutation &mutation) {
  constexpr std::string_view kOp = "Rename across a mountpoint";
  std::optional<InodeId> outer;
  std::string_view outer_name;
  for (auto [dir, name] : {std::pair(rename.parent, rename.name),
                           std::pair(rename.newparent, rename.newname)}) {
    if (ctx_.mountpoints.Below(dir)) continue;
    outer = dir;
    outer_name = name;
  }
  std::vector<AttrsRead> reads;
  if (outer.has_value()) ReadAttrs(request, *outer, std::nullopt, kOp, reads);
  LogPhase3Failure(kOp, ctx_.db.Transaction(
                            [&] { return RecordAttrs(mutation, reads, kOp); }));
  mutation.End();
  // What the name outside holds now: a native program may have changed what the
  // call moved, or what it moved since. As the next request would, while the
  // disk is awake (formal/names_below.tla, LookupF); else it stays unknown.
  InodeId found = 0;
  if (outer.has_value()) {
    absl::StatusOr<LookupResult> looked =
        LookupOrPopulate(ctx_, request, *outer, outer_name);
    LogPhase3Failure(kOp, looked.status());
    if (looked.ok()) found = looked->id;
  }
  // A replaced object that its name still has was not: both names were its.
  if (!plan.replaced || found == rename.dst) return;
  RecordReplaced(request, rename.dst, rename.newparent, std::move(held_dst),
                 kOp, mutation);
}

void DirCacheFS::RecordReplaced(Request &request, InodeId id, InodeId parent,
                                std::optional<FileDescriptor> held,
                                std::string_view op, const Mutation &ended) {
  bool was_held = held.has_value();
  Removal removal{.id = id, .held = std::move(held)};
  absl::StatusOr<CachedAttr> row = RequireAttr(id);
  if (!row.ok()) {
    LogPhase3Failure(op, row.status());
    SettleRemoval(AnswerMark(ctx_.answers, id), request, removal,
                  /*recorded=*/false);
    return;
  }
  // Not read, it records nothing: the row's count may be from after the rename
  // already (RecordCrossing's look-up may find another link of the file), or a
  // native program may have made another name of the file
  // below. The attributes stay unknown, and a leftover row is harmless.
  ReadRemoved(request, removal, parent, S_ISDIR(row->st.st_mode), op,
              std::numeric_limits<uint32_t>::max());
  AnswerMark mark(ctx_.answers, id);
  absl::Status recorded =
      ctx_.db.Transaction([&] { return RecordRemoval(ended, removal, op); });
  LogPhase3Failure(op, recorded);
  SettleRemoval(std::move(mark), request, removal, recorded.ok());
  NoteRemoved(request, id, was_held);
  // One that has other links, or is open: `ended` records nothing more.
  if (removal.fate == Removal::Fate::kAttrs) {
    NoteBestEffort("refresh after a rename", RefreshAttrsOf(request, id));
  }
}

absl::Status DirCacheFS::Rename(Request &request, FuseRequest &req,
                                InodeId parent, std::string_view name,
                                InodeId newparent, std::string_view newname,
                                unsigned int flags) {
  // The kernel's own check (fs/namei.c:6288-6293, Linux v7.3-rc7,
  // filename_renameat2; fs/fuse/dir.c:1319-1320, fuse_rename2).
  // Pinned: NameCallsFactsTest.EachCallDoesWhatItsStandInDoes
  if (!RenameTakesFlags(flags)) return req.ReplyErrno(EINVAL);
  // Out of or into a stub: across the boundary.
  if (IsStub(parent)) return RefuseStub(req, parent, "rename", EXDEV);
  if (IsStub(newparent)) {
    return RefuseStub(req, newparent, "rename", EXDEV);
  }

  RETURN_IF_ERROR(
      PrepareNames(request, {{parent, name}, {newparent, newname}}));
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));

  // Resolve the source and the destination, then phase 1: phase 3 links
  // the names to these ids, and Mutation::Owns only notices overlaps from
  // phase 1 on. They are what the names hold when renameat2 runs: only a
  // change of a parent's entries changes that, and every one takes the
  // parent's lock, which the kernel holds for both parents from before it
  // sent this request until the reply (Linux v7.3-rc7 fs/namei.c:
  // __start_renaming's lock_rename). Phase 1 refuses nothing (the invariant
  // checker's no-phase-1-refusal; formal/ finding rename_stale_source is
  // what a change of the entries would do).
  // Pinned: FuseDirectoryLockFactsTest.NoOtherChangeIsSentBeforeTheReply
  ASSIGN_OR_RETURN(LookupResult src,
                   LookupOrPopulate(ctx_, request, parent, name));
  // Model: RenameResolveDst.
  ctx_.events->NameResolved(ctx_, parent, name,
                            src.kind != LookupResult::Kind::kNegative);
  if (src.kind == LookupResult::Kind::kNegative) {
    return req.ReplyErrno(ENOENT);
  }
  // The stub itself, moved or replaced: across the boundary.
  if (src.kind == LookupResult::Kind::kRefused) {
    return RefuseStub(req, src.id, "rename", EXDEV);
  }
  RET_CHECK_EQ(src.kind, LookupResult::Kind::kFound);
  // The destination is resolved (populating newparent if need be) rather
  // than merely looked up: if the rename replaces an existing object, its
  // row -- which may be cached through another hard link, or an NFS
  // handle, even when this name is not -- must learn its new link count
  // (or be deleted) in phase 3, and that needs its id.
  ASSIGN_OR_RETURN(LookupResult dst,
                   LookupOrPopulate(ctx_, request, newparent, newname));
  RET_CHECK_NE(dst.kind, LookupResult::Kind::kUnknown);
  if (dst.kind == LookupResult::Kind::kRefused) {
    return RefuseStub(req, dst.id, "rename", EXDEV);
  }
  // (Two links to one inode: the kernel's vfs_rename() treats this as a
  // successful no-op and never sends it, but one may arrive, e.g. through a
  // stale kernel dentry.)
  std::optional<RenamePlan> plan = PlanRename(
      {.parent = parent,
       .newparent = newparent,
       .src = src.id,
       .dst = dst.kind == LookupResult::Kind::kFound ? std::optional(dst.id)
                                                     : std::nullopt},
      flags);
  if (!plan.has_value()) return req.ReplyErrno(ENOENT);
  ASSIGN_OR_RETURN(
      bool refused,
      TakesDirectoryAcross(request, parent, newparent, src.id, *plan));
  if (refused) return req.ReplyErrno(EXDEV);
  std::vector<std::string> names = {std::string(name)};
  std::vector<std::string> newnames = {std::string(newname)};

  std::optional<FileLosingName> dst_before = BeforeRemoval(newparent, dst.id);

  // Phase 1, one transaction: mark both names unknown, and every attribute
  // set the plan says the rename changes.
  std::vector<InodeId> crossing = MovedAcross(parent, newparent, src.id, *plan);
  RETURN_IF_ERROR(
      NoteMovedToLateDirectory(ctx_, parent, newparent, src.id, *plan));
  ASSIGN_OR_RETURN(Mutation mutation, BeginRename(ctx_, parent, name, newparent,
                                                  newname, *plan, crossing));
  // Before the call: a native program sees the new name before the kernel has
  // the reply (formal/names_below.tla, Begin;
  // known_bugs/names_below_move_kept).
  DropKernelAttrs(crossing, "Rename");

  // A replaced dst is removed as an unlink would remove it (see
  // RemoveChild).
  std::optional<FileDescriptor> held_dst;
  if (plan->replaced) held_dst = HoldForRemoval(request, dst.id);

  // Phase 2: the backing renameat2. On failure (EXDEV, ENOTEMPTY, EEXIST
  // for RENAME_NOREPLACE, ...) the error is returned unchanged, after a
  // best-effort re-resolve (see ReresolveAfterFailure).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status renamed = RenameName(request, mutation, caller,
                                    {.parent = parent,
                                     .name = name,
                                     .newparent = newparent,
                                     .newname = newname},
                                    flags, *plan, dst_before, held_dst);
  // Model: RenameSyscall.
  MutationReturned(mutation, renamed, /*journaled=*/!plan->does_nothing);
  if (!renamed.ok()) {
    mutation.End();
    absl::Status answer = AnswerToFailedChange(
        request, std::move(renamed),
        {{.directory = parent, .name = name, .is = src},
         {.directory = newparent, .name = newname, .is = dst}});
    ReresolveAfterFailure(request, parent, names);
    ReresolveAfterFailure(request, newparent, newnames);
    RefreshAfterFailure(request, std::to_array({parent, newparent}));
    return answer;
  }
  // And that of a directory that was replaced goes with it.
  NamesChanged({parent, newparent, dst.id});

  RenameCall call = {.parent = parent,
                     .name = name,
                     .newparent = newparent,
                     .newname = newname,
                     .src = src.id,
                     .dst = dst.id};
  if (crossing.empty()) {
    RecordRename(request, call, *plan, std::move(held_dst), mutation);
  } else {
    RecordCrossing(request, call, *plan, std::move(held_dst), mutation);
  }
  NoteRenamed(ctx_, src.id, dst.id, *plan,
              {.directory = parent, .name = names.front()},
              {.directory = newparent, .name = newnames.front()});
  // The kernel marks the parents' and the moved objects' fields stale
  // without moving their attr_version (fs/fuse/dir.c: fuse_rename_common,
  // fuse_dir_changed, fuse_update_ctime, Linux v7.3-rc7): every inode the
  // rename changed is dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change).
  // Read, not pinned: nothing rests on it
  DropKernelAttrs(plan->changed.Span(), "Rename");
  return req.ReplyErrno(0);
}

void DirCacheFS::ReresolveAfterFailure(Request &request, InodeId parent,
                                       std::span<const std::string> names) {
  // Phase 1 left `names` unknown, which is safe but not free: e.g. a
  // directory whose own dentry is unknown has no cached parent, so its ".."
  // costs a trip to the backing filesystem (ParentOf) until the
  // name is resolved. Re-reading just these names from the backing
  // filesystem now (one probe each, ResolveName; not assuming the
  // failed syscall changed nothing) restores that. Best effort: the op's
  // own error is what gets replied, whatever happens here.
  for (const std::string &name : names) {
    NoteBestEffort("resolving a name after a failure",
                   ReresolveName(request, parent, name).status());
  }
}

absl::StatusOr<LookupResult> DirCacheFS::ReresolveName(Request &request,
                                                       InodeId parent,
                                                       std::string_view name) {
  // Model: RenameFailed2 before a rename's second re-resolve.
  ctx_.events->Reresolve(ctx_, parent, name);
  absl::StatusOr<LookupResult> resolved =
      LookupOrPopulate(ctx_, request, parent, name);
  return resolved;
}

bool DirCacheFS::MadeAllTheSame(Request &request, InodeId parent,
                                std::string_view name,
                                const absl::Status &failed) {
  if (!ctx_.hidden_files.has_value()) return false;
  // The kernel asks only for a name that it knows to be of no file.
  bool exists = CarriedErrno(failed) == EEXIST;
  absl::StatusOr<bool> there =
      exists ? true : ServerHasName(ctx_, request, parent, name);
  LogIfFailed(there, "whether a name was made by a call that failed");
  if (!there.value_or(true)) return false;
  NamesChanged({parent});
  DropKernelAttrs(std::to_array({parent}), "a name made by a failed call");
  return !exists && there.ok();
}

absl::Status DirCacheFS::AnswerToFailedChange(
    Request &request, absl::Status failed,
    std::initializer_list<KernelEntry> entries) {
  if (!ctx_.hidden_files.has_value()) return failed;
  absl::Status answer = failed;
  for (const KernelEntry &entry : entries) {
    absl::StatusOr<bool> as_before =
        ServerHasAsBefore(ctx_, request, entry.directory, entry.name, entry.is);
    LogIfFailed(as_before, "whether a change of names that failed was made");
    if (as_before.value_or(false)) continue;
    LOG(WARNING) << "a change of " << EscapeBytes(entry.name)
                 << " in directory " << entry.directory
                 << " failed, and it was made or that is not known: " << failed;
    NamesChanged({entry.directory});
    DropKernelAttrs(std::to_array({entry.directory}),
                    "a failed change of names");
    answer = ErrnoToStatus(EINTR, "A change that may have been made failed");
  }
  return answer;
}

void DirCacheFS::RefreshAfterFailure(Request &request,
                                     std::span<const InodeId> parents) {
  for (InodeId parent : parents) {
    NoteBestEffort("refresh after a failed change of names",
                   RefreshAttrsOf(request, parent));
  }
}

bool DirCacheFS::HasReinstated() {
  return removed_.identities().AnyReinstated();
}

bool DirCacheFS::SettleReinstated(Request &request) {
  return !HasReinstated() || SettleEachReinstated(request);
}

bool DirCacheFS::SettleEachReinstated(Request &request) {
  RemovedIdentities &identities = removed_.identities();
  bool all_read = true;
  // UpsertInode's marks end here, its commit made or rolled back.
  std::vector<AnswerMark> reinstating = identities.TakeMarks();
  // Row and record are both there from the row's commit until the record goes
  // here, also over NoteRowBack's reopen, and an answer from either is right:
  // the record reads the object through its descriptor, and the row says that
  // its attributes are not known (ReinstateInode), so they are read too.
  AnswerMark mark(ctx_.answers, identities.ReinstatedIds());
  // Each id stays noted until it is in written_ or needs no place there:
  // NoteRowBack calls the source, and the ids after it must be found meanwhile
  // (MayBePunched, ForgetRecord). The round is over a copy, so it ends.
  std::vector<InodeId> noted(identities.ReinstatedIds().begin(),
                             identities.ReinstatedIds().end());
  for (InodeId id : noted) {
    // Noted twice (a row given back, rolled back and given back again in
    // one request), and let go at the first.
    auto removed = removed_.Find(id);
    if (removed != removed_.end()) {
      absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
      if (row.ok()) {
        NoteRowBack(mark, request, id, removed->second);
        removed_.Erase(mark, id);
        tmpfiles_.erase(id);
      } else if (!absl::IsNotFound(row.status())) {
        // Whether the row is there is unknown: it stays noted, and is read
        // again at the next settle. Meanwhile the record answers for the
        // nodeid, from the backing.
        LOG(ERROR) << "could not read whether inode " << id
                   << " got its row back from its removed record: "
                   << row.status();
        all_read = false;
        continue;
      }
      // Else rolled back: the record answers for the nodeid still, and the
      // next resolve of the object gives it its row back.
    }
    identities.Settled(mark, id);
  }
  return all_read;
}

void DirCacheFS::NoteRowBack(const AnswerMark &mark, Request &request,
                             InodeId id, const RemovedFile &removed) {
  // Its row came back unknown (ReinstateInode: a relinked object is a
  // written file); its last FORGET reconciles it. A removed object has no
  // written_ entry until here (RetiredInMemory takes it, BeginWriting adds
  // none), so it holds no descriptor. Its written hold committed with the
  // row (ReinstateInode), and nothing since made it an open's: an open's
  // HoldInode keeps a row's kind, and MarkHeld turns one into an open's
  // only at DESTROY (KeepHolds; FileHolds::Reconcile's writes only a missing
  // row).
  written_.Add(mark, id);
  if (!written_.HasRoom()) return;
  // Through an O_PATH descriptor of the object the record holds, as a
  // written file's last release keeps one (design.md "mmap after close"):
  // replies until the FORGET read it with no reopen by handle, and the
  // FORGET reconciles it to its current attributes. Without one (no room,
  // or the reopen failed), the FORGET leaves it unknown and dirty.
  BackingCall(request, "ReopenFd");
  absl::StatusOr<FileDescriptor> path_fd =
      ReopenFd(*removed.fd, O_PATH | O_CLOEXEC);
  if (!path_fd.ok()) {
    LOG(WARNING) << "could not hold relinked inode " << id
                 << " until its FORGET: " << path_fd.status();
    return;
  }
  // Hold refuses only an inode with no entry, one that holds a descriptor,
  // one that has lost a name (RetiredInMemory's Take forgot that, and the
  // record is of an object retired so), or no room, each excluded: a refusal
  // is a broken invariant, logged, not replied, the link having happened.
  if (absl::Status held = written_.Hold(mark, id, *std::move(path_fd));
      !held.ok()) {
    LOG(ERROR) << "NoteRowBack: " << held;
  }
}

void DirCacheFS::ForgetEveryRecord(Request &request) {
  for (InodeId id : removed_.Ids()) {
    ForgetRecord(request, id, ReinstatedHold::kWritten);
  }
}

void DirCacheFS::ForgetRemovedFile(Request &request, InodeId id) {
  if (ctx_.hidden_files.has_value()) ctx_.hidden_files->Forgotten(id);
  // A file that a link gave a name again is hidden from nobody by its hidden
  // one.
  std::optional<uint64_t> hidden;
  if (auto it = removed_.Find(id); it != removed_.end() && !it->second.named) {
    hidden = it->second.row.backing_ino;
  }
  ForgetRecord(request, id, ReinstatedHold::kNone);
  if (hidden.has_value()) RemoveHiddenNames(request, *hidden);
}

void DirCacheFS::ForgetRecord(Request &request, InodeId id,
                              ReinstatedHold hold) {
  deletes_.Forgotten(id);
  auto it = removed_.Find(id);
  if (it == removed_.end()) return;
  const RemovedFile &removed = it->second;
  // Over the row's record too, and its reads of the source: until the record
  // goes it answers for the nodeid from the object itself, as the row beside
  // it does (SettleEachReinstated).
  AnswerMark mark(ctx_.answers, id);
  // Named by a link of dcfs's, or by one behind it that a resolve found (the
  // row it gave back is not settled yet: SettleReinstated).
  if (removed.named || removed_.identities().Reinstated(id)) {
    RecordNamedRow(mark, request, id, removed, hold);
  }
  removed_.Erase(mark, id);
}

void DirCacheFS::RecordNamedRow(const AnswerMark &mark, Request &request,
                                InodeId id, const RemovedFile &removed,
                                ReinstatedHold hold) {
  // The row may be there already: a resolve gave it back, with a written
  // hold (ReinstateInode), and SettleReinstated could not read that it had
  // (its read failed), so the object never reached written_. It goes there
  // now, also if the row cannot be read again, so that the hold has an owner
  // until something ends it: at a last FORGET (kNone) the ReconcileWritten
  // that follows, or, if that fails, a later one, as any written file's. From
  // DESTROY (kWritten) the hold stays, for the next start's late close.
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  if (!absl::IsNotFound(row.status())) {
    written_.Add(mark, id);
    LOG_IF(ERROR, !row.ok())
        << "could not read whether inode " << id << ", which a link "
        << "named but could not record, has a row (if not, its NFS "
        << "handles will get ESTALE): " << row.status();
    return;
  }
  absl::Status recorded = RecordNamedRemoved(
      ctx_, request, mark, id, removed.row.fuse_gen, *removed.fd, hold);
  LOG_IF(ERROR, !recorded.ok())
      << "inode " << id << " has a name on the backing filesystem that "
      << "a link gave it but could not record, and no row: its NFS "
      << "handles will get ESTALE: " << recorded;
}

absl::Status DirCacheFS::ForgetRemoved(InodeId id) {
  absl::Status status = DeleteInode(ctx_, id);
  // Already gone is fine: nothing else can be relying on the row.
  if (absl::IsNotFound(status)) status = absl::OkStatus();
  return status;
}

absl::Status DirCacheFS::LinkRemoved(Request &request, FuseRequest &req,
                                     InodeId src, InodeId newparent,
                                     std::string_view newname) {
  RETURN_IF_ERROR(PrepareNames(request, {{newparent, newname}}));
  auto removed = removed_.Find(src);
  RET_CHECK(removed != removed_.end()) << "LinkRemoved of inode " << src;
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  const FileDescriptor &fd = *removed->second.fd;
  // Phase 1 as for a create of `newname` (BeginCreate: the name and
  // newparent's attributes unknown, newparent dirty): if the link happens,
  // the name holds an object the cache has no row for.
  ASSIGN_OR_RETURN(Mutation mutation, BeginCreate(ctx_, newparent, newname));
  // The linked object has no row, so BeginCreate does not name it: a
  // Mutation of `src` that only moves the guards, held over the link. It ends
  // before phase 3, whose fill of `src` begins after the link.
  InodeId of_src[] = {src};
  Mutation guards_of_src = BeginGuardsOnly(ctx_, of_src);
  // Phase 2. The backing filesystem's answer is the reply: vfs_link refuses
  // an inode with no link left (ENOENT) unless O_TMPFILE made it linkable
  // (an O_TMPFILE file without O_EXCL that was closed unnamed while the
  // kernel still held it, which RetireRemoved made a removed object: that
  // link succeeds), and refuses a directory (EPERM).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status linked =
      LinkFd(ctx_, request, mutation, caller, fd, newparent, newname);
  guards_of_src.End();
  MutationReturned(mutation, linked, /*journaled=*/true);
  if (!linked.ok()) {
    mutation.End();
    // The linked object's too, which the mutation does not name (no row).
    DropKernelAttrs(std::to_array({src}), "Link");
    return AnswerToFailedMake(request, &req, newparent, newname,
                              std::move(linked));
  }
  NamesChanged({newparent});
  // Phase 3, one transaction (row F1513): the object's row back under its
  // nodeid, the name linked to it, the row dirty, newparent's attributes
  // (RecordRelinked). The link exists: from here on a
  // failure is logged, never replied (audit-races F7), save one interim
  // exception (row F1358, below: a row with no times whose RecordRelinked
  // failed), and there is no interruption point.
  CachedAttr row = removed->second.row;
  // Until the record goes, or is noted named: the record answers for the
  // nodeid from the object itself, also once the row is back beside it
  // (SettleEachReinstated), so over the calls on the source in here too.
  std::optional<AnswerMark> begun(std::in_place, ctx_.answers, src);
  absl::StatusOr<struct statx> relinked =
      RecordRelinked(ctx_, request, mutation, *begun, src, row.fuse_gen, fd,
                     newparent, newname);
  mutation.End();
  // The object has a row again (or, if recording it failed, none: the
  // record still answers for it until the last FORGET). Settled here, at
  // once, while `removed` is valid: ReinstateInode noted the reinstatement,
  // which the settle at the request's end then finds settled already.
  if (relinked.ok()) {
    NoteRowBack(*begun, request, src, removed->second);
    removed_.Erase(*begun, src);
  } else {
    // The object has a name the cache does not know, and no row: a resolve
    // of the name, or else the record's last FORGET, gives the nodeid its
    // row back (row F1632; RemovedFile::named).
    removed->second.named = true;
  }
  begun.reset();
  // As Link's.
  DropKernelAttrs(std::to_array({newparent}), "Link");
  // What the relink's statx read (its probe), or the row's last known
  // attributes when it read nothing usable: a failed RecordRelinked answers
  // from the row with no timeout, rather than failing a link that happened. A
  // statx time that is no time is replied as reported, with no timeout. A
  // row with no times (inserted from a statx whose times were not times)
  // has nothing to reply when RecordRelinked failed (its statx, its read of
  // newparent's row, its probe or its transaction): for now the link is
  // replied as not completed (LinkNotCompleted's EEXIST, with that error in
  // its log line), never with a stand-in time. That is interim: row F1358
  // replies the raw times, uncached (design.md, runtime invariant checks).
  if (!relinked.ok() && !row.times.has_value()) {
    return LinkNotCompleted(src, newparent, newname, relinked.status());
  }
  LogUncachedReply("Link", relinked.status());
  ReplyAttr adopted = relinked.ok() ? WithStatxLogged(src, row, *relinked)
                                    : ReplyAttr{.attr = row};
  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(src);
  entry.generation = row.fuse_gen;
  absl::StatusOr<struct stat> st = StatOf(adopted);
  if (!st.ok()) return LinkNotCompleted(src, newparent, newname, st.status());
  entry.attr = *st;
  entry.attr_timeout = ReplyTimeoutFor(request, src, adopted);
  entry.entry_timeout = kKernelCacheTimeout;
  return ReplyEntry(request, req, entry);
}

absl::Status DirCacheFS::LinkNotCompleted(InodeId src, InodeId newparent,
                                          std::string_view newname,
                                          const absl::Status &why) const {
  // The link exists but no entry can be replied for it. An error reply
  // leaves the kernel's cached attributes of src (its link count and ctime)
  // and its negative entry of newname (fs/fuse/dir.c: fuse_link,
  // create_new_entry, Linux v7.3-rc7), except that EEXIST drops the entry:
  // so src's attributes are dropped and the reply is EEXIST, as a create's
  // is (CreatedButNotCompleted; formal/kcache.tla's error_paths).
  // Pinned: FuseAbsentNameFactsTest.EexistMakesTheKernelAskAgainAndEnospcDoesNot
  DropKernelAttrs(std::to_array({src}), "Link");
  return CreatedButNotCompleted(newparent, newname, why);
}

absl::Status DirCacheFS::Link(Request &request, FuseRequest &req, InodeId src,
                              InodeId newparent, std::string_view newname) {
  // A stub, or into one: across the boundary (the kernel links no
  // directory anyway, so only a forged request gets here).
  if (IsStub(src)) return RefuseStub(req, src, "link", EXDEV);
  if (IsStub(newparent)) {
    return RefuseStub(req, newparent, "link", EXDEV);
  }
  RETURN_IF_ERROR(RequireAttr(newparent).status());
  // The linkat has CAP_DAC_OVERRIDE (LinkFd), which a server knows nothing of.
  RETURN_IF_ERROR(AskAsCaller(request, req, newparent, W_OK | X_OK));
  if (auto removed = removed_.Find(src); removed != removed_.end()) {
    return LinkRemoved(request, req, src, newparent, newname);
  }

  // Missing row -> ESTALE, as above; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(src).status());
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  RETURN_IF_ERROR(PrepareNames(request, {{newparent, newname}}));

  // Phase 1: mark (newparent, newname) unknown, and the attributes the
  // link changes (src's nlink/ctime, newparent's mtime/ctime/size).
  std::vector<InodeId> crossing;
  if (ctx_.mountpoints.Below(newparent)) crossing.push_back(src);
  RETURN_IF_ERROR(NoteNamedInLateDirectory(ctx_, newparent, src));
  ASSIGN_OR_RETURN(Mutation mutation,
                   BeginLink(ctx_, src, newparent, newname, crossing));
  // Before the call, as in Rename.
  DropKernelAttrs(crossing, "Link");

  // Phase 2: the backing linkat. On failure (EEXIST, EXDEV, ...)
  // (newparent, newname) is re-resolved from the backing filesystem, as
  // CreateChild does, before the error is replied (AnswerToFailedMake).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status linked =
      LinkAt(ctx_, request, mutation, caller, src, newparent, newname);
  MutationReturned(mutation, linked, /*journaled=*/true);
  if (!linked.ok()) {
    mutation.End();
    return AnswerToFailedMake(request, &req, newparent, newname,
                              std::move(linked), src);
  }
  NamesChanged({newparent});

  // Phase 3, one transaction (row F1513): the new dentry, the bumped nlink
  // and newparent's attributes (its mtime and ctime, and on some
  // filesystems its size), read first with the mutation in flight
  // (RecordNewLink). The link exists: failures from here on are logged,
  // never replied (audit-races F7), a phase 3 that fails whole included
  // (the reply is the linked file's entry: the model's CRecFailedReply),
  // save one interim exception (row F1358): when no read of src's
  // attributes succeeds and its row has no times, EntryAfterPhase2 fails,
  // and the link is replied as not completed (LinkNotCompleted). An unnamed
  // file (Tmpfile) has its first name now.
  tmpfiles_.erase(src);
  // Linked, so not removed (an O_TMPFILE file whose row's delete was refused).
  deletes_.Drop(src);
  LogPhase3Failure(
      "Link",
      RecordNewLink(ctx_, request, mutation, src, newparent, newname).status());
  mutation.End();
  // The kernel marks newparent's modify fields stale without moving its
  // attr_version (fs/fuse/dir.c: create_new_entry, fuse_dir_changed, Linux
  // v7.3-rc7): dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change). src's come in the reply, whose install moves its
  // attr_version.
  // Pinned: FuseInvalInodeFactsTest.AnOlderReplyIsNotKept
  DropKernelAttrs(std::to_array({newparent}), "Link");

  absl::StatusOr<EntryReply> entry = EntryAfterPhase2(request, src);
  if (!entry.ok()) {
    return LinkNotCompleted(src, newparent, newname, entry.status());
  }
  return ReplyEntry(request, req, *entry);
}

absl::StatusOr<BackingFile> DirCacheFS::MakeBackingFile(Request &request,
                                                        InodeId id) {
  RETURN_IF_ERROR(registrar_.CheckDevice());
  // A removed object (step 23.2) is reopened through the descriptor its
  // record holds (an open of /proc/<pid>/fd/<n> of an O_PATH descriptor on
  // an unlinked file); anything else as OpenNodeToServe does.
  auto removed = removed_.Find(id);
  auto open_node = [&](int flags) ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                       kMayWaitForDisk) -> absl::StatusOr<FileDescriptor> {
    if (removed != removed_.end()) {
      BackingCall(request, "ReopenFd");
      return ReopenFd(*removed->second.fd, flags);
    }
    return OpenNodeToServe(ctx_, request, id, flags);
  };
  ASSIGN_OR_RETURN(FileDescriptor fd, open_node(O_RDONLY | O_CLOEXEC));

  // Ask the kernel to serve reads and writes itself, through its own
  // backing file on `fd`'s object, opened with each client's flags
  // (fs/fuse/passthrough.c:fuse_passthrough_open, Linux v7.3-rc7): `fd`
  // names the object; no client I/O goes through it. No backing id means
  // the kernel refused (PassthroughRegistrar), not a dcfs-level error:
  // Read()/Write() below serve the data themselves. This is called at most
  // once per inode (see BackingFile's comment): every later Open()/Create()
  // of the same inode reuses the backing_id this call returns.
  // Pinned: PassthroughRightsFactsTest.AClientOpensItsBackingWithItsFlags
  std::optional<BackingId> backing_id = registrar_.Register(fd);

  return BackingFile{.fd = std::move(fd), .backing_id = std::move(backing_id)};
}

std::optional<int32_t> DirCacheFS::IdOf(const BackingFile &file) {
  if (!file.backing_id.has_value()) return std::nullopt;
  return file.backing_id->value();
}

absl::StatusOr<std::optional<int32_t>> DirCacheFS::CountCreatedOpen(
    Request &request, InodeId id, int flags, bool joins) {
  bool writable = (flags & O_ACCMODE) != O_RDONLY;
  // The create's own open of the file asked the backing whether it may write.
  auto keep_write_fd =
      [&](BackingFile &file) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
        return writable && KeepsWriteFd(file)
                   ? ReopenToWrite(request, id, file, flags)
                   : absl::OkStatus();
      };
  Held<BackingFile> file = open_files_.FileOf(id);
  if (!joins) {
    ASSIGN_OR_RETURN(BackingFile made, MakeBackingFile(request, id));
    RETURN_IF_ERROR(keep_write_fd(made));
    file = open_files_.Add(id, std::move(made));
    CountOpen(AnswerMark(ctx_.answers, id), id, *file);
  } else {
    // Counted before it waits, as OpenInode's.
    CountOpen(AnswerMark(ctx_.answers, id), id, *file);
    if (absl::Status kept = keep_write_fd(*file); !kept.ok()) {
      file.LetGo();
      GiveBackFailedOpen(request, AnswerMark(ctx_.answers, id), id,
                         /*writable=*/false, HoldRow::kNotWritten);
      return kept;
    }
  }
  if (writable) ++file->writable_refs;
  return IdOf(*file);
}

void DirCacheFS::CountOpen(const AnswerMark &mark, InodeId id,
                           BackingFile &file) {
  bool held_before = !holds_.Hold(mark, id);
  if (file.refs++ == 0) file.held_before = held_before;
  ++file.changes;
}

absl::Status DirCacheFS::HoldCreatedOpen(const AnswerMark &mark, InodeId id,
                                         bool writable, bool joins) {
  // Phase 1 for every write the kernel will make through the passthrough
  // fd, as in Open(), right after the BackingFile is registered.
  if (writable) return BeginWriting(mark, id);
  // A read-only create holds the file as a cold read-only open does
  // (OpenInode: unknown on read), or joins its hold as OpenInode's shared
  // path does (with a writer, FileHolds::Reconcile leaves the row as it is).
  return holds_.HoldForReading(mark, id, joins);
}

void DirCacheFS::GiveBackFailedOpen(Request &request, const AnswerMark &mark,
                                    InodeId id, bool writable, HoldRow row) {
  // `mark` lasts over the close of the shared descriptor: nobody has written
  // through it, so whatever the row says then is right.
  // The entry is there: this open's reference keeps it (only the end of
  // the last counted open erases it).
  Held<BackingFile> file = open_files_.FileOf(id);
  if (writable && --file->writable_refs == 0) {
    EndFailedWriter(mark, id, *file);
  }
  // Others' opens keep their entry, registration, hold and held_inodes row.
  if (--file->refs > 0) return;
  if (file->was_closed) {
    // Another's, whose release left the file to this one.
    RetireClosed(request, id,
                 EndFile(request, mark, id, std::move(file), /*writes=*/false,
                         /*released=*/{}, /*attr=*/std::nullopt));
    return;
  }
  bool held_before = file->held_before;
  // The table's is the last Held of it.
  file.LetGo();
  open_files_.Erase(id);
  // A hold that a failed record kept goes on: only a record ends it.
  if (held_before) return;
  holds_.LetGo(mark, id);
  if (row == HoldRow::kNotWritten) return;
  // The held_inodes row a read-only create's HoldInode wrote goes with the
  // hold; if it cannot, the hold stays (as a failed last release's).
  if (absl::Status ended = holds_.Reconcile(mark, id); !ended.ok()) {
    holds_.Hold(mark, id);
    LOG(WARNING) << "could not end the hold of inode " << id
                 << " after its open failed, left held: " << ended;
  }
}

bool DirCacheFS::KeepsWriteFd(const BackingFile &file) const {
  return !file.backing_id.has_value() || ctx_.filesystem.flushes_at_close;
}

bool DirCacheFS::CloseCanFail(bool writable) const {
  return writable && ctx_.filesystem.flushes_at_close;
}

OpenReply DirCacheFS::OpenReplyOf(absl::optional_ref<const int32_t> backing_id,
                                  bool writable) const {
  // A declined open for writing keeps its FLUSH: the kernel holds pages of the
  // file, which it writes at a close, telling of one that failed, only where it
  // sends one. It tells the first close alone, whoever's it is
  // (mm/filemap.c:filemap_check_errors, Linux v6.18 and v7.3): so a reader's,
  // which natively fails on none of a writer's pages, has no FLUSH.
  // FullBackingTest.AReadersCloseTakesNoWritersError shows it through dcfs.
  // Read, not pinned: filemap_check_errors clears the inode's error at the
  // first close that asks; if it did not, a writer would hear of it all the
  // same, and a reader still has nothing to hear
  return {.backing_id = backing_id.as_optional(),
          .no_flush =
              !writable || (backing_id.has_value() && !CloseCanFail(writable))};
}

absl::StatusOr<FileDescriptor> DirCacheFS::OpenToWrite(
    Request &request, const BackingFile &shared, int flags) {
  BackingCall(request, "ReopenFd");
  absl::StatusOr<FileDescriptor> opened = ReopenFd(
      shared.fd, (flags & (O_ACCMODE | O_APPEND | O_NONBLOCK)) | O_CLOEXEC);
  NoteIfRootIsRefused(ctx_, opened.status());
  return opened;
}

absl::Status DirCacheFS::NameRefusingFlag(Request &request,
                                          const FileDescriptor &fd,
                                          const absl::Status &refused) {
  if (StatusToErrno(refused) != EPERM) return refused;
  BackingCall(request, "IoctlFd");
  absl::StatusOr<std::string> got =
      IoctlFd(fd, FS_IOC_GETFLAGS, "", sizeof(int));
  int flags = got.ok() ? InodeFlagsIn(*got) : 0;
  if ((flags & (FS_IMMUTABLE_FL | FS_APPEND_FL)) == 0) return refused;
  return ErrnoToStatus(
      EPERM, absl::StrCat(
                 "Writable open: the backing file is ",
                 (flags & FS_IMMUTABLE_FL) != 0 ? "immutable" : "append-only"));
}

absl::Status DirCacheFS::ReopenToWrite(Request &request, InodeId id,
                                       BackingFile &shared, int flags) {
  if (!ctx_.filesystem.has_inode_flags) {
    // Nothing set since can refuse this open beside the descriptor there is,
    // and its close would wait until the server has the writers' data
    // (fs/nfs/nfs4file.c:nfs4_file_flush, Linux v7.3-rc7): none is made. And
    // never O_APPEND, so that none has to replace it.
    // Pinned: NfsFactsTest.EachCloseOfTwoOpensTellsTheError
    if (shared.write_fd.has_value()) return absl::OkStatus();
    flags &= ~O_APPEND;
  }
  absl::StatusOr<FileDescriptor> opened = OpenToWrite(request, shared, flags);
  if (!opened.ok()) {
    return NameRefusingFlag(request, shared.fd, opened.status());
  }
  FileDescriptor allowed = *std::move(opened);
  if (!KeepsWriteFd(shared)) return absl::OkStatus();
  // The first writer's descriptor stays, unless it was opened O_APPEND and
  // this one was not (review L-a): copy_file_range refuses an O_APPEND
  // destination, so the first writer must not lose its descriptor to a later
  // appending one. A write lands at the kernel's offset through either kind
  // (backing::WriteFile writes with RWF_NOAPPEND, F3065). (A file that is
  // append-only allows only O_APPEND descriptors: a write at its end
  // appends, and one anywhere else is refused with EPERM, as natively.)
  // One of access mode 3 may not write (include/linux/fs.h:OPEN_FMODE).
  // Pinned: WritableOpenFactsTest.AnOpenOfModeThreeNeitherReadsNorWrites
  bool appends = (flags & O_APPEND) != 0;
  std::optional<FileDescriptor> goes = std::move(allowed);
  if ((flags & O_ACCMODE) != O_ACCMODE &&
      (!shared.write_fd.has_value() || (shared.write_fd_appends && !appends))) {
    std::swap(shared.write_fd, goes);
    shared.write_fd_appends = appends;
  }
  if (goes.has_value() && ctx_.filesystem.flushes_at_close) {
    // What this close is told is the writers', at theirs (Flush).
    BackingCall(request, "Close");
    RecordWriteError(id, goes->Close(), /*last=*/false);
  }
  return absl::OkStatus();
}

namespace {

// What an open(2) with `flags` asks of the file. An execve(2)'s says so by a
// flag of the kernel's own (include/linux/fs.h:__FMODE_EXEC), which no open(2)
// can set and the FUSE OPEN carries (nfs_acl_test's `program`): it reads the
// file, and needs only the right to run it.
// Pinned: KernelFactsFuseRequestsTest.OnlyTheOpenOfAnExecSaysThatItIsOne
int AccessModeOf(int flags) {
  constexpr int kForExec = 1 << 5;
  if ((flags & kForExec) != 0) return X_OK;
  switch (flags & O_ACCMODE) {
    case O_RDONLY:
      return R_OK;
    case O_WRONLY:
      return W_OK;
    default:
      return R_OK | W_OK;
  }
}

}  // namespace

absl::Status DirCacheFS::Open(Request &state, FuseRequest &req, InodeId id,
                              const OpenRequest &request) {
  if (IsStub(id)) return RefuseStub(req, id, "open");
  int open_flags = static_cast<int>(request.flags);
  RETURN_IF_ERROR(AskAsCaller(state, req, id, AccessModeOf(open_flags)));
  if (constexpr int kDirectAppend = O_DIRECT | O_APPEND;
      ctx_.filesystem.refuses_direct_append &&
      (open_flags & kDirectAppend) == kDirectAppend) {
    return ErrnoToStatus(EINVAL, "an open with O_DIRECT and O_APPEND");
  }
  // The revalidation model's OpenF (formal/reval.tla): how the open ended,
  // and the shared backing fd it left.
  const bool shared = HasOpenFiles(id);
  absl::Status status = OpenInode(state, req, id, request);
  ctx_.events->FileOpened(ctx_, id, open_flags, shared, status, SharedFdOf(id));
  if (status.ok()) {
    NoteLifetime(id, LifetimeStep::kOpened,
                 (open_flags & O_ACCMODE) != O_RDONLY ? 1 : 0);
  }
  return status;
}

void DirCacheFS::CountWriter(Request &request, InodeId id, BackingFile &file) {
  if (file.writable_refs++ > 0) return;
  BackingCall(request, "StatFd");
  absl::StatusOr<struct statx> now = StatFd(ctx_, request, file.fd);
  WarnUncached(ctx_, id, now.status(),
               "could not read the attributes before the first open for "
               "writing, which counts as one that stored");
  file.before_writes = now.ok() ? std::optional(*now) : std::nullopt;
}

absl::Status DirCacheFS::OpenInode(Request &state, FuseRequest &req, InodeId id,
                                   const OpenRequest &request) {
  int open_flags = static_cast<int>(request.flags);
  // RequireAttr(), not GetAttr(): the kernel's generic open path
  // (do_file_open_root, fs/namei.c) automatically retries a failed open
  // once with LOOKUP_REVAL after -ESTALE, and that second FUSE OPEN hits
  // this same call against the now-invalidated row -- which must come
  // back ESTALE again, not ENOENT. A removed object (step 23.2) is
  // answered by its record (reopened through its descriptor below).
  // Pinned: FuseRequestFactsTest.AnOpenAnsweredEstaleRetriesOnceWithReval
  ASSIGN_OR_RETURN(ReplyAttr reply, RequireAttrOrRemoved(state, id));
  ASSIGN_OR_RETURN(reply, FreshAttr(state, id, reply));
  // The kernel calls opendir(), not open(), on a directory, so this would
  // only trip on a row that changed type out from under a stale nodeid.
  RET_CHECK(!S_ISDIR(reply.attr.st.st_mode))
      << "Open on directory inode " << id;
  // See Init()'s comment: FUSE_CAP_ATOMIC_O_TRUNC is deliberately not
  // granted, so the kernel strips O_TRUNC from the OPEN and truncates with
  // its own SETATTR(size=0) right after it, instead of folding the
  // truncate into this call.
  RET_CHECK(!(open_flags & O_TRUNC))
      << "O_TRUNC open reached DirCacheFS::Open for inode " << id;

  // One shared backing fd is registered for every open of this inode,
  // whatever access mode each one asks for (see BackingFile's comment):
  // reuse it if some other open of `id` is already outstanding, else
  // create it fresh.
  Held<BackingFile> file = open_files_.FileOf(id);
  bool writable = (open_flags & O_ACCMODE) != O_RDONLY;
  const bool shared = file != nullptr;
  if (!shared) {
    // Unknown on read (russ, 2026-12-19): the kernel may read the file from
    // the reply on, so its attributes are unknown before, and its
    // held_inodes row records the hold (OpenMarkCode; design.md, "Access
    // times"). A writable open's phase 1 (BeginWriting) stands for the
    // hold. Whether there is a row to hold is the row's to say (HoldInode
    // writes nothing for an inode with none), not removed_'s: a removed
    // object whose row came back before its settle has one. After the
    // reopen, whose identity check may record what changed behind dcfs's
    // back (ReconcileAttrs: a fill, then the open, as the model allows).
    ASSIGN_OR_RETURN(BackingFile made, MakeBackingFile(state, id));
    AnswerMark mark(ctx_.answers, id);
    if (!writable) {
      // If it fails, there is no open: the passthrough registration goes with
      // the descriptor.
      RETURN_IF_ERROR(holds_.HoldForReading(mark, id, /*joins=*/false));
    }
    file = open_files_.Add(id, std::move(made));
    CountOpen(mark, id, *file);
  } else {
    // Counted before each wait from here on: a last close amid one leaves the
    // file to this open.
    CountOpen(AnswerMark(ctx_.answers, id), id, *file);
  }
  // Whether this open may write is the backing filesystem's call at open
  // time (an immutable or append-only file, step 23.4's chattr, or a
  // read-only filesystem; the kernel's own check sees no such flag on a
  // FUSE inode), so each writable open asks it, by an open of its own: a
  // flag may be newer than the opens there are, set through dcfs or behind
  // its back (review L-b). (Found by copy_test: after a chattr +i, a writable
  // open succeeded and wrote.)
  absl::Status allowed = absl::OkStatus();
  if (writable) {
    allowed = ReopenToWrite(state, id, *file, open_flags);
  } else if (shared) {
    // An open joining a hold that no writer keeps finds its held_inodes
    // row, or writes it (the last writer's leaving could not: Release), as
    // the writer's leaving would have (formal/dcfs_atime.tla, FOpen). With
    // a writer, FileHolds::Reconcile leaves the row as it is.
    allowed = holds_.HoldForReading(AnswerMark(ctx_.answers, id), id,
                                    /*joins=*/true);
  }
  if (!allowed.ok()) {
    file.LetGo();
    GiveBackFailedOpen(state, AnswerMark(ctx_.answers, id), id,
                       /*writable=*/false, HoldRow::kNotWritten);
    return allowed;
  }
  std::optional<int32_t> backing_id = IdOf(*file);
  if (writable) {
    CountWriter(state, id, *file);
    // The source let the file be opened for writing (as MutationReturned).
    ctx_.source_read_only_at_start = false;
    // Phase 1 for every write the kernel will make through the passthrough
    // fd, before the open is replied to: a crash while it is open leaves
    // "unknown", never the pre-write size/mtime marked current.
    AnswerMark mark(ctx_.answers, id);
    if (absl::Status status = BeginWriting(mark, id); !status.ok()) {
      // The open is failing, so no Release will ever come for it.
      file.LetGo();
      GiveBackFailedOpen(state, mark, id, writable, HoldRow::kNotWritten);
      return status;
    }
    // The kernel keeps the attributes it cached at a writable open
    // (fs/fuse/file.c:fuse_open, Linux v7.3-rc7), and a writable MAP_SHARED
    // mapping of the file then changes its modify fields with no request,
    // marking only the access time (fs/fuse/passthrough.c:
    // fuse_passthrough_mmap's fuse_file_accessed): dropped, after
    // BeginWriting, so that every reply from here on carries the writer's
    // zero timeout (formal/kcache.tla's drop_at_open;
    // known_bugs/kcache_drop_before_change is a drop made before it). What
    // is pinned is that a mapping's store changes the file; the rest is read.
    // Pinned: MappingFactsTest.AStoreIntoAHoleMovesTheBlocksTheMtimeAndTheCtime
    DropKernelAttrs(std::to_array({id}), "Open");
  }

  // The reply sets no keep_cache or direct_io (OpenReply carries neither): a
  // passthrough open must drop any stale page cache for this file, and
  // passthrough requires the default cache mode, which the declined path
  // benefits from too, with the normal page cache like any other file.
  OpenReply opened = OpenReplyOf(backing_id, writable);

  opened.fh = open_files_.Open(
      OpenFile{.ino = id,
               .writable = writable,
               .sync_flags = open_flags & O_SYNC,
               .write_errors_seen = SampleWriteError(ctx_, id)});

  return req.ReplyOpen(opened);
}

namespace {

// How a declined READ or WRITE with these flags moves its bytes: as one
// direct transfer when the client's file is O_DIRECT (IoFd then gave an
// O_DIRECT descriptor).
FileIo FileIoOf(int request_flags) {
  return (request_flags & O_DIRECT) != 0 ? FileIo::kDirect : FileIo::kBuffered;
}

// The flags of a declined READ or WRITE that a backing descriptor must
// carry for the backing to treat the request as it would the client's:
// O_DIRECT (its alignment rules and its bypass of the page cache) and
// O_NOATIME (no access time). The sync flags need no descriptor: the kernel
// follows a sync write with a FUSE_FSYNC (fs/fuse/file.c:
// fuse_cache_write_iter's generic_write_sync, Linux v7.3-rc7), which Fsync
// serves. PerOpenFlagsTest (per_open_flags_test.cc) pins all three against
// the backing.
// Pinned: FuseRequestFactsTest.ASyncWriteIsFollowedByAnFsyncBeforeItReturns, FuseRequestFactsTest.AReadOrWriteCarriesTheFlagsTheFileHasThen
constexpr int kOwnFdFlags = O_DIRECT | O_NOATIME;

// Phase 1 of a change of a file's data. That of a removed file, which has no
// row (see Setattr), only moves the guards.
absl::StatusOr<Mutation> BeginDataChange(Context &ctx, InodeId id, bool removed,
                                         const SideEffectXattrs &xattrs) {
  if (!removed) return BeginAttrChange(ctx, id, xattrs);
  InodeId ids[] = {id};
  return BeginGuardsOnly(ctx, ids);
}

}  // namespace

absl::StatusOr<std::reference_wrapper<const FileDescriptor>> DirCacheFS::IoFd(
    Request &request, OpenFile &open, const BackingFile &backing,
    int request_flags, bool write) {
  if ((request_flags & kOwnFdFlags) == 0) {
    return std::cref(write ? backing.WriteFd() : backing.fd);
  }
  // O_APPEND too, because an F_SETFL may turn it off while O_DIRECT stays:
  // a descriptor kept with it would append a write the kernel placed.
  int own = request_flags & (O_ACCMODE | O_APPEND | kOwnFdFlags);
  if (!open.own_fd.has_value() || open.own_fd_flags != own) {
    BackingCall(request, "ReopenFd");
    ASSIGN_OR_RETURN(
        open.own_fd,
        ReopenFd(backing.fd, own | O_CLOEXEC | O_NOCTTY | O_NONBLOCK));
    open.own_fd_flags = own;
  }
  return std::cref(*open.own_fd);
}

absl::Status DirCacheFS::Read(Request &state, FuseRequest &req, InodeId /*ino*/,
                              const ReadRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  if (found.file->backing_id.has_value()) {
    // A read, a splice and a mapping of a passthrough file go to the backing
    // file (fs/fuse/file.c:fuse_file_read_iter, fuse_splice_read,
    // fuse_file_mmap, Linux v7.3), so no program waits for this READ: it is a
    // hint, a posix_fadvise(POSIX_FADV_WILLNEED) or a readahead(2)
    // (mm/fadvise.c:generic_fadvise), for pages of the mount's own page cache
    // that nothing will read. The backing gets the hint instead. The answer is
    // an error, which leaves those pages not up to date and which no program is
    // told (fuse_readpages_end); a short one would tell the kernel that the
    // file ends there (fuse_short_read).
    // Pinned: PassthroughRightsFactsTest.OnlyAHintReadsAPassthroughFile
    BackingCall(state, "ReadAhead");
    RETURN_IF_ERROR(ReadAhead(found.file->fd, request.size,
                              static_cast<off_t>(request.offset)));
    return req.ReplyErrno(EIO);
  }
  // The declined path: Open() did not get passthrough for this inode.
  int open_flags = static_cast<int>(request.flags);
  ASSIGN_OR_RETURN(
      std::reference_wrapper<const FileDescriptor> fd,
      IoFd(state, found.open, *found.file, open_flags, /*write=*/false));
  BackingCall(state, "ReadFile");
  ASSIGN_OR_RETURN(std::string buf, ReadFile(fd.get(), request.size,
                                             static_cast<off_t>(request.offset),
                                             FileIoOf(open_flags)));
  return req.ReplyBuf(buf);
}

absl::Status DirCacheFS::Write(Request &state, FuseRequest &req,
                               InodeId /*ino*/, const WriteRequest &request) {
  // The declined path: with passthrough granted, the kernel writes through
  // its own backing file and WRITE is never sent for this inode; only
  // reached when Open() did not get passthrough for it.
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  InodeId id = found.open.ino;
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));

  // Phase 1: the size/mtime/ctime (and side-effect xattrs) this write is
  // about to change. (A writable open already made `id` durably dirty, so
  // this commits without a WAL fsync unless a sync point has cleared that
  // meanwhile.) Phase 3 of the xattrs is the last writable Release().
  ASSIGN_OR_RETURN(
      Mutation mutation,
      BeginDataChange(
          ctx_, id, removed_.Contains(id),
          SideEffectXattrs{.changed = kXattrsRemovedByWrite, .removed = {}}));

  // Phase 2: through the write descriptor, which is there while a file without
  // passthrough is open for writing (KeepsWriteFd), or the open's own (IoFd).
  int open_flags = static_cast<int>(request.flags);
  ASSIGN_OR_RETURN(
      std::reference_wrapper<const FileDescriptor> fd,
      IoFd(state, found.open, *found.file, open_flags, /*write=*/true));
  BackingCall(state, "WriteFile");
  ASSIGN_OR_RETURN(size_t n, WriteFile(mutation, caller, fd.get(), request.data,
                                       static_cast<off_t>(request.offset),
                                       request.cache ? FileIo::kWriteback
                                                     : FileIoOf(open_flags)));

  // Phase 3: nothing here -- the attributes stay unknown until the last
  // FORGET records them (ReconcileWritten), not every individual write.
  return req.ReplyWrite(n);
}

namespace {

// Whether a read at `now` has no access time to record. Almost always `times`,
// those of the answer's own state of the cache, tell it, so that it takes no
// other read of the row. Without a time of the clock there is none to record
// either; RunDueSyncPoint, which reads the clock after each request, logs why.
bool HasNoneToRecord(const Context &ctx,
                     absl::optional_ref<const RawTimes> times,
                     ClockReading now) {
  if (!now.ok()) return true;
  if (!times.has_value()) return false;
  absl::StatusOr<std::optional<struct timespec>> due =
      DueAtime(ctx, *times, absl::ToTimespec(*now));
  return due.ok() && !due->has_value();
}

}  // namespace

bool DirCacheFS::StampAtime(Request &request, InodeId id, SourceReads reads) {
  ClockReading now = ctx_.now();
  if (HasNoneToRecord(ctx_, request.times_of_answer, now)) return true;
  auto source_stamps = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return SourceStamps(ctx_, request, opts_.proc_dir, id, *now);
  };
  auto touch_atime = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return TouchAtime(ctx_, id, absl::ToTimespec(*now),
                      DiskRef<absl::StatusOr<bool>()>(source_stamps));
  };
  auto read_attrs = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                        kMayWaitForDisk) -> absl::StatusOr<struct stat> {
    ASSIGN_OR_RETURN(CachedAttr row, GetAttr(ctx_, id));
    ASSIGN_OR_RETURN(ReplyAttr fresh,
                     FreshAttr(request, id, ReplyAttr{.attr = row}));
    return StatOf(fresh);
  };
  auto stamp_on_source = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    BackingCall(request, "StampOnSource");
    LogIfFailed(StampOnSource(ctx_, request, id),
                "the source could not take the access time either");
  };
  bool answered = true;
  absl::Status stamped = [&](bool &read_answered) ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                             kMayWaitForDisk) -> absl::Status {
    ASSIGN_OR_RETURN(AtimeTouch touch, touch_atime());
    if (touch != AtimeTouch::kUnknownAttrs || reads == SourceReads::kNone) {
      return absl::OkStatus();
    }
    // The mount's rule needs the source's times: read now.
    absl::StatusOr<struct stat> read = read_attrs();
    read_answered = !IsReadFailure(read.status());
    ASSIGN_OR_RETURN(struct stat st, std::move(read));
    ASSIGN_OR_RETURN(touch, touch_atime());
    if (touch != AtimeTouch::kUnknownAttrs) return absl::OkStatus();
    // The cache could not record them either. The rule goes by those a program
    // is shown: the row's access time may be later than the source's.
    RawTimes shown = {
        .atime = st.st_atim, .mtime = st.st_mtim, .ctime = st.st_ctim};
    ASSIGN_OR_RETURN(std::optional<struct timespec> due,
                     DueAtime(ctx_, shown, absl::ToTimespec(*now)));
    if (!due.has_value()) return absl::OkStatus();
    if (!IsKnownOutside(id)) {
      // Nothing is recorded of what may be below a mountpoint name: its time is
      // the source's alone.
      stamp_on_source();
      return absl::OkStatus();
    }
    return FailedPreconditionErrorBuilder()
           << "nor its attributes, read from the source for that";
  }(answered);
  if (!stamped.ok()) {
    LOG(WARNING) << "Could not record the access time of inode " << id
                 << " in the cache: " << stamped;
    // The source keeps it instead: read as the program did, once. The row goes
    // on saying the old time until its attributes are read again (F3122).
    if (reads == SourceReads::kAll ||
        (reads == SourceReads::kUntilOneFails && answered)) {
      stamp_on_source();
    }
  }
  return answered;
}

void DirCacheFS::StampListing(Request &request, InodeId dir, uint64_t fh) {
  OpenDirectory *open = open_files_.DirectoryOf(fh);
  if (open == nullptr) {
    StampAtime(request, dir);
    return;
  }
  bool failed = open->read_failed || open->stamp_failed;
  if (!StampAtime(request, dir,
                  failed ? SourceReads::kNone : SourceReads::kUntilOneFails)) {
    open->stamp_failed = true;
  }
}

absl::Status DirCacheFS::Flush(Request &state, FuseRequest &req,
                               InodeId /*ino*/, const FlushRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  // Nothing is recorded here: the file is held until its last RELEASE, so
  // its attributes stay unknown (unknown on read; and while the kernel may
  // store to it unseen, MayStoreUnseen, until the last FORGET), every
  // attribute read meanwhile reads a descriptor dcfs holds (FreshAttr), and
  // the last release records them (FillReleasedAttrs). A record here would
  // store values marked unknown, read by nothing.
  if (CloseCanFail(found.open.writable)) {
    // The inode's one descriptor tells each close what a close of the open's
    // own would (kernel_facts_nfs_test, EachCloseOfTwoOpensTellsTheError). The
    // kernel lets no signal end its wait for this reply (fs/fuse/file.c:
    // fuse_flush, `force`), and dcfs serves nobody else until the server
    // answers.
    // Pinned: PassthroughRightsFactsTest.NoSignalEndsAFlushWait
    BackingCall(state, "FlushFd");
    RETURN_IF_ERROR(FlushFd(found.file->WriteFd()));
    // What a sync point was told first, the server's close no longer tells.
    // Natively every close is told until an fsync has been, and marks nobody as
    // told (fs/nfs/nfs4file.c:nfs4_file_flush, Linux v6.18).
    // Pinned: NfsFactsTest.EachCloseOfTwoOpensTellsTheError
    if (int untold = UntoldWriteError(ctx_, found.open.ino); untold != 0) {
      return ErrnoToStatus(untold,
                           "an earlier write of the file's data failed");
    }
  }
  return req.ReplyErrno(0);
}

void DirCacheFS::EndLastOpen(Request &request, const AnswerMark &mark,
                             InodeId id, const FileDescriptor &fd, bool writes,
                             bool xattrs, absl::FunctionRef<bool()> still_last,
                             struct statx &released) {
  auto end_hold = [&] {
    if (!still_last()) return false;
    holds_.LetGo(mark, id);
    return true;
  };
  // (For a writer nothing here waits, so no other open comes.)
  bool recorded = writes;
  if (writes) {
    holds_.LetGo(mark, id);
    // The last writer's own release has nothing to record: its row is a
    // mutation's since BeginWriting, kept by every sync point while it was
    // written, EndWriting has just touched the guard, and the attributes
    // stay unknown, with its written hold, until the last FORGET
    // (FileHolds::Reconcile keeps the row while written_ holds the file).
    if (absl::Status ended = holds_.Reconcile(mark, id); !ended.ok()) {
      // As a failed record (below): the hold goes on, so that its
      // held_inodes row never outlives it (formal/dcfs.tla's
      // HeldMarkExact), until a later last release or the next start
      // (cache::RecoverDirty) ends it.
      holds_.Hold(mark, id);
      LOG(WARNING) << "Release: could not end the hold of inode " << id
                   << ", left held: " << ended;
    }
  } else {
    // Whether the inode has a row is the row's to say, not removed_'s: a
    // removed object that got its row back before its settle has both, and
    // its hold's row ends here too (FillReleasedAttrs records nothing for
    // an inode with no row). A written file's xattrs are recorded in the
    // same record.
    if (absl::Status filled =
            FillReleasedAttrs(ctx_, request, id, fd, IsWrittenFile(id), xattrs,
                              end_hold, &released);
        !filled.ok()) {
      // The record is the step that ends the hold (HeldFill), so a failed
      // one leaves the file held: no record makes its attributes current
      // until a later last release records (WriteAttrs: MayStoreUnseen),
      // and its held_inodes row, which the transaction left, ends at the
      // next start (cache::RecoverDirty) if no release records first.
      holds_.Hold(mark, id);
      LOG(WARNING) << "Release: could not record the attributes of inode " << id
                   << " read through its held descriptor, leaving "
                   << "them unknown: " << filled;
    }
    holds_.MarkRecorded(mark, id);
    recorded = !holds_.Holds(id);
  }
  // What a written file's last FORGET compares with (ReconcileWritten): a file
  // that is still so owes nothing but its dirty row. A record that failed left
  // none for what a mapping stored since the last sync point.
  if (recorded && released.stx_mask != 0) {
    written_.NoteReleased(id, WrittenFiles::StoreFields::Of(released));
  }
}

void DirCacheFS::HoldUntilForget(Request &request, const AnswerMark &mark,
                                 InodeId id, const FileDescriptor &fd) {
  // See design.md "mmap after close" (held-fd workaround): a written file
  // keeps an O_PATH descriptor until its last FORGET, which pins the
  // backing inode for the reconciliation there. O_PATH: no open file the
  // backing filesystem would see (no writer, no lease), only a reference.
  // At most written_.max_held() of them (review M-1): beyond that the file
  // holds none, and its FORGET is the phase 1 alone. One held since an earlier
  // close is the same object (it pins it) and stays: no reopen, and none
  // lost to EMFILE.
  // Nor any that may be on a name that is to go with the last descriptor on it
  // (WrittenFiles::LoseName).
  if (!written_.Contains(id) || written_.Holds(id) || written_.LostAName(id)) {
    return;
  }
  if (!written_.HasRoom()) {
    // At cap 0 the constructor said so already.
    if (written_.max_held() > 0 &&
        !held_cap_logged_.exchange(true, std::memory_order_relaxed)) {
      LOG(WARNING) << "Release: " << written_.held()
                   << " written files already "
                   << "hold a descriptor (the cap); files written from now "
                      "on hold none until some are forgotten, and their "
                      "last FORGET marks their attributes unknown instead";
    }
    return;
  }
  BackingCall(request, "ReopenFd");
  absl::StatusOr<FileDescriptor> path_fd = ReopenFd(fd, O_PATH | O_CLOEXEC);
  absl::Status held = path_fd.ok()
                          ? written_.Hold(mark, id, *std::move(path_fd))
                          : path_fd.status();
  if (!held.ok()) {
    LOG(WARNING) << "Release: could not hold written inode " << id
                 << " until its FORGET (its reconciliation there will "
                    "mark its attributes unknown instead): "
                 << held;
  }
}

namespace {

// Whether a file has the size and the times of its last change in `is` that it
// had in `was`: nothing has been stored to it between the two.
bool SameContent(absl::optional_ref<const struct statx> was,
                 const struct statx &is) {
  auto same = [](const struct statx_timestamp &a,
                 const struct statx_timestamp &b) {
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
  };
  return was.has_value() && is.stx_mask != 0 && was->stx_size == is.stx_size &&
         same(was->stx_mtime, is.stx_mtime) &&
         same(was->stx_ctime, is.stx_ctime);
}

// `mark`, made now if it is not.
AnswerMark &MarkUnlessMarked(std::optional<AnswerMark> &mark,
                             ChangeClock &answers, InodeId id) {
  if (!mark.has_value()) mark.emplace(answers, id);
  return *mark;
}

}  // namespace

struct statx DirCacheFS::AttrsAtLastWriterEnd(Request &request, InodeId id,
                                              const FileDescriptor &fd) {
  if (removed_.Contains(id)) return {};
  absl::StatusOr<struct statx> read = ReadAttrsFromFd(ctx_, request, id, fd);
  if (read.ok()) return *read;
  LOG(WARNING) << "Release: could not read the attributes of inode " << id
               << " from its open fd: " << read.status();
  return {};
}

HeldFd DirCacheFS::EndFile(Request &request, const AnswerMark &mark, InodeId id,
                           Held<BackingFile> file, bool writes,
                           struct statx released,
                           std::optional<absl::StatusOr<CachedAttr>> attr) {
  auto still_last = [&file, then = file->changes] {
    return file->changes == then;
  };
  // The last release ends the hold and records what the kernel's reads and
  // writes through passthrough left. The file's last name may have become one
  // of the NFS client's, which the read here counts and the row does not
  // (MostLinksAfterRemoval).
  bool has_no_name = HasNoName(id);
  EndLastOpen(request, mark, id, file->fd, writes, ReleasedXattrsWanted(id),
              still_last, released);
  if (!still_last()) return {};

  // Row lifetime (see ReadRemoval): the last dcfs open of a file
  // whose last link is gone takes the row with it. A row whose attributes
  // are current has nlink > 0 (WriteAttrs never marks nlink 0
  // current), so only an unknown one needs a look: the row is deleted if
  // the last release's statx (FillReleasedAttrs) says nlink 0. If that
  // statx failed the row is kept (a later access re-stats it; a leftover
  // row for a vanished file is harmless, deleting a live one is not). A
  // row that is already gone (invalidated meanwhile) has nothing left to
  // delete.
  bool delete_row = false;
  if (!attr.has_value()) attr = GetAttr(ctx_, id);
  if (attr->ok() && !(*attr)->valid && released.stx_mask != 0) {
    delete_row = released.stx_nlink == 0 || has_no_name;
  }
  if (!attr->ok() && !absl::IsNotFound(attr->status())) {
    LOG(WARNING) << "Release: could not read the cached attributes of inode "
                 << id << ", keeping its row: " << attr->status();
  }

  // Erasing drops the BackingFile, which ends its passthrough registration, and
  // whose FileDescriptor closes our own fd (the kernel took its own reference
  // to the backing file back in PassthroughRegistrar, independent of this one)
  // -- unless the file is gone and the kernel still holds its nodeid: then the
  // fd is kept for the removed record (RetireRemoved).
  HeldFd held;
  if (delete_row) {
    // Not the descriptor alone: a request that holds the file reads on through
    // it. The registration ends with the opens.
    file->backing_id.reset();
    held = HeldFd(file);
  } else {
    HoldUntilForget(request, mark, id, file->fd);
    if (!still_last()) return {};
  }
  file.LetGo();
  open_files_.Erase(id);
  return held;
}

bool DirCacheFS::HasWriter(InodeId id) const {
  Held<const BackingFile> file = open_files_.FileOf(id);
  return file != nullptr && file->writable_refs > 0;
}

void DirCacheFS::RetireClosed(Request &request, InodeId id, HeldFd held) {
  if (held == nullptr) return;
  if (absl::Status retired = RetireRemoved(request, id, held); !retired.ok()) {
    LOG(WARNING) << "Release: could not delete the row of unlinked inode " << id
                 << ": " << retired;
    deletes_.NoteRefused(id, std::move(held));
  }
}

absl::Status DirCacheFS::Release(Request &state, FuseRequest &req,
                                 InodeId /*ino*/,
                                 const ReleaseRequest &request) {
  // The kernel ignores RELEASE errors, so nothing below may skip any of
  // this open's bookkeeping: the open-file entry is always dropped, the
  // refcounts always decremented, and on the last reference the
  // passthrough registration and our fd are always closed. Cache
  // failures along the way are logged at WARNING and leave the
  // attributes unknown (to repopulate on the next access); the reply is
  // always 0. Only a broken internal invariant (RET_CHECK) returns early.
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  InodeId id = found.open.ino;
  bool writable = found.open.writable;
  BackingFile &backing_file = *found.file;
  RETURN_IF_ERROR(open_files_.Close(request.fh));
  // What this release read of the file, if it did (the last release's
  // record, or the last writable release's read): stx_mask 0 if not.
  struct statx released{};
  // Its row: a last writer's release reads it before it ends the writes and
  // changes none of its attributes after; any other last release, once its
  // record is made.
  std::optional<absl::StatusOr<CachedAttr>> attr;
  bool last = backing_file.refs == 0;
  // Whether no other open of the file began or ended since.
  auto alone = [&backing_file, then = backing_file.changes] {
    return backing_file.changes == then;
  };
  if (last) EndWriteErrors(ctx_, id);
  bool writes_end = writable && backing_file.writable_refs == 0;
  // One mark, over every change of a set that this release makes
  // (Context::answers). Over its reads of the source no more shows than is
  // known:
  // - after EndWriting the attributes are unknown, and the timeout zero while
  //   written_ has the file or it is removed;
  // - until EndLastOpen's record, they are unknown by the row or by the
  //   unmarked hold, which goes after it (MarkRecorded);
  // - over HoldUntilForget's reopen the file is still in open_files_, whose
  //   descriptor an answer reads through (UnseenFdOf).
  std::optional<AnswerMark> mark;
  if (writes_end) {
    // Another's, if one opens the file for writing during a wait.
    std::optional<struct statx> before_writes =
        std::exchange(backing_file.before_writes, std::nullopt);
    // For the row lifetime below, at the last release: a read of the
    // still-open shared fd (the last writer's release records no attributes:
    // its written hold keeps them unknown until the kernel's last FORGET).
    if (last) released = AttrsAtLastWriterEnd(state, id, backing_file.fd);
    // After that: over NFS a stat sends the data that is left.
    absl::Status unheard = UnheardWriteError(ctx_, state, backing_file.fd);
    RecordWriteError(id, unheard, last && alone());
    // Its xattrs, while the file still counts as open for writing: only then
    // may a capability it has not got be recorded (MayRecordCapability). Not
    // of a file whose row is gone, or goes with this release (no link left).
    attr = GetAttr(ctx_, id);
    if (attr->ok() && (released.stx_mask == 0 || released.stx_nlink > 0)) {
      RecordReleasedXattrs(state, id, backing_file.fd);
    }
    // The end of the passthrough writes (see BeginWriting), first, for the
    // fill guards (EndWriting): a fill that read the attributes before the
    // last writes must not record them, and a sync point whose syncfs began
    // before them must not clear the dirty row (formal/dcfs_atime.tla:
    // EndWriting before the held fill).
    //
    // An open for writing that stored nothing (many programs open so and only
    // read) drives no sync point: it would send an empty flush to a disk that
    // may sleep. Its row stays, so a store that the times do not show, on a
    // filesystem with a coarse clock, costs no more than a later sync.
    mark.emplace(ctx_.answers, id);
    bool stored = !last || !SameContent(before_writes, released);
    last = last && alone();
    if (alone() || !HasWriter(id)) {
      EndWriting(*mark, id, stored);
    } else if (stored) {
      // The writes go on, and what the next writer ends with says nothing of
      // these.
      NoteMutationRow(ctx_);
    }
    // A reader keeps the file held: from now on a sync point may clear its
    // row, so the hold gets its held_inodes row, with no copy (the writes
    // moved the attributes), unless it has one (WriterLeavesMarkCode). If
    // that write fails, the mutation's dirty row stays until a reconcile
    // writes it: at a request's end (ReconcileUnmarked), or the next open
    // that joins the hold (OpenInode).
    if (!last) {
      if (absl::Status marked = holds_.Reconcile(*mark, id); !marked.ok()) {
        LOG(ERROR) << "Release: could not record that inode " << id
                   << " stays held for reading after its last writer: "
                   << marked;
      }
    }
  }
  // A release that leaves another open only drops its count (FReleaseFrom).
  if (!last) {
    mark.reset();
    // The revalidation model's ReleaseF (formal/reval.tla).
    ctx_.events->FileReleased(ctx_, id, writable, SharedFdOf(id));
    NoteLifetime(id, LifetimeStep::kReleased, writable ? 1 : 0);
    return req.ReplyErrno(0);
  }
  HeldFd gone =
      EndFile(state, MarkUnlessMarked(mark, ctx_.answers, id), id,
              std::move(found.file), writes_end, released, std::move(attr));
  mark.reset();
  ctx_.events->FileReleased(ctx_, id, writable, SharedFdOf(id));
  RetireClosed(state, id, std::move(gone));
  // The lifetime model's Release (formal/lifetime.tla), after the
  // retirement.
  NoteLifetime(id, LifetimeStep::kReleased, writable ? 1 : 0);
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::SyncOpenFile(Request &request,
                                      const OpenFiles::Found &found,
                                      bool datasync) {
  InodeId id = found.open.ino;
  BackingCall(request, "FsyncFd");
  absl::Status synced = FsyncFd(found.file->fd, datasync);
  if (!synced.ok() && removed_.Contains(id)) {
    // (No row to mark, nor to make: nothing would clear it.)
    NoteWriteError(ctx_, id, StatusToErrno(synced));
  } else if (!synced.ok()) {
    // The kernel says it once: dcfs's own fsync of the file would return 0
    // (DirtyNeeds::kFailed). Without the mark a power loss could leave the
    // cache a size the disk does not have, no more.
    absl::Status marked = MarkSyncFailed(ctx_, id, StatusToErrno(synced));
    LOG_IF(WARNING, !marked.ok())
        << "marking inode " << id << ", whose fsync failed: " << marked;
  }
  // To each open its own: the descriptor that was told is that of all of them,
  // or a sync point's.
  int told = TellWriteError(ctx_, id, found.open.write_errors_seen);
  RETURN_IF_ERROR(synced);
  if (told != 0) {
    return ErrnoToStatus(told, "an earlier write of the file's data failed");
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::SyncIfAsked(Request &request,
                                     const OpenFiles::Found &found,
                                     int sync_flags) {
  // (O_SYNC has the bit of O_DSYNC, which alone asks for the data.)
  if (sync_flags == 0) return absl::OkStatus();
  return SyncOpenFile(request, found, /*datasync=*/sync_flags == O_DSYNC);
}

absl::Status DirCacheFS::Fsync(Request &state, FuseRequest &req,
                               InodeId /*ino*/, const FsyncRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  // A writable open's attributes are not recorded, as in Flush().
  // Backing durability is the backing filesystem's own job; passing the
  // sync through is still correct (and cheap) regardless of `writable`.
  RETURN_IF_ERROR(SyncOpenFile(state, found, request.datasync));
  // The fsync makes durable what the backing filesystem's fsync does, no
  // more (a sync point that runs no syncfs, so the dirty set stays; step
  // 25.28b).
  // What dcfs cached about the file (its inode number, the handle an NFS
  // client holds) is made durable with it.
  RETURN_IF_ERROR(MakeCacheDurable(ctx_));
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Opendir(Request &state, FuseRequest &req, InodeId id,
                                 const OpendirRequest &request) {
  // A mountpoint opens with nothing behind it (Readdir lists it empty), but for
  // the kernel's walk to what is below it. (Below a stub dcfs serves nothing.)
  if (ctx_.mountpoints.Covers(id)) {
    if (IsStub(id) || !HandleWalks::IsWalk(request.flags)) {
      return req.ReplyOpen(OpenReply{});
    }
    uint64_t handle = open_files_.NewHandle();
    walks_.Opened(handle);
    return req.ReplyOpen(OpenReply{.fh = handle, .backing_id = std::nullopt});
  }
  // Listing a stub is looking inside the boundary.
  if (IsStub(id)) return RefuseStub(req, id, "opendir");
  // A removed directory can still be opened (by a process whose working
  // directory it was); the kernel itself then answers its reads with
  // ENOENT, as for any removed directory.
  ASSIGN_OR_RETURN(ReplyAttr reply, RequireAttrOrRemoved(state, id));
  ASSIGN_OR_RETURN(reply, FreshAttr(state, id, reply));
  if (!S_ISDIR(reply.attr.st.st_mode)) return req.ReplyErrno(ENOTDIR);
  RETURN_IF_ERROR(AskToRead(state, req, id, reply.attr));
  uint64_t handle = open_files_.Open(OpenDirectory{
      .ino = id, .write_errors_seen = SampleWriteError(ctx_, id)});
  return req.ReplyOpen(OpenReply{.fh = handle, .backing_id = std::nullopt});
}

namespace {

constexpr InterruptionPoint kListingBelow("a listing's next name");
constexpr InterruptionPoint kListingParent("a listing's \"..\"");
constexpr InterruptionPoint kRefresh("refreshing a listing's entry");

// The "." or ".." entry of a plain READDIR reply: the directory's (or its
// parent's) backing inode number, as every other entry reports, never its
// nodeid.
struct stat DotStat(const CachedAttr &attr) {
  struct stat st = {};
  st.st_ino = static_cast<ino_t>(attr.backing_ino);
  st.st_mode = S_IFDIR;
  return st;
}

// What a READDIR or READDIRPLUS replies once building its `count` entries
// stopped with `built` (docs/style.md 1.12, the most useful answer): an
// interruption point's EINTR, which comes only once some entries are built
// (OnceListingHasEntries), is OK, those entries being a short listing, a
// valid getdents result (the kernel's own getdents returns one when a
// signal comes after its first entry: fs/readdir.c:366, filldir64; Linux
// v7.3-rc7), which the next call continues from its last offset. Any
// other error, a backing syscall's own EINTR before the first entry
// included, is the reply.
// Pinned: BlockedDiskTest.AGetdentsWithASignalPendingEndsAfterItsFirstEntry
absl::Status ShortListingOnInterrupt(const absl::Status &built, size_t count) {
  if (count > 0 && GetErrnoFromStatus(built).value_or(0) == EINTR) {
    return absl::OkStatus();
  }
  return built;
}

// The interruption point a listing's next backing read passes: none
// before its first entry (as the kernel's getdents delivers one before it
// checks for a signal), `point` once `entries` has one.
template <typename Entry>
std::optional<InterruptionPoint> OnceListingHasEntries(
    const std::vector<Entry> &entries, InterruptionPoint point) {
  if (entries.empty()) return std::nullopt;
  return point;
}

// The ListDir cursor a readdir offset resumes from: offsets 0 and 1 are
// reserved for "." and ".."; real entries start at offset 2 (cursor 0).
int64_t CursorFromOffset(off_t off) { return off >= 2 ? off - 2 : 0; }

// The buffer space a readdir entry named `name` needs, as DirentWriter writes
// it. Used to stop asking the cache (ListDir/GetAttr) for more entries than a
// reply can possibly hold, rather than collecting the whole directory and
// letting ReplyDirs() alone discard what doesn't fit -- that would cost one
// cache read per entry of the directory on every single readdir call,
// quadratic in directory size.
size_t DirEntrySize(std::string_view name) {
  return DirentWriter::Size(name.size());
}

// As DirEntrySize, for a readdirplus entry.
size_t DirEntryPlusSize(std::string_view name) {
  return DirentWriter::PlusSize(name.size());
}

// How many rows a listing reads per query: one more than a reply of `budget`
// bytes can hold at the smallest entry (a one-byte name).
int64_t RowsToRead(size_t budget,
                   absl::FunctionRef<size_t(std::string_view)> entry_size) {
  return static_cast<int64_t>(budget / entry_size("a")) + 1;
}

}  // namespace

absl::StatusOr<DirCacheFS::KnownRows> DirCacheFS::ListKnown(
    InodeId dir, int64_t cursor, int64_t end, ListingOf of, size_t room,
    absl::FunctionRef<size_t(std::string_view)> entry_size,
    absl::optional_ref<const DirectoryReading> reading) {
  KnownRows known = {.listed = {}, .room = room, .full = false};
  RETURN_IF_ERROR(ListEntries(
      ctx_, dir, cursor, of,
      [&](std::string_view name, InodeId child, int64_t next_cursor,
          const CachedAttr *absl_nullable attr,
          const ListedAs *absl_nullable listed) -> absl::StatusOr<bool> {
        if (next_cursor > end) return false;
        if (reading.has_value() && !reading->names.contains(name)) return true;
        // Stop once the reply is full: the kernel will call again from the
        // cursor this entry's offset encodes.
        size_t size = entry_size(name);
        known.full = size > known.room;
        if (known.full) return false;
        known.listed.push_back({.name = std::string(name),
                                .child = child,
                                .next_cursor = next_cursor,
                                .attr = attr != nullptr
                                            ? std::optional<CachedAttr>(*attr)
                                            : std::nullopt,
                                .alone = {}});
        if (listed != nullptr) {
          known.listed.back().alone = {.name = std::string(name),
                                       .ino = listed->ino,
                                       .type = listed->type};
        }
        known.room -= size;
        return true;
      },
      RowsToRead(room, entry_size)));
  return known;
}

absl::Status DirCacheFS::ResolveForListing(
    Request &request, InodeId dir, const std::vector<UnknownRow> &unknown,
    size_t room, absl::FunctionRef<size_t(std::string_view)> entry_size,
    bool has_entry, Resolved &resolved) {
  size_t count = NamesToProbe(unknown.size(), room, [&](size_t i) {
    return entry_size(unknown[i].name);
  });
  std::vector<std::string> names;
  names.reserve(count);
  for (size_t i = 0; i < count; ++i) names.push_back(unknown[i].name);
  resolved.probed += names.size();
  // Never interrupted before the listing has an entry: an empty reply is its
  // end. (So unknown names that are gone are resolved up to one that is there.
  // They are of changes that were not recorded, so there are few.)
  absl::StatusOr<ResolvedNames> resolves =
      ResolveNames(ctx_, request, dir, names, has_entry);
  if (!resolves.ok()) {
    // The directory's own failure: the backing's listing gives no name either.
    // One that is gone has no row any more: ENOENT, as getdents64 says of it
    // (fs/readdir.c:iterate_dir, Linux v7.3).
    // Pinned: HeldDescriptorFactsTest.AHeldDirectoryThatWasRemovedIsENOENT
    RETURN_IF_ERROR(GetAttr(ctx_, dir).status());
    return std::move(resolves).status();
  }
  ResolvedNames &found = *resolves;
  // One that is there needs its row, whose number is its offset. One that is
  // gone needs none (the cache's disk may be full), unless a change of the
  // directory since may have made it.
  if (found.changed) {
    // TODO(coroutines): wait for what kept them from being recorded instead.
    resolved.stopped = ProducedErrnoToStatus(
        EAGAIN, absl::StrCat("Directory ", dir, " changed while ",
                             EscapeBytes(names.front()),
                             " was resolved for a listing of it"));
    return absl::OkStatus();
  }
  for (size_t i = 0; i < found.results.size(); ++i) {
    if (found.results[i].kind != LookupResult::Kind::kNegative) continue;
    resolved.gone.insert(absl::c_upper_bound(resolved.gone, unknown[i].name),
                         unknown[i].name);
  }
  resolved.stopped = std::move(found.stopped);
  return absl::OkStatus();
}

absl::StatusOr<std::vector<UnknownRow>> DirCacheFS::UnknownFrom(
    InodeId dir, int64_t cursor, int64_t limit, const Resolved &resolved) {
  ASSIGN_OR_RETURN(
      std::vector<UnknownRow> unknown,
      ListUnknownRows(ctx_, dir, cursor, limit + std::ssize(resolved.gone),
                      resolved.of));
  std::erase_if(unknown, [&](const UnknownRow &row) {
    return absl::c_binary_search(resolved.gone, row.name);
  });
  return unknown;
}

absl::StatusOr<ListingState> DirCacheFS::StateFrom(InodeId dir, int64_t cursor,
                                                   const Resolved &resolved) {
  ASSIGN_OR_RETURN(ListingState state,
                   GetListingState(ctx_, dir, cursor, resolved.of));
  if (!state.first_unknown.has_value() || resolved.gone.empty()) return state;
  ASSIGN_OR_RETURN(
      std::vector<UnknownRow> unknown,
      UnknownFrom(dir, *state.first_unknown - 1, /*limit=*/1, resolved));
  state.first_unknown = std::nullopt;
  if (!unknown.empty()) state.first_unknown = unknown.front().cursor;
  return state;
}

absl::StatusOr<ListingState> DirCacheFS::StateAfterResolving(
    Request &request, InodeId dir, int64_t cursor, Resolved &resolved) {
  ASSIGN_OR_RETURN(ListingState state, StateFrom(dir, cursor, resolved));
  if (state.complete) return state;
  if (resolved.waiting_since.has_value()) {
    ASSIGN_OR_RETURN(int64_t epoch, DirEpoch(ctx_, dir));
    if (epoch == *resolved.waiting_since) return state;
  }
  // `dir` was found changed, or gone: not every name has a row now, and any
  // that has may be unknown again.
  resolved.gone.clear();
  // Whatever stopped the listing is asked again, of what `dir` holds now.
  resolved.stopped = ReadOn(request, dir, resolved);
  if (IsReadFailure(resolved.stopped)) return resolved.stopped;
  return StateFrom(dir, cursor, resolved);
}

absl::StatusOr<ListingState> DirCacheFS::FirstListingState(Request &request,
                                                           InodeId dir,
                                                           int64_t cursor,
                                                           Resolved &resolved) {
  ASSIGN_OR_RETURN(ListingState state,
                   GetListingState(ctx_, dir, cursor, resolved.of));
  if (state.complete) return state;
  ASSIGN_OR_RETURN(resolved.waiting_since, ReadingWaits(ctx_, dir));
  if (resolved.waiting_since.has_value()) return state;
  return StateAfterReading(request, dir, cursor, resolved);
}

absl::StatusOr<ListingState> DirCacheFS::StateAfterReading(Request &request,
                                                           InodeId dir,
                                                           int64_t cursor,
                                                           Resolved &resolved) {
  RETURN_IF_ERROR(ReadOn(request, dir, resolved));
  return StateFrom(dir, cursor, resolved);
}

absl::Status DirCacheFS::ReadOn(Request &request, InodeId dir,
                                Resolved &resolved) {
  ASSIGN_OR_RETURN(bool every_name, ListUntilComplete(ctx_, request, dir));
  resolved.has_read = true;
  resolved.waiting_since = std::nullopt;
  if (!every_name) {
    ASSIGN_OR_RETURN(resolved.waiting_since, DirEpoch(ctx_, dir));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<UnknownRow>> DirCacheFS::UnknownToList(
    InodeId dir, const ListingState &state, const KnownRows &known,
    const Resolved &resolved,
    absl::FunctionRef<size_t(std::string_view)> entry_size) {
  if (!state.first_unknown.has_value() || known.full) {
    return std::vector<UnknownRow>();
  }
  // (A round probes no more, whatever room the reply has: NamesToProbe.)
  return UnknownFrom(dir, *state.first_unknown - 1,
                     std::min<int64_t>(RowsToRead(known.room, entry_size),
                                       kProbesOfOneRequest),
                     resolved);
}

absl::StatusOr<std::vector<DirCacheFS::Listed>> DirCacheFS::ListCached(
    Request &request, InodeId dir, int64_t cursor, ListingOf of, size_t budget,
    absl::FunctionRef<size_t(std::string_view)> entry_size) {
  // A readdir reply is built from the cached dentries (its offsets are
  // their rowids), so it needs the names recorded, not just read. The first
  // request for an incomplete directory reads a part of its names, and checks
  // again; one after it does only where the parts before have no name left to
  // give. Only another
  // request can keep that population from being recorded (a guard event of
  // `dir`, or its epoch moving, between the population's snapshot and its
  // commit: see CanFill). Today nothing else runs; under coroutines
  // the kernel's lock on `dir`, held across a READDIR, keeps out every
  // mutation of its names (formal/README.md, KernelDirLock), not every
  // guard event of `dir`. A listing that could not be recorded is
  // reported (EAGAIN), not populated again.
  // TODO(coroutines): wait for what kept it from being recorded instead.
  RETURN_IF_ERROR(AskAgainForNamesOfClient(ctx_, dir));
  Resolved resolved = {.of = of};
  ASSIGN_OR_RETURN(ListingState state,
                   FirstListingState(request, dir, cursor, resolved));

  // Now every name there has a row, or every one that the reading has come to,
  // but some may be unknown, as a listed one is to a listing of kObjects
  // (docs/design.md, "Readdir"). A round takes the known names before the first
  // unknown one that it has not found gone; if the reply has room for that too,
  // the round resolves it and those after it for the next. (It looks from
  // `cursor` each time: formal/listing_two.tla, "asked_is_known".) Each round
  // resolves a name or is the last. So is the one after kProbesOfOneRequest
  // probes, if the reply has a name: a short one, which the next request
  // continues. Invariants (formal/listing.tla): no name is given from behind an
  // unknown one, and the reply is empty only if every name after `cursor` is
  // known or was just found gone. No syscall comes between a round's look for
  // unknown names and its walk, nor from the last one to the return, so no name
  // can become unknown in between (formal/README.md, readdirplus_unlocked).
  while (true) {
    int64_t end =
        state.first_unknown.value_or(std::numeric_limits<int64_t>::max());
    ASSIGN_OR_RETURN(KnownRows known,
                     ListKnown(dir, cursor, end, of, budget, entry_size,
                               /*reading=*/std::nullopt));
    ASSIGN_OR_RETURN(std::vector<UnknownRow> unknown,
                     UnknownToList(dir, state, known, resolved, entry_size));
    ListingStep step = NextStep(
        {.of_names = of == ListingOf::kNames,
         .complete = state.complete,
         .has_read = resolved.has_read,
         .probed = resolved.probed,
         .stopped = !resolved.stopped.ok(),
         .has_name = !known.listed.empty(),
         .is_full = known.full,
         .unknown_next = !unknown.empty(),
         .unknown_fits = !unknown.empty() &&
                         entry_size(unknown.front().name) <= known.room});
    if (step == ListingStep::kReadOn) {
      ASSIGN_OR_RETURN(state,
                       StateAfterReading(request, dir, cursor, resolved));
      continue;
    }
    if (step == ListingStep::kReply) {
      // Model: ReaddirStep (or the readdir's Arrive) serving.
      ctx_.events->ListChecked(ctx_, dir, true);
      request.times_of_answer = state.times;
      return std::move(known.listed);
    }
    if (step == ListingStep::kFail) {
      ctx_.events->ListChecked(ctx_, dir, false);
      return resolved.stopped;
    }
    RETURN_IF_ERROR(ResolveForListing(request, dir, unknown, known.room,
                                      entry_size, !known.listed.empty(),
                                      resolved));
    if (IsReadFailure(resolved.stopped)) return resolved.stopped;
    ASSIGN_OR_RETURN(state,
                     StateAfterResolving(request, dir, cursor, resolved));
  }
}

absl::StatusOr<std::vector<DirCacheFS::Listed>> DirCacheFS::ListAlone(
    InodeId dir, int64_t cursor, size_t budget,
    absl::FunctionRef<size_t(std::string_view)> entry_size,
    const DirectoryReading &reading,
    absl::FunctionRef<bool(std::string_view)> leave_out) {
  std::vector<Listed> listed;
  size_t room = budget;
  while (true) {
    // The known names before the next unknown one, and that.
    ASSIGN_OR_RETURN(std::vector<UnknownRow> unknown,
                     ListUnknownRows(ctx_, dir, cursor, /*limit=*/1));
    int64_t end = unknown.empty() ? std::numeric_limits<int64_t>::max()
                                  : unknown.front().cursor;
    ASSIGN_OR_RETURN(KnownRows known,
                     ListKnown(dir, cursor, end, ListingOf::kObjects, room,
                               entry_size, reading));
    absl::c_move(known.listed, std::back_inserter(listed));
    room = known.room;
    if (known.full || unknown.empty()) return listed;
    cursor = end;
    auto alone = reading.names.find(unknown.front().name);
    if (alone == reading.names.end()) continue;
    if (leave_out(alone->first)) continue;
    size_t size = entry_size(alone->first);
    if (size > room) return listed;
    room -= size;
    listed.push_back(
        {.name = alone->first, .next_cursor = end, .alone = alone->second});
  }
}

absl::StatusOr<std::vector<DirCacheFS::Listed>> DirCacheFS::ListFrom(
    Request &request, InodeId dir, off_t off, ListingOf of, size_t budget,
    absl::FunctionRef<size_t(std::string_view)> entry_size,
    OpenDirectory &open) {
  int64_t cursor = CursorFromOffset(off);
  if (!open.read_failed) {
    return ListCached(request, dir, cursor, of, budget, entry_size);
  }
  if (off == 0 || !open.reading.has_value()) {
    ASSIGN_OR_RETURN(open.reading, ReadNamesAlone(ctx_, request, dir, cursor));
  }
  // Whose file cannot be read to tell whether the name is dcfs's own.
  auto may_be_hidden = [this](std::string_view name) {
    return ctx_.hidden_files.has_value() && MayBeHiddenName(name);
  };
  return ListAlone(dir, cursor, budget, entry_size, *open.reading,
                   may_be_hidden);
}

absl::StatusOr<std::optional<InodeId>> DirCacheFS::ParentToList(
    Request &request, InodeId dir, const OpenDirectory &open,
    std::optional<InterruptionPoint> interruption_point) {
  if (open.read_failed) return CachedParentOf(ctx_, dir);
  return ParentOf(ctx_, request, dir, interruption_point);
}

namespace {

// Whether a listing gives "." and "..": not if the backing's own failed before
// them.
bool GivesDots(absl::optional_ref<const DirectoryReading> reading) {
  return !reading.has_value() || reading->end.ok() ||
         reading->dot_dot.has_value();
}

// The ".." of a directory whose parent the cache does not know, as `reading`
// has it.
struct stat UnknownParent(absl::optional_ref<const DirectoryReading> reading) {
  struct stat st = {};
  if (reading.has_value()) st.st_ino = reading->dot_dot.value_or(0);
  st.st_mode = S_IFDIR;
  return st;
}

// The name alone, as readdir(2) has it: the kernel looks it up if it is used,
// as it does a stub's (AppendDirEntriesPlus).
EntryReply NameAlone(const BackingDirent &dirent) {
  EntryReply entry{};
  entry.attr.st_ino = dirent.ino;
  entry.attr.st_mode = dirent.type;
  return entry;
}

}  // namespace

absl::Status DirCacheFS::AppendDirEntries(Request &request, InodeId dir,
                                          off_t off,
                                          const std::vector<Listed> &listed,
                                          const OpenDirectory &open,
                                          std::vector<FuseDirEntry> &entries) {
  bool dots = GivesDots(open.reading);
  if (dots && off < 1) {
    ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(dir));
    entries.push_back({.name = ".", .stbuf = DotStat(attr), .off = 1});
  }
  if (dots && off < 2) {
    // The root is its own parent (ParentOf), as a mount's root is: what is
    // above --source is not part of the tree dcfs serves.
    ASSIGN_OR_RETURN(
        std::optional<InodeId> parent,
        ParentToList(request, dir, open,
                     OnceListingHasEntries(entries, kListingParent)));
    struct stat up = UnknownParent(open.reading);
    if (parent.has_value()) {
      ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(*parent));
      up = DotStat(attr);
    }
    entries.push_back({.name = "..", .stbuf = up, .off = 2});
  }
  for (const Listed &e : listed) {
    if (e.alone.has_value()) {
      entries.push_back({.name = e.name,
                         .stbuf = NameAlone(*e.alone).attr,
                         .off = e.next_cursor + 2});
      continue;
    }
    // A stub's backing_ino is its nodeid (SubvolumeRow). Rows with valid
    // attributes came with the listing; the rest are read as before.
    std::optional<CachedAttr> attr = e.attr;
    if (!attr.has_value()) {
      ASSIGN_OR_RETURN(attr, RequireAttr(e.child));
    }
    struct stat st = {};
    st.st_ino = attr->backing_ino;
    st.st_mode = attr->st.st_mode;
    entries.push_back({.name = e.name, .stbuf = st, .off = e.next_cursor + 2});
  }
  return absl::OkStatus();
}

absl::StatusOr<EntryReply> DirCacheFS::EntryToList(
    Request &request, InodeId id, OpenDirectory &open,
    std::optional<InterruptionPoint> interruption_point) {
  CachedAttr row = {};
  if (open.read_failed) {
    ASSIGN_OR_RETURN(row, RequireAttr(id));
  }
  if (!open.read_failed || row.valid) {
    absl::StatusOr<EntryReply> entry =
        EntryFor(request, id, interruption_point);
    if (entry.ok() || CarriedErrno(entry.status()) == EINTR) return entry;
    ASSIGN_OR_RETURN(row, RequireAttr(id));
    LogUnread(id, entry.status());
    open.read_failed |= IsReadFailure(entry.status());
  }
  EntryReply name_alone{};
  name_alone.attr.st_ino = row.backing_ino;
  name_alone.attr.st_mode = row.st.st_mode;
  return name_alone;
}

absl::Status DirCacheFS::AppendDotsPlus(
    Request &request, InodeId dir, off_t off, OpenDirectory &open,
    std::vector<FuseDirEntryPlus> &entries) {
  if (!GivesDots(open.reading)) return absl::OkStatus();
  if (off < 1) {
    ASSIGN_OR_RETURN(EntryReply entry,
                     EntryToList(request, dir, open,
                                 OnceListingHasEntries(entries, kRefresh)));
    entries.push_back({.name = ".", .entry = entry, .off = 1});
  }
  if (off < 2) {
    ASSIGN_OR_RETURN(
        std::optional<InodeId> parent,
        ParentToList(request, dir, open,
                     OnceListingHasEntries(entries, kListingParent)));
    EntryReply entry{};
    entry.attr = UnknownParent(open.reading);
    if (parent.has_value()) {
      ASSIGN_OR_RETURN(entry,
                       EntryToList(request, *parent, open,
                                   OnceListingHasEntries(entries, kRefresh)));
    }
    entries.push_back({.name = "..", .entry = entry, .off = 2});
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::AppendDirEntriesPlus(
    Request &request, InodeId dir, off_t off, const std::vector<Listed> &listed,
    OpenDirectory &open, std::vector<FuseDirEntryPlus> &entries) {
  RETURN_IF_ERROR(AppendDotsPlus(request, dir, off, open, entries));
  // EntryToList may refresh an entry's attributes (syscalls; a fill, guarded on
  // its own). Only entries that fit the reply were listed, so nothing is
  // refreshed for an entry the reply then drops.
  bool searched_rightly = KernelSearchesRightly(request, dir);
  for (const Listed &e : listed) {
    if (e.alone.has_value()) {
      entries.push_back({.name = e.name,
                         .entry = NameAlone(*e.alone),
                         .off = e.next_cursor + 2});
      continue;
    }
    std::optional<InterruptionPoint> point =
        OnceListingHasEntries(entries, kRefresh);
    // Before its entry: a mountpoint's is its empty directory.
    if (dir == kRootInode) RETURN_IF_ERROR(NoteInRoot(ctx_, e.name, e.child));
    absl::StatusOr<EntryReply> entry =
        [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
            kMayWaitForDisk) -> absl::StatusOr<EntryReply> {
      // By its name alone: its attributes are read from the backing when the
      // kernel asks for them, which it does of the mount over it instead.
      if (ctx_.mountpoints.Covers(e.child)) {
        EntryReply name{};
        ASSIGN_OR_RETURN(name.attr.st_ino, MountpointIno(e.child));
        name.attr.st_mode = S_IFDIR;
        return name;
      }
      if (e.attr.has_value()) {
        return EntryForAttr(request, e.child, *e.attr, point);
      }
      return EntryToList(request, e.child, open, point);
    }();
    // Its object was found gone: the reply ends before the name, unknown now.
    if (!entry.ok() && CarriedErrno(RequireAttr(e.child).status()) == ESTALE) {
      return absl::OkStatus();
    }
    RETURN_IF_ERROR(entry.status());
    entry->entry_timeout = std::min(
        NameTimeoutIn(dir, *entry, searched_rightly), EntryTimeoutFor(e.name));
    entries.push_back(
        {.name = e.name, .entry = *entry, .off = e.next_cursor + 2});
  }
  return absl::OkStatus();
}

namespace {

bool IsDotOrDotDot(std::string_view name) {
  return name == "." || name == "..";
}

// Whether `name` in `dir` is a hidden name of dcfs's own, or is of a file that
// cannot be read to tell.
bool IsNotShown(Context &ctx, Request &request, InodeId dir,
                std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (!MayBeHiddenName(name)) return false;
  absl::StatusOr<LookupResult> found =
      LookupOrPopulate(ctx, request, dir, name);
  return !found.ok() || found->kind == LookupResult::Kind::kNegative;
}

}  // namespace

absl::StatusOr<std::vector<BackingDirent>> DirCacheFS::NamesBelow(
    Request &request, InodeId dir, off_t off, size_t size) {
  for (;;) {
    ASSIGN_OR_RETURN(std::vector<BackingDirent> listed,
                     ReadDirectoryFrom(ctx_, request, dir, off, size));
    if (!ctx_.hidden_files.has_value() || listed.empty()) return listed;
    off = listed.back().next;
    std::vector<BackingDirent> shown;
    for (BackingDirent &dirent : listed) {
      if (IsNotShown(ctx_, request, dir, dirent.name)) continue;
      shown.push_back(std::move(dirent));
    }
    // A reply with no name is the listing's end.
    if (!shown.empty()) return shown;
  }
}

namespace {

// ReadNamesAlone, without the names that no listing shows.
absl::StatusOr<DirectoryReading> ReadShownNames(Context &ctx, Request &request,
                                                InodeId dir, int64_t cursor)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(DirectoryReading reading,
                   ReadNamesAlone(ctx, request, dir, cursor));
  for (const std::string &name : SortedKeys(reading.names)) {
    if (IsNotShown(ctx, request, dir, name)) reading.names.erase(name);
  }
  return reading;
}

}  // namespace

absl::StatusOr<std::vector<BackingDirent>> DirCacheFS::NamesOfLate(
    Request &request, InodeId dir, uint64_t fh, off_t off, size_t size) {
  OpenDirectory *found = open_files_.DirectoryOf(fh);
  OpenDirectory unopened = {.ino = dir};
  OpenDirectory &open = found != nullptr ? *found : unopened;
  int64_t cursor = CursorFromOffset(off);
  // The names of a failed listing (ListFrom) may have hidden ones among them.
  if (off == 0 || open.read_failed || !open.reading.has_value()) {
    ASSIGN_OR_RETURN(open.reading, ReadShownNames(ctx_, request, dir, cursor));
    open.read_failed = false;
  }
  const DirectoryReading &reading = *open.reading;
  std::vector<BackingDirent> names;
  if (off < 1 && GivesDots(reading)) {
    ASSIGN_OR_RETURN(ino_t dot, MountpointIno(dir));
    names.push_back({.name = ".", .ino = dot, .type = S_IFDIR, .next = 1});
  }
  if (off < 2 && reading.dot_dot.has_value()) {
    ino_t up = *reading.dot_dot;
    // The root is its own parent, as in any listing (AppendDirEntries).
    if (dir == kRootInode) {
      ASSIGN_OR_RETURN(up, MountpointIno(dir));
    }
    names.push_back({.name = "..", .ino = up, .type = S_IFDIR, .next = 2});
  }
  ASSIGN_OR_RETURN(std::vector<Listed> listed,
                   ListAlone(dir, cursor, size, DirEntrySize, reading,
                             [](std::string_view) { return false; }));
  for (const Listed &row : listed) {
    names.push_back(reading.names.at(row.name));
    names.back().next = row.next_cursor + 2;
  }
  if (names.empty()) RETURN_IF_ERROR(reading.end);
  return names;
}

absl::StatusOr<std::vector<BackingDirent>> DirCacheFS::NamesUnrecorded(
    Request &request, InodeId dir, uint64_t fh, off_t off, size_t size) {
  if (ctx_.mountpoints.Below(dir)) return NamesBelow(request, dir, off, size);
  return NamesOfLate(request, dir, fh, off, size);
}

absl::Status DirCacheFS::ReaddirBelow(Request &request, FuseRequest &req,
                                      InodeId dir, uint64_t fh, size_t size,
                                      off_t off) {
  ASSIGN_OR_RETURN(std::vector<BackingDirent> listed,
                   NamesUnrecorded(request, dir, fh, off, size));
  std::vector<FuseDirEntry> entries;
  size_t used = 0;
  for (const BackingDirent &dirent : listed) {
    used += DirEntrySize(dirent.name);
    if (used > size) break;
    struct stat listed_as{};
    listed_as.st_ino = dirent.ino;
    // A subvolume's stub shows a number of its own, by which the kernel finds
    // the name of one it opens by handle.
    if (S_ISDIR(dirent.type) &&
        ctx_.filesystem.empty_subvolume_dir_ino.has_value() &&
        !IsDotOrDotDot(dirent.name)) {
      listed_as.st_ino = ListedBelow(request, dir, dirent).attr.st_ino;
    }
    listed_as.st_mode = dirent.type;
    entries.push_back(
        {.name = dirent.name, .stbuf = listed_as, .off = dirent.next});
  }
  return req.ReplyDirs(entries, size);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryBelow(Request &request, InodeId dir,
                                                  std::string_view name) {
  ASSIGN_OR_RETURN(LookupResult found,
                   LookupOrPopulate(ctx_, request, dir, name));
  if (found.kind == LookupResult::Kind::kNegative) return EntryReply{};
  ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, found.id));
  entry.entry_timeout = NameTimeoutIn(request, dir, entry);
  return entry;
}

EntryReply DirCacheFS::ListedBelow(Request &request, InodeId dir,
                                   const BackingDirent &dirent) {
  if (IsDotOrDotDot(dirent.name)) return NameAlone(dirent);
  // (Of one that cannot be read, the kernel's own look-up answers why.)
  absl::StatusOr<EntryReply> found = EntryBelow(request, dir, dirent.name);
  return found.ok() && found->nodeid != 0 ? *found : NameAlone(dirent);
}

absl::Status DirCacheFS::ReaddirplusBelow(Request &request, FuseRequest &req,
                                          InodeId dir, uint64_t fh, size_t size,
                                          off_t off) {
  std::vector<FuseDirEntryPlus> entries;
  absl::Cleanup settle = [&] {
    for (const FuseDirEntryPlus &e : entries) {
      SettlePlaceholder(static_cast<InodeId>(e.entry.nodeid));
    }
  };
  ASSIGN_OR_RETURN(std::vector<BackingDirent> listed,
                   NamesUnrecorded(request, dir, fh, off, size));
  size_t used = 0;
  for (const BackingDirent &dirent : listed) {
    used += DirEntryPlusSize(dirent.name);
    if (used > size) break;
    if (!entries.empty() &&
        !CheckInterrupted(ctx_, request, kListingBelow).ok()) {
      break;
    }
    entries.push_back({.name = dirent.name,
                       .entry = ListedBelow(request, dir, dirent),
                       .off = dirent.next});
  }
  return ReplyListed(request, req, entries, size);
}

absl::StatusOr<std::optional<std::pair<InodeId, ino_t>>> DirCacheFS::HeldChild(
    Request &request, InodeId mountpoint, const BackingDirent &dirent) {
  // By the inode number; a subvolume's, its tree id, may be a directory's too.
  ASSIGN_OR_RETURN(std::vector<InodeId> rows,
                   RowsOfBackingNumber(ctx_, dirent.ino));
  rows.push_back(static_cast<InodeId>(kSubvolumeNodeidBase + dirent.ino));
  if (absl::c_none_of(
          rows, [&](InodeId id) { return lookups_.Counted(id).has_value(); })) {
    return std::nullopt;
  }
  ASSIGN_OR_RETURN(EntryReply entry,
                   EntryBelow(request, mountpoint, dirent.name));
  auto child = static_cast<InodeId>(entry.nodeid);
  if (!KernelHolds(entry)) return std::nullopt;
  return std::pair(child, entry.attr.st_ino);
}

std::optional<FuseDirEntryPlus> DirCacheFS::EntryOfWalk(
    Request &request, InodeId mountpoint, const BackingDirent &dirent) {
  FuseDirEntryPlus listed = {
      .name = dirent.name, .entry = NameAlone(dirent), .off = dirent.next};
  if (IsDotOrDotDot(dirent.name)) return listed;
  absl::StatusOr<std::optional<std::pair<InodeId, ino_t>>> child =
      HeldChild(request, mountpoint, dirent);
  if (!child.ok()) {
    LOG_EVERY_N_SEC(WARNING, 60)
        << "a file handle from below a name of mountpoints= may get "
           "ESTALE this time: "
        << EscapeBytes(dirent.name) << ": " << child.status();
    return std::nullopt;
  }
  if (!child->has_value()) return std::nullopt;
  const auto &[id, ino] = **child;
  listed.entry.attr.st_ino = ino;
  walks_.Listed(static_cast<Ino>(mountpoint), dirent.name,
                static_cast<Ino>(id));
  return listed;
}

absl::Status DirCacheFS::ReaddirOfWalk(Request &request, FuseRequest &req,
                                       InodeId mountpoint, size_t size,
                                       off_t off, bool plus) {
  std::vector<FuseDirEntryPlus> entries;
  size_t used = 0;
  // An empty reply is the end of the listing, so the names that none of the
  // kernel's children has are read past here. (One entry fits any reply: the
  // kernel offers a page or more.)
  while (entries.empty()) {
    ASSIGN_OR_RETURN(std::vector<BackingDirent> listed,
                     ReadDirectoryFrom(ctx_, request, mountpoint, off, size));
    if (listed.empty()) break;
    for (const BackingDirent &dirent : listed) {
      off = dirent.next;
      std::optional<FuseDirEntryPlus> entry =
          EntryOfWalk(request, mountpoint, dirent);
      if (!entry.has_value()) continue;
      used += DirEntryPlusSize(entry->name);
      if (used > size) break;
      entries.push_back(*std::move(entry));
    }
  }
  if (plus) return req.ReplyDirsPlus(entries, size);
  std::vector<FuseDirEntry> plain;
  plain.reserve(entries.size());
  for (const FuseDirEntryPlus &e : entries) {
    plain.push_back({.name = e.name, .stbuf = e.entry.attr, .off = e.off});
  }
  return req.ReplyDirs(plain, size);
}

absl::Status DirCacheFS::Readdir(Request &request, FuseRequest &req,
                                 InodeId dir, uint64_t fh, size_t size,
                                 off_t off) {
  if (walks_.IsOpen(fh)) {
    return ReaddirOfWalk(request, req, dir, size, off, /*plus=*/false);
  }
  if (ctx_.mountpoints.Covers(dir)) {
    // Its "." and "..", as an empty directory lists, with the inode
    // numbers a stat of each shows (MountpointEntry; SOURCE's root's, as
    // any listing's DotStat).
    std::vector<FuseDirEntry> entries;
    if (off < 1) {
      struct stat dot = {};
      ASSIGN_OR_RETURN(dot.st_ino, MountpointIno(dir));
      dot.st_mode = S_IFDIR;
      entries.push_back({.name = ".", .stbuf = dot, .off = 1});
    }
    if (off < 2) {
      ASSIGN_OR_RETURN(CachedAttr root, RequireAttr(kRootInode));
      entries.push_back({.name = "..", .stbuf = DotStat(root), .off = 2});
    }
    return req.ReplyDirs(entries, size);
  }
  if (IsStub(dir)) return RefuseStub(req, dir, "readdir");
  if (IsNeverRecorded(ctx_, dir)) {
    return ReaddirBelow(request, req, dir, fh, size, off);
  }
  std::vector<FuseDirEntry> entries;
  RETURN_IF_ERROR(ListForOpen(
      dir, fh,
      DiskRef<absl::Status(OpenDirectory &)>(
          [&](OpenDirectory &open)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                entries.clear();
                return ListNames(request, dir, size, off, open, entries);
              })));
  // The access time is stamped in the cache, wherever the listing came from: at
  // each reply, the last and empty one too, as each getdents64 does natively
  // (MountRuleTest.EachPartOfAListingStampsAsNatively compares the two).
  StampListing(request, dir, fh);
  return req.ReplyDirs(entries, size);
}

absl::Status DirCacheFS::ListForOpen(
    InodeId dir, uint64_t fh, DiskRef<absl::Status(OpenDirectory &)> list) {
  OpenDirectory *found = open_files_.DirectoryOf(fh);
  OpenDirectory unopened = {.ino = dir};
  OpenDirectory &open = found != nullptr ? *found : unopened;
  absl::Status listed = list(open);
  if (open.read_failed || !IsReadFailure(listed)) return listed;
  // The directory is gone: so says the failure.
  if (!GetAttr(ctx_, dir).ok()) return listed;
  LogUnread(dir, listed);
  open.read_failed = true;
  return list(open);
}

absl::Status DirCacheFS::ListNames(Request &request, InodeId dir, size_t size,
                                   off_t off, OpenDirectory &open,
                                   std::vector<FuseDirEntry> &entries) {
  size_t used = 0;
  if (off < 1) used += DirEntrySize(".");
  if (off < 2) used += DirEntrySize("..");
  // First, before any syscall: see ListCached.
  ASSIGN_OR_RETURN(std::vector<Listed> listed,
                   ListFrom(request, dir, off, ListingOf::kNames,
                            size > used ? size - used : 0, DirEntrySize, open));
  // Between the failure and the reply: an interrupt after some entries
  // were built replies those.
  absl::Status built =
      AppendDirEntries(request, dir, off, listed, open, entries);
  RETURN_IF_ERROR(ShortListingOnInterrupt(built, entries.size()));
  if (entries.empty() && open.reading.has_value()) return open.reading->end;
  return absl::OkStatus();
}

absl::Status DirCacheFS::ListPlus(Request &request, InodeId dir, size_t size,
                                  off_t off, OpenDirectory &open,
                                  std::vector<FuseDirEntryPlus> &entries) {
  size_t used = 0;
  if (off < 1) used += DirEntryPlusSize(".");
  if (off < 2) used += DirEntryPlusSize("..");
  // An empty reply would be the end of the listing, so one whose first name was
  // found gone is made again, with what the name leads to now. This tries no
  // failed call again: each turn has taken a row that a name of `dir` led to,
  // and a row written in its place was just read from the backing, so it does
  // not go again without a change from outside.
  std::vector<Listed> listed;
  do {
    // First, before any syscall: see ListCached.
    ASSIGN_OR_RETURN(listed, ListFrom(request, dir, off, ListingOf::kObjects,
                                      size > used ? size - used : 0,
                                      DirEntryPlusSize, open));
    // Between the failure and the reply: an interrupt after some entries
    // were built replies those.
    RETURN_IF_ERROR(ShortListingOnInterrupt(
        AppendDirEntriesPlus(request, dir, off, listed, open, entries),
        entries.size()));
  } while (entries.empty() && !listed.empty());
  if (entries.empty() && open.reading.has_value()) return open.reading->end;
  return absl::OkStatus();
}

absl::Status DirCacheFS::Readdirplus(Request &request, FuseRequest &req,
                                     InodeId dir, uint64_t fh, size_t size,
                                     off_t off) {
  if (walks_.IsOpen(fh)) {
    return ReaddirOfWalk(request, req, dir, size, off, /*plus=*/true);
  }
  if (ctx_.mountpoints.Covers(dir)) {
    // Its "." and "..", as an empty directory lists; the kernel links
    // neither (fs/fuse/readdir.c:fuse_direntplus_link, Linux v6.18), so no
    // lookup is counted.
    // Pinned: FuseRequestFactsTest.ReaddirplusCountsNoLookupForDotOrDotDot
    std::vector<FuseDirEntryPlus> entries;
    if (off < 1) {
      EntryReply entry{};
      ASSIGN_OR_RETURN(entry.attr.st_ino, MountpointIno(dir));
      entry.attr.st_mode = S_IFDIR;
      entries.push_back({.name = ".", .entry = entry, .off = 1});
    }
    if (off < 2) {
      ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, kRootInode));
      entries.push_back({.name = "..", .entry = entry, .off = 2});
    }
    return req.ReplyDirsPlus(entries, size);
  }
  if (IsStub(dir)) return RefuseStub(req, dir, "readdirplus");
  if (IsNeverRecorded(ctx_, dir)) {
    return ReaddirplusBelow(request, req, dir, fh, size, off);
  }
  std::vector<FuseDirEntryPlus> entries;
  // The placeholders listed in a reply that did not reach the kernel go.
  auto drop = [&] {
    for (const FuseDirEntryPlus &e : entries) {
      SettlePlaceholder(static_cast<InodeId>(e.entry.nodeid));
    }
    entries.clear();
  };
  absl::Cleanup settle = drop;
  RETURN_IF_ERROR(ListForOpen(
      dir, fh,
      DiskRef<absl::Status(OpenDirectory &)>(
          [&](OpenDirectory &open)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                drop();
                return ListPlus(request, dir, size, off, open, entries);
              })));
  // As for Readdir: once a reply, however often ListPlus listed for it.
  StampListing(request, dir, fh);
  return ReplyListed(request, req, entries, size);
}

absl::Status DirCacheFS::ReplyListed(Request &request, FuseRequest &req,
                                     std::vector<FuseDirEntryPlus> &entries,
                                     size_t size) {
  RETURN_IF_ERROR(req.ReplyDirsPlus(entries, size));
  // The kernel counts a lookup for every entry in the reply with a nonzero
  // nodeid except "." and ".." (fuse_direntplus_link), whether or not it
  // fits the caller's buffer (it sends FORGET for those it cannot link).
  // Every entry collected above fits the reply (checked as it was listed),
  // so all of them were sent. A nodeid given its row back by the listing
  // answers from the row (as at ReplyEntry).
  SettleReinstated(request);
  for (const FuseDirEntryPlus &e : entries) {
    if (e.name != "." && e.name != ".." && e.entry.nodeid != 0) {
      CountLookup(static_cast<InodeId>(e.entry.nodeid));
      NoteLifetime(static_cast<InodeId>(e.entry.nodeid), LifetimeStep::kLookup);
    }
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::Releasedir(FuseRequest &req, InodeId id,
                                    const ReleasedirRequest &request) {
  // (A mountpoint's open has no entry.)
  open_files_.CloseDirectory(request.fh);
  walks_.Released(request.fh);
  // Few directories have one, and there may be many open ones to look at. (A
  // reading of the names stays: nfsd opens and closes the directory for each
  // request of a listing.)
  if (ctx_.dirty.write_errors.contains(id) &&
      !open_files_.IsDirectoryOpen(id)) {
    EndWriteErrors(ctx_, id);
  }
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Fsyncdir(Request &state, FuseRequest &req, InodeId id,
                                  const FsyncdirRequest &request) {
  if (IsStub(id)) return RefuseStub(req, id, "fsyncdir");
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // A removed directory (step 23.2): through its record's descriptor.
    BackingCall(state, "FsyncDirFd");
    RETURN_IF_ERROR(FsyncDirFd(*it->second.fd, request.datasync));
    RETURN_IF_ERROR(MakeCacheDurable(ctx_));
    return req.ReplyErrno(0);
  }
  // Missing row -> ESTALE; see RequireAttr(). There is no phase 1/3 here:
  // the syscall, then the cache's durable point, as in Fsync().
  RETURN_IF_ERROR(RequireAttr(id).status());
  absl::Status synced = FsyncDir(ctx_, state, id, request.datasync);
  // As in Fsync(): a new descriptor each time is told of a write that failed
  // only if nobody was.
  if (!synced.ok() && FsyncTellsOnce(ctx_, S_IFDIR)) {
    absl::Status marked = MarkSyncFailed(ctx_, id, StatusToErrno(synced));
    LOG_IF(WARNING, !marked.ok())
        << "marking directory " << id << ", whose fsync failed: " << marked;
  }
  if (OpenDirectory *open = open_files_.DirectoryOf(request.fh);
      open != nullptr) {
    int told = TellWriteError(ctx_, id, open->write_errors_seen);
    if (synced.ok() && told != 0) {
      synced = ErrnoToStatus(told, "an earlier write of the directory failed");
    }
  }
  RETURN_IF_ERROR(synced);
  RETURN_IF_ERROR(MakeCacheDurable(ctx_));
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Statfs(Request &request, FuseRequest &req,
                                InodeId id) {
  // A stale nodeid is ESTALE; every other, a removed object's and a stub's
  // too, is on the source filesystem.
  RETURN_IF_ERROR(RequireAttrOrRemoved(request, id).status());
  InlineIo io;
  co::Request<absl::StatusOr<struct statvfs>> run(
      io, StatFilesystem(ctx_, request));
  ASSIGN_OR_RETURN(struct statvfs st, AnswerAtOnce(io, run));
  return req.ReplyStatfs(st);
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

namespace {

// The reply to a getxattr(2) or listxattr(2) that offered `size` bytes, for
// an answer of `length` bytes: its length (size 0), ERANGE if it does not fit
// (a cached answer: the backing was not asked, so the room is checked here),
// or the bytes.
absl::Status ReplyXattr(FuseRequest &req, size_t size, size_t length,
                        std::string_view bytes) {
  if (size == 0) return req.ReplyXattrSize(length);
  if (size < length) return req.ReplyErrno(ERANGE);
  return req.ReplyBuf(bytes);
}

}  // namespace

// A cached value answers; one the cache does not know is read whole (sized
// once, read once), recorded, and answered from the cache's copy with the
// size the client offered (the length for size 0, ERANGE for room too small,
// as natively). If the value changed between that sizing and read (ERANGE),
// nothing is recorded and the client's own request goes to the backing once,
// with its size: a race is ERANGE to the client as the same two calls on the
// backing are (getxattr(2): "there is a possibility that the attribute value
// may change between the two calls"), and the program asks again. A removed
// object has no cache: its descriptor answers the request once.
namespace {

// Whether xattr `name` is one that reading it needs the right to read the
// object (fs/xattr.c:xattr_permission).
// Pinned: BackingCallsFactsTest.OnlyAUsersXattrNeedsTheRightToReadTheObject
bool IsUserXattr(std::string_view name) { return name.starts_with("user."); }

}  // namespace

absl::Status DirCacheFS::ReplyAcl(Request &request, FuseRequest &req,
                                  InodeId id, size_t size, mode_t mode) {
  ASSIGN_OR_RETURN(std::string acl, AclOf(request, id));
  if (ModeSaysAll(acl, mode)) return req.ReplyErrno(ENODATA);
  return ReplyXattr(req, size, acl.size(), acl);
}

absl::Status DirCacheFS::ReplyDerivedXattr(Request &request, FuseRequest &req,
                                           InodeId id, std::string_view name,
                                           size_t size) {
  // The cache says nothing of these (XattrsOf in backing.cc).
  auto it = removed_.Find(id);
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  HeldFd open = OpenFdOf(id);
  InlineIo io;
  co::Request<absl::StatusOr<XattrBytes>> run(
      io, ReadDerivedXattr(
              ctx_, request, caller, id, name, size,
              it != removed_.end()
                  ? absl::optional_ref<const FileDescriptor>(*it->second.fd)
                  : open));
  ASSIGN_OR_RETURN(XattrBytes made, AnswerAtOnce(io, run));
  return ReplyXattr(req, size, made.length, made.bytes);
}

co::Co<absl::StatusOr<std::optional<XattrBytes>>> DirCacheFS::ReadSourceXattr(
    Request &request, InodeId id, std::string_view name, size_t size) {
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // Read through the held descriptor (the kernel asks for the ACLs of a
    // removed directory, say, when checking an open of it).
    co_return co_await ReadXattrFdSized(ctx_, request, *it->second.fd, name,
                                        size);
  }
  // Unknown: resolve just this name (a sizing and a read), record it and
  // answer from what was read; a refresh that raced is the backing's own
  // answer to the client's request.
  co_return co_await ResolveXattrForClient(ctx_, request, id, name, size,
                                           OpenFdOf(id));
}

absl::StatusOr<std::optional<XattrBytes>> DirCacheFS::ReadKnownXattr(
    Request &request, InodeId id, std::string_view name, size_t size) {
  // What the cache has is answered without a coroutine (Readlink).
  if (!removed_.Contains(id)) {
    absl::StatusOr<std::optional<std::string>> value = GetXattr(ctx_, id, name);
    if (absl::IsNotFound(value.status())) return std::nullopt;
    RETURN_IF_ERROR(value.status());
    if (value->has_value()) {
      return XattrBytes{.length = (*value)->size(),
                        .bytes = **std::move(value)};
    }
  }
  InlineIo io;
  co::Request<absl::StatusOr<std::optional<XattrBytes>>> run(
      io, ReadSourceXattr(request, id, name, size));
  return AnswerAtOnce(io, run);
}

absl::Status DirCacheFS::Getxattr(Request &request, FuseRequest &req,
                                  InodeId id, std::string_view name,
                                  size_t size) {
  // Establishes the row exists (ESTALE via RequireAttr() if not) before
  // treating a NotFound from GetXattr() below as "no such xattr"
  // (ENODATA): that call's own NotFound doesn't distinguish a missing row
  // from a present row with no such xattr.
  ASSIGN_OR_RETURN(ReplyAttr row, RequireAttrOrRemoved(request, id));
  // A stub has no xattrs (the kernel asks for its ACLs when checking
  // permissions on it: none, so its mode decides).
  if (IsStub(id)) return req.ReplyErrno(ENODATA);
  bool derived = IsDerivedXattr(ctx_.filesystem, name);
  if (!derived) {
    // Before the cache, which keeps no row for what no object can have.
    std::optional<int> error = KnownErrnoWithoutXattrHandler(ctx_, name);
    if (!error.has_value()) {
      InlineIo io;
      co::Request<absl::StatusOr<int>> run(
          io, ErrnoWithoutXattrHandler(ctx_, name));
      ASSIGN_OR_RETURN(error, AnswerAtOnce(io, run));
    }
    if (*error != 0) return req.ReplyErrno(*error);
  }
  // The kernel keeps an ACL with the inode, whatever its attributes' timeout:
  // dropped before the reply, which it then does not keep.
  // Pinned: FuseAclTest.AnAclIsKeptUnlessInvalidatedWhileItIsRead
  if (absl::StartsWith(name, kAclXattrPrefix) && !IsKnownOutside(id)) {
    DropKernelAttrs(std::to_array({id}), "Getxattr");
  }
  if (ctx_.filesystem.nfs4_acls && name == kAclAccessXattr) {
    return ReplyAcl(request, req, id, size, row.attr.st.st_mode);
  }
  if (IsUserXattr(name)) {
    RETURN_IF_ERROR(AskToRead(request, req, id, row.attr));
  }
  if (derived) return ReplyDerivedXattr(request, req, id, name, size);
  ASSIGN_OR_RETURN(std::optional<XattrBytes> read,
                   ReadKnownXattr(request, id, name, size));
  if (!read.has_value()) return req.ReplyErrno(ENODATA);
  return ReplyXattr(req, size, read->length, read->bytes);
}

namespace {

// The prefix of the trusted.* xattr names (include/uapi/linux/xattr.h:
// XATTR_TRUSTED_PREFIX (Linux v7.3-rc7)).
// Pinned: FilesystemAnswersFactsTest.OnlyBtrfsListsTrustedNamesToAnyone
constexpr std::string_view kTrustedXattrPrefix = "trusted.";

bool IsTrustedXattr(std::string_view name) {
  return absl::StartsWith(name, kTrustedXattrPrefix);
}

// Whether a backing listxattr(2) made as `caller` lists the trusted.* names
// root does: for root, whose backing calls keep the daemon's capabilities
// (as_caller.h's AsCaller), and for a caller /proc shows holding
// CAP_SYS_ADMIN in dcfs's user namespace (Credentials::capabilities: none
// where /proc cannot vouch for them, or where the caller is in another
// user namespace, whose capabilities capable() does not count). Root's
// listing is whole even where it lacks CAP_SYS_ADMIN, a decided limit: an
// overlayfs copy-up lists a lower file's xattrs with its mounter's
// credentials inside the calling task, whose /proc shows the caller's
// (docs/design.md, "Caller credentials", rule 3).
bool ListsTrustedXattrs(const Credentials &caller) {
  return caller.uid == 0 || caller.capabilities.Has(CAP_SYS_ADMIN);
}

// The names of `id`'s xattrs, read as root and recorded with their values as
// RefreshXattrs does (or not: AnswerUnrecorded), or nullopt where the names or
// a value could not be read, as when a writer raced it, and nothing is
// recorded.
absl::StatusOr<std::optional<std::vector<std::string>>> RefreshedXattrNames(
    Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  CacheFill snapshot = BeginFill(ctx);
  InlineIo io;
  co::Request<absl::StatusOr<std::vector<std::pair<std::string, std::string>>>>
      run(io, ReadXattrs(ctx, request, id));
  absl::StatusOr<std::vector<std::pair<std::string, std::string>>> xattrs =
      AnswerAtOnce(io, run);
  if (!xattrs.ok()) {
    if (!IsXattrRace(xattrs.status())) {
      LOG(WARNING) << "listxattr: could not read the xattrs of inode " << id
                   << ", which the backing filesystem is asked to list: "
                   << xattrs.status();
    }
    return std::nullopt;
  }
  AnswerUnrecorded(ctx, id, "xattrs",
                   FillXattrs(ctx, snapshot, id, *xattrs).status());
  std::vector<std::string> names;
  for (auto &[name, value] : *xattrs) names.push_back(std::move(name));
  return names;
}

// Whether the backing filesystem lists its trusted.* names to `caller`:
// kAnyone for a caller that ListsTrustedXattrs, else the rule of the source's
// file system (the only one served), made at the start: no read at all.
TrustedNamesListedTo TrustedNamesListedToCaller(const Context &ctx,
                                                const Credentials &caller) {
  if (ListsTrustedXattrs(caller)) return TrustedNamesListedTo::kAnyone;
  return ctx.filesystem.trusted_names;
}

}  // namespace

// As Getxattr: the cached names answer; an unknown set is refreshed (one
// listxattr sizing and read, and a getxattr sizing and read per name) and
// answered from what was read; a refresh that fails passes the client's own
// request through once, as the caller. A caller that may be listed fewer
// names than root (ListsTrustedXattrs) is answered without the trusted.*
// names where the backing filesystem's type hides them from it
// (BackingFilesystem::trusted_names), and, for a type dcfs does not know, by
// the backing, as the caller. A removed object's names are listed as the
// caller, through its descriptor.
absl::Status DirCacheFS::Listxattr(Request &request, FuseRequest &req,
                                   InodeId id, size_t size) {
  // See Getxattr(): establishes the row exists (ESTALE via RequireAttr()
  // if not) before relying on ListXattrs()'s own NotFound, which
  // only ever means a missing row here (unlike GetXattr(), it has no
  // "not found" outcome of its own to conflate it with).
  ASSIGN_OR_RETURN(ReplyAttr row, RequireAttrOrRemoved(request, id));
  // None (see Getxattr).
  if (IsStub(id)) {
    return ReplyXattr(req, size, 0, "");
  }
  std::optional<std::vector<std::string>> names;
  if (auto it = removed_.Find(id); it != removed_.end()) {
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    InlineIo io;
    co::Request<absl::StatusOr<XattrBytes>> run(
        io, ListXattrsFdSized(ctx_, request, caller, *it->second.fd, size));
    ASSIGN_OR_RETURN(XattrBytes read, AnswerAtOnce(io, run));
    return ReplyXattr(req, size, read.length, read.bytes);
  }
  ASSIGN_OR_RETURN(names, ListXattrs(ctx_, id));
  // The backing's answer to the client's request, as `caller`.
  auto list_as_caller =
      [&](const Credentials &caller)
          ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) -> absl::Status {
    InlineIo io;
    co::Request<absl::StatusOr<XattrBytes>> run(
        io, ListXattrsSized(ctx_, request, caller, id, size));
    ASSIGN_OR_RETURN(XattrBytes read, AnswerAtOnce(io, run));
    return ReplyXattr(req, size, read.length, read.bytes);
  };
  if (!names.has_value()) {
    // Unknown: refreshed as root, the whole set, which the cache records.
    ASSIGN_OR_RETURN(names, RefreshedXattrNames(ctx_, request, id));
  }
  if (!names.has_value()) {
    // Not all could be read, which a listing of the names need not: the
    // client's own request goes to the backing once, as the caller.
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    return list_as_caller(caller);
  }
  // A server asks for the right to read the object, though a local filesystem
  // asks for none (fs/nfsd/nfs4proc.c:nfsd4_listxattrs). To one who may not,
  // the NFS client gives an error, or by what it remembers of the caller the
  // names without the user.* ones (fs/nfs/nfs4proc.c:nfs4_listxattr_nfs4_user).
  // Pinned: NfsFactsTest.ListingXattrsNeedsTheRightToReadTheObject
  if (absl::c_any_of(*names, IsUserXattr)) {
    RETURN_IF_ERROR(AskToRead(request, req, id, row.attr));
  }
  // The ACL that dcfs makes for the kernel is not the filesystem's to list.
  if (ctx_.filesystem.nfs4_acls) {
    std::erase(*names, kAclAccessXattr);
  }
  const std::vector<std::string> &derived = ctx_.derived_xattr_names;
  // The cache has none of the derived names, which every object lists but a
  // symlink (kernel_facts_nfs_test, EveryObjectButASymlinkListsTheAcl).
  if (!S_ISLNK(row.attr.st.st_mode)) {
    names->insert(names->begin(), derived.begin(), derived.end());
  }
  // The cache holds the names root lists. A caller without CAP_SYS_ADMIN
  // may be listed fewer, as the backing filesystem's type decides
  // (BackingFilesystem::trusted_names): its sizing and its read alike are
  // answered without the trusted.* names where the type hides them, from the
  // cache; where dcfs does not know the type, by the backing, as the caller,
  // and recorded nowhere.
  if (std::ranges::any_of(*names, IsTrustedXattr)) {
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    TrustedNamesListedTo listed = TrustedNamesListedToCaller(ctx_, caller);
    if (listed == TrustedNamesListedTo::kUnknown) return list_as_caller(caller);
    if (listed == TrustedNamesListedTo::kCapSysAdmin) {
      std::erase_if(*names, IsTrustedXattr);
    }
  }
  std::string buf = XattrListBytes(*std::move(names));
  return ReplyXattr(req, size, buf.size(), buf);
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

absl::Status DirCacheFS::Access(FuseRequest &req, InodeId ino, int mask) {
  // Init() refuses a mount without default_permissions, under which the
  // kernel never sends ACCESS (fuse_permission, fs/fuse/dir.c). Should one
  // arrive anyway, deny it: dcfs checks nothing itself, and ENOSYS would
  // make the kernel allow every later access(2) without asking
  // (fc->no_access). Logged at most once a minute: without
  // default_permissions the kernel sends one per access(2) and chdir(2).
  // Read, not pinned: a kernel that sent ACCESS under default_permissions
  // would be answered EACCES here, failing every access(2) and chdir(2) on
  // the mount, loudly.
  LOG_EVERY_N_SEC(ERROR, 60)
      << "ACCESS received: default_permissions is not in effect; denying "
         "(nodeid "
      << static_cast<uint64_t>(ino) << ", mask " << mask << ")";
  return req.ReplyErrno(EACCES);
}

absl::Status DirCacheFS::Create(Request &state, FuseRequest &req,
                                InodeId parent, const CreateRequest &request) {
  if (IsStub(parent)) return RefuseStub(req, parent, "create");
  std::string_view name = request.name;
  int open_flags = static_cast<int>(request.flags);

  // Phase 2 here also creates the new file, with the caller's flags. That fd
  // is used only to create/truncate the file; it is not kept -- once
  // RecordNewChild (below) has probed the result, a fresh shared backing
  // descriptor for the inode is opened via MakeBackingFile, exactly like
  // Open()'s, so a concurrent Open()/Create() of the same inode later
  // reuses it regardless of what access mode this call asked for; or, if
  // dcfs has the inode open already (a name a hard link made behind its
  // back), the create joins that one (below).
  //
  // A writable create is phase 1 of the passthrough writes that follow, as
  // in Open(): RecordNewChild records the new row with its attributes
  // already marked unknown, in the same transaction, and BeginWriting runs
  // before the reply. RecordNewChild's MarkDirty is not enough: no fill
  // guard sees it, so a sync point while this create waits on a syscall
  // after it (the parent's refresh, MakeBackingFile) may clear the row, and
  // the writes after the reply would have none. BeginWriting's phase 1
  // makes the row dirty again, and lasts until the last release. Since step
  // 23.11 that phase 1 commits at normal durability while the row is still
  // in ctx.dirty.durable (RecordNewChild put it there: born dirty in the
  // same commit as the row), and with a WAL fsync only if a sync point in
  // the gap emptied that set.
  bool writable = (open_flags & O_ACCMODE) != O_RDONLY;
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  absl::StatusOr<NewChild> made = CreateChild(
      state, parent, name,
      DiskRef<absl::Status(const Mutation &, const FileDescriptor &)>(
          [&](const Mutation &mutation, const FileDescriptor &parent_fd)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) -> absl::Status {
                absl::Status status =
                    CreateAt(ctx_, state, mutation, caller, parent_fd, name,
                             open_flags, request.mode)
                        .status();
                bool may_be_there = (open_flags & O_EXCL) == 0;
                if (!may_be_there || StatusToErrno(status) != EEXIST) {
                  return status;
                }
                if (req.CallerIsShownAProgram(opts_.proc_dir)) {
                  return ErrnoToStatus(ELOOP, "The name to create is there");
                }
                return OpenFileAt(ctx_, state, mutation, caller, parent_fd,
                                  name, open_flags, request.kill_suidgid)
                    .status();
              }),
      &req, writable);
  // ELOOP: the kernel took the name for absent, and something is there. A
  // caller that asks again (AskedAgain) is to find and open it itself: dcfs
  // would follow a symlink in its own namespace, and wait for the other end of
  // a FIFO. Another caller gets a regular file that is there (OpenFileAt), and
  // of anything else is told that the name is there. (So is one that was shown
  // a program at first and no longer is.)
  if (StatusToErrno(made.status()) == ELOOP) {
    return ErrnoToStatus(EEXIST, "The name to create is there");
  }
  if (failed_make_.has_value() && StatusToErrno(failed_make_->error) == ELOOP) {
    failed_make_.reset();
  }
  ASSIGN_OR_RETURN(NewChild child, std::move(made));
  // The kernel sends CREATE only for a name it just found absent
  // (fs/namei.c:lookup_open, fs/fuse/dir.c:fuse_atomic_open; Linux
  // v7.3-rc7), so in-band the object is new. One dcfs has open is an
  // out-of-band change (unsupported; row F3013): a hard link put
  // behind dcfs in the place of what CreateAt made. Survived as such changes
  // are: one warning, then the create joins the open as OpenInode's shared path
  // does, leaving the other opens intact; refs and writable_refs go on
  // counting the opens the kernel holds (the checker's open-count).
  // Pinned: FuseAbsentNameFactsTest.CreateIsSentOnlyOfANameFoundAbsent
  bool joins = HasOpenFiles(child.id);
  if (joins) {
    LOG(WARNING) << "inode " << child.id
                 << ": out-of-band change on the backing filesystem "
                    "(unsupported): the created name "
                 << EscapeBytes(name) << " in directory " << parent
                 << " is a link, made behind dcfs, to a file dcfs has open; "
                    "joining its opens";
  }
  absl::StatusOr<std::optional<int32_t>> backing_id =
      CountCreatedOpen(state, child.id, open_flags, joins);
  if (!backing_id.ok()) {
    return CreatedButNotCompleted(parent, name, backing_id.status());
  }
  std::optional<AnswerMark> begun(std::in_place, ctx_.answers, child.id);
  if (absl::Status hold = HoldCreatedOpen(*begun, child.id, writable, joins);
      !hold.ok()) {
    GiveBackFailedOpen(state, *begun, child.id, writable,
                       HoldRow::kMaybeWritten);
    begun.reset();
    return CreatedButNotCompleted(parent, name, hold);
  }
  begun.reset();
  // After the BackingFile exists, so a writable create's still-unknown
  // attributes are served from its fd (RefreshAttrsOf), not a reopen; a
  // refresh that fails falls back to the probe's attributes.
  absl::StatusOr<EntryReply> entry =
      EntryAfterPhase2(state, child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    GiveBackFailedOpen(state, AnswerMark(ctx_.answers, child.id), child.id,
                       writable, HoldRow::kMaybeWritten);
    return CreatedButNotCompleted(parent, name, entry.status());
  }

  OpenReply opened = OpenReplyOf(*backing_id, writable);

  opened.fh = open_files_.Open(
      OpenFile{.ino = child.id,
               .writable = writable,
               .sync_flags = open_flags & O_SYNC,
               .write_errors_seen = SampleWriteError(ctx_, child.id)});

  entry->entry_timeout = NameTimeoutIn(state, req.nodeid(), *entry);
  RETURN_IF_ERROR(req.ReplyCreate(*entry, opened));
  CountLookup(child.id);
  // The revalidation model's OpenF (formal/reval.tla), of a new file or of
  // one it joins.
  ctx_.events->FileOpened(ctx_, child.id, open_flags, /*shared=*/joins,
                          absl::OkStatus(), SharedFdOf(child.id));
  // The lifetime model's Create (formal/lifetime.tla); for a join of an
  // out-of-band link, a step the model does not have (no change behind
  // dcfs is in it).
  NoteLifetime(child.id, LifetimeStep::kCreated, writable ? 1 : 0);
  return absl::OkStatus();
}

absl::Status DirCacheFS::Fallocate(Request &state, FuseRequest &req, InodeId id,
                                   const FallocateRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  // With O_APPEND: a file made append-only since the program opened it takes
  // no other open, and an fallocate through the program's own would be served
  // (fs/open.c:vfs_fallocate looks at no O_APPEND, Linux v7.3-rc7).
  // Pinned: WritableOpenFactsTest.AnOpenKeepsItsRightsWhenTheFlagsChange
  std::optional<FileDescriptor> for_this_call;
  if (!KeepsWriteFd(*found.file)) {
    ASSIGN_OR_RETURN(for_this_call,
                     OpenToWrite(state, *found.file, O_WRONLY | O_APPEND));
  }
  const FileDescriptor &fd =
      for_this_call.has_value() ? *for_this_call : found.file->WriteFd();

  // Phase 1.
  const bool removed = removed_.Contains(id);
  // The side-effect xattrs phase 1 forgot, which phase 3 reads back.
  std::vector<std::string_view> read_back;
  ASSIGN_OR_RETURN(
      Mutation mutation,
      BeginDataChange(ctx_, id, removed,
                      SideEffectXattrs{.changed = {},
                                       .removed = kXattrsRemovedByWrite,
                                       .forgotten = &read_back}));

  // Phase 2.
  BackingCall(state, "FallocateFd");
  absl::Status status = FallocateFd(
      mutation, caller, fd, static_cast<int>(request.mode),
      static_cast<off_t>(request.offset), static_cast<off_t>(request.length));
  if (!status.ok()) {
    // A failure's refresh runs as an ordinary fill, after End() (hence
    // status is carried across it). The kernel holds no attributes that could
    // be stale: the file is open for writing (KernelMayWrite).
    if (!removed) {
      mutation.End();
      NoteBestEffort("refresh after a failed fallocate",
                     RefreshAttrsFromFd(ctx_, state, id, fd));
    }
    return absl::StatusBuilder(std::move(status));
  }

  // Phase 3, at most one transaction (row F1513; AttrChangePhase3): the
  // attributes and the xattrs phase 1 forgot, read through `fd`; none while
  // the file is open for writing and phase 1 forgot none. Failures are
  // logged, never replied (audit-races F7).
  if (!removed) {
    AttrChangePhase3(state, mutation, id, fd, read_back, "Fallocate");
  }
  // Before the reply: from then on only the program's own open may keep a
  // program from starting (KeepsWriteFd).
  for_this_call.reset();
  RETURN_IF_ERROR(SyncIfAsked(state, found, found.open.sync_flags));
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Lseek(Request &state, FuseRequest &req, InodeId ino,
                               const LseekRequest &request) {
  off_t offset = request.offset;
  int whence = static_cast<int>(request.whence);
  // An open file's request: its handle's inode has the shared backing fd,
  // which also serves a file removed while open (Release closes it, not
  // Unlink). It is not a mutation: no phase, no refresh; lseek changes
  // nothing the cache holds.
  ASSIGN_OR_RETURN(OpenFiles::Found found, open_files_.Find(request.fh));
  RET_CHECK_EQ(found.open.ino, ino)
      << "Lseek on handle " << request.fh << " of another inode";
  const BackingFile &backing_file = *found.file;
  if ((whence == SEEK_DATA || whence == SEEK_HOLE) &&
      !backing_file.backing_id.has_value() && backing_file.writable_refs > 0) {
    // No passthrough and a writer: its stores through a shared mapping sit
    // in the kernel's page cache and reach the backing at writeback or at
    // the unmap (fs/fuse/file.c: fuse_vma_close), so the backing's holes may
    // hold data the file has, and a copy by data ranges would lose it. Answer
    // as the kernel does for a daemon with no lseek operation (fuse_lseek's
    // fallback to generic_file_llseek; that fallback is read, not pinned):
    // the file is all data, to its size.
    // Pinned: FuseRequestFactsTest.AStoresOfASharedMappingReachTheServerAtTheUnmap
    if (offset < 0) {
      // Refused or taken as 0, as the backing has it. Asked for a hole,
      // whatever the program asks for: a filesystem that takes it as 0 may
      // still find no data there.
      // Pinned: LseekFactsTest.ANegativeOffsetIsRefusedOrIsTheStart
      BackingCall(state, "LseekFd");
      RETURN_IF_ERROR(LseekFd(backing_file.fd, offset, SEEK_HOLE).status());
      offset = 0;
    }
    BackingCall(state, "StatFd");
    ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx_, state, backing_file.fd));
    off_t size = static_cast<off_t>(stx.stx_size);
    if (offset >= size) return ErrnoToStatus(ENXIO, "lseek");
    return req.ReplyLseek(whence == SEEK_DATA ? offset : size);
  }
  BackingCall(state, "LseekFd");
  ASSIGN_OR_RETURN(off_t result, LseekFd(backing_file.fd, offset, whence));
  return req.ReplyLseek(result);
}

namespace {

// How much of a copy is made between two looks for a signal: less than a tenth
// of a second of a disk's time, and the calls cost nothing beside it.
constexpr size_t kCopyPiece = size_t{8} << 20;

}  // namespace

absl::StatusOr<size_t> DirCacheFS::CopyPieces(
    Request &state, const Mutation &mutation, const Credentials &caller,
    const FileDescriptor &from, const FileDescriptor &to,
    const CopyFileRangeRequest &request) const {
  size_t most =
      ctx_.filesystem.copy_ends_at_a_signal ? kCopyPiece : request.length;
  size_t copied = 0;
  while (true) {
    size_t piece = std::min<size_t>(most, request.length - copied);
    BackingCall(state, "CopyFileRangeFd");
    absl::StatusOr<size_t> more = CopyFileRangeFd(
        mutation, caller, from, request.off_in + static_cast<off_t>(copied), to,
        request.off_out + static_cast<off_t>(copied), piece,
        static_cast<unsigned int>(request.flags));
    if (!more.ok()) {
      if (copied != 0) return copied;
      return more;
    }
    copied += *more;
    if (*more < piece || copied == request.length ||
        state.interrupts->Interrupted()) {
      return copied;
    }
  }
}

absl::Status DirCacheFS::CopyFileRange(Request &state, FuseRequest &req,
                                       InodeId /*ino_in*/,
                                       const CopyFileRangeRequest &request) {
  ASSIGN_OR_RETURN(OpenFiles::Found from, open_files_.Find(request.fh_in));
  ASSIGN_OR_RETURN(OpenFiles::Found to, open_files_.Find(request.fh_out));
  const InodeId out = to.open.ino;
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  std::optional<FileDescriptor> for_this_call;
  // No copy may go to a descriptor with O_APPEND. The program's own has it no
  // more: the kernel would have refused the copy itself, before any request
  // (fs/read_write.c:generic_copy_file_checks, Linux v7.3-rc7). It was opened
  // with it, and fcntl(2) cleared it since, of which no request tells.
  // Pinned: WritableOpenFactsTest.ACopyIsRefusedOnlyWhileTheDestinationAppends
  if (!KeepsWriteFd(*to.file) || to.file->write_fd_appends) {
    absl::StatusOr<FileDescriptor> opened =
        OpenToWrite(state, *to.file, O_WRONLY);
    // A file made append-only since the program opened it takes no such open,
    // but a copy through the program's own: the kernel makes that one itself,
    // through its own open file (fs/fuse/file.c:fuse_copy_file_range, Linux
    // v7.3-rc7). An immutable one takes neither open, nor a copy.
    // Pinned: WritableOpenFactsTest.AnOpenKeepsItsRightsWhenTheFlagsChange
    // Pinned: KernelFactsFuseRequestsTest.ADeclinedCopyIsTheKernels
    if (StatusToErrno(opened.status()) == EPERM &&
        OpenToWrite(state, *to.file, O_WRONLY | O_APPEND).ok()) {
      return ErrnoToStatus(EOPNOTSUPP,
                           "a copy to a file made append-only since its open");
    }
    ASSIGN_OR_RETURN(for_this_call, std::move(opened));
  }
  const FileDescriptor &out_fd =
      for_this_call.has_value() ? *for_this_call : to.file->WriteFd();

  // Phase 1, as a declined Write: the destination's attributes and the
  // xattrs a write removes. The destination is open for writing, so its
  // attributes stay unknown until its last release anyway.
  const bool removed = removed_.Contains(out);
  // The side-effect xattrs phase 1 forgot, which phase 3 reads back.
  std::vector<std::string_view> read_back;
  ASSIGN_OR_RETURN(
      Mutation mutation,
      BeginDataChange(ctx_, out, removed,
                      SideEffectXattrs{.changed = {},
                                       .removed = kXattrsRemovedByWrite,
                                       .forgotten = &read_back}));
  // Phase 2. Whatever the backing filesystem says is replied (EINVAL for
  // overlapping ranges of one file, ...); the kernel falls back to copying the
  // data itself for EOPNOTSUPP and EXDEV.
  absl::StatusOr<size_t> copied =
      CopyPieces(state, mutation, caller, from.file->fd, out_fd, request);
  if (!copied.ok()) {
    if (!removed) {
      mutation.End();
      NoteBestEffort("refresh after a failed copy_file_range",
                     RefreshAttrsFromFd(ctx_, state, out, out_fd));
    }
    return copied.status();
  }
  // Phase 3, at most one transaction (row F1513; AttrChangePhase3): the
  // destination's attributes (kept unknown while it is open for writing)
  // and the xattrs phase 1 forgot, read through `out_fd`; none while it is
  // open for writing and phase 1 forgot none. Failures are logged, never
  // replied.
  if (!removed) {
    AttrChangePhase3(state, mutation, out, out_fd, read_back, "CopyFileRange");
  }
  for_this_call.reset();  // before the reply, as Fallocate's
  // At the source's end there was nothing to copy, and nothing is synced
  // (fs/read_write.c:vfs_copy_file_range, Linux v6.12, v6.18): a disk may
  // sleep.
  // Pinned: CopyFactsTest.ACopyFromTheSourcesEndCopiesNothing
  if (*copied == 0) return req.ReplyWrite(0);
  // (For the source's flags too, as xfs and btrfs sync a clone:
  // fs/xfs/xfs_file.c:xfs_file_remap_range.) Read, not pinned: a kernel
  // whose clones were not synced would only cost a sync that is not needed.
  RETURN_IF_ERROR(
      SyncIfAsked(state, to, from.open.sync_flags | to.open.sync_flags));
  return req.ReplyWrite(*copied);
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
    out.resize(BytesWritten(ctx_.filesystem, cmd, out));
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
    answer.out.resize(BytesWritten(ctx_.filesystem, cmd, answer.out));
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

absl::Status DirCacheFS::Tmpfile(Request &state, FuseRequest &req,
                                 InodeId parent,
                                 const TmpfileRequest &request) {
  if (IsStub(parent)) return RefuseStub(req, parent, "tmpfile");
  RETURN_IF_ERROR(registrar_.CheckDevice());
  int open_flags = static_cast<int>(request.flags);
  // Missing row -> ESTALE; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(parent).status());
  ASSIGN_OR_RETURN(Credentials caller, CallerTheKernelJudged(req));
  ASSIGN_OR_RETURN(FileDescriptor parent_fd,
                   OpenNode(ctx_, state, parent, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor fd, TmpfileAt(ctx_, state, caller, parent_fd,
                                                open_flags, request.mode));
  // The file's shared descriptor (a brand new inode cannot have another), as
  // MakeBackingFile's.
  BackingCall(state, "ReopenFd");
  ASSIGN_OR_RETURN(FileDescriptor shared, ReopenFd(fd, O_RDONLY | O_CLOEXEC));
  ASSIGN_OR_RETURN(NewChild child, RecordTmpfile(ctx_, state, fd));
  std::optional<BackingId> registered = registrar_.Register(shared);
  BackingFile made{.fd = std::move(shared),
                   .backing_id = std::move(registered),
                   .writable_refs = 1,
                   .refs = 1};
  if (KeepsWriteFd(made)) made.write_fd = std::move(fd);
  // Closed before the reply, if it was not kept.
  fd = FileDescriptor();
  OpenReply opened = OpenReplyOf(IdOf(made), /*writable=*/true);
  open_files_.Add(child.id, std::move(made));
  std::optional<AnswerMark> begun(std::in_place, ctx_.answers, child.id);
  holds_.Hold(*begun, child.id);
  tmpfiles_.insert(child.id);
  // `mark` lasts over the close of the descriptor: nothing was written through
  // it, and nobody has been told of the file.
  auto undo = [&](const AnswerMark &mark) {
    EndWriting(mark, child.id, /*stored=*/true);
    open_files_.Erase(child.id);
    holds_.LetGo(mark, child.id);
    tmpfiles_.erase(child.id);
    written_.Take(mark, child.id);
    // The file goes with its only descriptor; so does its row (review L5).
    if (absl::Status forgotten = ForgetRemoved(child.id); !forgotten.ok()) {
      LogPhase3Failure("Tmpfile undo", forgotten);
      deletes_.NoteRefused(child.id, HeldFd());
    }
  };
  // Phase 1 for the writes the kernel will make through the passthrough
  // fd, as in Create (O_TMPFILE always asks for write access: open(2) fails
  // with EINVAL otherwise, fs/open.c:build_open_flags).
  // Pinned: RelinkFactsTest.ATmpfileGetsItsFirstNameAndNoneAfterIt
  if (absl::Status status = BeginWriting(*begun, child.id); !status.ok()) {
    undo(*begun);
    return status;
  }
  begun.reset();
  absl::StatusOr<EntryReply> entry = EntryFor(state, child.id);
  if (!entry.ok()) {
    undo(AnswerMark(ctx_.answers, child.id));
    return entry.status();
  }
  opened.fh = open_files_.Open(
      OpenFile{.ino = child.id,
               .writable = true,
               .sync_flags = open_flags & O_SYNC,
               .write_errors_seen = SampleWriteError(ctx_, child.id)});
  entry->entry_timeout = NameTimeoutIn(state, req.nodeid(), *entry);
  RETURN_IF_ERROR(req.ReplyCreate(*entry, opened));
  CountLookup(child.id);
  ctx_.events->FileOpened(ctx_, child.id, open_flags, /*shared=*/false,
                          absl::OkStatus(), SharedFdOf(child.id));
  // The lifetime model's Tmpfile (formal/lifetime.tla).
  NoteLifetime(child.id, LifetimeStep::kTmpfile);
  return absl::OkStatus();
}

bool DirCacheFS::IsUnnamedTmpfile(InodeId id) const {
  return tmpfiles_.contains(id);
}

bool DirCacheFS::HasOpenFiles(InodeId id) const {
  return open_files_.FileOf(id) != nullptr;
}

HeldFd DirCacheFS::OpenFdOf(InodeId id) const {
  Held<const BackingFile> file = open_files_.FileOf(id);
  return HeldFd(std::move(file));
}

SharedFd DirCacheFS::SharedFdOf(InodeId id) const {
  Held<const BackingFile> file = open_files_.FileOf(id);
  if (file == nullptr) return {};
  using WriteFd = SharedFd::WriteFd;
  return {.held = true,
          .write_fd = !file->write_fd.has_value() ? WriteFd::kNone
                      : file->write_fd_appends    ? WriteFd::kAppend
                                                  : WriteFd::kPlain,
          .refs = file->refs,
          .writable_refs = file->writable_refs};
}

Lifetime DirCacheFS::LifetimeOf(InodeId id) const {
  Lifetime kept;
  kept.lookups = lookups_.Counted(id).value_or(0);
  if (auto it = removed_.Find(id); it != removed_.end()) {
    kept.removed = true;
    kept.removed_generation = it->second.row.fuse_gen;
  }
  if (written_.Contains(id)) {
    kept.written = written_.Holds(id) ? Lifetime::Written::kHeld
                                      : Lifetime::Written::kNoFd;
  }
  if (Held<const BackingFile> file = open_files_.FileOf(id); file != nullptr) {
    kept.refs = file->refs;
  }
  return kept;
}

void DirCacheFS::NoteLifetime(InodeId id, LifetimeStep step, uint64_t arg) {
  ctx_.events->LifetimeChanged(ctx_, id, step, arg,
                               [&] { return LifetimeOf(id); });
}

void DirCacheFS::NoteRemoved(Request &request, InodeId id, bool was_held) {
  SettleReinstated(request);
  NoteLifetime(id, LifetimeStep::kRemoved, was_held ? 1 : 0);
}

std::optional<uint64_t> DirCacheFS::Lookups(Ino id) const {
  return lookups_.Counted(id);
}

void DirCacheFS::ForEachLookup(
    absl::FunctionRef<void(Ino, uint64_t)> each) const {
  // In nodeid order (a sorted copy), each count found by its key.
  const absl::flat_hash_map<Ino, uint64_t> &counts = lookups_.Counts();
  for (Ino id : SortedKeys(counts)) each(id, counts.find(id)->second);
}

void DirCacheFS::ForEachWritten(absl::FunctionRef<void(Ino, bool)> each) const {
  written_.ForEach(each);
}

void DirCacheFS::ForEachOpenForWrite(absl::FunctionRef<void(Ino)> each) const {
  for (int64_t id : holds_.Writing()) each(id);
}

void DirCacheFS::ForEachRemoved(absl::FunctionRef<void(Ino)> each) const {
  for (InodeId id : removed_.Ids()) each(id);
}

namespace {

Bookkeeping::SharedFile CountsOf(const BackingFile &file) {
  return {.refs = file.refs, .writable_refs = file.writable_refs};
}

}  // namespace

std::optional<Bookkeeping::SharedFile> DirCacheFS::SharedFileOf(Ino id) const {
  Held<const BackingFile> file = open_files_.FileOf(id);
  if (file == nullptr) return std::nullopt;
  return CountsOf(*file);
}

void DirCacheFS::ForEachSharedFile(
    absl::FunctionRef<void(Ino, const Bookkeeping::SharedFile &)> each) const {
  for (InodeId id : open_files_.Ids()) {
    each(id, CountsOf(*open_files_.FileOf(id)));
  }
}

void DirCacheFS::ForEachOpenFile(
    absl::FunctionRef<void(Ino, bool writable)> each) const {
  open_files_.ForEachOpen(
      [&](const OpenFile &open) { each(open.ino, open.writable); });
}

}  // namespace dcfs
