// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dir_cache_fs.h"

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>  // FS_IOC_*, RENAME_*
#include <linux/fuse.h>
#include <linux/magic.h>
#include <sys/inotify.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_set.h"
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
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/credentials.h"
#include "dcfs/dead_holder_scan.h"
#include "dcfs/dead_holders.h"
#include "dcfs/escape.h"
#include "dcfs/fd.h"
#include "dcfs/fuse_request.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/interruption_point.h"
#include "dcfs/ioctl_requests.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/libfuse_capabilities.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_options.h"
#include "dcfs/mounts_below.h"
#include "dcfs/protocol_events.h"
#include "dcfs/ret_check.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/time_convert.h"
#include "fuse_lowlevel.h"

namespace dcfs {

namespace {

// The keys of the hash table `table` (a set's elements, a map's keys), in
// ascending order. Where a walk of the table writes the cache database or
// calls the backing filesystem, it takes the keys from here: an absl hash
// table is seeded with the address of a static (absl/hash/internal/hash.h,
// MixingHashState::Seed, of `kSeed`), so its own order changes with ASLR and
// with the binary's layout, and the order of those writes must not. A copy
// and a sort per walk: the walks are a shutdown's and a sweep's, not a
// request's.
template <typename Table>
std::vector<typename Table::key_type> SortedKeys(const Table &table) {
  std::vector<typename Table::key_type> keys;
  keys.reserve(table.size());
  for (const auto &entry : table) {
    if constexpr (requires { entry.first; }) {
      keys.push_back(entry.first);
    } else {
      keys.push_back(entry);
    }
  }
  absl::c_sort(keys);
  return keys;
}

// Empties `table` one entry at a time in key order, so that the descriptors
// its values hold are closed in that order: the last close of an unlinked
// file evicts it, and that is the backing filesystem's metadata I/O (the
// order of a hash table's own clear follows the address, as SortedKeys says).
template <typename Table>
void EraseInOrder(Table &table) {
  for (const auto &key : SortedKeys(table)) table.erase(key);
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
// phase 3 reads them back (AttrChangePhase3, ResolveSideEffectXattrs),
// exactly as it does the attributes the operation changes; but for one the
// operation can only remove (SideEffectXattrs's `removed`), whose
// absent record phase 1 keeps and phase 3 does not read back.
//
//  - system.posix_acl_access: any chmod of a file with an access ACL
//    rewrites the ACL to match the new mode (posix_acl_chmod,
//    fs/posix_acl.c:611: ext4, xfs, btrfs), for FUSE_SET_ATTR_MODE. The
//    chmod dcfs makes for KILL_PRIV (SetAttr) changes setuid and
//    setgid alone, which the ACL does not hold (__posix_acl_chmod_masq takes
//    the owner, group and other bits, fs/posix_acl.c:516-559), so it
//    rewrites the ACL as it was. system.posix_acl_default is never touched
//    by a chmod.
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
//    (formal/known_bugs/cap_kept_present_over_truncate). (All Linux
//    v7.3-rc7.)
//
// Not covered (not verified, and not something dcfs changes itself): LSM
// relabeling, security.evm/security.ima rewrites.
constexpr std::string_view kAclAccessXattr = "system.posix_acl_access";
constexpr std::string_view kCapabilityXattr = "security.capability";
constexpr std::string_view kXattrsRemovedByWrite[] = {kCapabilityXattr};
constexpr std::string_view kAclAccessXattrs[] = {kAclAccessXattr};

// The side-effect xattrs a Setattr with `to_set` may change: the access ACL
// for a chmod.
std::span<const std::string_view> XattrsChangedBySetattr(int to_set) {
  if ((to_set & FUSE_SET_ATTR_MODE) != 0) return kAclAccessXattrs;
  return {};
}

// ... and those it can only remove: security.capability for a chown or a
// truncate.
std::span<const std::string_view> XattrsRemovedBySetattr(int to_set) {
  if (RunsAChown(to_set) || (to_set & FUSE_SET_ATTR_SIZE) != 0) {
    return kXattrsRemovedByWrite;
  }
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

// How often the daemon as a whole may warn that it served something uncached:
// "at most one such line per minute for the whole daemon", one limit shared
// by every case (docs/rules/design/error-worse-than-miss.md). A clock
// decides log volume here, never what is served (AGENTS.md, "What protects
// the product", item 6).
constexpr absl::Duration kUncachedWarningInterval = absl::Minutes(1);

// How often a periodic sync point that fails again may be warned about, so
// that a backing that cannot be made durable logs a line a minute, not one
// a period (row F150: "once a minute, like DirCacheFS::MayWarnUncached").
// The first failure after a success, and one of a new errno, are always
// logged (WarnFailedSync). A clock decides log volume here, never what is
// synced.
constexpr absl::Duration kFailedSyncWarningInterval = absl::Minutes(1);

// Whether a line limited to one per `interval` may be logged at `now`,
// `last` being when the last one was (InfinitePast: none yet); if so,
// records `now` as the last. A clock set back since the last line (the
// real clock is the wall clock) allows one at once, rather than none until
// it catches up.
bool MayLogAgain(absl::Time now, absl::Duration interval, absl::Time &last) {
  if (now >= last && now - last < interval) return false;
  last = now;
  return true;
}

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

DirCacheFS::DirCacheFS(Context &ctx, const Options &opts)
    : ctx_(ctx),
      opts_(opts),
      started_(ctx.clock->TimeNow()),
      last_sync_(started_),
      written_(MaxHeldFds(opts).first) {
  ctx_.open_for_write = &open_for_write_;
  ctx_.written = &written_;
  ctx_.open_files = &open_files_held_;
  ctx_.unmarked_holds = &unmarked_holds_;
  ctx_.adopted = &adopted_;
  ctx_.removed = &removed_.identities();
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
  removed_.EraseInOrder();
  EraseInOrder(pins_);
  EraseInOrder(open_files_);
  EraseInOrder(backing_files_);
  if (ctx_.open_for_write == &open_for_write_) ctx_.open_for_write = nullptr;
  if (ctx_.written == &written_) ctx_.written = nullptr;
  if (ctx_.open_files == &open_files_held_) ctx_.open_files = nullptr;
  if (ctx_.unmarked_holds == &unmarked_holds_) ctx_.unmarked_holds = nullptr;
  if (ctx_.adopted == &adopted_) ctx_.adopted = nullptr;
  if (ctx_.removed == &removed_.identities()) ctx_.removed = nullptr;
}

absl::Status DirCacheFS::Init(struct fuse_conn_info &conn) {
  // dcfs makes no permission checks: the kernel makes them from the
  // attributes dcfs reports, but only under default_permissions. Without it
  // every caller could do anything the daemon (root) can. The caller
  // (fuse_ops.cc's Init) makes libfuse refuse the INIT on an error.
  if (!HasDefaultPermissions(opts_.mount_options)) {
    return FailedPreconditionErrorBuilder()
           << "The mount options (" << absl::StrJoin(opts_.mount_options, ",")
           << ") lack " << kDefaultPermissions
           << ", which dcfs requires: the kernel would leave permission "
              "checks to dcfs, which makes none; refusing to mount";
  }
  // conn.max_read is not one of the fields fuse_apply_conn_info_opts() sets
  // and fuse_session_new() leaves it zero-initialized, so a "-o
  // max_read=N" mount option (see Options::max_read) must be copied here
  // explicitly: do_init() (fuse_lowlevel.c) rejects the mount otherwise,
  // since it requires this to equal the max_read it parsed from the mount
  // options independently.
  if (opts_.max_read.has_value()) conn.max_read = *opts_.max_read;

  // The backing's own stack depth, never compared with the kernel's limit:
  // one it refuses leaves passthrough off, and the EPERM of every backing
  // open reaches MakeBackingFile's backing_id 0 as ELOOP does
  // (docs/design.md, "The stack depth dcfs declares"). A depth not known
  // exactly declares at least what dcfs declared before F169.
  const StackDepth &backing = opts_.backing_stack_depth;
  ASSIGN_OR_RETURN(
      bool passthrough,
      RequestCapabilities(
          conn, static_cast<uint32_t>(
                    backing.exact ? backing.at_least
                                  : std::max(backing.at_least,
                                             FUSE_BACKING_STACKED_OVER))));

  // A kernel without passthrough is a missing capability with a fallback.
  LOG(LEVEL(passthrough ? absl::LogSeverity::kInfo
                        : absl::LogSeverity::kWarning))
      << "FUSE kernel protocol " << conn.proto_major << "." << conn.proto_minor
      << "; FUSE_CAP_PASSTHROUGH "
      << (passthrough ? "requested" : "NOT granted (not offered)")
      << ", backing stack depth " << backing << " declared as "
      << conn.max_backing_stack_depth
      << "; FUSE_CAP_POSIX_ACL, FUSE_CAP_DONT_MASK and "
         "FUSE_CAP_HANDLE_KILLPRIV_V2 requested"
      << "; FUSE_CAP_ATOMIC_O_TRUNC, FUSE_CAP_OVER_IO_URING and "
         "FUSE_CAP_SPLICE_READ intentionally not requested";
  return absl::OkStatus();
}

absl::Status DirCacheFS::Destroy() {
  // Files still open (a DESTROY with opens: SIGTERM, a lazy unmount). The
  // kernel sends no more requests, and passthrough reads and writes go on
  // without the daemon, so their attributes stay unknown and each keeps
  // its held_inodes row (KeepHolds), for the next start.
  // F1596: the adopted opens closed by now end first, so that a clean stop
  // with none left forgets the held mounts.
  if (scan_ != nullptr) FinishScans();
  writers_left_ = !adopted_.empty();
  // Invariant: open_files_held_ keeps every hold until KeepHolds, below,
  // has recorded them, so that what records an attribute or reinstates a
  // row meanwhile (ReconcileWritten, ForgetEveryRecord's RecordNamedRemoved)
  // sees each file still held: unknown, and with its hold's row.
  for (InodeId id : SortedKeys(backing_files_)) {
    const BackingFile &backing_file = backing_files_.at(id);
    if (backing_file.writable_refs > 0) {
      writers_left_ = true;
      // Still open for writing, through the dead mount too: a phase 1 makes
      // its capability unknown again, then its writes end, so the sync
      // point clears its row (design.md, "Access times";
      // formal/dcfs_steps.tla, DestroyWriting). If phase 1 fails, the file
      // stays open for writing: its row stays dirty, for the next start.
      if (absl::Status begun = DestroyPhase1(id); !begun.ok()) {
        LOG(ERROR) << "Destroy: could not forget the security.capability "
                   << "of inode " << id << ", still open for writing, so "
                   << "the shutdown will not be clean: " << begun;
        continue;
      }
      EndWriting(id);
    }
  }
  // The kernel has let go of every nodeid (it sends no FORGETs at
  // unmount): reconcile the written files it still held (see
  // ReconcileWritten), before FinishRun's sync point.
  // See design.md "mmap after close" (held-fd workaround).
  // In batches, each one phase 1 (a transaction) for those that need it.
  constexpr size_t kBatch = 4096;
  std::vector<InodeId> written;
  written.reserve(written_.entries());
  written_.ForEach([&](InodeId id, bool) { written.push_back(id); });
  absl::c_sort(written);
  for (size_t i = 0; i < written.size(); i += kBatch) {
    ReconcileWritten(std::span<const InodeId>(written).subspan(
        i, std::min(kBatch, written.size() - i)));
  }
  // F1555: adopted opens are a dead mount's, still: as this run's own
  // writers above, and they keep the held mounts for the next start. After
  // the reconciliation, which then keeps an adopted file's attributes
  // unknown (it is still in open_for_write_: WriteAttrs).
  for (int64_t id : SortedKeys(adopted_)) {
    auto own = backing_files_.find(id);
    if (own != backing_files_.end() && own->second.writable_refs > 0) continue;
    if (absl::Status begun = DestroyPhase1(id); !begun.ok()) {
      LOG(ERROR) << "Destroy: could not forget the security.capability "
                 << "of inode " << id << ", whose writable open a dead "
                 << "mount holds, so the shutdown will not be clean: " << begun;
      continue;
    }
    EndWriting(id);
  }
  adopted_.clear();
  adopted_watch_.clear();
  watched_.clear();
  ForgetEveryRecord();
  KeepHolds();
  open_files_held_.clear();
  // unmarked_holds_ stays: FinishRun's sync point must keep the dirty row
  // of a hold whose held_inodes row was never written (KeepHolds tried it
  // again), so that the stop is not recorded clean.
  lookups_.clear();
  EraseInOrder(pins_);
  placeholders_.clear();
  bad_time_warned_.clear();
  written_.Clear();
  // The lifetime model's Destroy (formal/lifetime.tla).
  ctx_.events->Destroyed(ctx_);
  return absl::OkStatus();
}

void DirCacheFS::KeepHolds() {
  // A hold for reading has its row by ReconcileHold's rule; one open for
  // writing may not (its mutation's row stood for it), and now wants one.
  for (InodeId id : SortedKeys(backing_files_)) {
    absl::Status marked = backing_files_.at(id).writable_refs > 0
                              ? MarkHeld(ctx_, id)
                              : ReconcileHold(id);
    if (!marked.ok()) {
      LOG(ERROR) << "Destroy: could not record that inode " << id
                 << " stays open on the dead mount: " << marked;
    }
  }
}

absl::Status DirCacheFS::ReconcileHold(InodeId id) {
  absl::Status reconciled = ReconcileHoldRow(id);
  // A hold for reading whose row could not be written keeps its dirty row
  // through sync points until a reconcile writes it (Context::
  // unmarked_holds): a failed step does not end the protection the writer's
  // mutation row gave it, as a failed record does not end the hold.
  // Logged once as it goes in and once as it comes out, not at each
  // request's ReconcileUnmarked.
  if (!reconciled.ok() && open_files_held_.contains(id) &&
      !open_for_write_.contains(id)) {
    if (unmarked_holds_.insert(id).second) {
      LOG(WARNING) << "the held_inodes row of inode " << id
                   << " cannot be written; its dirty row is kept until it "
                   << "can be: " << reconciled;
    }
  } else if (unmarked_holds_.erase(id) == 1) {
    LOG(INFO) << "inode " << id << " no longer keeps its dirty row for its "
              << "hold: "
              << (reconciled.ok() ? "its row is written" : "the hold ended");
  }
  return reconciled;
}

void DirCacheFS::ReconcileUnmarked() {
  // Each failed already, logged where it did; a failure again is not.
  for (InodeId id : SortedKeys(unmarked_holds_)) {
    ReconcileHold(id).IgnoreError();
  }
}

absl::Status DirCacheFS::ReconcileHoldRow(InodeId id) {
  // The rule (formal/dcfs_atime.tla's fHeldMark; the checker's held-row):
  // an inode wants its held_inodes row exactly when it has an inodes row
  // (the row's to say, not removed_'s: MarkHeld writes nothing without
  // one) and an open of this run holds it (open_files_held_, a hold whose
  // last record failed included), but with a writable open of this run
  // (open_for_write_) the row may stand or not and is left as it is: the
  // mutation's dirty row stands for the hold (WriterLeavesMarkCode). The
  // model's mark at a relink is "iff held" (RelinkHeldMark): a mark beside
  // a writer is harmless, so the two agree.
  if (open_for_write_.contains(id)) return absl::OkStatus();
  bool wanted = open_files_held_.contains(id);
  ASSIGN_OR_RETURN(bool present, IsHeld(ctx_, id));
  if (wanted == present) return absl::OkStatus();
  if (wanted) return MarkHeld(ctx_, id);
  return ctx_.db.Transaction([&] { return EndHold(ctx_, id); });
}

absl::Status DirCacheFS::DestroyPhase1(InodeId id) {
  absl::StatusOr<Mutation> begun = BeginAttrChange(
      ctx_, id, SideEffectXattrs{.removed = kXattrsRemovedByWrite});
  // NotFound: no row (a removed object's, or one invalidated meanwhile);
  // nothing to forget.
  if (!begun.ok() && absl::IsNotFound(begun.status())) return absl::OkStatus();
  return begun.status();
}

namespace {

// Whether the writable open `holder` has of a dead dcfs mount is adopted:
// whether this cache has its object's row, to keep unknown.
bool AdoptsTheOpen(Context &ctx, const DeadHolder &holder) {
  InodeId id = static_cast<InodeId>(holder.node.nodeid);
  absl::StatusOr<CachedAttr> row = GetAttr(ctx, id);
  if (absl::IsNotFound(row.status())) {
    LOG(INFO) << "a dead dcfs mount's writable open of nodeid " << id
              << " (process " << holder.pid << ", descriptor " << holder.fd
              << ") has no row here; nothing cached to keep unknown";
    return false;
  }
  // A row that cannot be read is not "no row": left unadopted, the open's
  // writes would go on unseen, and a later fill would serve its size and
  // times as current. So it is adopted, whatever its generation, which
  // cannot be compared. A row that reads wrong (a corrupt time) leaves
  // Adopt's phase 1, an UPDATE that never decodes it, to succeed; an error
  // that also fails that write (a persistent I/O error of the cache disk)
  // fails the start, as any failed phase 1 of Adopt does (docs/design.md,
  // "Access times").
  if (!row.ok()) {
    LOG(ERROR) << "a dead dcfs mount's writable open of nodeid " << id
               << " (process " << holder.pid << ", descriptor " << holder.fd
               << ") is adopted though its row cannot be read: "
               << row.status();
    return true;
  }
  // A row of another object under the same nodeid (a cache rebuilt since)
  // is not the one the open is on: its generation says.
  if (row->fuse_gen != holder.node.generation) {
    LOG(INFO) << "a dead dcfs mount's writable open of nodeid " << id
              << " (process " << holder.pid << ", descriptor " << holder.fd
              << ") is on another object than this cache's row of it "
                 "(generation "
              << holder.node.generation << ", the row's " << row->fuse_gen
              << "); nothing cached to keep unknown";
    return false;
  }
  return true;
}

}  // namespace

absl::Status DirCacheFS::Adopt(const std::vector<HeldMount> &mounts,
                               const ProcReader &proc) {
  if (mounts.empty()) return absl::OkStatus();
  LOG(INFO) << "looking for the writable opens of " << mounts.size()
            << " dead dcfs mount(s) of earlier runs";
  // On this thread: dcfs serves nothing yet, so nobody waits for it.
  ASSIGN_OR_RETURN(std::vector<DeadHolder> holders,
                   FindDeadHolders(proc, mounts));
  // In inode order, as SortedKeys says why: each is a phase 1 and a watch.
  absl::btree_set<InodeId> found;
  for (const DeadHolder &holder : holders) {
    InodeId id = static_cast<InodeId>(holder.node.nodeid);
    if (found.contains(id)) continue;
    if (!AdoptsTheOpen(ctx_, holder)) continue;
    found.insert(id);
  }
  if (found.empty()) {
    LOG(INFO) << "no writable open of a dead dcfs mount of an earlier run "
                 "is left";
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(adopted_closes_, syscalls::inotify_init1(IN_NONBLOCK));
  ASSIGN_OR_RETURN(scan_done_, syscalls::eventfd(/*initval=*/0));
  ASSIGN_OR_RETURN(scan_, DeadHolderScan::Create(mounts, proc, scan_done_));
  for (InodeId id : found) {
    // BeginWriting's phase 1, but no written_ entry: the kernel holds no
    // nodeid of this run for it, so no FORGET will come.
    open_for_write_.insert(id);
    adopted_.insert(id);
    RETURN_IF_ERROR(
        BeginAttrChange(ctx_, id,
                        SideEffectXattrs{.changed = kXattrsRemovedByWrite})
            .status())
        << "adopting the writable open of inode " << id
        << " that a dead dcfs mount holds";
    int wd = -1;
    absl::StatusOr<FileDescriptor> node =
        OpenNode(ctx_, id, O_PATH | O_NOFOLLOW);
    absl::StatusOr<int> watch =
        node.ok() ? syscalls::inotify_add_watch(
                        adopted_closes_, ProcFdPath(*node), IN_CLOSE_WRITE)
                  : absl::StatusOr<int>(node.status());
    if (watch.ok()) {
      wd = *watch;
      watched_[wd] = id;
    } else {
      LOG(WARNING) << "cannot watch for the end of inode " << id
                   << "'s writable open on a dead dcfs mount (its "
                      "attributes stay unknown until this run stops): "
                   << watch.status();
    }
    adopted_watch_[id] = wd;
  }
  LOG(INFO) << "adopted the writable opens of " << found.size()
            << " inode(s) that a dead dcfs mount of an earlier run holds";
  // An open closed between the scan and its watch queued no event. (On the
  // helper thread, as every later scan, though nothing waits for this one.)
  scan_->Start();
  EndUnheld(scan_->Finish(), Closes{.all = true});
  return absl::OkStatus();
}

void DirCacheFS::TakeAdoptedCloses(Closes &closed) {
  // inotify(7) needs room for one event only; a page holds many.
  constexpr size_t kEventBytes = 4096;
  alignas(inotify_event) char buf[kEventBytes];
  while (true) {
    absl::StatusOr<size_t> n =
        ReadInotifyEvents(adopted_closes_, buf, sizeof(buf));
    if (!n.ok()) {
      if (StatusToErrno(n.status()) == EAGAIN) return;
      LOG(WARNING) << "reading the closes of adopted opens: " << n.status();
      closed.all = true;
      return;
    }
    for (const inotify_event *event :
         InotifyEvents(std::span<const char>(buf, *n))) {
      // An overflow lost some: look at every one.
      if ((event->mask & IN_Q_OVERFLOW) != 0) closed.all = true;
      NoteAdoptedClose(*event, closed);
    }
  }
}

void DirCacheFS::NoteAdoptedClose(const inotify_event &event, Closes &closed) {
  auto it = watched_.find(event.wd);
  if (it == watched_.end()) return;
  closed.ids.insert(it->second);
  // The watch went with its inode (deleted, or its filesystem gone).
  if ((event.mask & IN_IGNORED) != 0) {
    adopted_watch_[it->second] = -1;
    watched_.erase(it);
  }
}

void DirCacheFS::OnAdoptedCloses() {
  TakeAdoptedCloses(waiting_closes_);
  StartWaitingScan();
}

void DirCacheFS::OnScanDone() {
  EndUnheld(scan_->Finish(), std::exchange(scanning_closes_, {}));
  StartWaitingScan();
}

void DirCacheFS::FinishScans() {
  // On this thread, which no lock holder waits for once the connection has
  // ended (main.cc, AbortConnection, before fuse_session_destroy calls
  // Destroy).
  TakeAdoptedCloses(waiting_closes_);
  if (scan_->running()) {
    EndUnheld(scan_->Finish(), std::exchange(scanning_closes_, {}));
  }
  if (!waiting_closes_.empty()) {
    scan_->Start();
    EndUnheld(scan_->Finish(), std::exchange(waiting_closes_, {}));
  }
}

void DirCacheFS::StartWaitingScan() {
  // A close seen while a scan runs may have come after that scan read its
  // holder's descriptors: it waits for the next scan (OnScanDone).
  if (scan_->running() || waiting_closes_.empty()) return;
  scanning_closes_ = std::exchange(waiting_closes_, {});
  scan_->Start();
}

void DirCacheFS::EndUnheld(
    const absl::StatusOr<std::vector<DeadHolder>> &holders,
    const Closes &closed) {
  if (!holders.ok()) {
    LOG(WARNING) << "looking for the writable opens dead dcfs mounts still "
                    "hold (the adopted ones stay as they are): "
                 << holders.status();
    return;
  }
  absl::flat_hash_set<InodeId> held;
  for (const DeadHolder &holder : *holders) {
    held.insert(static_cast<InodeId>(holder.node.nodeid));
  }
  std::vector<InodeId> ended;
  for (int64_t id : SortedKeys(adopted_)) {
    if (held.contains(id) || !closed.Has(id)) continue;
    ended.push_back(id);
  }
  for (InodeId id : ended) EndAdopted(id);
}

void DirCacheFS::EndAdopted(InodeId id) {
  if (auto it = adopted_watch_.find(id); it != adopted_watch_.end()) {
    if (it->second >= 0) {
      watched_.erase(it->second);
      if (absl::Status removed =
              syscalls::inotify_rm_watch(adopted_closes_, it->second);
          !removed.ok()) {
        LOG(WARNING) << "removing the watch of inode " << id << ": " << removed;
      }
    }
    adopted_watch_.erase(it);
  }
  adopted_.erase(id);
  LOG(INFO) << "the last writable open of inode " << id
            << " that a dead dcfs mount held is closed";
  ctx_.events->AdoptedEnded(ctx_, id);
  // This run's own writable open keeps the writes going: its last release
  // ends them.
  auto own = backing_files_.find(id);
  if (own != backing_files_.end() && own->second.writable_refs > 0) return;
  EndWriting(id);
  // As a last writable release records them (from its descriptor here,
  // by handle): current now that nothing writes.
  if (absl::Status refreshed = RefreshAttrs(ctx_, id);
      !refreshed.ok() && !absl::IsNotFound(refreshed)) {
    LOG(WARNING) << "could not record the attributes of inode " << id
                 << " after its adopted writable open ended, leaving them "
                    "unknown: "
                 << refreshed;
  }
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
    return ErrnoToStatus(ESTALE, absl::StrCat("No cached row for nodeid ", id));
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
  if (!MayWarnUncached()) return;
  if (lookups_.contains(id)) bad_time_warned_.insert(id);
  LOG(WARNING) << "inode " << id
               << ": the backing reports a time that is no time (a "
                  "nanosecond field of a second or more): "
               << FormatRawTimes(*reply.raw_times)
               << "; caching nothing of it (a reply carries it as reported)";
}

bool DirCacheFS::MayWarnUncached() {
  return MayLogAgain(ctx_.clock->TimeNow(), kUncachedWarningInterval,
                     last_uncached_warning_);
}

void DirCacheFS::LogUncachedReply(std::string_view op,
                                  const absl::Status &status) {
  if (!IsPhase3Failure(status) || !MayWarnUncached()) return;
  LogPhase3Failure(op, status);
}

absl::StatusOr<ReplyAttr> DirCacheFS::RequireAttrOrRemoved(InodeId id) {
  auto it = removed_.Find(id);
  if (it == removed_.end()) {
    ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(id));
    return ReplyAttr{.attr = attr};
  }
  BackingCall("StatFd");
  ASSIGN_OR_RETURN(struct statx stx, StatFd(it->second.fd));
  ReplyAttr reply = WithStatxLogged(id, it->second.row, stx);
  reply.attr.valid = true;
  return reply;
}

absl::Status DirCacheFS::ReplyEntry(FuseRequest &req,
                                    const fuse_entry_param &entry) {
  RET_CHECK_NE(entry.ino, 0u);
  // A nodeid given its row back in this request answers from the row from
  // this reply on (its lifetime line says so).
  SettleReinstated();
  absl::Cleanup settle = [&] {
    SettlePlaceholder(static_cast<InodeId>(entry.ino));
  };
  // Each entry's own timeout: kKernelCacheTimeout, but a placeholder's 0
  // (StubEntry).
  RETURN_IF_ERROR(req.ReplyEntry(entry.ino, entry.generation, entry.attr,
                                 absl::Seconds(entry.attr_timeout),
                                 absl::Seconds(entry.entry_timeout)));
  ++lookups_[static_cast<InodeId>(entry.ino)];
  NoteLifetime(static_cast<InodeId>(entry.ino), LifetimeStep::kLookup);
  return absl::OkStatus();
}

std::optional<FileDescriptor> DirCacheFS::HoldForRemoval(InodeId id) {
  if (!lookups_.contains(id)) return std::nullopt;
  absl::StatusOr<FileDescriptor> fd = OpenNode(ctx_, id, O_PATH | O_NOFOLLOW);
  if (!fd.ok()) {
    LOG(WARNING) << "inode " << id << " is about to be removed but cannot "
                 << "be held for the kernel's remaining references to it, "
                 << "which will get ESTALE: " << fd.status();
    return std::nullopt;
  }
  return *std::move(fd);
}

absl::Status DirCacheFS::RetireRemoved(InodeId id,
                                       std::optional<FileDescriptor> held) {
  RET_CHECK(!HasOpenFiles(id))
      << "retiring inode " << id << " with an open file";
  Removal removal{.id = id};
  RETURN_IF_ERROR(DeleteRemovedRow(id, removal));
  RetiredInMemory(id, removal.retired_row, std::move(held));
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

void DirCacheFS::RetiredInMemory(InodeId id,
                                 const std::optional<CachedAttr> &row,
                                 std::optional<FileDescriptor> held) {
  // An unnamed file that was never linked goes this way too.
  tmpfiles_.erase(id);
  // Its held descriptor would keep the unlinked file's space allocated
  // (design.md "mmap after close"); the removed record, if any, holds one.
  written_.Take(id);
  // A row that was already gone (invalidated meanwhile) leaves nothing to
  // answer from.
  if (held.has_value() && row.has_value() && lookups_.contains(id)) {
    removed_.Keep(id, Removed{.row = *row, .fd = *std::move(held)});
  }
}

bool DirCacheFS::KnownLastLink(InodeId id) {
  if (lookups_.contains(id) || OpenFdOf(id).has_value()) return false;
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
  return attr.ok() && attr->valid && attr->st.st_nlink <= 1;
}

void DirCacheFS::ReadAttrs(InodeId id,
                           absl::optional_ref<const FileDescriptor> fd,
                           std::string_view op, std::vector<AttrsRead> &reads) {
  absl::StatusOr<struct statx> stx = ReadPhase3Attrs(ctx_, id, fd);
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
absl::StatusOr<RemovedRead> ReadThrough(Context &ctx, InodeId id,
                                        const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(struct statx stx, ReadPhase3Attrs(ctx, id, fd));
  return RemovedRead{.stx = stx};
}

}  // namespace

void DirCacheFS::ReadRemoval(Removal &removal, bool is_dir,
                             std::string_view op) {
  // A directory has exactly one link that matters here and no open-file
  // state in dcfs (Opendir keeps nothing), so the backing rmdir removed it
  // for good; its (necessarily empty) children cascade away with it.
  if (is_dir) {
    removal.fate = Removal::Fate::kRetire;
    return;
  }
  // While dcfs has the file open, that fd is the reliable way to stat it
  // (the kernel and NFS clients may keep using the nodeid, and passthrough
  // keeps the backing file alive), and the row stays.
  absl::optional_ref<const FileDescriptor> open_fd = OpenFdOf(removal.id);
  bool open = open_fd.has_value();
  // Else the descriptor held across the removal still reaches the object,
  // whether or not links remain; else its handle, unless it is gone.
  absl::optional_ref<const FileDescriptor> fd =
      open ? open_fd : absl::optional_ref<const FileDescriptor>(removal.held);
  absl::StatusOr<RemovedRead> read = fd.has_value()
                                         ? ReadThrough(ctx_, removal.id, *fd)
                                         : ReadRemovedAttrs(ctx_, removal.id);
  if (!read.ok()) {
    LogPhase3Failure(op, read.status());
    return;
  }
  // Gone (its handle no longer decodes, and the removed name was its last
  // known link), or not open with no link left (gone but for a held
  // descriptor; or something outside dcfs pins the inode, but nothing
  // reaches it through dcfs any more): the row is retired.
  removal.stale = read->stale;
  if ((read->stale && removal.last_link) ||
      (!open && read->stx.has_value() && read->stx->stx_nlink == 0)) {
    removal.fate = Removal::Fate::kRetire;
    return;
  }
  // A stale handle with other links possible (known, or the count unknown
  // before phase 1): no evidence the object is gone (xfs and btrfs answer
  // ESTALE for an inode they cannot read). Unknown, as phase 1 left it.
  if (!read->stx.has_value()) return;
  // An open object: the attributes kept unknown while its link count is 0
  // (WriteAttrs), the row kept until its last release.
  removal.fate = Removal::Fate::kAttrs;
  removal.stx = *read->stx;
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
    case Removal::Fate::kNothing:
      return absl::OkStatus();
  }
  return absl::OkStatus();
}

void DirCacheFS::SettleRemoval(Removal &removal) {
  if (!removal.retired) return;
  RetiredInMemory(removal.id, removal.retired_row, std::move(removal.held));
}

absl::StatusOr<fuse_entry_param> DirCacheFS::StubEntry(InodeId id) {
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
  if (IsPlaceholderStub(id)) {
    ASSIGN_OR_RETURN(reply, PlaceholderAttr(*stub));
  } else {
    ASSIGN_OR_RETURN(struct statx root, PinnedRootStat(*stub));
    // A root time that is no time is replied as the row's, as the probe
    // that recorded the row keeps it (russ, 2026-12-01, option (a) of row
    // F1357; SetRefused).
    reply = WithStatxLogged(id, stub->attr, root);
    reply.raw_times.reset();
  }
  fuse_entry_param entry{};
  entry.ino = static_cast<fuse_ino_t>(id);
  entry.generation = stub->attr.fuse_gen;
  ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
  // Writes inside the subvolume never reach dcfs: the kernel asks again at
  // each stat, which the pin answers from memory (formal/subvol_pins.tla,
  // AttrsLive).
  entry.attr_timeout = 0;
  // Each walk of a placeholder's name looks it up again (fs/fuse/dir.c:
  // fuse_dentry_revalidate), which makes a new one (PlaceholderAttr).
  entry.entry_timeout =
      IsPlaceholderStub(id) ? 0 : absl::ToDoubleSeconds(kKernelCacheTimeout);
  return entry;
}

absl::StatusOr<ReplyAttr> DirCacheFS::PlaceholderAttr(
    const SubvolumeRow &stub) {
  bool remake = remaking_placeholder_ == stub.id;
  if (auto made = placeholders_.find(stub.id);
      !remake && made != placeholders_.end()) {
    return made->second;
  }
  // The parent is no stub: a stub refuses everything inside it.
  ASSIGN_OR_RETURN(CachedAttr parent_row, RequireAttr(stub.parent));
  ASSIGN_OR_RETURN(fuse_entry_param parent,
                   EntryForAttr(stub.parent, parent_row, std::nullopt));
  // The row keeps the placeholder's nodeid (st_ino) and generation.
  ReplyAttr reply{.attr = stub.attr};
  CachedAttr &attr = reply.attr;
  attr.valid = true;
  // S_IFDIR | S_IRUGO | S_IWUSR | S_IXUGO (fs/btrfs/inode.c:new_simple_dir).
  attr.st.st_mode = S_IFDIR | S_IRUSR | S_IRGRP | S_IROTH | S_IWUSR | S_IXUSR |
                    S_IXGRP | S_IXOTH;
  // fs/inode.c:inode_init_always_gfp, Linux v6.18.
  attr.st.st_nlink = 1;
  attr.st.st_rdev = 0;
  attr.st.st_size = 0;
  attr.st.st_blocks = 0;
  // The superblock's block size (fs/stat.c:generic_fillattr), as the
  // parent's.
  attr.st.st_blksize = parent.attr.st_blksize;
  attr.st.st_uid = parent.attr.st_uid;
  attr.st.st_gid = parent.attr.st_gid;
  attr.btime.reset();
  absl::Time now = ctx_.clock->TimeNow();
  // btrfs copies the parent's atime field as it is, one that is no time
  // too: then the reply carries the three times as they are.
  if (absl::StatusOr<absl::Time> atime = FromTimespec(parent.attr.st_atim);
      atime.ok()) {
    attr.times = StatxTimeSet{.atime = *atime, .mtime = now, .ctime = now};
  } else {
    reply.raw_times = RawTimes{.atime = parent.attr.st_atim,
                               .mtime = absl::ToTimespec(now),
                               .ctime = absl::ToTimespec(now)};
  }
  if (remake) {
    remade_placeholder_ = reply;
  } else {
    placeholders_.emplace(stub.id, reply);
  }
  return reply;
}

absl::StatusOr<fuse_entry_param> DirCacheFS::SubvolumeEntry(InodeId id) {
  ASSIGN_OR_RETURN(
      FoundSubvolume found,
      FindSubvolume(ctx_, id, InterruptionPoint("a lookup of \".\"'s decode")));
  fuse_entry_param entry{};
  entry.ino = static_cast<fuse_ino_t>(found.identity.nodeid);
  entry.generation = found.identity.generation;
  ASSIGN_OR_RETURN(entry.attr, StatOf(found.attr));
  // Not 0, as a stub's StubEntry is: the kernel's reconnection of the
  // decoded directory asks its attributes (fs/exportfs/expfs.c:get_name,
  // vfs_getattr_nosec, Linux v6.18) before it lists the parent, which
  // records the row StubEntry needs; that listing's READDIRPLUS entry then
  // replaces this timeout with 0.
  entry.attr_timeout = absl::ToDoubleSeconds(ReplyTimeoutFor(id, found.attr));
  entry.entry_timeout = absl::ToDoubleSeconds(kKernelCacheTimeout);
  return entry;
}

absl::StatusOr<struct statx> DirCacheFS::PinnedRootStat(
    const SubvolumeRow &stub) {
  if (auto pin = pins_.find(stub.id); pin != pins_.end()) {
    // A deleted subvolume's pin would still answer (B7 of
    // kernel_facts_btrfs_subvol_test; formal/subvol_pins.tla,
    // DeadNotServed).
    absl::Status live = CheckPinLive(ctx_, stub, pin->second.handle);
    if (GetErrnoFromStatus(live).value_or(0) == ESTALE) pins_.erase(pin);
    RETURN_IF_ERROR(live);
    BackingCall(kPinnedRootCall);
    return StatFd(pin->second.fd);
  }
  ASSIGN_OR_RETURN(PinnedRoot pinned, PinBoundary(ctx_, stub));
  pins_.emplace(stub.id, Pin{.fd = std::move(pinned.fd),
                             .handle = std::move(pinned.handle)});
  return pinned.stx;
}

void DirCacheFS::SweepPins() {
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
    absl::StatusOr<bool> gone = PinGone(ctx_, pin->second.handle);
    if (!gone.ok()) {
      LOG(WARNING) << "could not check the pin of subvolume nodeid "
                   << static_cast<uint64_t>(id)
                   << " with no row: " << gone.status();
    }
    // A live subvolume's pin without a row stays, and is asked about again
    // at the next sweep: the subvolume may be deleted meanwhile.
    if (gone.value_or(false)) {
      pins_.erase(pin);
    } else {
      all_checked = false;
    }
  }
  if (all_checked) rows_dropped_at_sweep_ = *dropped;
}

void DirCacheFS::SettlePlaceholder(InodeId id) {
  if (lookups_.contains(id)) return;
  placeholders_.erase(id);
}

namespace {

// A mountpoint's mode bits (MountpointEntry): what mkdir(1) by root makes
// with the usual umask 022.
constexpr mode_t kMountpointMode = 0755;

}  // namespace

std::optional<std::string> DirCacheFS::MountpointOf(
    const ProtocolRequest &request) const {
  const MountpointNames &mountpoints = ctx_.mountpoints;
  if (mountpoints.names.empty()) return std::nullopt;
  for (Ino id : {request.ino, request.newparent}) {
    if (auto it = mountpoints.ids.find(id); it != mountpoints.ids.end()) {
      return it->second;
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

absl::StatusOr<fuse_entry_param> DirCacheFS::MountpointEntry(InodeId id) {
  fuse_entry_param entry{};
  entry.ino = static_cast<fuse_ino_t>(id);
  // Its own, from its row: the identity NFS handles carry. A stub's are
  // derived from its subvolume; never its pin's (it is never pinned:
  // formal/subvol_pins.tla, MountpointsNeverPinned).
  if (IsStub(id)) {
    ASSIGN_OR_RETURN(SubvolumeRow stub, GetSubvolume(ctx_, id));
    entry.generation = stub.attr.fuse_gen;
    entry.attr.st_ino = static_cast<ino_t>(id);
  } else {
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    entry.generation = row.fuse_gen;
    entry.attr.st_ino = row.backing_ino;
  }
  // An empty directory of dcfs's own, the same whatever the directory under
  // it holds or how it changes (russ, 2026-12-18: "Empty dir, refuse
  // changes"): root's, mode 0755, as a mkdir by root makes, two links (an
  // empty directory's), and its times the epoch, so that nobody takes them
  // for the backing's.
  entry.attr.st_mode = S_IFDIR | kMountpointMode;
  entry.attr.st_nlink = 2;
  entry.attr_timeout = absl::ToDoubleSeconds(kKernelCacheTimeout);
  entry.entry_timeout = absl::ToDoubleSeconds(kKernelCacheTimeout);
  return entry;
}

absl::Status DirCacheFS::ServeMountpoint(
    FuseRequest &req, const ProtocolRequest &request, std::string_view name,
    absl::FunctionRef<absl::Status()> handler) {
  // INFO, once per name per run (russ, 2026-12-18: "INFO, once per name per
  // run"): systemd's check that a mount point is empty, before it mounts
  // the bind, reaches dcfs at every boot, so the line says what is known,
  // not that the mount is missing.
  if (mountpoints_logged_.insert(std::string(name)).second) {
    LOG(INFO) << "a request (" << request << ") reached mountpoint "
              << EscapeBytes(name)
              << " before anything was mounted over it; served an empty "
                 "directory, changes refused (systemd checks a mount point "
                 "this way before mounting over it; see README, \"Binding a "
                 "raw directory over its name\"); later requests on it are "
                 "not logged";
  }
  InodeId id = static_cast<InodeId>(request.ino);
  switch (request.op) {
    // Their handlers answer a mountpoint themselves (an empty listing, no
    // xattrs), or read nothing of it (STATFS: its filesystem's).
    case Op::kOpendir:
    case Op::kReaddir:
    case Op::kReaddirplus:
    case Op::kReleasedir:
    case Op::kRelease:
    case Op::kListxattr:
    case Op::kStatfs:
      return handler();
    case Op::kLookup: {
      // Inside an empty directory: its "." and "..", nothing else.
      if (request.name == ".") {
        ASSIGN_OR_RETURN(fuse_entry_param entry, MountpointEntry(id));
        return ReplyEntry(req, entry);
      }
      if (request.name == "..") {
        ASSIGN_OR_RETURN(fuse_entry_param entry, EntryFor(kRootInode));
        return ReplyEntry(req, entry);
      }
      return req.ReplyErrno(ENOENT);
    }
    case Op::kGetattr: {
      ASSIGN_OR_RETURN(fuse_entry_param entry, MountpointEntry(id));
      return req.ReplyAttr(entry.attr, kKernelCacheTimeout);
    }
    case Op::kGetxattr:
      return req.ReplyErrno(ENODATA);
    case Op::kReadlink:
      return req.ReplyErrno(EINVAL);
    case Op::kIoctl:
      return req.ReplyErrno(ENOTTY);
    case Op::kFsyncdir:
    case Op::kFsync:
    case Op::kFlush:
      return req.ReplyErrno(0);
    default:
      // A change at or below it (russ, 2026-12-18: "Empty dir, refuse
      // changes"). EROFS: it cannot be changed here, which no permission
      // would allow either; EACCES would send the caller after its
      // permissions.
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
  if (stubs_logged_.insert(id).second) {
    const absl::StatusOr<SubvolumeRow> &stub = current;
    LOG(ERROR) << "refusing " << op << " on or inside the boundary stub "
               << (stub.ok() ? EscapeBytes(stub->name) : "(unreadable)")
               << " (nodeid " << static_cast<uint64_t>(id) << ", in directory "
               << (stub.ok() ? stub->parent : 0) << ") with " << ErrnoName(err)
               << ": a subvolume boundary, which one dcfs does not cross "
                  "(see README); logged once per stub";
  }
  return req.ReplyErrno(err);
}

absl::StatusOr<fuse_entry_param> DirCacheFS::EntryFor(
    InodeId id, std::optional<InterruptionPoint> interruption_point) {
  if (ctx_.mountpoints.Covers(id)) return MountpointEntry(id);
  if (IsStub(id)) return StubEntry(id);
  ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(id));
  return EntryForAttr(id, attr, interruption_point);
}

absl::StatusOr<fuse_entry_param> DirCacheFS::EntryForAttr(
    InodeId id, CachedAttr attr,
    std::optional<InterruptionPoint> interruption_point) {
  ASSIGN_OR_RETURN(ReplyAttr reply,
                   FreshAttr(id, ReplyAttr{.attr = attr}, interruption_point));

  fuse_entry_param entry{};
  entry.ino = static_cast<fuse_ino_t>(id);
  entry.generation = reply.attr.fuse_gen;
  ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
  entry.attr_timeout = absl::ToDoubleSeconds(ReplyTimeoutFor(id, reply));
  entry.entry_timeout = absl::ToDoubleSeconds(kKernelCacheTimeout);
  return entry;
}

absl::Duration DirCacheFS::ReplyTimeoutFor(InodeId id,
                                           const ReplyAttr &reply) const {
  // A reply that carries times as the backing reported them, uncached, is
  // asked for again.
  if (reply.raw_times.has_value()) return absl::ZeroDuration();
  return AttrTimeoutFor(id);
}

bool DirCacheFS::KernelMayWrite(InodeId id) const {
  return open_for_write_.contains(id) || written_.Contains(id);
}

absl::optional_ref<const FileDescriptor> DirCacheFS::UnseenFdOf(
    InodeId id) const {
  // Held: its opens' descriptor (unknown on read), whether or not it is
  // written.
  if (absl::optional_ref<const FileDescriptor> open = OpenFdOf(id);
      open.has_value()) {
    return open;
  }
  if (!MayStoreUnseen(ctx_, id)) return std::nullopt;
  return written_.HeldOf(id);
}

absl::Duration DirCacheFS::AttrTimeoutFor(InodeId id) const {
  // A store through a MAP_SHARED mapping (KernelMayWrite) changes the file
  // without invalidating the kernel's cache; a zero timeout makes it ask,
  // and dcfs answers from a descriptor it holds (audit-races F1b). A
  // removed object has left written_ but may still be mapped
  // (formal/kcache.tla's Zero).
  if (KernelMayWrite(id) || removed_.Contains(id)) {
    return absl::ZeroDuration();
  }
  return kKernelCacheTimeout;
}

absl::Status DirCacheFS::RefreshAttrsOf(InodeId id, struct statx *fetched) {
  // Always the case for an inode open for writing (its attributes stay
  // unknown while the kernel may be writing to it): the fd is already open,
  // so this is one statx that touches no disk, not a reopen by handle.
  if (absl::optional_ref<const FileDescriptor> fd = OpenFdOf(id);
      fd.has_value()) {
    return RefreshAttrsFromFd(ctx_, id, *fd, fetched);
  }
  return RefreshAttrs(ctx_, id, fetched);
}

absl::StatusOr<fuse_entry_param> DirCacheFS::EntryAfterPhase2(
    InodeId id, const struct statx &fetched,
    absl::optional_ref<const struct statx> probed) {
  if (fetched.stx_mask != 0) {
    // What phase 3 read, whether or not it could record it.
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    ReplyAttr reply = WithStatxLogged(id, row, fetched);
    fuse_entry_param entry{};
    entry.ino = static_cast<fuse_ino_t>(id);
    entry.generation = reply.attr.fuse_gen;
    ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
    entry.attr_timeout = absl::ToDoubleSeconds(ReplyTimeoutFor(id, reply));
    entry.entry_timeout = absl::ToDoubleSeconds(kKernelCacheTimeout);
    return entry;
  }
  absl::StatusOr<fuse_entry_param> entry = EntryFor(id);
  if (entry.ok()) return entry;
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
  fuse_entry_param fallback{};
  fallback.ino = static_cast<fuse_ino_t>(id);
  fallback.generation = reply.attr.fuse_gen;
  ASSIGN_OR_RETURN(fallback.attr, StatOf(reply));
  fallback.attr_timeout = 0;
  fallback.entry_timeout = absl::ToDoubleSeconds(kKernelCacheTimeout);
  return fallback;
}

absl::StatusOr<ReplyAttr> DirCacheFS::FreshAttr(
    InodeId id, ReplyAttr current,
    std::optional<InterruptionPoint> interruption_point) {
  // The caller's interruption point, if it has one, before a backing read.
  const auto stop_if_interrupted = [&]() -> absl::Status {
    return interruption_point.has_value()
               ? CheckInterrupted(ctx_, *interruption_point)
               : absl::OkStatus();
  };
  // Model: a getattr's first step (GAFrom), served or refreshed. Every
  // caller read `attr` from the cache with no syscall since.
  Scope scope(*ctx_.events, ctx_, &ProtocolEvents::GetattrBegin,
              &ProtocolEvents::GetattrEnd, id, current.attr.valid);
  // The frame's result is its End's status.
  return scope.Finish([&]() -> absl::StatusOr<ReplyAttr> {
    // A held file's row is unknown (HeldUnknown), so a held one never
    // returns here.
    if (current.attr.valid) return current;
    RETURN_IF_ERROR(stop_if_interrupted());
    struct statx stx{};
    // The kernel may change it unseen: the row is unknown (`current` says
    // so, read with no syscall since) until its last release (a read
    // moves its access time: unknown on read) or its last FORGET (a write
    // through a mapping), so the backing is read and nothing is recorded
    // (formal/dcfs_atime.tla, HeldRead and WritingFill): through a
    // descriptor dcfs holds (UnseenFdOf), or past the cap by handle
    // (StatNode), which would otherwise commit a record of unknown values
    // at every request until the FORGET.
    if (absl::optional_ref<const FileDescriptor> fd = UnseenFdOf(id);
        fd.has_value()) {
      ASSIGN_OR_RETURN(stx, ReadAttrsFromFd(ctx_, id, *fd));
    } else if (MayStoreUnseen(ctx_, id)) {
      ASSIGN_OR_RETURN(stx, StatNode(ctx_, id));
    } else {
      RETURN_IF_ERROR(RefreshAttrsOf(id, &stx));
    }
    // The row itself (fuse_gen, identity) may have changed meanwhile, e.g.
    // an invalidation by the open's identity check: re-read it.
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    return WithStatxLogged(id, row, stx);
  }());
}

absl::Status DirCacheFS::BeginWriting(InodeId id) {
  open_for_write_.insert(id);
  // A removed object has no row to mark (see Setattr); being in
  // open_for_write_ still gives its attribute replies a zero timeout.
  if (removed_.Contains(id)) return absl::OkStatus();
  // Its last FORGET looks at it again (see ReconcileWritten); the held
  // descriptor comes at its last close.
  written_.Add(id);
  // Ends right away: for as long as the open lasts, open_for_write_ (not an
  // in-flight mutation) is what keeps the attributes unknown (see
  // RefreshAttrs), and the kernel itself removes
  // security.capability through the mount before any write. The copy a
  // read-only open's hold keeps goes in the same phase 1 (FOpenW).
  return BeginWrites(ctx_, id,
                     SideEffectXattrs{.changed = kXattrsRemovedByWrite})
      .status();
}

void DirCacheFS::DropKernelAttrs(std::span<const InodeId> ids,
                                 std::string_view op) const {
  for (InodeId id : ids) {
    if (absl::Status dropped = ctx_.kernel_cache->DropAttributes(id);
        !dropped.ok()) {
      // A handler runs only after INIT, and an inode the kernel does not
      // hold is no failure (SessionLoop::DropAttributes), so the one cause
      // is a connection aborted (EINVAL), which fails every later request
      // too; any failure is still an error dcfs produced, at ERROR, as a
      // failed reply is (FuseRequest::ReplyFailureAndLogIfNotOk).
      LOG(ERROR) << op << ": the drop of inode " << id
                 << "'s cached attributes failed with " << dropped
                 << "; the kernel may keep the old attributes unless the "
                    "connection was aborted";
    }
  }
}

void DirCacheFS::EndWriting(InodeId id) {
  EndWrites(ctx_, id);
  open_for_write_.erase(id);
}

void DirCacheFS::EndFailedWriter(InodeId id, BackingFile &file) {
  if (!adopted_.contains(id)) EndWriting(id);
  file.DropWriterState();
}

void DirCacheFS::NoteXattrRemoved(InodeId id, std::string_view name) {
  auto it = backing_files_.find(id);
  if (name != kCapabilityXattr || it == backing_files_.end() ||
      it->second.writable_refs == 0) {
    return;
  }
  it->second.capability_removed = true;
}

namespace {

// Whether `status` is a read of an xattr that raced with a writer: ERANGE
// from a sizing and a read that disagree (getxattr(2)). An ordinary writer
// causes it, so it is not logged as an error.
bool IsXattrRace(const absl::Status &status) {
  return GetErrnoFromStatus(status).value_or(0) == ERANGE;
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

void DirCacheFS::ResolveSideEffectXattrs(
    InodeId id, std::span<const std::string_view> names,
    absl::optional_ref<const FileDescriptor> fd, std::string_view op) {
  for (std::string_view name : names) {
    NoteXattrReadFailure(op, id, name,
                         RefreshXattr(ctx_, id, name, fd).status());
  }
}

struct statx DirCacheFS::AttrChangePhase3(
    Mutation &mutation, InodeId id, absl::optional_ref<const FileDescriptor> fd,
    std::span<const std::string_view> xattrs, std::string_view op) {
  // Open for writing, with no side-effect xattr to read back: the
  // attributes are all phase 3 would record, and WriteAttrs keeps them
  // unknown while the open lasts (BeginWriting), so the record would store
  // values nothing reads as current. No transaction: the row is dirty since
  // phase 1 and stays unknown, as a crash right now would leave it
  // (formal/dcfs_atime.tla: FSetRecordsNothing). The statx is still made,
  // for the reply.
  if (xattrs.empty() && open_for_write_.contains(id)) {
    std::vector<AttrsRead> reads;
    ReadAttrs(id, fd, op, reads);
    mutation.End();
    if (reads.empty()) return {};
    return reads.front().stx;
  }
  return AttrChangePhase3(mutation, id, fd, xattrs, op,
                          [] { return absl::OkStatus(); });
}

struct statx DirCacheFS::AttrChangePhase3(
    Mutation &mutation, InodeId id, absl::optional_ref<const FileDescriptor> fd,
    std::span<const std::string_view> xattrs, std::string_view op,
    absl::FunctionRef<absl::Status()> own) {
  // The reads, with the mutation in flight (the model's A_dstat).
  std::vector<AttrsRead> reads;
  ReadAttrs(id, fd, op, reads);
  std::vector<XattrRead> values;
  for (std::string_view name : xattrs) {
    absl::StatusOr<std::optional<std::string>> value =
        ReadPhase3Xattr(ctx_, id, name, fd);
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

bool DirCacheFS::SyncDue(absl::Time now) const {
  // docs/rules/design/dirty-row-no-sooner.md (formal/durability.tla's
  // RowDue): a row drives a syncfs only once the kernel would have written
  // its state back by itself. A mutation's row once older than
  // vm.dirty_expire_centisecs; atime-only rows (step 23.8) once older than
  // the dirtytime expiry: before that a syncfs would force the write-back
  // lazytime defers.
  const WritebackSettings &kernel = ctx_.writeback;
  return (ctx_.dirty.any && now - ctx_.dirty.any_since >= kernel.expiry) ||
         (ctx_.dirty.atime &&
          now - ctx_.dirty.atime_since >= kernel.atime_expiry);
}

void DirCacheFS::MaybeSyncNow() {
  const absl::Time now = ctx_.clock->TimeNow();
  const WritebackSettings &kernel = ctx_.writeback;
  // formal/durability.tla's PointDue. A period of zero turns the kernel's
  // periodic writeback off, and dcfs's periodic sync point with it (russ,
  // 2026-12-18: "No periodic sync"): then one runs only for a due row, and
  // at most once an expiry, so that a syncfs that failed, which leaves the
  // rows as old as they were, is not tried again at every request. With an
  // expiry of zero that spaces nothing: after a failure the next waits for
  // a new dirty row (Context::dirty.seq). Either way a clock decides
  // only how often a failing backing is asked again, not what is durable.
  bool due = kernel.period > absl::ZeroDuration()
                 ? now - last_sync_ >= kernel.period
                 : SyncDue(now) && now - last_sync_ >= kernel.expiry &&
                       (kernel.expiry > absl::ZeroDuration() ||
                        failed_at_seq_ != ctx_.dirty.seq);
  if (!due) return;
  last_sync_ = now;
  SweepPins();
  // With no row due no backing syscall is made: the disks may be spun
  // down.
  // Counted before the syncfs: a row added during it (a cold open's) is a
  // new one, which a failure must not hide.
  uint64_t seq_before = ctx_.dirty.seq;
  // Only a sync point that ran says whether syncing fails: one not due (a
  // raised vm.dirty_expire_centisecs, with a period) leaves the last
  // failure standing, so the next failure is still a repeat
  // (WarnFailedSync). With no period it cannot happen: `due` needs SyncDue.
  if (SyncDue(now)) {
    absl::Status synced = SyncBacking(ctx_);
    // Safe to carry on: the dirty entries stay, and only cost a larger
    // re-read after a crash.
    if (!synced.ok()) WarnFailedSync(now, synced);
    if (synced.ok()) last_good_sync_ = now;
    failed_at_seq_ = synced.ok() ? std::nullopt : std::optional(seq_before);
  }
  // The durable point comes after the backing half, so that it covers the
  // dirty set's clearing too, and after the request's reply
  // (FinishSyncPoint), so that no request waits for it (step 25.28b).
  durable_point_due_ = true;
}

absl::Status DirCacheFS::SyncNow() {
  // Unconditional, unlike MaybeSyncNow's backing half: a change written
  // through a passthrough file, or by a write the daemon served, may have no
  // due row (or none at all, once its row was cleared while the file stayed
  // open), and its pages are the backing's, which only a syncfs makes
  // durable. The periodic clock (last_sync_) is left alone: this point
  // answers a program, and the next periodic one comes when it would have.
  absl::Time now = ctx_.clock->TimeNow();
  uint64_t seq_before = ctx_.dirty.seq;
  // Quiet as a periodic point is: its success at VLOG, its failure through
  // WarnFailedSync (a line a minute while it fails the same way), so that a
  // program that asks again and again does not flood the log. A success
  // resets what the warning counts from, as a periodic point's does.
  absl::Status synced = SyncBacking(ctx_, SyncPointLog::kVerbose);
  if (!synced.ok()) {
    WarnFailedSync(now, synced);
    failed_at_seq_ = seq_before;
    return synced;
  }
  last_good_sync_ = now;
  failed_at_seq_ = std::nullopt;
  // As FinishSyncPoint's: nothing repairs it, and the run ends.
  absl::Status durable = MakeCacheDurable();
  LOG_IF(ERROR, !durable.ok())
      << "DCFS_IOC_SYNC: fsync of the cache's WAL failed; dcfs discards the "
         "cache and stops: "
      << durable;
  return durable;
}

void DirCacheFS::WarnFailedSync(absl::Time now, const absl::Status &failed) {
  // failed_at_seq_ still says whether the last sync point failed. A
  // failure of another errno than the last line's is a new cause (a write
  // error that then makes the filesystem go read-only: fault_shutdown_test's
  // read-only case), so it is logged too.
  int err = StatusToErrno(failed);
  bool repeat = failed_at_seq_.has_value() && err == last_sync_warning_errno_;
  if (repeat &&
      !MayLogAgain(now, kFailedSyncWarningInterval, last_sync_warning_)) {
    return;
  }
  last_sync_warning_ = now;
  last_sync_warning_errno_ = err;
  // The ages below are never negative: MaybeSyncNow runs a sync point only
  // at a `now` no earlier than last_sync_, which is no earlier than
  // started_ (its first value) and than any last_good_sync_ (a past value
  // of it); a clock set back holds sync points off until it catches up.
  absl::StatusOr<int64_t> rows = CountDirtyRows(ctx_);
  std::string kept = rows.ok()
                         ? absl::StrCat("keeping ", *rows, " dirty rows")
                         : absl::StrCat("keeping the dirty rows (not counted: ",
                                        rows.status().ToString(), ")");
  std::string since =
      last_good_sync_.has_value()
          ? absl::StrCat("the last sync point that succeeded was ",
                         absl::FormatDuration(now - *last_good_sync_), " ago")
          : absl::StrCat("no sync point has succeeded since the start ",
                         absl::FormatDuration(now - started_), " ago");
  LOG(WARNING) << "periodic sync of the backing filesystems failed, " << kept
               << "; " << since
               << " (while it fails the same way, at most one such line a "
                  "minute): "
               << failed;
}

absl::Status DirCacheFS::MakeCacheDurable() {
  // A held failure first: a COMMIT that failed and rolled back may leave
  // the data version where the last durable point found it.
  RETURN_IF_ERROR(ctx_.db.StorageFailure());
  ASSIGN_OR_RETURN(bool committed, ctx_.db.CommittedSinceDurable());
  if (!committed) return absl::OkStatus();
  RETURN_IF_ERROR(ctx_.db.MakeDurable());
  // Model: CacheDurable.
  ctx_.events->CacheMadeDurable(ctx_);
  return absl::OkStatus();
}

void DirCacheFS::NoteBackingAccess(std::string_view what, absl::Time at) {
  const absl::Duration idle = at - last_backing_access_;
  last_backing_access_ = at;
  if (idle > kIdleThreshold && idle != absl::InfiniteDuration()) {
    LOG(INFO) << "first backing access after "
              << absl::FormatDuration(absl::Trunc(idle, absl::Seconds(1)))
              << " idle (" << what << ")";
  }
}

void DirCacheFS::FinishSyncPoint() {
  if (!durable_point_due_) return;
  durable_point_due_ = false;
  absl::Status durable = MakeCacheDurable();
  // Nothing repairs this: Linux reports a writeback error to one fsync only
  // (Documentation/filesystems/vfs.rst:718, Linux v7.3-rc7), and the pages
  // it could not write may never reach the disk (fs/ext4/page-io.c:114 and
  // :137, Linux v7.3-rc7), so SQLite's recovery would stop at the gap. The
  // connection holds the failure (sqlite3::Connection::MakeDurable), and
  // the cache's poison follows: the session loop serves nothing more
  // (main.cc's end check) and the daemon renames the cache aside and ends.
  LOG_IF(ERROR, !durable.ok())
      << "sync point: fsync of the cache's WAL failed; dcfs discards the "
         "cache and stops: "
      << durable;
}

absl::StatusOr<NewChild> DirCacheFS::CreateChild(
    InodeId parent, std::string_view name,
    absl::FunctionRef<absl::Status(const FileDescriptor &parent_fd)> do_create,
    bool open_for_write) {
  // Missing row -> ESTALE; see RequireAttr().
  ASSIGN_OR_RETURN(CachedAttr parent_attr, RequireAttr(parent));

  // Phase 1: mark (parent, name) unknown before touching the backing
  // filesystem, so a crash between here and phase 3 leaves "unknown"
  // (resolved on the next lookup) rather than stale; every other name of
  // `parent` keeps its state. Also marks `parent`'s attributes unknown
  // (refreshed below).
  std::vector<std::string> names = {std::string(name)};
  ASSIGN_OR_RETURN(Mutation mutation, BeginCreate(ctx_, parent, name));
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted =
          CheckInterrupted(ctx_, InterruptionPoint("a create's syscall"));
      !interrupted.ok()) {
    mutation.End();
    return interrupted;
  }

  // Phase 2: the op-specific backing syscall, against a parent fd opened
  // once and shared with phase 3 below. On failure (EEXIST, ENOENT, ...)
  // `name` is re-resolved from the backing filesystem before the error is
  // returned, so phase 1's "unknown" doesn't linger on a name nothing else
  // is going to change -- e.g. a failed mkdir of an already-existing
  // directory must not leave that directory's own ".." unresolvable.
  ASSIGN_OR_RETURN(FileDescriptor parent_fd,
                   OpenNode(ctx_, parent, O_RDONLY | O_DIRECTORY));
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status created = do_create(parent_fd);
  // Model: CreateSyscall.
  ctx_.events->MutationSyscall(ctx_, created);
  if (!created.ok()) {
    mutation.End();
    RETURN_IF_ERROR(ReresolveAfterFailure(parent, names));
    return created;
  }

  // Phase 3, one transaction (row F1513; RecordNewChild): the new
  // child and `parent`'s attributes, the dentry and the attributes only if
  // this mutation Owns `parent`. The object now exists, but the reply must
  // name it by a row, so a failure to record it is the one phase-3 failure
  // still replied: as EEXIST (CreatedButNotCompleted; the name stays
  // unknown, and the next lookup finds the object). A failure of the
  // parent's attributes alone is logged, not replied (audit-races F7).
  bool probed = false;
  absl::StatusOr<NewChild> child =
      RecordNewChild(ctx_, mutation, parent, parent_attr.device, parent_fd,
                     name, open_for_write, &probed);
  mutation.End();
  // The create changed `parent` (its modify fields, and its link count for
  // a directory), which the kernel marks stale without moving its
  // attr_version on a success, and not at all on an error reply
  // (fs/fuse/dir.c: create_new_entry, fuse_create_open, fuse_dir_changed,
  // Linux v7.3-rc7): dropped, after phase 3, success or not
  // (formal/kcache.tla's drop_after_change and error_paths).
  DropKernelAttrs(std::to_array({parent}), "create");
  if (!child.ok()) {
    // A probe that found the name gone again (ENOENT, before any statx saw
    // the object) is replied as it is: the kernel's negative entry is then
    // right, and EEXIST would not be true.
    if (!probed && GetErrnoFromStatus(child.status()).value_or(0) == ENOENT) {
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
    if (!probed) {
      return CreatedButNotCompleted(parent, name,
                                    absl::StatusBuilder(child.status())
                                        << "while probing the new child");
    }
    return CreatedButNotCompleted(parent, name, child.status());
  }
  return child;
}

absl::Status DirCacheFS::Getattr(FuseRequest &req, fuse_ino_t ino,
                                 fuse_file_info *fi) {
  if (InodeId id = static_cast<InodeId>(ino); removed_.Contains(id)) {
    ASSIGN_OR_RETURN(ReplyAttr reply, RequireAttrOrRemoved(id));
    ASSIGN_OR_RETURN(struct stat st, StatOf(reply));
    return req.ReplyAttr(st, ReplyTimeoutFor(id, reply));
  }
  // A placeholder made for a nodeid the kernel holds no counted lookup of
  // goes again (a pin stays).
  absl::Cleanup settle = [&] { SettlePlaceholder(static_cast<InodeId>(ino)); };
  // An interruption point before the refresh, if one is needed
  // (formal/dcfs.tla's Interrupt at GA_stat).
  ASSIGN_OR_RETURN(fuse_entry_param entry,
                   EntryFor(static_cast<InodeId>(ino),
                            InterruptionPoint("a getattr's refresh")));
  return req.ReplyAttr(entry.attr, absl::Seconds(entry.attr_timeout));
}

namespace {

// A SETATTR that removes privilege (FUSE_SET_ATTR_KILL_PRIV) clears what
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
                                   int to_set, const StatFields &st,
                                   Credentials &caller) {
  if ((to_set & FUSE_SET_ATTR_KILL_PRIV) == 0) return absl::OkStatus();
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

// A SETATTR that runs a chown (RunsAChown) runs it with CAP_FSETID
// exactly where the caller holds it over the inode, as a native chown asks
// (fs/attr.c:setattr_should_drop_sgid (Linux v7.3-rc7)).
absl::Status SetCapFsetidForChown(const FuseRequest &req, const ProcDir &proc,
                                  int to_set, const StatFields &st,
                                  Credentials &caller) {
  if (!RunsAChown(to_set)) return absl::OkStatus();
  return SetCapFsetidWrtInode(req, proc, st, caller);
}

// A setxattr of the access ACL runs with CAP_FSETID exactly where the caller
// holds it over the inode, as a native one asks: the backing filesystem
// clears setgid for a caller outside the file's group without it
// (fs/posix_acl.c:posix_acl_update_mode (Linux v7.3-rc7);
// SetXattr). The FUSE side's own verdict,
// FUSE_SETXATTR_ACL_KILL_SGID, needs FUSE_SETXATTR_EXT, which libfuse 3.18.2
// would not hand over (lib/fuse_lowlevel.c:_do_setxattr; kernel_facts_test's
// FuseAclFactsTest). No other xattr's set changes the mode.
absl::Status SetCapFsetidForAcl(const FuseRequest &req, const ProcDir &proc,
                                std::string_view name, const StatFields &st,
                                Credentials &caller) {
  if (name != kAclAccessXattr) return absl::OkStatus();
  return SetCapFsetidWrtInode(req, proc, st, caller);
}

}  // namespace

absl::Status DirCacheFS::Setattr(FuseRequest &req, fuse_ino_t ino,
                                 struct stat *attr, int to_set,
                                 fuse_file_info *fi) {
  InodeId id = static_cast<InodeId>(ino);
  if (IsStub(id)) return RefuseStub(req, id, "setattr");
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  // Whether the REMOVEXATTR of security.capability came right before this
  // SETATTR (BackingFile::capability_removed): consumed by this SETATTR,
  // whatever it sets.
  auto backing_it = backing_files_.find(id);
  bool capability_removed =
      backing_it != backing_files_.end() &&
      std::exchange(backing_it->second.capability_removed, false);
  // A SETATTR that sets nothing is a chown(path, -1, -1) or the kernel's
  // privilege removal before a write (fuse_setattr drops the mode under
  // FUSE_CAP_HANDLE_KILLPRIV_V2, fs/fuse/dir.c:2340-2342 (Linux v7.3-rc7)),
  // which always comes while the file is open for writing; then it is
  // taken for the second (docs/design.md, "Caller credentials").
  bool write_removal = SetsNothing(to_set) && open_for_write_.contains(id);
  // Only a write's removal right after the kernel took security.capability
  // away may come from a writer holding CAP_FSETID, whose bits stay: the
  // SETATTR is answered as a GETATTR. docs/design.md ("Caller credentials",
  // "Setuid and setgid on writes") says why, and what a chown(path, -1, -1)
  // taken for it costs.
  if (write_removal && capability_removed) {
    ASSIGN_OR_RETURN(bool writer_keeps_bits,
                     req.CallerHasCapFsetid(opts_.proc_dir));
    if (writer_keeps_bits) return Getattr(req, ino, fi);
  }
  // Any other write's removal is a writer's without CAP_FSETID: setuid and
  // setgid go as its write would take them, not by a chown, which a
  // non-owner may not make.
  if (write_removal) to_set |= FUSE_SET_ATTR_KILL_PRIV;
  // A truncate carries FATTR_KILL_SUIDGID (libfuse's FUSE_SET_ATTR_KILL_SUID)
  // exactly when the caller lacks CAP_FSETID, the kernel's own
  // capable(CAP_FSETID) (fuse_do_setattr, fs/fuse/dir.c:2241-2243 (Linux
  // v7.3-rc7)): then setuid and setgid go as that caller's write would take
  // them, whatever its uid. The truncate itself keeps them
  // (SetAttr runs it with CAP_FSETID).
  constexpr int kTruncateKill = FUSE_SET_ATTR_SIZE | FUSE_SET_ATTR_KILL_SUID;
  if ((to_set & kTruncateKill) == kTruncateKill) {
    to_set |= FUSE_SET_ATTR_KILL_PRIV;
  }
  if (auto it = removed_.Find(id); it != removed_.end()) {
    return SetattrRemoved(req, id, it->second.fd, *attr, to_set, caller);
  }

  // Confirm this nodeid still has a row before changing anything (a
  // missing row is a stale nodeid: ESTALE, see RequireAttr). `fi` is not
  // consulted: identity here is by inode, not by whichever handle the
  // kernel happened to pass, and SetAttr reopens the inode by
  // handle for whatever access each change needs (even when this inode has
  // a shared, possibly O_RDWR, backing fd open).
  ASSIGN_OR_RETURN(CachedAttr current, RequireAttr(id));
  RETURN_IF_ERROR(
      SetCapFsetidOverInode(req, opts_.proc_dir, to_set, current.st, caller));
  RETURN_IF_ERROR(
      SetCapFsetidForChown(req, opts_.proc_dir, to_set, current.st, caller));

  // Phase 1 of the write-through rule (see backing.cc's file comment):
  // mark the cached attributes, and the xattrs the backing filesystem
  // changes as a side effect, unknown before the syscall(s) below, so a
  // crash before phase 3 leaves "unknown" -- repopulated on the next
  // access -- rather than ever reporting stale data as current.
  std::vector<std::string_view> read_back;
  const SideEffectXattrs side_effects{.changed = XattrsChangedBySetattr(to_set),
                                      .removed = XattrsRemovedBySetattr(to_set),
                                      .forgotten = &read_back};
  // An explicit access time on a directory or symlink replaces the stamp
  // dcfs keeps in the cache for it, earlier or not: phase 1 drops it with
  // the attributes it makes unknown (BeginAtimeSet), so that whatever phase
  // 3 does (it may roll back), the next record of the attributes is the
  // backing filesystem's (a kept stamp would win over an earlier explicit
  // time: kKeepStamp). Where the backing did not change (the syscall
  // failed, or never ran), restore_stamp puts it back.
  bool sets_atime =
      (to_set & (FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_ATIME_NOW)) != 0;
  ASSIGN_OR_RETURN(Mutation mutation,
                   sets_atime ? BeginAtimeSet(ctx_, id, side_effects)
                              : BeginAttrChange(ctx_, id, side_effects));
  // The stamp put back after a set that changed nothing (`current`: the
  // row before phase 1). Best effort, as the refresh it comes with: if it
  // fails, the row records the backing's earlier access time, an advance
  // dcfs had recorded lost, never a later time than the backing's. A crash
  // after phase 1's durable drop, before the syscall, loses it the same
  // way, as a power loss loses any cache-only stamp.
  auto restore_stamp = [&] {
    if (!sets_atime || !current.times.has_value()) return;
    NoteBestEffort("restore of the access-time stamp after a failed set",
                   RestoreAtimeStamp(ctx_, id, current.times->atime));
  };
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted =
          CheckInterrupted(ctx_, InterruptionPoint("a setattr's syscall"));
      !interrupted.ok()) {
    mutation.End();
    restore_stamp();
    return interrupted;
  }

  // Phase 2: the syscall(s) themselves.
  ctx_.events->MutationSyscallStarting(ctx_);
  bool changed = false;
  absl::Status set_status = SetAttr(ctx_, caller, id, *attr, to_set, &changed);
  // Model: AttrChangeSyscall.
  ctx_.events->MutationSyscall(ctx_, set_status);
  if (!set_status.ok()) {
    mutation.End();
    restore_stamp();
    return AfterFailedSet(id, std::move(set_status), changed);
  }

  // Phase 3, at most one transaction (row F1513; AttrChangePhase3), then
  // the reply; a failure is logged, never replied (audit-races F7).
  struct statx stx =
      AttrChangePhase3(mutation, id, OpenFdOf(id), read_back, "Setattr");
  return ReplyAfterSet(req, id, stx);
}

absl::Status DirCacheFS::ReplyAfterSet(FuseRequest &req, InodeId id,
                                       const struct statx &stx) {
  absl::StatusOr<fuse_entry_param> entry = EntryAfterPhase2(id, stx);
  if (!entry.ok()) return DropAfterChange(id, "Setattr", entry.status());
  return req.ReplyAttr(entry->attr, absl::Seconds(entry->attr_timeout));
}

absl::Status DirCacheFS::DropAfterChange(InodeId id, std::string_view op,
                                         absl::Status status) const {
  // The kernel keeps what it cached on an error reply but EINTR
  // (fs/fuse/dir.c: fuse_do_setattr, fuse_link, Linux v7.3-rc7), so an
  // error replied after the backing changed `id` drops it first
  // (formal/kcache.tla's error_paths).
  DropKernelAttrs(std::to_array({id}), op);
  return status;
}

absl::Status DirCacheFS::AfterFailedSet(InodeId id, absl::Status set_status,
                                        bool changed) {
  // Best effort: refresh right away rather than leaving the row "unknown"
  // until whatever the next access happens to be, but a failure here must
  // never shadow `set_status`, which is what actually gets reported.
  // (A side-effect xattr stays unknown, for its next reader.)
  NoteBestEffort("refresh after a failed set", RefreshAttrs(ctx_, id));
  // A step changed the object before a later one failed: the kernel keeps
  // what it cached on an error reply (fs/fuse/dir.c:fuse_do_setattr, Linux
  // v7.3-rc7), so it is dropped, after the refresh (formal/kcache.tla's
  // error_paths).
  if (changed) DropKernelAttrs(std::to_array({id}), "Setattr");
  return set_status;
}

absl::Status DirCacheFS::SetattrRemoved(FuseRequest &req, InodeId id,
                                        const FileDescriptor &fd,
                                        const struct stat &attr, int to_set,
                                        Credentials &caller) {
  // No phase 1 or 3: nothing about a removed object is cached, in the
  // database or in the record (whose every read goes to the descriptor), so
  // there is nothing to mark unknown or record, and a crash loses nothing
  // that could be stale (the record is in memory only).
  ASSIGN_OR_RETURN(ReplyAttr before, RequireAttrOrRemoved(id));
  RETURN_IF_ERROR(SetCapFsetidOverInode(req, opts_.proc_dir, to_set,
                                        before.attr.st, caller));
  RETURN_IF_ERROR(SetCapFsetidForChown(req, opts_.proc_dir, to_set,
                                       before.attr.st, caller));
  BackingCall("SetAttrFd");
  bool changed = false;
  if (absl::Status set = SetAttrFd(caller, fd, attr, to_set, &changed);
      !set.ok()) {
    // As AfterFailedSet's.
    if (changed) DropKernelAttrs(std::to_array({id}), "Setattr");
    return set;
  }
  absl::StatusOr<ReplyAttr> fresh = RequireAttrOrRemoved(id);
  absl::StatusOr<struct stat> st =
      fresh.ok() ? StatOf(*fresh) : absl::StatusOr<struct stat>(fresh.status());
  if (!st.ok()) return DropAfterChange(id, "Setattr", st.status());
  return req.ReplyAttr(*st, ReplyTimeoutFor(id, *fresh));
}

absl::Status DirCacheFS::Lookup(FuseRequest &req, fuse_ino_t parent_ino,
                                std::string_view name) {
  InodeId parent = static_cast<InodeId>(parent_ino);

  // "." and "..": an interruption point before a refresh, if one is
  // needed (for ".", formal/dcfs.tla's Interrupt at GA_stat), and before
  // ParentOf's backing reads.
  if (name == "." && IsSubvolumeStub(parent)) {
    ASSIGN_OR_RETURN(fuse_entry_param entry, SubvolumeEntry(parent));
    return ReplyEntry(req, entry);
  }
  if (name == ".") {
    ASSIGN_OR_RETURN(
        fuse_entry_param entry,
        EntryFor(parent, InterruptionPoint("a lookup of \".\"'s refresh")));
    return ReplyEntry(req, entry);
  }
  if (IsStub(parent)) {
    if (name != "..") return RefuseStub(req, parent, "lookup");
    // A subvolume's row is gone after a wipe: its ".." is found again from
    // its tree id (the kernel reconnecting a directory decoded from a
    // handle, fs/exportfs/expfs.c:reconnect_path).
    if (IsSubvolumeStub(parent) &&
        absl::IsNotFound(GetSubvolume(ctx_, parent).status())) {
      ASSIGN_OR_RETURN(
          InodeId up,
          SubvolumeParent(ctx_, parent,
                          InterruptionPoint("a subvolume's parent")));
      ASSIGN_OR_RETURN(
          fuse_entry_param entry,
          EntryFor(up, InterruptionPoint("a lookup of \"..\"'s refresh")));
      return ReplyEntry(req, entry);
    }
    RETURN_IF_ERROR(RequireAttr(parent).status());  // ESTALE if gone
    ASSIGN_OR_RETURN(SubvolumeRow stub, GetSubvolume(ctx_, parent));
    ASSIGN_OR_RETURN(
        fuse_entry_param entry,
        EntryFor(stub.parent,
                 InterruptionPoint("a lookup of \"..\"'s refresh")));
    return ReplyEntry(req, entry);
  }
  if (name == "..") {
    ASSIGN_OR_RETURN(
        InodeId up,
        ParentOf(ctx_, parent, InterruptionPoint("a directory's parent")));
    ASSIGN_OR_RETURN(
        fuse_entry_param entry,
        EntryFor(up, InterruptionPoint("a lookup of \"..\"'s refresh")));
    return ReplyEntry(req, entry);
  }

  ASSIGN_OR_RETURN(LookupResult result, LookupOrPopulate(ctx_, parent, name));
  if (result.kind == LookupResult::Kind::kNegative) {
    return req.ReplyNegativeEntry(kKernelCacheTimeout);
  }
  // LookupOrPopulate never returns kUnknown -- it always resolves to a
  // positive entry, a (possibly freshly-cached) negative one, or a refused
  // boundary with its stub (EntryFor answers a stub from its row).
  RET_CHECK_NE(result.kind, LookupResult::Kind::kUnknown);
  // A lookup of a placeholder's name makes a new one, as btrfs makes one at
  // each lookup that finds no dentry of it (PlaceholderAttr). It replaces
  // the one the kernel holds only once its reply reaches the kernel: a
  // failed lookup leaves the held one, as btrfs does.
  if (IsPlaceholderStub(result.id)) remaking_placeholder_ = result.id;
  // A mountpoint's name (the mount's path walk looks it up): its empty
  // directory (EntryFor).
  if (parent == kRootInode) {
    RETURN_IF_ERROR(NoteMountpoint(ctx_, name, result.id));
  }
  absl::Cleanup remade = [&] {
    remaking_placeholder_.reset();
    remade_placeholder_.reset();
  };
  ASSIGN_OR_RETURN(fuse_entry_param entry, EntryFor(result.id));
  RETURN_IF_ERROR(ReplyEntry(req, entry));
  if (remade_placeholder_.has_value()) {
    placeholders_.insert_or_assign(result.id, *std::move(remade_placeholder_));
  }
  return absl::OkStatus();
}

namespace {

// Takes `n` of the kernel's lookups of `id` off `lookups`; returns whether
// that was its last one.
bool DropLookups(absl::flat_hash_map<InodeId, uint64_t> &lookups, InodeId id,
                 uint64_t n) {
  auto it = lookups.find(id);
  if (it == lookups.end() || it->second < n) {
    // dcfs counted fewer lookups than the kernel holds: some reply that
    // handed out `id` was not counted. A removed record for it may then
    // go too early (its last references get ESTALE), never too late.
    LOG(ERROR) << "FORGET of " << n << " lookups of nodeid " << id
               << ", but only " << (it == lookups.end() ? 0 : it->second)
               << " counted";
    if (it != lookups.end()) lookups.erase(it);
    return true;
  }
  it->second -= n;
  if (it->second > 0) return false;
  lookups.erase(it);
  return true;
}

}  // namespace

void DirCacheFS::ReconcileWritten(std::span<const InodeId> ids) {
  // See design.md "mmap after close" (held-fd workaround).
  //
  // First each file alone: its held descriptor, its statx through it (no
  // disk), and whether anything needs recording. A file nothing stored to
  // since its last writable release is recorded by a fill alone. Then one
  // phase 1 for all the others (one transaction, durable unless all were
  // durably dirty already: review M-1), then each refresh. The held
  // descriptors stay open until their refresh; every inode of a batch is
  // distinct (the kernel forgets each once, and written_ holds each once).
  // Each leaves written_ before its record, which is then current.
  struct Changed {
    InodeId id;
    std::optional<FileDescriptor> held;
    bool fresh;  // `held`'s statx succeeded: refresh through it.
  };
  std::vector<Changed> changed;
  // A file nothing stored to since its release: the snapshot taken before
  // its statx, and the statx, recorded as one fill (FillAttrsFromStatx).
  struct Unchanged {
    InodeId id;
    FillSnapshot snapshot;
    struct statx fresh;
  };
  std::vector<Unchanged> unchanged;
  for (InodeId id : ids) {
    if (!written_.Contains(id)) continue;
    std::optional<WrittenFiles::StoreFields> released = written_.ReleasedOf(id);
    std::optional<FileDescriptor> held = written_.Take(id);
    // Still open (the kernel cannot have forgotten it then, but DESTROY
    // comes regardless): its attributes are served from its shared
    // descriptor, and its last release records them (it has left
    // written_).
    if (HasOpenFiles(id)) continue;
    absl::StatusOr<CachedAttr> cached = GetAttr(ctx_, id);
    if (!cached.ok()) {
      // NotFound: gone already (invalidated, or deleted with its last
      // link).
      if (!absl::IsNotFound(cached.status())) {
        LOG(ERROR) << "could not read the cached attributes of written "
                   << "inode " << id
                   << " to reconcile them: " << cached.status();
      }
      continue;
    }
    std::optional<struct statx> fresh;
    FillSnapshot snapshot{};
    if (held.has_value()) {
      // The held descriptor is the object itself (it pins it: no recycled
      // inode number to check for), and the statx touches no disk.
      snapshot = BeginFill(ctx_);
      BackingCall("StatFd");
      absl::StatusOr<struct statx> stx = StatFd(*held);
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
      LogPhase3Failure("FORGET reconciliation", ForgetRemoved(id));
      continue;
    }
    // What a store through a mapping changes: the size (not past EOF, but
    // the file may have been truncated or written before the last close),
    // the blocks it allocates, mtime and ctime. The times are the fields'.
    // A statx time that is no time is no answer, as the failed statx above
    // is: the row goes unknown below, nothing of it cached.
    std::optional<StatxTimeSet> times;
    if (fresh.has_value()) {
      times = StatxTimes(*fresh);
      if (!times.has_value()) {
        // Logged as every reply path's is.
        LogBadTimes(id, WithStatx(*cached, *fresh));
        fresh = std::nullopt;
      }
    }
    // A current row is one whose open failed after BeginWriting (no write
    // came). Every other is unknown (MayStoreUnseen) and is compared with
    // what its last writable release read, when its row was durably dirty
    // (BeginWriting; a sync point keeps a writer's row): unchanged, a fill
    // records them (the common case: no mapping outlived the open).
    if (fresh.has_value() && cached->valid) {
      if (static_cast<uint64_t>(cached->st.st_size) == fresh->stx_size &&
          static_cast<uint64_t>(cached->st.st_blocks) == fresh->stx_blocks &&
          cached->times.has_value() && cached->times->mtime == times->mtime &&
          cached->times->ctime == times->ctime) {
        continue;
      }
    } else if (fresh.has_value() && released.has_value() &&
               *released == WrittenFiles::StoreFields::Of(*fresh)) {
      // `held` closes here: the fill below needs no descriptor.
      unchanged.push_back(
          Unchanged{.id = id, .snapshot = snapshot, .fresh = *fresh});
      continue;
    }
    changed.push_back(
        Changed{.id = id, .held = std::move(held), .fresh = fresh.has_value()});
  }
  for (const Unchanged &u : unchanged) {
    if (absl::Status refreshed =
            FillAttrsFromStatx(ctx_, u.id, u.snapshot, u.fresh);
        !refreshed.ok() && !absl::IsNotFound(refreshed)) {
      LOG(ERROR) << "could not record the attributes of written inode " << u.id
                 << ", leaving them unknown: " << refreshed;
    }
  }
  if (changed.empty()) return;
  // Phase 1, as for a setattr: the attributes unknown and the inodes
  // durably dirty before anything new is recorded. There is no syscall of
  // its own (the stores already happened); phase 3 is the refresh, an
  // ordinary fill after the mutation's end, through the held descriptor.
  // Without one (or if its statx failed) the attributes stay unknown, for
  // the next access to re-read.
  std::vector<InodeId> changed_ids;
  changed_ids.reserve(changed.size());
  for (const Changed &c : changed) changed_ids.push_back(c.id);
  absl::StatusOr<Mutation> mutation = BeginAttrChanges(ctx_, changed_ids);
  if (!mutation.ok()) {
    LOG(ERROR) << "could not begin reconciling the attributes of "
               << changed.size() << " written inode(s) (the first "
               << changed.front().id
               << "), leaving them as they are: " << mutation.status();
    return;
  }
  mutation->End();
  for (const Changed &c : changed) {
    if (!c.fresh) continue;
    if (absl::Status refreshed = RefreshAttrsFromFd(ctx_, c.id, *c.held);
        !refreshed.ok() && !absl::IsNotFound(refreshed)) {
      LOG(ERROR) << "could not record the reconciled attributes of "
                 << "written inode " << c.id
                 << ", leaving them unknown: " << refreshed;
    }
  }
}

void DirCacheFS::Forget(FuseRequest &req, fuse_ino_t ino, uint64_t nlookup) {
  InodeId id = static_cast<InodeId>(ino);
  // The last FORGET of a removed object closes its descriptor, which lets
  // the backing filesystem free it; that of a file written during this run
  // reconciles its attributes (see ReconcileWritten).
  // See design.md "mmap after close" (held-fd workaround).
  if (DropLookups(lookups_, id, nlookup)) {
    ForgetRecord(id);
    placeholders_.erase(id);
    const InodeId ids[] = {id};
    ReconcileWritten(ids);
    bad_time_warned_.erase(id);
  }
  NoteLifetime(id, LifetimeStep::kForgot, nlookup);
  // forget/forget_multi have no error reply: fuse_reply_none is the only
  // valid one.
  req.ReplyNone();
}

void DirCacheFS::ForgetMulti(FuseRequest &req,
                             std::span<const fuse_forget_data> forgets) {
  // The batch's written files are reconciled together: one phase 1 for
  // all that need one (see ReconcileWritten).
  std::vector<InodeId> forgotten;
  std::vector<InodeId> dropped;
  for (const fuse_forget_data &forget : forgets) {
    InodeId id = static_cast<InodeId>(forget.ino);
    if (DropLookups(lookups_, id, forget.nlookup)) {
      ForgetRecord(id);
      placeholders_.erase(id);
      dropped.push_back(id);
      if (written_.Contains(id)) forgotten.push_back(id);
    }
  }
  ReconcileWritten(forgotten);
  for (InodeId id : dropped) bad_time_warned_.erase(id);
  for (const fuse_forget_data &forget : forgets) {
    NoteLifetime(static_cast<InodeId>(forget.ino), LifetimeStep::kForgotInBatch,
                 forget.nlookup);
  }
  req.ReplyNone();
}

absl::Status DirCacheFS::Readlink(FuseRequest &req, fuse_ino_t ino) {
  InodeId id = static_cast<InodeId>(ino);
  if (IsStub(id)) return RefuseStub(req, id, "readlink");
  if (auto it = removed_.Find(id); it != removed_.end()) {
    BackingCall("ReadSymlinkFd");
    ASSIGN_OR_RETURN(std::string target, ReadSymlinkFd(it->second.fd));
    return req.ReplyReadlink(target);
  }
  absl::StatusOr<std::string> target = CachedReadlink(ctx_, id);
  if (target.ok()) {
    // Served from the cache: the access time is stamped there (step 23.8).
    StampAtime(id);
    return req.ReplyReadlink(*target);
  }
  if (!absl::IsNotFound(target.status())) return target.status();

  // Not cached yet. Confirm this really is a symlink (rather than, say, a
  // caller racing a stale nodeid) before reading the backing filesystem.
  ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  ASSIGN_OR_RETURN(ReplyAttr reply, FreshAttr(id, ReplyAttr{.attr = row}));
  RET_CHECK(S_ISLNK(reply.attr.st.st_mode))
      << "Readlink on non-symlink inode " << id;

  const FillSnapshot snapshot = BeginFill(ctx_);
  ASSIGN_OR_RETURN(std::string real_target, ReadSymlink(ctx_, id));
  RETURN_IF_ERROR(FillSymlink(ctx_, snapshot, id, real_target).status());
  return req.ReplyReadlink(real_target);
}

absl::Status DirCacheFS::Mknod(FuseRequest &req, fuse_ino_t parent_ino,
                               std::string_view name, mode_t mode, dev_t rdev) {
  InodeId parent = static_cast<InodeId>(parent_ino);
  if (IsStub(parent)) return RefuseStub(req, parent, "mknod");
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  ASSIGN_OR_RETURN(
      NewChild child,
      CreateChild(parent, name, [&](const FileDescriptor &parent_fd) {
        return MknodAt(ctx_, caller, parent_fd, name, mode, rdev);
      }));
  // The object exists: a refresh that fails falls back to its probe's
  // attributes rather than failing the create, and a reply that still
  // cannot be made is EEXIST (CreatedButNotCompleted).
  absl::StatusOr<fuse_entry_param> entry =
      EntryAfterPhase2(child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    return CreatedButNotCompleted(parent, name, entry.status());
  }
  return ReplyEntry(req, *entry);
}

absl::Status DirCacheFS::Mkdir(FuseRequest &req, fuse_ino_t parent_ino,
                               std::string_view name, mode_t mode) {
  InodeId parent = static_cast<InodeId>(parent_ino);
  if (IsStub(parent)) return RefuseStub(req, parent, "mkdir");
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  ASSIGN_OR_RETURN(
      NewChild child,
      CreateChild(parent, name, [&](const FileDescriptor &parent_fd) {
        return MkdirAt(ctx_, caller, parent_fd, name, mode);
      }));
  // The object exists: a refresh that fails falls back to its probe's
  // attributes rather than failing the create, and a reply that still
  // cannot be made is EEXIST (CreatedButNotCompleted).
  absl::StatusOr<fuse_entry_param> entry =
      EntryAfterPhase2(child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    return CreatedButNotCompleted(parent, name, entry.status());
  }
  return ReplyEntry(req, *entry);
}

// Unlink, Rmdir and Rename never call fuse_lowlevel_notify_inval_entry():
// the kernel itself drops its dentries for every name these ops touch
// (d_delete/d_move on success), and picks up the changed nlink/ctime of the
// inodes involved from the attributes our subsequent LOOKUP/GETATTR replies
// carry. Under the exclusive-access model nothing else can have changed
// those names behind the kernel's back, so there is nothing left for dcfs
// to invalidate in the kernel.

absl::Status DirCacheFS::Unlink(FuseRequest &req, fuse_ino_t parent_ino,
                                std::string_view name) {
  return RemoveChild(req, static_cast<InodeId>(parent_ino), name,
                     /*is_dir=*/false);
}

absl::Status DirCacheFS::Rmdir(FuseRequest &req, fuse_ino_t parent_ino,
                               std::string_view name) {
  return RemoveChild(req, static_cast<InodeId>(parent_ino), name,
                     /*is_dir=*/true);
}

absl::Status DirCacheFS::RemoveChild(FuseRequest &req, InodeId parent,
                                     std::string_view name, bool is_dir) {
  if (IsStub(parent)) {
    return RefuseStub(req, parent, is_dir ? "rmdir" : "unlink");
  }
  // Missing row -> ESTALE; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(parent).status());
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));

  // The child's id is needed for phase 3 (its row's fate depends on its
  // remaining link count), so an uncached name is resolved first. Phase 1
  // marks it unknown, and the unlinkat removes the same object: only a
  // change of the parent's entries changes what the name holds, and every
  // one takes the parent's lock, which the kernel holds from before it sent
  // this request until the reply (Linux v7.3-rc7 fs/namei.c:
  // filename_unlinkat's and filename_rmdir's start_dirop). Phase 1 refuses
  // nothing (the invariant checker's no-phase-1-refusal).
  ASSIGN_OR_RETURN(LookupResult child, LookupOrPopulate(ctx_, parent, name));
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

  bool last_link = KnownLastLink(child.id);
  // Phase 1: mark (parent, name) unknown and mark the attributes that are
  // about to change (the parent's mtime/ctime/nlink, the child's
  // nlink/ctime) unknown, in one transaction.
  ASSIGN_OR_RETURN(Mutation mutation,
                   BeginRemove(ctx_, parent, name, child.id));
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted =
          CheckInterrupted(ctx_, InterruptionPoint("an unlink's syscall"));
      !interrupted.ok()) {
    mutation.End();
    return interrupted;
  }
  // The kernel will keep asking about the child if something still refers
  // to it (a working directory, an O_PATH descriptor); once removed, it is
  // reachable only through a descriptor taken now.
  std::optional<FileDescriptor> held = HoldForRemoval(child.id);

  // Phase 2: the backing unlinkat. On failure (ENOTEMPTY, EBUSY, ...) the
  // error is returned as is, after a best-effort re-resolve (see
  // ReresolveAfterFailure).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status unlinked =
      UnlinkAt(ctx_, caller, parent, name, is_dir ? AT_REMOVEDIR : 0);
  // Model: UnlinkSyscall.
  ctx_.events->MutationSyscall(ctx_, unlinked);
  if (!unlinked.ok()) {
    mutation.End();
    RETURN_IF_ERROR(ReresolveAfterFailure(parent, names));
    return unlinked;
  }

  // Phase 3, one transaction (row F1513; see Removal). The unlink has
  // happened: from here on each failure is logged and leaves what it did
  // not record unknown, never replied (audit-races F7). The reads first,
  // with the mutation in flight: the parent's statx (the model's U_dstat),
  // then what the child's row becomes. Then the name absent, the parent's
  // attributes and the child's fate, each only if no other mutation of its
  // object overlapped this one (Mutation::Owns; else it stays unknown).
  constexpr std::string_view kOp = "Unlink/Rmdir";
  std::vector<AttrsRead> reads;
  ReadAttrs(parent, std::nullopt, kOp, reads);
  bool was_held = held.has_value();
  Removal removal{
      .id = child.id, .held = std::move(held), .last_link = last_link};
  ReadRemoval(removal, is_dir, kOp);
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
  if (recorded.ok()) SettleRemoval(removal);
  // The lifetime model's Remove and Settle (formal/lifetime.tla).
  NoteLifetime(child.id, LifetimeStep::kRemoved, was_held ? 1 : 0);
  // The kernel marks the parent's modify fields stale without moving its
  // attr_version (fs/fuse/dir.c: fuse_unlink, fuse_dir_changed, Linux
  // v7.3-rc7): both dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change).
  DropKernelAttrs(std::to_array({parent, child.id}), kOp);
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Symlink(FuseRequest &req, std::string_view link,
                                 fuse_ino_t parent_ino, std::string_view name) {
  InodeId parent = static_cast<InodeId>(parent_ino);
  if (IsStub(parent)) return RefuseStub(req, parent, "symlink");
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  ASSIGN_OR_RETURN(
      NewChild child,
      CreateChild(parent, name, [&](const FileDescriptor &parent_fd) {
        return SymlinkAt(ctx_, caller, parent_fd, name, link);
      }));
  // The object exists: a refresh that fails falls back to its probe's
  // attributes rather than failing the create, and a reply that still
  // cannot be made is EEXIST (CreatedButNotCompleted).
  absl::StatusOr<fuse_entry_param> entry =
      EntryAfterPhase2(child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    return CreatedButNotCompleted(parent, name, entry.status());
  }
  return ReplyEntry(req, *entry);
}

absl::Status DirCacheFS::Rename(FuseRequest &req, fuse_ino_t parent_ino,
                                std::string_view name, fuse_ino_t newparent_ino,
                                std::string_view newname, unsigned int flags) {
  InodeId parent = static_cast<InodeId>(parent_ino);
  InodeId newparent = static_cast<InodeId>(newparent_ino);
  // The kernel's own check (fs/namei.c:6288-6293, Linux v7.3-rc7,
  // filename_renameat2; fs/fuse/dir.c:1319-1320, fuse_rename2): RENAME_EXCHANGE
  // excludes the other two; anything unknown is refused. RENAME_WHITEOUT
  // (followups row F321) goes to the backing like the others.
  constexpr unsigned int kKnown =
      RENAME_NOREPLACE | RENAME_EXCHANGE | RENAME_WHITEOUT;
  bool exchange = (flags & RENAME_EXCHANGE) != 0;
  bool exchange_with_other_flags = exchange && (flags & ~RENAME_EXCHANGE) != 0;
  if ((flags & ~kKnown) != 0 || exchange_with_other_flags) {
    return req.ReplyErrno(EINVAL);
  }
  bool whiteout = (flags & RENAME_WHITEOUT) != 0;
  // Out of or into a stub: across the boundary.
  if (IsStub(parent)) return RefuseStub(req, parent, "rename", EXDEV);
  if (IsStub(newparent)) {
    return RefuseStub(req, newparent, "rename", EXDEV);
  }

  // Missing row -> ESTALE for both parents; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(parent).status());
  RETURN_IF_ERROR(RequireAttr(newparent).status());
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));

  // Resolve the source and the destination, then phase 1: phase 3 links
  // the names to these ids, and Mutation::Owns only notices overlaps from
  // phase 1 on. They are what the names hold when renameat2 runs: only a
  // change of a parent's entries changes that, and every one takes the
  // parent's lock, which the kernel holds for both parents from before it
  // sent this request until the reply (Linux v7.3-rc7 fs/namei.c:
  // __start_renaming's lock_rename). Phase 1 refuses nothing (the invariant
  // checker's no-phase-1-refusal; formal/ finding rename_stale_source is
  // what a change of the entries would do).
  ASSIGN_OR_RETURN(LookupResult src, LookupOrPopulate(ctx_, parent, name));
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
                   LookupOrPopulate(ctx_, newparent, newname));
  RET_CHECK_NE(dst.kind, LookupResult::Kind::kUnknown);
  if (dst.kind == LookupResult::Kind::kRefused) {
    return RefuseStub(req, dst.id, "rename", EXDEV);
  }
  bool dst_exists = dst.kind == LookupResult::Kind::kFound;
  if (exchange && !dst_exists) return req.ReplyErrno(ENOENT);
  // Two links to one inode: the kernel's vfs_rename() treats this as a
  // successful no-op and never sends it, but dcfs handles it the same way
  // should one arrive (e.g. through a stale kernel dentry).
  bool same_inode = dst_exists && dst.id == src.id;
  std::vector<std::string> names = {std::string(name)};
  std::vector<std::string> newnames = {std::string(newname)};

  bool dst_last_link =
      dst_exists && !same_inode && !exchange && KnownLastLink(dst.id);
  // Phase 1, one transaction: mark both names unknown, and every attribute
  // set the rename changes unknown.
  ASSIGN_OR_RETURN(
      Mutation mutation,
      BeginRename(ctx_, parent, name, newparent, newname, src.id,
                  dst_exists && !same_inode ? std::optional<InodeId>(dst.id)
                                            : std::nullopt));

  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted =
          CheckInterrupted(ctx_, InterruptionPoint("a rename's syscall"));
      !interrupted.ok()) {
    mutation.End();
    return interrupted;
  }
  // A replaced dst is removed as an unlink would remove it (see
  // RemoveChild).
  std::optional<FileDescriptor> held_dst;
  if (dst_exists && !same_inode && !exchange) {
    held_dst = HoldForRemoval(dst.id);
  }

  // Phase 2: the backing renameat2. On failure (EXDEV, ENOTEMPTY, EEXIST
  // for RENAME_NOREPLACE, ...) the error is returned unchanged, after a
  // best-effort re-resolve (see ReresolveAfterFailure).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status renamed =
      RenameAt(ctx_, caller, parent, name, newparent, newname, flags);
  // Model: RenameSyscall.
  ctx_.events->MutationSyscall(ctx_, renamed);
  if (!renamed.ok()) {
    mutation.End();
    RETURN_IF_ERROR(ReresolveAfterFailure(parent, names));
    RETURN_IF_ERROR(ReresolveAfterFailure(newparent, newnames));
    return renamed;
  }

  // The rename has happened: from here on each failure is logged and
  // leaves what it did not record unknown, never replied (audit-races F7).
  // Phase 3, one transaction (row F1513; see Removal): the reads first,
  // with the mutation in flight (both parents' statx, the model's R_dstat
  // and R_estat; src's; an exchanged dst's; a replaced dst's fate), then
  // the dentries as they now are and what was read, each under Owns of its
  // object. A moved directory's cached subtree hangs off its unchanged id.
  // src and dst are what the names held when renameat2 ran (the kernel's
  // lock, above), whatever other links the objects have.
  constexpr std::string_view kOp = "Rename";
  std::vector<AttrsRead> reads;
  ReadAttrs(parent, std::nullopt, kOp, reads);
  if (newparent != parent) ReadAttrs(newparent, std::nullopt, kOp, reads);
  ReadAttrs(src.id, std::nullopt, kOp, reads);
  bool replaced = dst_exists && !same_inode && !exchange;
  if (dst_exists && !same_inode && exchange) {
    ReadAttrs(dst.id, std::nullopt, kOp, reads);
  }
  bool dst_was_held = held_dst.has_value();
  Removal removal{
      .id = dst.id, .held = std::move(held_dst), .last_link = dst_last_link};
  if (replaced) {
    // A replaced directory can only have been empty, and is gone for good;
    // a file follows Unlink's row-lifetime rule.
    if (absl::StatusOr<CachedAttr> dst_attr = RequireAttr(dst.id);
        !dst_attr.ok()) {
      LogPhase3Failure(kOp, dst_attr.status());
    } else {
      ReadRemoval(removal, S_ISDIR(dst_attr->st.st_mode), kOp);
    }
  }
  absl::Status recorded = ctx_.db.Transaction([&]() -> absl::Status {
    if (mutation.Owns(newparent)) {
      RETURN_IF_ERROR(Phase3Step(ctx_, kOp, [&] {
        return LinkDentry(ctx_, newparent, newname, src.id);
      }));
    }
    if (mutation.Owns(parent)) {
      // A whiteout is a new object at `name` that the transaction did not
      // see: the name stays unknown, as phase 1 left it (the model's
      // WhiteoutEntry).
      if (exchange || same_inode) {
        RETURN_IF_ERROR(Phase3Step(
            ctx_, kOp, [&] { return LinkDentry(ctx_, parent, name, dst.id); }));
      } else if (!whiteout) {
        RETURN_IF_ERROR(Phase3Step(
            ctx_, kOp, [&] { return SetNegative(ctx_, parent, name); }));
      }
    }
    RETURN_IF_ERROR(RecordAttrs(mutation, reads, kOp));
    return RecordRemoval(mutation, removal, kOp);
  });
  LogPhase3Failure(kOp, recorded);
  mutation.End();
  if (recorded.ok()) SettleRemoval(removal);
  if (replaced) {
    // The lifetime model's Remove and Settle (formal/lifetime.tla).
    NoteLifetime(dst.id, LifetimeStep::kRemoved, dst_was_held ? 1 : 0);
  }
  // The kernel marks the parents' and the moved objects' fields stale
  // without moving their attr_version (fs/fuse/dir.c: fuse_rename_common,
  // fuse_dir_changed, fuse_update_ctime, Linux v7.3-rc7): every inode the
  // rename changed is dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change).
  std::vector<InodeId> changed = {parent, src.id};
  if (newparent != parent) changed.push_back(newparent);
  if (dst_exists && !same_inode) changed.push_back(dst.id);
  DropKernelAttrs(changed, kOp);
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::ReresolveAfterFailure(
    InodeId parent, std::span<const std::string> names) {
  // Phase 1 left `names` unknown, which is safe but not free: e.g. a
  // directory whose own dentry is unknown has no cached parent, so its ".."
  // costs a trip to the backing filesystem (ParentOf) until the
  // name is resolved. Re-reading just these names from the backing
  // filesystem now (one probe each, ResolveName; not assuming the
  // failed syscall changed nothing) restores that. Best effort: the op's
  // own error is what gets replied, whatever happens here.
  // An interrupt at a re-resolve's interruption point
  // (dcfs/interruption_point.h) ends the request there: the EINTR is
  // returned, to be replied, and the names not re-resolved yet stay unknown
  // (formal/dcfs.tla's Interrupt at the re-resolve's RN_probe or PD_read:
  // the request is done).
  for (const std::string &name : names) {
    // Model: RenameFailed2 before a rename's second re-resolve.
    ctx_.events->Reresolve(ctx_, parent, name);
    absl::StatusOr<LookupResult> resolved =
        LookupOrPopulate(ctx_, parent, name);
    if (!resolved.ok() && StatusToErrno(resolved.status()) == EINTR) {
      return resolved.status();
    }
  }
  return absl::OkStatus();
}

void DirCacheFS::RemovedRecords::Keep(InodeId id, Removed removed) {
  Erase(id);
  identities_.Add(removed.row.device, removed.row.backing_ino,
                  {.id = id, .fuse_gen = removed.row.fuse_gen});
  table_.emplace(id, std::move(removed));
}

void DirCacheFS::RemovedRecords::NoteNamed(InodeId id) {
  if (auto it = table_.find(id); it != table_.end()) it->second.named = true;
}

void DirCacheFS::RemovedRecords::Erase(InodeId id) {
  auto it = table_.find(id);
  if (it == table_.end()) return;
  const CachedAttr &row = it->second.row;
  // Another record kept later may hold the same object (two nodeids for
  // it, which only a change behind dcfs's back, unsupported, can make):
  // its holder stays.
  if (std::optional<RemovedIdentities::Holder> holder =
          identities_.Holding(row.device, row.backing_ino);
      holder.has_value() && holder->id == id) {
    identities_.Remove(row.device, row.backing_ino);
  }
  table_.erase(it);
}

void DirCacheFS::RemovedRecords::EraseInOrder() {
  for (InodeId id : SortedKeys(table_)) Erase(id);
}

void DirCacheFS::SettleReinstated() {
  RemovedIdentities &identities = removed_.identities();
  if (!identities.AnyReinstated()) return;
  for (InodeId id : identities.TakeReinstated()) {
    // Noted twice (a row given back, rolled back and given back again in
    // one request), and let go at the first.
    auto removed = removed_.Find(id);
    if (removed == removed_.end()) continue;
    absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
    if (row.ok()) {
      NoteRowBack(id, removed->second);
      removed_.Erase(id);
      tmpfiles_.erase(id);
      continue;
    }
    // Rolled back: the record answers for the nodeid still, and the next
    // resolve of the object gives it its row back.
    if (absl::IsNotFound(row.status())) continue;
    // Whether the row is there is unknown: read again at the next settle.
    // Meanwhile the record answers for the nodeid, from the backing.
    LOG(ERROR) << "could not read whether inode " << id
               << " got its row back from its removed record: " << row.status();
    identities.NoteReinstated(id);
  }
}

void DirCacheFS::NoteRowBack(InodeId id, const Removed &removed) {
  // Its row came back unknown (ReinstateInode: a relinked object is a
  // written file); its last FORGET reconciles it. A removed object has no
  // written_ entry until here (RetiredInMemory takes it, BeginWriting adds
  // none), so it holds no descriptor.
  written_.Add(id);
  if (!written_.HasRoom()) return;
  // Through an O_PATH descriptor of the object the record holds, as a
  // written file's last release keeps one (design.md "mmap after close"):
  // replies until the FORGET read it with no reopen by handle, and the
  // FORGET reconciles it to its current attributes. Without one (no room,
  // or the reopen failed), the FORGET leaves it unknown and dirty.
  BackingCall("ReopenFd");
  absl::StatusOr<FileDescriptor> path_fd =
      ReopenFd(removed.fd, O_PATH | O_CLOEXEC);
  if (!path_fd.ok()) {
    LOG(WARNING) << "could not hold relinked inode " << id
                 << " until its FORGET: " << path_fd.status();
    return;
  }
  // Hold refuses only an inode with no entry, one that holds a descriptor,
  // or no room, each excluded above: a refusal is a broken invariant,
  // logged (as Release's NoteReleased), not replied, the link having
  // happened.
  if (absl::Status held = written_.Hold(id, *std::move(path_fd)); !held.ok()) {
    LOG(ERROR) << "NoteRowBack: " << held;
  }
}

void DirCacheFS::ForgetEveryRecord() {
  std::vector<InodeId> removed;
  removed.reserve(removed_.size());
  for (const auto &[id, record] : removed_) removed.push_back(id);
  absl::c_sort(removed);
  for (InodeId id : removed) ForgetRecord(id);
}

void DirCacheFS::ForgetRecord(InodeId id) {
  auto it = removed_.Find(id);
  if (it == removed_.end()) return;
  const Removed &removed = it->second;
  if (removed.named) RecordNamedRow(id, removed);
  removed_.Erase(id);
}

void DirCacheFS::RecordNamedRow(InodeId id, const Removed &removed) {
  // The row may be there already: a resolve gave it back and
  // SettleReinstated could not read that it had (its read failed).
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  if (row.ok()) return;
  if (!absl::IsNotFound(row.status())) {
    LOG(ERROR) << "could not read whether inode " << id << ", which a link "
               << "named but could not record, has a row (if not, its NFS "
               << "handles will get ESTALE): " << row.status();
    return;
  }
  absl::Status recorded = RecordNamedRemoved(ctx_, id, removed.row.fuse_gen,
                                             removed.fd, removed.row.device);
  LOG_IF(ERROR, !recorded.ok())
      << "inode " << id << " has a name on the backing filesystem that "
      << "a link gave it but could not record, and no row: its NFS "
      << "handles will get ESTALE: " << recorded;
}

absl::Status DirCacheFS::ForgetRemoved(InodeId id) {
  absl::Status status = DeleteInode(ctx_, id);
  // Already gone is fine: nothing else can be relying on the row.
  if (absl::IsNotFound(status)) return absl::OkStatus();
  return status;
}

absl::Status DirCacheFS::LinkRemoved(FuseRequest &req, InodeId src,
                                     InodeId newparent,
                                     std::string_view newname) {
  RETURN_IF_ERROR(RequireAttr(newparent).status());
  auto removed = removed_.Find(src);
  RET_CHECK(removed != removed_.end()) << "LinkRemoved of inode " << src;
  const FileDescriptor &fd = removed->second.fd;
  // Phase 1 as for a create of `newname` (BeginCreate: the name and
  // newparent's attributes unknown, newparent dirty): if the link happens,
  // the name holds an object the cache has no row for.
  std::vector<std::string> names = {std::string(newname)};
  ASSIGN_OR_RETURN(Mutation mutation, BeginCreate(ctx_, newparent, newname));
  if (absl::Status interrupted =
          CheckInterrupted(ctx_, InterruptionPoint("a link's syscall"));
      !interrupted.ok()) {
    mutation.End();
    return interrupted;
  }
  // Phase 2. The backing filesystem's answer is the reply: vfs_link refuses
  // an inode with no link left (ENOENT) unless O_TMPFILE made it linkable
  // (an O_TMPFILE file without O_EXCL that was closed unnamed while the
  // kernel still held it, which RetireRemoved made a removed object: that
  // link succeeds), and refuses a directory (EPERM).
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status linked = LinkFd(ctx_, fd, newparent, newname);
  ctx_.events->MutationSyscall(ctx_, linked);
  if (!linked.ok()) {
    mutation.End();
    // Nothing changed: the name is resolved again (the error is the reply,
    // or EINTR if a re-resolve is interrupted).
    RETURN_IF_ERROR(ReresolveAfterFailure(newparent, names));
    RefreshAttrs(ctx_, newparent).IgnoreError();
    return linked;
  }
  // Phase 3, one transaction (row F1513): the object's row back under its
  // nodeid, the name linked to it, the row dirty, newparent's attributes
  // (RecordRelinked). The link exists: from here on a
  // failure is logged, never replied (audit-races F7), save one interim
  // exception (row F1358, below: a row with no times whose RecordRelinked
  // failed), and there is no interruption point.
  CachedAttr row = removed->second.row;
  absl::StatusOr<struct statx> relinked =
      RecordRelinked(ctx_, mutation, src, row.fuse_gen, fd, newparent, newname);
  mutation.End();
  // As Link's.
  DropKernelAttrs(std::to_array({newparent}), "Link");
  // The object has a row again (or, if recording it failed, none: the
  // record still answers for it until the last FORGET).
  if (relinked.ok()) {
    NoteRowBack(src, removed->second);
    removed_.Erase(src);
    tmpfiles_.erase(src);
  } else {
    // The object has a name the cache does not know, and no row: a resolve
    // of the name, or else the record's last FORGET, gives the nodeid its
    // row back (row F1632; Removed::named).
    removed_.NoteNamed(src);
  }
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
  fuse_entry_param entry{};
  entry.ino = static_cast<fuse_ino_t>(src);
  entry.generation = row.fuse_gen;
  absl::StatusOr<struct stat> st = StatOf(adopted);
  if (!st.ok()) return LinkNotCompleted(src, newparent, newname, st.status());
  entry.attr = *st;
  entry.attr_timeout =
      relinked.ok() ? absl::ToDoubleSeconds(ReplyTimeoutFor(src, adopted)) : 0;
  entry.entry_timeout = absl::ToDoubleSeconds(kKernelCacheTimeout);
  return ReplyEntry(req, entry);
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
  DropKernelAttrs(std::to_array({src}), "Link");
  return CreatedButNotCompleted(newparent, newname, why);
}

absl::Status DirCacheFS::Link(FuseRequest &req, fuse_ino_t ino,
                              fuse_ino_t newparent_ino,
                              std::string_view newname) {
  InodeId src = static_cast<InodeId>(ino);
  InodeId newparent = static_cast<InodeId>(newparent_ino);
  // A stub, or into one: across the boundary (the kernel links no
  // directory anyway, so only a forged request gets here).
  if (IsStub(src)) return RefuseStub(req, src, "link", EXDEV);
  if (IsStub(newparent)) {
    return RefuseStub(req, newparent, "link", EXDEV);
  }
  if (auto removed = removed_.Find(src); removed != removed_.end()) {
    return LinkRemoved(req, src, newparent, newname);
  }

  // Missing row -> ESTALE for both ends; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(src).status());
  RETURN_IF_ERROR(RequireAttr(newparent).status());

  // Phase 1: mark (newparent, newname) unknown, and the attributes the
  // link changes (src's nlink/ctime, newparent's mtime/ctime/size).
  std::vector<std::string> names = {std::string(newname)};
  ASSIGN_OR_RETURN(Mutation mutation, BeginLink(ctx_, src, newparent, newname));
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted =
          CheckInterrupted(ctx_, InterruptionPoint("a link's syscall"));
      !interrupted.ok()) {
    mutation.End();
    return interrupted;
  }

  // Phase 2: the backing linkat. On failure (EEXIST, EXDEV, ...)
  // (newparent, newname) is re-resolved from the backing filesystem (see
  // CreateChild's identical handling) before the error (errno payload
  // intact) is returned.
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status linked = LinkAt(ctx_, src, newparent, newname);
  ctx_.events->MutationSyscall(ctx_, linked);
  if (absl::Status status = linked; !status.ok()) {
    mutation.End();
    RETURN_IF_ERROR(ReresolveAfterFailure(newparent, names));
    // Best effort, as Setattr: the op's own error is what gets replied.
    NoteBestEffort("refresh after a failed link", RefreshAttrsOf(src));
    NoteBestEffort("refresh after a failed link",
                   RefreshAttrs(ctx_, newparent));
    return status;
  }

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
  LogPhase3Failure(
      "Link", RecordNewLink(ctx_, mutation, src, newparent, newname).status());
  mutation.End();
  // The kernel marks newparent's modify fields stale without moving its
  // attr_version (fs/fuse/dir.c: create_new_link, fuse_dir_changed, Linux
  // v7.3-rc7): dropped, after phase 3 (formal/kcache.tla's
  // drop_after_change). src's come in the reply, whose install moves its
  // attr_version.
  DropKernelAttrs(std::to_array({newparent}), "Link");

  absl::StatusOr<fuse_entry_param> entry = EntryAfterPhase2(src);
  if (!entry.ok()) {
    return LinkNotCompleted(src, newparent, newname, entry.status());
  }
  return ReplyEntry(req, *entry);
}

absl::StatusOr<DirCacheFS::BackingFile> DirCacheFS::MakeBackingFile(
    InodeId id) {
  // A removed object (step 23.2) is reopened through the descriptor its
  // record holds (an open of /proc/<pid>/fd/<n> of an O_PATH descriptor on
  // an unlinked file); anything else by handle.
  auto removed = removed_.Find(id);
  auto open_node = [&](int flags) -> absl::StatusOr<FileDescriptor> {
    if (removed != removed_.end()) {
      BackingCall("ReopenFd");
      return ReopenFd(removed->second.fd, flags);
    }
    return OpenNode(ctx_, id, flags);
  };
  absl::StatusOr<FileDescriptor> fd = open_node(O_RDWR | O_CLOEXEC);
  bool writable = true;
  if (!fd.ok()) {
    int err = GetErrnoFromStatus(fd.status()).value_or(0);
    // Only an error that specifically means "this object cannot be opened
    // for writing" (an immutable or append-only file, or a read-only
    // backing filesystem) falls back to O_RDONLY; anything else (ESTALE,
    // ENOENT, ...) is returned exactly as a single OpenNode call would
    // report it, unchanged.
    if (err != EACCES && err != EROFS && err != EPERM) return fd.status();
    writable = false;
    ASSIGN_OR_RETURN(fd, open_node(O_RDONLY | O_CLOEXEC));
  }

  // Ask the kernel to serve reads and writes itself, through its own
  // backing file on `fd`'s object, opened with each client's flags
  // (fs/fuse/passthrough.c:fuse_passthrough_open, Linux v7.3-rc7): `fd`
  // names the object; no client I/O goes through it. A 0 backing_id means
  // the kernel refused (RegisterBackingFile), not a dcfs-level error:
  // Read()/Write() below serve the data themselves. This is called at most
  // once per inode (see BackingFile's comment): every later Open()/Create()
  // of the same inode reuses the backing_id this call returns.
  int backing_id = RegisterBackingFile(*fd);

  return BackingFile{
      .fd = *std::move(fd), .backing_id = backing_id, .writable = writable};
}

int DirCacheFS::RegisterBackingFile(const FileDescriptor &fd) {
  if (session_ == nullptr || passthrough_off_.load()) return 0;
  // The session owns its descriptor.
  BorrowedFd device(fuse_session_fd(session_));
  absl::StatusOr<int> id = RegisterPassthroughBackingFile(device.get(), fd);
  if (id.ok()) return *id;
  // Not libfuse's fuse_passthrough_open, which logs every refusal at ERR:
  // EPERM is the connection's (passthrough off), the rest the file's.
  int err = GetErrnoFromStatus(id.status()).value_or(0);
  if (err == EPERM) {
    if (!passthrough_off_.exchange(true)) {
      LOG(INFO) << "the kernel left FUSE passthrough off for this connection ("
                << id.status() << "); dcfs serves every file's I/O itself";
    }
  } else if (!told_file_refused_.exchange(true)) {
    LOG(INFO) << "the kernel refused passthrough for a backing file"
              << (err == ELOOP ? " stacked too deep" : "") << " ("
              << id.status()
              << "); dcfs serves such files' I/O itself, and says so once";
  }
  return 0;
}

absl::Status DirCacheFS::Open(FuseRequest &req, fuse_ino_t ino,
                              fuse_file_info &fi) {
  InodeId id = static_cast<InodeId>(ino);
  if (IsStub(id)) return RefuseStub(req, id, "open");
  // The revalidation model's OpenF (formal/reval.tla): how the open ended,
  // and the shared backing fd it left.
  const bool shared = backing_files_.contains(id);
  absl::Status status = OpenInode(req, id, fi);
  ctx_.events->FileOpened(ctx_, id, fi.flags, shared, status, SharedFdOf(id));
  if (!status.ok()) return status;
  NoteLifetime(id, LifetimeStep::kOpened,
               (fi.flags & O_ACCMODE) != O_RDONLY ? 1 : 0);
  return absl::OkStatus();
}

absl::Status DirCacheFS::OpenInode(FuseRequest &req, InodeId id,
                                   fuse_file_info &fi) {
  // RequireAttr(), not GetAttr(): the kernel's generic open path
  // (do_file_open_root, fs/namei.c) automatically retries a failed open
  // once with LOOKUP_REVAL after -ESTALE, and that second FUSE OPEN hits
  // this same call against the now-invalidated row -- which must come
  // back ESTALE again, not ENOENT. A removed object (step 23.2) is
  // answered by its record (reopened through its descriptor below).
  ASSIGN_OR_RETURN(ReplyAttr reply, RequireAttrOrRemoved(id));
  ASSIGN_OR_RETURN(reply, FreshAttr(id, reply));
  // The kernel calls opendir(), not open(), on a directory, so this would
  // only trip on a row that changed type out from under a stale nodeid.
  RET_CHECK(!S_ISDIR(reply.attr.st.st_mode))
      << "Open on directory inode " << id;
  // See Init()'s comment: FUSE_CAP_ATOMIC_O_TRUNC is deliberately not
  // granted, so the kernel strips O_TRUNC from the OPEN and truncates with
  // its own SETATTR(size=0) right after it, instead of folding the
  // truncate into this call.
  RET_CHECK(!(fi.flags & O_TRUNC))
      << "O_TRUNC open reached DirCacheFS::Open for inode " << id;

  // One shared backing fd is registered for every open of this inode,
  // whatever access mode each one asks for (see BackingFile's comment):
  // reuse it if some other open of `id` is already outstanding, else
  // create it fresh.
  auto backing_it = backing_files_.find(id);
  int backing_id = 0;
  bool writable = (fi.flags & O_ACCMODE) != O_RDONLY;
  const bool shared = backing_it != backing_files_.end();
  // Whether this open put `id` in open_files_held_ (its undo takes it out).
  bool held_here = false;
  if (!shared) {
    // A cold open reopens the object by handle (dcfs/interruption_point.h).
    RETURN_IF_ERROR(CheckInterrupted(ctx_, InterruptionPoint("an open")));
    // Unknown on read (russ, 2026-12-19): the kernel may read the file from
    // the reply on, so its attributes are unknown before, and its
    // held_inodes row records the hold (OpenMarkCode; design.md, "Access
    // times"). A writable open's phase 1 (BeginWriting) stands for the
    // hold. Whether there is a row to hold is the row's to say (HoldInode
    // writes nothing for an inode with none), not removed_'s: a removed
    // object whose row came back before its settle has one. After the
    // reopen, whose identity check may record what changed behind dcfs's
    // back (ReconcileAttrs: a fill, then the open, as the model allows).
    ASSIGN_OR_RETURN(BackingFile backing_file, MakeBackingFile(id));
    if (!writable) {
      if (absl::Status held = HoldInode(ctx_, id); !held.ok()) {
        // No open: the passthrough registration goes with the descriptor.
        if (backing_file.backing_id > 0) {
          req.PassthroughClose(backing_file.backing_id).IgnoreError();
        }
        return held;
      }
    }
    backing_id = backing_file.backing_id;
    backing_it = backing_files_.emplace(id, std::move(backing_file)).first;
    // Already there if a last release's record failed: that hold goes on
    // until a record ends it, whatever becomes of this open.
    held_here = open_files_held_.insert(id).second;
  } else {
    backing_id = backing_it->second.backing_id;
    // An open joining a hold that no writer keeps finds its held_inodes
    // row, or writes it (the last writer's leaving could not: Release), as
    // the writer's leaving would have (formal/dcfs_atime.tla, FOpen).
    if (!writable && backing_it->second.writable_refs == 0) {
      RETURN_IF_ERROR(ReconcileHold(id));
    }
  }
  // Whether this open may write is the backing filesystem's call at open
  // time (an immutable or append-only file, step 23.4's chattr, or a
  // read-only filesystem; the kernel's own check sees no such flag on a
  // FUSE inode). A shared backing fd made for this open (O_RDWR, which
  // the backing filesystem allowed) answers it. One that was already
  // there does not: it may predate a flag, set through dcfs or behind its
  // back (review L-b), or be read-only only because O_RDWR was refused
  // while this open's mode (O_WRONLY | O_APPEND on an append-only file)
  // is allowed. (Found by copy_test: after a chattr +i, a writable open
  // succeeded and wrote.)
  BackingFile &shared_file = backing_it->second;
  if (writable && shared && shared_file.writable) {
    // A read-write fd outstanding: the backing filesystem allowed writing
    // when it was opened, and while it is open the filesystem cannot be
    // remounted read-only (a writer blocks that), so only an immutable or
    // append-only flag set since can refuse this open. One FS_IOC_GETFLAGS
    // on the shared fd reads them from the inode in memory (no disk I/O,
    // one syscall, no open file the backing filesystem would notice), and
    // this refuses as may_open() would: EPERM.
    BackingCall("IoctlFd");
    absl::StatusOr<std::string> got =
        IoctlFd(shared_file.fd, FS_IOC_GETFLAGS, "", sizeof(int));
    if (got.ok()) {
      int flags = 0;
      std::memcpy(&flags, got->data(), std::min(got->size(), sizeof(flags)));
      if ((flags & FS_IMMUTABLE_FL) ||
          ((flags & FS_APPEND_FL) && !(fi.flags & O_APPEND))) {
        return ErrnoToStatus(
            EPERM,
            absl::StrCat(
                "Writable open of inode ", id, ": the backing file is ",
                (flags & FS_IMMUTABLE_FL) ? "immutable" : "append-only"));
      }
    } else if (int err = StatusToErrno(got.status());
               err != ENOTTY && err != EOPNOTSUPP && err != EINVAL) {
      // (A filesystem without these flags answers ENOTTY or EOPNOTSUPP:
      // nothing can refuse the open there.)
      return got.status();
    }
  } else if (writable && !shared_file.writable) {
    // Through /proc/self/fd of the shared fd: the same object, and the
    // backing filesystem's own open-time checks (may_open).
    const int check_flags =
        (fi.flags & (O_ACCMODE | O_APPEND)) | O_CLOEXEC | O_NOCTTY | O_NONBLOCK;
    BackingCall("ReopenFd");
    absl::StatusOr<FileDescriptor> allowed =
        ReopenFd(shared_file.fd, check_flags);
    if (!allowed.ok()) {
      if (!shared) {
        if (backing_id > 0) req.PassthroughClose(backing_id).IgnoreError();
        backing_files_.erase(backing_it);
        if (held_here) open_files_held_.erase(id);
      }
      return allowed.status();
    }
    // A read-only shared fd cannot carry declined writes without
    // kOwnFdFlags, fallocate or copy_file_range (review L1); this open's
    // descriptor can, so it becomes the inode's write fd (WriteFd) -- if
    // there is none yet, or it replaces one opened O_APPEND by one without
    // (review L-a): copy_file_range refuses an O_APPEND destination, and a
    // pwrite through one lands at the end whatever offset the kernel sent,
    // so the first writer must not lose its descriptor to a later
    // appending one. (A file that is append-only allows only O_APPEND
    // descriptors: then every one appends, as the backing file would.)
    const bool appends = (fi.flags & O_APPEND) != 0;
    if (!shared_file.writable && (!shared_file.write_fd.has_value() ||
                                  (shared_file.write_fd_appends && !appends))) {
      shared_file.write_fd = *std::move(allowed);
      shared_file.write_fd_appends = appends;
    }
  }
  backing_it->second.refs++;
  if (writable) {
    backing_it->second.writable_refs++;
    // Phase 1 for every write the kernel will make through the passthrough
    // fd, before the open is replied to: a crash while it is open leaves
    // "unknown", never the pre-write size/mtime marked current.
    if (absl::Status status = BeginWriting(id); !status.ok()) {
      // Undo the registration above (the open is failing, so no Release
      // will ever come for it).
      if (--backing_it->second.writable_refs == 0) {
        EndFailedWriter(id, backing_it->second);
      }
      if (--backing_it->second.refs == 0) {
        if (backing_id > 0) req.PassthroughClose(backing_id).IgnoreError();
        backing_files_.erase(backing_it);
        if (held_here) open_files_held_.erase(id);
      }
      return status;
    }
    // The kernel keeps the attributes it cached at a writable open
    // (fs/fuse/file.c:fuse_open, Linux v7.3-rc7), and a writable MAP_SHARED
    // mapping of the file then changes its modify fields with no request,
    // marking only the access time (fs/fuse/passthrough.c:
    // fuse_passthrough_mmap's fuse_file_accessed): dropped, after
    // BeginWriting, so that every reply from here on carries the writer's
    // zero timeout (formal/kcache.tla's drop_at_open;
    // known_bugs/kcache_drop_before_change is a drop made before it).
    DropKernelAttrs(std::to_array({id}), "Open");
  }

  if (backing_id > 0) fi.backing_id = backing_id;
  // A passthrough open must drop any stale page cache for this file
  // (fi.keep_cache = 0 is also correct, if redundant, on the declined
  // path). Leave fi.direct_io at its default 0 -- passthrough requires the
  // default cache mode, and the declined path benefits from the normal
  // page cache like any other file.
  fi.keep_cache = 0;

  uint64_t handle = next_handle_++;
  open_files_.emplace(handle, OpenFile{.ino = id, .writable = writable});
  fi.fh = handle;

  return req.ReplyOpen(fi);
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
// serves; test/qemu/guest/per_open_flags_test.cc:PerOpenFlagsTest pins all
// three against the backing, and
// test/qemu/guest/kernel_facts_test.cc:FuseRequestFactsTest pins the
// FUSE_FSYNC and that each request carries the file's flags.
constexpr int kOwnFdFlags = O_DIRECT | O_NOATIME;

}  // namespace

absl::StatusOr<std::reference_wrapper<const FileDescriptor>> DirCacheFS::IoFd(
    OpenFile &open, const BackingFile &backing, int request_flags, bool write) {
  if ((request_flags & kOwnFdFlags) == 0) {
    return std::cref(write ? backing.WriteFd() : backing.fd);
  }
  // O_APPEND too, because an F_SETFL may turn it off while O_DIRECT stays:
  // a descriptor kept with it would append a write the kernel placed.
  int own = request_flags & (O_ACCMODE | O_APPEND | kOwnFdFlags);
  if (!open.own_fd.has_value() || open.own_fd_flags != own) {
    BackingCall("ReopenFd");
    ASSIGN_OR_RETURN(
        open.own_fd,
        ReopenFd(backing.fd, own | O_CLOEXEC | O_NOCTTY | O_NONBLOCK));
    open.own_fd_flags = own;
  }
  return std::cref(*open.own_fd);
}

absl::Status DirCacheFS::Read(FuseRequest &req, fuse_ino_t ino, size_t size,
                              off_t off, fuse_file_info &fi) {
  // The declined path: only reached when Open() did not get passthrough
  // for this inode (or, per fuse_passthrough_open()'s contract, in the
  // unlikely case the kernel sends READ anyway despite passthrough).
  auto it = open_files_.find(fi.fh);
  RET_CHECK(it != open_files_.end()) << "Read on unknown handle " << fi.fh;
  auto backing_it = backing_files_.find(it->second.ino);
  RET_CHECK(backing_it != backing_files_.end())
      << "Read on inode " << it->second.ino << " with no BackingFile";
  ASSIGN_OR_RETURN(std::reference_wrapper<const FileDescriptor> fd,
                   IoFd(it->second, backing_it->second, fi.flags,
                        /*write=*/false));
  BackingCall("ReadFile");
  ASSIGN_OR_RETURN(std::string buf,
                   ReadFile(fd.get(), size, off, FileIoOf(fi.flags)));
  return req.ReplyBuf(buf);
}

absl::Status DirCacheFS::Write(FuseRequest &req, fuse_ino_t ino,
                               std::span<const char> buf, off_t off,
                               fuse_file_info &fi) {
  // The declined path: with passthrough granted, the kernel writes through
  // its own backing file and WRITE is never sent for this inode; only
  // reached when Open() did not get passthrough for it.
  auto it = open_files_.find(fi.fh);
  RET_CHECK(it != open_files_.end()) << "Write on unknown handle " << fi.fh;
  InodeId id = it->second.ino;
  auto backing_it = backing_files_.find(id);
  RET_CHECK(backing_it != backing_files_.end())
      << "Write on inode " << id << " with no BackingFile";
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));

  // Phase 1: the size/mtime/ctime (and side-effect xattrs) this write is
  // about to change. (A writable open already made `id` durably dirty, so
  // this commits without a WAL fsync unless a sync point has cleared that
  // meanwhile.) Phase 3 of the xattrs is the last writable Release(). A
  // removed object has no row (see Setattr): no phases.
  std::optional<Mutation> mutation;
  if (!removed_.Contains(id)) {
    ASSIGN_OR_RETURN(
        Mutation begun,
        BeginAttrChange(ctx_, id,
                        SideEffectXattrs{.changed = kXattrsRemovedByWrite}));
    mutation.emplace(std::move(begun));
  }
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted =
          CheckInterrupted(ctx_, InterruptionPoint("a write's syscall"));
      !interrupted.ok()) {
    if (mutation.has_value()) mutation->End();
    return interrupted;
  }

  // Phase 2: IoFd selects WriteFd() or the open's own descriptor. WriteFd()
  // is O_RDONLY only if MakeBackingFile fell back and no write_fd was kept;
  // a write through that descriptor fails with the syscall's EBADF.
  ASSIGN_OR_RETURN(std::reference_wrapper<const FileDescriptor> fd,
                   IoFd(it->second, backing_it->second, fi.flags,
                        /*write=*/true));
  BackingCall("WriteFile");
  ASSIGN_OR_RETURN(size_t n,
                   WriteFile(caller, fd.get(), buf, off, FileIoOf(fi.flags)));

  // Phase 3: nothing here -- the attributes stay unknown until the last
  // FORGET records them (ReconcileWritten), not every individual write.
  return req.ReplyWrite(n);
}

void DirCacheFS::StampAtime(InodeId id) {
  absl::StatusOr<bool> stamped =
      TouchAtime(ctx_, id, absl::ToTimespec(ctx_.clock->TimeNow()));
  // NotFound: the row is gone (invalidated meanwhile); nothing to stamp.
  if (!stamped.ok() && !absl::IsNotFound(stamped.status())) {
    LOG(WARNING) << "Could not record the access time of inode " << id
                 << " in the cache: " << stamped.status();
  }
}

absl::Status DirCacheFS::Flush(FuseRequest &req, fuse_ino_t ino,
                               fuse_file_info &fi) {
  auto it = open_files_.find(fi.fh);
  RET_CHECK(it != open_files_.end()) << "Flush on unknown handle " << fi.fh;
  // Nothing is recorded here: the file is held until its last RELEASE, so
  // its attributes stay unknown (unknown on read; and while the kernel may
  // store to it unseen, MayStoreUnseen, until the last FORGET), every
  // attribute read meanwhile reads a descriptor dcfs holds (FreshAttr), and
  // the last release records them (FillReleasedAttrs). A record here would
  // store values marked unknown, read by nothing.
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Release(FuseRequest &req, fuse_ino_t ino,
                                 fuse_file_info &fi) {
  // The kernel ignores RELEASE errors, so nothing below may skip any of
  // this open's bookkeeping: the open-file entry is always dropped, the
  // refcounts always decremented, and on the last reference the
  // passthrough registration and our fd are always closed. Cache
  // failures along the way are logged at WARNING and leave the
  // attributes unknown (to repopulate on the next access); the reply is
  // always 0. Only a broken internal invariant (RET_CHECK) returns early.
  auto it = open_files_.find(fi.fh);
  RET_CHECK(it != open_files_.end()) << "Release on unknown handle " << fi.fh;
  InodeId id = it->second.ino;
  bool writable = it->second.writable;
  open_files_.erase(it);

  auto backing_it = backing_files_.find(id);
  RET_CHECK(backing_it != backing_files_.end())
      << "Release on inode " << id << " with no BackingFile";
  BackingFile &backing_file = backing_it->second;
  RET_CHECK_GT(backing_file.refs, 0)
      << "Release: refs underflow for inode " << id;
  RET_CHECK(!writable || backing_file.writable_refs > 0)
      << "Release: writable_refs underflow for inode " << id;
  --backing_file.refs;
  if (writable && --backing_file.writable_refs == 0) {
    // No writer of this run is left to write through it (review L-a); a
    // readers' shared fd stays.
    backing_file.DropWriterState();
  }
  // An adopted open of a dead mount (Adopt) keeps the writes going: its end
  // (EndAdopted) ends them.
  // What this release read of the file, if it did (the last release's
  // record, or the last writable release's read): stx_mask 0 if not.
  struct statx released{};
  bool last = backing_file.refs == 0;
  bool writes_end =
      writable && backing_file.writable_refs == 0 && !adopted_.contains(id);
  if (writes_end) {
    // The end of the passthrough writes (see BeginWriting), first, for the
    // fill guards (EndWriting): a fill that read the attributes before the
    // last writes must not record them, and a sync point whose syncfs began
    // before them must not clear the dirty row (formal/dcfs_atime.tla:
    // EndWriting before the held fill).
    EndWriting(id);
    // A reader keeps the file held: from now on a sync point may clear its
    // row, so the hold gets its held_inodes row, with no copy (the writes
    // moved the attributes), unless it has one (WriterLeavesMarkCode). If
    // that write fails, the mutation's dirty row stays until a reconcile
    // writes it: at a request's end (ReconcileUnmarked), or the next open
    // that joins the hold (OpenInode).
    if (!last) {
      if (absl::Status marked = ReconcileHold(id); !marked.ok()) {
        LOG(ERROR) << "Release: could not record that inode " << id
                   << " stays held for reading after its last writer: "
                   << marked;
      }
    }
  }
  // The last release ends the hold and records what the kernel's reads and
  // writes through passthrough left (FillReleasedAttrs; design.md, "Access
  // times"). A release that leaves another open only drops its count
  // (FReleaseFrom). The last writer's own release has nothing to record
  // but the hold's end (ReconcileHold): its row is a mutation's since
  // BeginWriting, kept by every sync point while it was written,
  // EndWriting has just touched the guard, and the attributes stay unknown
  // until the last FORGET.
  if (last && writes_end) {
    open_files_held_.erase(id);
    if (absl::Status ended = ReconcileHold(id); !ended.ok()) {
      // As a failed record (below): the hold goes on, so that its
      // held_inodes row never outlives it (formal/dcfs.tla's
      // HeldMarkExact), until a later last release or the next start
      // (cache::RecoverDirty) ends it.
      open_files_held_.insert(id);
      LOG(WARNING) << "Release: could not end the hold of inode " << id
                   << ", left held: " << ended;
    }
  } else if (last) {
    open_files_held_.erase(id);
    // Whether the inode has a row is the row's to say, not removed_'s: a
    // removed object that got its row back before its settle has both, and
    // its hold's row ends here too (FillReleasedAttrs records nothing for
    // an inode with no row).
    if (absl::Status filled =
            FillReleasedAttrs(ctx_, id, backing_file.fd, &released);
        !filled.ok()) {
      // The record is the step that ends the hold (HeldFill), so a failed
      // one leaves the file held: no record makes its attributes current
      // until a later last release records (WriteAttrs: MayStoreUnseen),
      // and its held_inodes row, which the transaction left, ends at the
      // next start (cache::RecoverDirty) if no release records first.
      open_files_held_.insert(id);
      LOG(WARNING) << "Release: could not record the attributes of inode " << id
                   << " read through its held descriptor, leaving "
                   << "them unknown: " << filled;
    } else if (released.stx_mask == 0) {
      LOG(WARNING) << "Release: could not read the attributes of inode " << id
                   << " through its held descriptor; recorded them unknown";
    }
    if (!open_files_held_.contains(id)) unmarked_holds_.erase(id);
  }
  if (writes_end && !removed_.Contains(id)) {
    // For the FORGET to compare with (written_'s StoreFields) and the row
    // lifetime below: a read of the still-open shared fd (the last writer's
    // release records nothing). A removed object has no written_ entry;
    // every other file has the one its BeginWriting gave it, so a refusal
    // is a broken invariant, logged; the FORGET then records the
    // attributes as a mutation does.
    if (absl::StatusOr<struct statx> read =
            ReadAttrsFromFd(ctx_, id, backing_file.fd);
        read.ok()) {
      released = *read;
    } else {
      LOG(WARNING) << "Release: could not read the attributes of inode " << id
                   << " from its open fd: " << read.status();
    }
    if (released.stx_mask != 0) {
      if (absl::Status noted = written_.NoteReleased(
              id, WrittenFiles::StoreFields::Of(released));
          !noted.ok()) {
        LOG(ERROR) << "Release: " << noted;
      }
    }
    ResolveSideEffectXattrs(id, kXattrsRemovedByWrite, backing_file.fd,
                            "Release");
  }
  if (!last) {
    // The revalidation model's ReleaseF (formal/reval.tla).
    ctx_.events->FileReleased(ctx_, id, writable, SharedFdOf(id));
    NoteLifetime(id, LifetimeStep::kReleased, writable ? 1 : 0);
    return req.ReplyErrno(0);
  }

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
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
  if (attr.ok() && !attr->valid && released.stx_mask != 0) {
    delete_row = released.stx_nlink == 0;
  }
  if (!attr.ok() && !absl::IsNotFound(attr.status())) {
    LOG(WARNING) << "Release: could not read the cached attributes of inode "
                 << id << ", keeping its row: " << attr.status();
  }

  if (backing_file.backing_id > 0) {
    if (absl::Status closed = req.PassthroughClose(backing_file.backing_id);
        !closed.ok()) {
      LOG(ERROR) << "Release: closing passthrough backing id "
                 << backing_file.backing_id << " of inode " << id
                 << " failed: " << closed;
    }
  }
  // Erasing drops the BackingFile, whose FileDescriptor closes our own fd
  // (the kernel took its own reference to the backing file back in
  // PassthroughOpen, independent of this one) -- unless the file is gone
  // and the kernel still holds its nodeid: then the fd is kept for the
  // removed record (RetireRemoved).
  std::optional<FileDescriptor> held;
  if (delete_row) held = std::move(backing_file.fd);
  // See design.md "mmap after close" (held-fd workaround): a written file
  // keeps an O_PATH descriptor until its last FORGET, which pins the
  // backing inode for the reconciliation there. O_PATH: no open file the
  // backing filesystem would see (no writer, no lease), only a reference.
  // At most written_.max_held() of them (review M-1): beyond that the file
  // holds none, and its FORGET is the phase 1 alone. One held since an earlier
  // close is the same object (it pins it) and stays: no reopen, and none
  // lost to EMFILE.
  if (written_.Contains(id) && !delete_row && !written_.Holds(id)) {
    if (!written_.HasRoom()) {
      // At cap 0 the constructor said so already.
      if (!held_cap_logged_ && written_.max_held() > 0) {
        held_cap_logged_ = true;
        LOG(WARNING) << "Release: " << written_.held()
                     << " written files already "
                     << "hold a descriptor (the cap); files written from now "
                        "on hold none until some are forgotten, and their "
                        "last FORGET marks their attributes unknown instead";
      }
    } else {
      BackingCall("ReopenFd");
      absl::StatusOr<FileDescriptor> path_fd =
          ReopenFd(backing_file.fd, O_PATH | O_CLOEXEC);
      if (path_fd.ok()) {
        RETURN_IF_ERROR(written_.Hold(id, *std::move(path_fd)));
      } else {
        LOG(WARNING) << "Release: could not hold written inode " << id
                     << " until its FORGET (its reconciliation there will "
                        "mark its attributes unknown instead): "
                     << path_fd.status();
      }
    }
  }
  backing_files_.erase(backing_it);
  ctx_.events->FileReleased(ctx_, id, writable, SharedFdOf(id));
  if (delete_row) {
    if (absl::Status retired = RetireRemoved(id, std::move(held));
        !retired.ok()) {
      LOG(WARNING) << "Release: could not delete the row of unlinked inode "
                   << id << ": " << retired;
    }
  }
  // The lifetime model's Release (formal/lifetime.tla), after the
  // retirement.
  NoteLifetime(id, LifetimeStep::kReleased, writable ? 1 : 0);
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Fsync(FuseRequest &req, fuse_ino_t ino, int datasync,
                               fuse_file_info &fi) {
  auto it = open_files_.find(fi.fh);
  RET_CHECK(it != open_files_.end()) << "Fsync on unknown handle " << fi.fh;
  InodeId id = it->second.ino;
  auto backing_it = backing_files_.find(id);
  RET_CHECK(backing_it != backing_files_.end())
      << "Fsync on inode " << id << " with no BackingFile";
  const FileDescriptor &fd = backing_it->second.fd;
  // A writable open's attributes are not recorded, as in Flush().
  // Backing durability is the backing filesystem's own job; passing the
  // sync through is still correct (and cheap) regardless of `writable`.
  // An interruption point before the fsync (dcfs/interruption_point.h):
  // an fsync replied EINTR did not run; after it only the cache's durable
  // point and the reply follow.
  RETURN_IF_ERROR(
      CheckInterrupted(ctx_, InterruptionPoint("an fsync's syscall")));
  BackingCall("FsyncFd");
  RETURN_IF_ERROR(FsyncFd(fd, datasync != 0));
  // The fsync makes durable what the backing filesystem's fsync does, no
  // more (a sync point that runs no syncfs, so the dirty set stays; step
  // 25.28b).
  // What dcfs cached about the file (its inode number, the handle an NFS
  // client holds) is made durable with it.
  RETURN_IF_ERROR(MakeCacheDurable());
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Opendir(FuseRequest &req, fuse_ino_t ino,
                                 fuse_file_info &fi) {
  InodeId id = static_cast<InodeId>(ino);
  // A mountpoint opens with nothing behind it (Readdir lists it empty).
  if (ctx_.mountpoints.Covers(id)) return req.ReplyOpen(fi);
  // Listing a stub is looking inside the boundary.
  if (IsStub(id)) return RefuseStub(req, id, "opendir");
  // A removed directory can still be opened (by a process whose working
  // directory it was); the kernel itself then answers its reads with
  // ENOENT, as for any removed directory.
  ASSIGN_OR_RETURN(ReplyAttr reply, RequireAttrOrRemoved(id));
  // An interruption point before a refresh, if one is needed
  // (formal/dcfs.tla's Interrupt at GA_stat).
  ASSIGN_OR_RETURN(
      reply, FreshAttr(id, reply, InterruptionPoint("an opendir's refresh")));
  if (!S_ISDIR(reply.attr.st.st_mode)) return req.ReplyErrno(ENOTDIR);
  return req.ReplyOpen(fi);
}

namespace {

constexpr InterruptionPoint kListingParent("a listing's \"..\"");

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

}  // namespace

absl::StatusOr<std::vector<DirCacheFS::Listed>> DirCacheFS::ListCached(
    InodeId dir, int64_t cursor, size_t budget,
    absl::FunctionRef<size_t(std::string_view)> entry_size) {
  // A readdir reply is built from the cached dentries (its offsets are
  // their rowids), so it needs the listing recorded, not just read. An
  // incomplete directory is populated once and checked again. Only another
  // request can keep that population from being recorded (a guard event of
  // `dir`, or its epoch moving, between the population's snapshot and its
  // commit: see CanFill). Today nothing else runs; under coroutines
  // the kernel's lock on `dir`, held across a READDIR, keeps out every
  // mutation of its names (formal/README.md, KernelDirLock), not every
  // guard event of `dir`. A listing that could not be recorded is
  // reported (EAGAIN), not populated again.
  // TODO(coroutines): wait for what kept it from being recorded instead.
  //
  // The invariant this relies on (formal/ finding readdirplus_unlocked):
  // the IsDirComplete check that vouches for a listing and the ListDir
  // that builds it run with no backing syscall between them -- under
  // coroutines, no suspension point -- so no name can become unknown in
  // between. ListDir skips every row that is not present, so a name made
  // unknown after the check (a mutation's phase 1) would otherwise be left
  // out although it may still exist. Only cache reads happen from the
  // check to the return; the callers' "." and ".." (ParentOf, EntryFor's
  // refresh) and readdirplus's per-entry EntryFor come after, and serve
  // this snapshot, which was the directory's state when it was checked.
  ASSIGN_OR_RETURN(bool complete, IsDirComplete(ctx_, dir));
  // Model: ReaddirStep (or the readdir's Arrive); a listing served is taken
  // right below, with no syscall in between.
  ctx_.events->ListChecked(ctx_, dir, complete);
  if (!complete) {
    // Recorded or not, completeness is checked again: only that check may
    // vouch for the listing.
    ASSIGN_OR_RETURN(Populated populated, PopulateDirectory(ctx_, dir));
    ASSIGN_OR_RETURN(complete, IsDirComplete(ctx_, dir));
    // Model: ReaddirStep after the population.
    ctx_.events->ListChecked(ctx_, dir, complete);
    // A subvolume it could not identify (left unknown) keeps the listing
    // incomplete for as long as it cannot be: why, not EAGAIN.
    if (!complete) RETURN_IF_ERROR(populated.unidentified);
  }
  if (!complete) {
    return ProducedErrnoToStatus(
        EAGAIN, absl::StrCat("Directory ", dir,
                             " changed while being listed: its listing "
                             "could not be recorded"));
  }
  std::vector<Listed> listed;
  size_t used = 0;
  // Rows to read per query: what a reply of `budget` bytes can hold at the
  // smallest entry (a one-byte name), not the cache's usual 64.
  const size_t smallest = entry_size("a");
  const int64_t rows = static_cast<int64_t>(budget / smallest) + 1;
  RETURN_IF_ERROR(ListDir(
      ctx_, dir, cursor,
      [&](std::string_view name, InodeId child, int64_t next_cursor,
          const CachedAttr *attr) -> absl::StatusOr<bool> {
        // Stop once the reply is full: the kernel will call again from the
        // cursor this entry's offset encodes.
        const size_t size = entry_size(name);
        if (used + size > budget) return false;
        listed.push_back({.name = std::string(name),
                          .child = child,
                          .next_cursor = next_cursor,
                          .attr = attr != nullptr
                                      ? std::optional<CachedAttr>(*attr)
                                      : std::nullopt});
        used += size;
        return true;
      },
      rows));
  return listed;
}

absl::Status DirCacheFS::AppendDirEntries(InodeId dir, off_t off,
                                          const std::vector<Listed> &listed,
                                          std::vector<FuseDirEntry> &entries) {
  if (off < 1) {
    ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(dir));
    entries.push_back({.name = ".", .stbuf = DotStat(attr), .off = 1});
  }
  if (off < 2) {
    // The root is its own parent (ParentOf), as a mount's root is: what is
    // above --source is not part of the tree dcfs serves.
    ASSIGN_OR_RETURN(
        InodeId parent,
        ParentOf(ctx_, dir, OnceListingHasEntries(entries, kListingParent)));
    ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(parent));
    entries.push_back({.name = "..", .stbuf = DotStat(attr), .off = 2});
  }
  for (const Listed &e : listed) {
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

absl::Status DirCacheFS::AppendDirEntriesPlus(
    InodeId dir, off_t off, const std::vector<Listed> &listed,
    std::vector<FuseDirEntryPlus> &entries) {
  constexpr InterruptionPoint kRefresh("refreshing a listing's entry");
  if (off < 1) {
    ASSIGN_OR_RETURN(fuse_entry_param entry,
                     EntryFor(dir, OnceListingHasEntries(entries, kRefresh)));
    entries.push_back({.name = ".", .entry = entry, .off = 1});
  }
  if (off < 2) {
    ASSIGN_OR_RETURN(
        InodeId parent,
        ParentOf(ctx_, dir, OnceListingHasEntries(entries, kListingParent)));
    ASSIGN_OR_RETURN(
        fuse_entry_param entry,
        EntryFor(parent, OnceListingHasEntries(entries, kRefresh)));
    entries.push_back({.name = "..", .entry = entry, .off = 2});
  }
  // EntryFor may refresh an entry's attributes (syscalls; a fill, guarded on
  // its own). Only entries that fit the reply were listed, so nothing is
  // refreshed for an entry the reply then drops.
  for (const Listed &e : listed) {
    std::optional<InterruptionPoint> point =
        OnceListingHasEntries(entries, kRefresh);
    // Before its entry: a mountpoint's is its empty directory.
    if (dir == kRootInode) {
      RETURN_IF_ERROR(NoteMountpoint(ctx_, e.name, e.child));
    }
    absl::StatusOr<fuse_entry_param> entry =
        [&]() -> absl::StatusOr<fuse_entry_param> {
      if (ctx_.mountpoints.Covers(e.child)) return MountpointEntry(e.child);
      if (e.attr.has_value()) return EntryForAttr(e.child, *e.attr, point);
      return EntryFor(e.child, point);
    }();
    // A stub whose name no longer holds its subvolume (PinBoundary
    // marked the name unknown, so the next lookup probes it): listed as
    // READDIR lists it, from its row, with nodeid 0, which the kernel links
    // nothing for (fs/fuse/readdir.c:fuse_direntplus_link, Linux v6.18).
    // getdents is not retried, so failing would lose the whole listing.
    if (!entry.ok() && IsStub(e.child) &&
        GetErrnoFromStatus(entry.status()).value_or(0) == ESTALE) {
      ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(e.child));
      entry = fuse_entry_param{};
      entry->attr.st_ino = row.backing_ino;
      entry->attr.st_mode = row.st.st_mode;
    }
    RETURN_IF_ERROR(entry.status());
    entries.push_back(
        {.name = e.name, .entry = *entry, .off = e.next_cursor + 2});
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::Readdir(FuseRequest &req, fuse_ino_t ino, size_t size,
                                 off_t off, fuse_file_info &fi) {
  InodeId dir = static_cast<InodeId>(ino);
  if (ctx_.mountpoints.Covers(dir)) {
    // Its "." and "..", as an empty directory lists, with the inode
    // numbers a stat of each shows (MountpointEntry; SOURCE's root's, as
    // any listing's DotStat).
    std::vector<FuseDirEntry> entries;
    if (off < 1) {
      ASSIGN_OR_RETURN(fuse_entry_param self, MountpointEntry(dir));
      entries.push_back(
          {.name = ".",
           .stbuf = {.st_ino = self.attr.st_ino, .st_mode = S_IFDIR},
           .off = 1});
    }
    if (off < 2) {
      ASSIGN_OR_RETURN(CachedAttr root, RequireAttr(kRootInode));
      entries.push_back({.name = "..", .stbuf = DotStat(root), .off = 2});
    }
    return req.ReplyDirs(entries, size);
  }
  if (IsStub(dir)) return RefuseStub(req, dir, "readdir");
  size_t used = 0;
  if (off < 1) used += DirEntrySize(".");
  if (off < 2) used += DirEntrySize("..");
  // First, before any syscall: see ListCached.
  ASSIGN_OR_RETURN(std::vector<Listed> listed,
                   ListCached(dir, CursorFromOffset(off),
                              size > used ? size - used : 0, DirEntrySize));
  // Served from the cache: the access time is stamped there (step 23.8),
  // once per listing (at its first reply; relatime would make the later
  // ones no-ops anyway).
  if (off == 0) StampAtime(dir);

  std::vector<FuseDirEntry> entries;
  // Between the failure and the reply: an interrupt after some entries
  // were built replies those.
  absl::Status built = AppendDirEntries(dir, off, listed, entries);
  RETURN_IF_ERROR(ShortListingOnInterrupt(built, entries.size()));
  return req.ReplyDirs(entries, size);
}

absl::Status DirCacheFS::Readdirplus(FuseRequest &req, fuse_ino_t ino,
                                     size_t size, off_t off,
                                     fuse_file_info &fi) {
  InodeId dir = static_cast<InodeId>(ino);
  if (ctx_.mountpoints.Covers(dir)) {
    // Its "." and "..", as an empty directory lists; the kernel links
    // neither (fs/fuse/readdir.c:fuse_direntplus_link, Linux v6.18), so no
    // lookup is counted.
    std::vector<FuseDirEntryPlus> entries;
    if (off < 1) {
      ASSIGN_OR_RETURN(fuse_entry_param entry, MountpointEntry(dir));
      entries.push_back({.name = ".", .entry = entry, .off = 1});
    }
    if (off < 2) {
      ASSIGN_OR_RETURN(fuse_entry_param entry, EntryFor(kRootInode));
      entries.push_back({.name = "..", .entry = entry, .off = 2});
    }
    return req.ReplyDirsPlus(entries, size);
  }
  if (IsStub(dir)) return RefuseStub(req, dir, "readdirplus");
  size_t used = 0;
  if (off < 1) used += DirEntryPlusSize(".");
  if (off < 2) used += DirEntryPlusSize("..");
  // First, before any syscall: see ListCached.
  ASSIGN_OR_RETURN(std::vector<Listed> listed,
                   ListCached(dir, CursorFromOffset(off),
                              size > used ? size - used : 0, DirEntryPlusSize));
  // Served from the cache: the access time is stamped there (step 23.8),
  // once per listing, as for Readdir.
  if (off == 0) StampAtime(dir);

  std::vector<FuseDirEntryPlus> entries;
  // The placeholders listed in a reply that did not reach the kernel go.
  absl::Cleanup settle = [&] {
    for (const FuseDirEntryPlus &e : entries) {
      SettlePlaceholder(static_cast<InodeId>(e.entry.ino));
    }
  };
  // Between the failure and the reply: an interrupt after some entries
  // were built replies those.
  absl::Status built = AppendDirEntriesPlus(dir, off, listed, entries);
  RETURN_IF_ERROR(ShortListingOnInterrupt(built, entries.size()));
  RETURN_IF_ERROR(req.ReplyDirsPlus(entries, size));
  // The kernel counts a lookup for every entry in the reply with a nonzero
  // nodeid except "." and ".." (fuse_direntplus_link), whether or not it
  // fits the caller's buffer (it sends FORGET for those it cannot link).
  // Every entry collected above fits the reply (checked as it was listed),
  // so all of them were sent. A nodeid given its row back by the listing
  // answers from the row (as at ReplyEntry).
  SettleReinstated();
  for (const FuseDirEntryPlus &e : entries) {
    if (e.name != "." && e.name != ".." && e.entry.ino != 0) {
      ++lookups_[static_cast<InodeId>(e.entry.ino)];
      NoteLifetime(static_cast<InodeId>(e.entry.ino), LifetimeStep::kLookup);
    }
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::Releasedir(FuseRequest &req, fuse_ino_t ino,
                                    fuse_file_info &fi) {
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Fsyncdir(FuseRequest &req, fuse_ino_t ino,
                                  int datasync, fuse_file_info &fi) {
  InodeId id = static_cast<InodeId>(ino);
  if (IsStub(id)) return RefuseStub(req, id, "fsyncdir");
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // A removed directory (step 23.2): through its record's descriptor.
    BackingCall("FsyncDirFd");
    RETURN_IF_ERROR(FsyncDirFd(it->second.fd, datasync != 0));
    RETURN_IF_ERROR(MakeCacheDurable());
    return req.ReplyErrno(0);
  }
  // Missing row -> ESTALE; see RequireAttr(). There is no phase 1/3 here:
  // the syscall, then the cache's durable point, as in Fsync().
  RETURN_IF_ERROR(RequireAttr(id).status());
  RETURN_IF_ERROR(
      CheckInterrupted(ctx_, InterruptionPoint("an fsyncdir's syscall")));
  RETURN_IF_ERROR(FsyncDir(ctx_, id, datasync != 0));
  RETURN_IF_ERROR(MakeCacheDurable());
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Statfs(FuseRequest &req, fuse_ino_t ino) {
  InodeId id = static_cast<InodeId>(ino);
  // StatFilesystem() calls GetAttr() itself (it isn't a
  // DirCacheFS method and so can't use RequireAttr()); check here first so
  // a stale nodeid comes back ESTALE rather than whatever plain NotFound
  // maps to.
  RETURN_IF_ERROR(RequireAttrOrRemoved(id).status());
  // Every object dcfs serves is on the source filesystem (it reads a clone
  // of SOURCE's mount, with nothing mounted below it: CloneSource), so the
  // root answers for a removed one, and for a stub.
  if (removed_.Contains(id) || IsStub(id)) id = kRootInode;
  ASSIGN_OR_RETURN(struct statvfs st, StatFilesystem(ctx_, id));
  return req.ReplyStatfs(st);
}

absl::Status DirCacheFS::Setxattr(FuseRequest &req, fuse_ino_t ino,
                                  std::string_view name, std::string_view value,
                                  int flags) {
  InodeId id = static_cast<InodeId>(ino);
  if (IsStub(id)) return RefuseStub(req, id, "setxattr");
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // A removed object (step 23.2; see Setattr): through its descriptor.
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    // Only the access ACL's set needs the object's ids (its CAP_FSETID).
    if (name == kAclAccessXattr) {
      ASSIGN_OR_RETURN(ReplyAttr before, RequireAttrOrRemoved(id));
      RETURN_IF_ERROR(SetCapFsetidForAcl(req, opts_.proc_dir, name,
                                         before.attr.st, caller));
    }
    BackingCall("SetXattrFd");
    RETURN_IF_ERROR(SetXattrFd(caller, it->second.fd, name, value, flags));
    // As below.
    DropKernelAttrs(std::to_array({id}), "Setxattr");
    return req.ReplyErrno(0);
  }
  // Missing row -> ESTALE; see RequireAttr().
  ASSIGN_OR_RETURN(CachedAttr current, RequireAttr(id));
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  RETURN_IF_ERROR(
      SetCapFsetidForAcl(req, opts_.proc_dir, name, current.st, caller));

  // Phase 1: mark this one xattr unknown, not the whole set (see
  // ForgetXattr), and the attributes (setxattr(2) bumps ctime).
  ASSIGN_OR_RETURN(Mutation mutation, BeginXattrChange(ctx_, id, name));
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted = CheckInterrupted(
          ctx_, InterruptionPoint("an xattr change's syscall"));
      !interrupted.ok()) {
    mutation.End();
    return interrupted;
  }

  // Phase 2: the backing syscall, reusing this inode's shared backing fd
  // (see the BackingFile map) if one is already open. XATTR_CREATE/
  // XATTR_REPLACE in `flags`, and EPERM for "user." on a symlink or
  // special file, pass straight through from the real syscall.
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::StatusOr<XattrReadBack> stored =
      SetXattr(ctx_, caller, id, name, value, flags, OpenFdOf(id));
  // Model: AttrChangeSyscall.
  ctx_.events->MutationSyscall(ctx_, stored.status());
  if (!stored.ok()) {
    mutation.End();
    // `name` stays unknown (the syscall may or may not have changed it),
    // for the next reader to resolve; the attributes are refreshed as a
    // best effort, as Setattr does on its own phase-2 failure.
    NoteBestEffort("refresh after a failed setxattr", RefreshAttrsOf(id));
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
  AttrChangePhase3(mutation, id, std::nullopt, {}, "Setxattr", [&] {
    if (!stored->ok()) return absl::OkStatus();
    return RecordPhase3Xattr(ctx_, mutation, id, name, **stored);
  });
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
absl::Status DirCacheFS::Getxattr(FuseRequest &req, fuse_ino_t ino,
                                  std::string_view name, size_t size) {
  InodeId id = static_cast<InodeId>(ino);
  // Establishes the row exists (ESTALE via RequireAttr() if not) before
  // treating a NotFound from GetXattr() below as "no such xattr"
  // (ENODATA): that call's own NotFound doesn't distinguish a missing row
  // from a present row with no such xattr.
  RETURN_IF_ERROR(RequireAttrOrRemoved(id).status());
  // A stub has no xattrs (the kernel asks for its ACLs when checking
  // permissions on it: none, so its mode decides).
  if (IsStub(id)) return req.ReplyErrno(ENODATA);
  std::optional<XattrBytes> read;
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // Read through the held descriptor (the kernel asks for the ACLs of a
    // removed directory, say, when checking an open of it).
    BackingCall("ReadXattrFdSized");
    ASSIGN_OR_RETURN(read, ReadXattrFdSized(it->second.fd, name, size));
  } else {
    absl::StatusOr<std::optional<std::string>> value = GetXattr(ctx_, id, name);
    if (!value.ok()) {
      if (absl::IsNotFound(value.status())) return req.ReplyErrno(ENODATA);
      return value.status();
    }
    if (value->has_value()) {
      return ReplyXattr(req, size, (*value)->size(), **value);
    }
    // Unknown: resolve just this name (a sizing and a read), record it and
    // answer from what was read; a refresh that raced is the backing's own
    // answer to the client's request.
    ASSIGN_OR_RETURN(read,
                     ResolveXattrForClient(ctx_, id, name, size, OpenFdOf(id)));
  }
  if (!read.has_value()) return req.ReplyErrno(ENODATA);
  return ReplyXattr(req, size, read->length, read->bytes);
}

namespace {

// The prefix of the trusted.* xattr names (include/uapi/linux/xattr.h:
// XATTR_TRUSTED_PREFIX (Linux v7.3-rc7)).
constexpr std::string_view kTrustedXattrPrefix = "trusted.";

bool IsTrustedXattr(std::string_view name) {
  return absl::StartsWith(name, kTrustedXattrPrefix);
}

// To whom a backing filesystem's listxattr(2) lists trusted.* names, by its
// type (statfs(2)'s f_type). The VFS filters nothing in a listing
// (fs/xattr.c:vfs_listxattr); each filesystem decides (all Linux v7.3-rc7).
enum class TrustedNamesListedTo {
  // btrfs: fs/btrfs/xattr.c:btrfs_listxattr lists every name it holds.
  kAnyone,
  // capable(CAP_SYS_ADMIN): ext2, ext3 and ext4, which share one magic
  // (fs/ext4/xattr_trusted.c:ext4_xattr_trusted_list,
  // fs/ext2/xattr_trusted.c:ext2_xattr_trusted_list), xfs
  // (fs/xfs/xfs_xattr.c:xfs_xattr_put_listent) and tmpfs
  // (mm/shmem.c:shmem_listxattr, fs/xattr.c:simple_xattr_list's
  // ns_capable_noaudit(&init_user_ns, CAP_SYS_ADMIN)).
  kCapSysAdmin,
  // Any other: dcfs does not know, and asks the backing as the caller.
  kUnknown,
};

TrustedNamesListedTo TrustedNamesListedBy(int64_t f_type) {
  switch (f_type) {
    case BTRFS_SUPER_MAGIC:
      return TrustedNamesListedTo::kAnyone;
    case EXT4_SUPER_MAGIC:
    case XFS_SUPER_MAGIC:
    case TMPFS_MAGIC:
      return TrustedNamesListedTo::kCapSysAdmin;
    default:
      return TrustedNamesListedTo::kUnknown;
  }
}

// Whether a backing listxattr(2) made as `caller` lists the trusted.* names
// root does: for root, whose backing calls keep the daemon's capabilities
// (backing.cc's AsCaller), and for a caller /proc shows holding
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

// The names of `id`'s xattrs, refreshed as root (RefreshXattrs,
// which records the whole set), or nullopt where the refresh raced a writer
// (IsXattrRace) and recorded nothing.
absl::StatusOr<std::optional<std::vector<std::string>>> RefreshedXattrNames(
    Context &ctx, InodeId id) {
  absl::StatusOr<std::vector<std::pair<std::string, std::string>>> xattrs =
      RefreshXattrs(ctx, id);
  if (!xattrs.ok()) {
    if (IsXattrRace(xattrs.status())) return std::nullopt;
    return xattrs.status();
  }
  std::vector<std::string> names;
  for (auto &[name, value] : *xattrs) names.push_back(std::move(name));
  return names;
}

// Whether the backing filesystem `id` is on lists its trusted.* names to
// `caller`: kAnyone for a caller that ListsTrustedXattrs, else the rule of
// that filesystem's type (the source's, now that no other filesystem is
// served), from its row in the cache: two cache reads, no backing call.
absl::StatusOr<TrustedNamesListedTo> TrustedNamesListedToCaller(
    Context &ctx, const Credentials &caller, InodeId id) {
  if (ListsTrustedXattrs(caller)) return TrustedNamesListedTo::kAnyone;
  ASSIGN_OR_RETURN(CachedAttr attr, GetAttr(ctx, id));
  ASSIGN_OR_RETURN(FilesystemRow fs, GetFilesystem(ctx, attr.device));
  return TrustedNamesListedBy(fs.fstype);
}

}  // namespace

// As Getxattr: the cached names answer; an unknown set is refreshed (one
// listxattr sizing and read, and a getxattr sizing and read per name) and
// answered from what was read; a refresh that raced passes the client's own
// request through once, as the caller. A caller that may be listed fewer
// names than root (ListsTrustedXattrs) is answered without the trusted.*
// names where the backing filesystem's type hides them from it
// (TrustedNamesListedBy), and, for a type dcfs does not know, by the
// backing, as the caller. A removed object's names are listed as the
// caller, through its descriptor.
absl::Status DirCacheFS::Listxattr(FuseRequest &req, fuse_ino_t ino,
                                   size_t size) {
  InodeId id = static_cast<InodeId>(ino);
  // See Getxattr(): establishes the row exists (ESTALE via RequireAttr()
  // if not) before relying on ListXattrs()'s own NotFound, which
  // only ever means a missing row here (unlike GetXattr(), it has no
  // "not found" outcome of its own to conflate it with).
  RETURN_IF_ERROR(RequireAttrOrRemoved(id).status());
  std::optional<std::vector<std::string>> names;
  if (IsStub(id) || ctx_.mountpoints.Covers(id)) {
    names.emplace();  // None (see Getxattr; a mountpoint's empty directory).
  } else if (auto it = removed_.Find(id); it != removed_.end()) {
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    BackingCall("ListXattrsFdSized");
    ASSIGN_OR_RETURN(XattrBytes read,
                     ListXattrsFdSized(caller, it->second.fd, size));
    return ReplyXattr(req, size, read.length, read.bytes);
  } else {
    ASSIGN_OR_RETURN(names, ListXattrs(ctx_, id));
  }
  // The backing's answer to the client's request, as `caller`.
  auto list_as_caller = [&](const Credentials &caller) -> absl::Status {
    ASSIGN_OR_RETURN(XattrBytes read, ListXattrsSized(ctx_, caller, id, size));
    return ReplyXattr(req, size, read.length, read.bytes);
  };
  if (!names.has_value()) {
    // Unknown: refreshed as root, the whole set, which the cache records.
    ASSIGN_OR_RETURN(names, RefreshedXattrNames(ctx_, id));
  }
  if (!names.has_value()) {
    // A refresh that raced a writer: the client's own request goes to the
    // backing once, as the caller, and nothing is recorded.
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    return list_as_caller(caller);
  }
  // The cache holds the names root lists. A caller without CAP_SYS_ADMIN
  // may be listed fewer, as the backing filesystem's type decides
  // (TrustedNamesListedBy): its sizing and its read alike are answered
  // without the trusted.* names where the type hides them, from the cache;
  // where dcfs does not know the type, by the backing, as the caller, and
  // recorded nowhere.
  if (std::ranges::any_of(*names, IsTrustedXattr)) {
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    ASSIGN_OR_RETURN(TrustedNamesListedTo listed,
                     TrustedNamesListedToCaller(ctx_, caller, id));
    if (listed == TrustedNamesListedTo::kUnknown) return list_as_caller(caller);
    if (listed == TrustedNamesListedTo::kCapSysAdmin) {
      std::erase_if(*names, IsTrustedXattr);
    }
  }
  std::string buf = XattrListBytes(*std::move(names));
  return ReplyXattr(req, size, buf.size(), buf);
}

absl::Status DirCacheFS::Removexattr(FuseRequest &req, fuse_ino_t ino,
                                     std::string_view name) {
  InodeId id = static_cast<InodeId>(ino);
  if (IsStub(id)) return RefuseStub(req, id, "removexattr");
  if (auto it = removed_.Find(id); it != removed_.end()) {
    // A removed object (step 23.2; see Setattr): through its descriptor.
    ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
    BackingCall("RemoveXattrFd");
    RETURN_IF_ERROR(RemoveXattrFd(caller, it->second.fd, name));
    NoteXattrRemoved(id, name);
    // As Setxattr's.
    DropKernelAttrs(std::to_array({id}), "Removexattr");
    return req.ReplyErrno(0);
  }
  // Missing row -> ESTALE; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(id).status());
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));

  // Phase 1, as Setxattr.
  ASSIGN_OR_RETURN(Mutation mutation, BeginXattrChange(ctx_, id, name));
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted = CheckInterrupted(
          ctx_, InterruptionPoint("an xattr change's syscall"));
      !interrupted.ok()) {
    mutation.End();
    return interrupted;
  }

  // Phase 2: ENODATA (already removed, or never existed) passes straight
  // through from the real syscall.
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status remove_status =
      RemoveXattr(ctx_, caller, id, name, OpenFdOf(id));
  // Model: AttrChangeSyscall.
  ctx_.events->MutationSyscall(ctx_, remove_status);
  if (!remove_status.ok()) {
    mutation.End();
    // As Setxattr: `name` stays unknown.
    NoteBestEffort("refresh after a failed removexattr", RefreshAttrsOf(id));
    return remove_status;
  }
  NoteXattrRemoved(id, name);

  // Phase 3, one transaction (row F1513; AttrChangePhase3): `name` absent
  // and the attributes (removexattr(2) bumps ctime), unless another
  // mutation of `id` overlapped this one: then they stay unknown. Failures
  // are logged, never replied (audit-races F7).
  AttrChangePhase3(mutation, id, std::nullopt, {}, "Removexattr", [&] {
    return RecordPhase3Xattr(ctx_, mutation, id, name, std::nullopt);
  });
  // As Setxattr's.
  DropKernelAttrs(std::to_array({id}), "Removexattr");
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Access(FuseRequest &req, fuse_ino_t ino, int mask) {
  // Init() refuses a mount without default_permissions, under which the
  // kernel never sends ACCESS (fuse_permission, fs/fuse/dir.c). Should one
  // arrive anyway, deny it: dcfs checks nothing itself, and ENOSYS would
  // make the kernel allow every later access(2) without asking
  // (fc->no_access). Logged at most once a minute: without
  // default_permissions the kernel sends one per access(2) and chdir(2).
  LOG_EVERY_N_SEC(ERROR, 60)
      << "ACCESS received: default_permissions is not in effect; denying "
         "(nodeid "
      << ino << ", mask " << mask << ")";
  return req.ReplyErrno(EACCES);
}

absl::Status DirCacheFS::Create(FuseRequest &req, fuse_ino_t parent_ino,
                                std::string_view name, mode_t mode,
                                fuse_file_info &fi) {
  InodeId parent = static_cast<InodeId>(parent_ino);
  if (IsStub(parent)) return RefuseStub(req, parent, "create");

  // Phase 2 here also creates the new file, with the caller's exact flags
  // (so O_TRUNC/O_EXCL/the requested access mode all apply as the caller
  // asked -- this is how e.g. `echo x > newfile` and O_EXCL work). That fd
  // is used only to create/truncate the file; it is not kept -- once
  // RecordNewChild (below) has probed the result, a fresh shared backing
  // descriptor for this (brand new, so definitely not already open) inode
  // is opened via MakeBackingFile, exactly like Open()'s, so a concurrent
  // Open()/Create() of the same inode later reuses it regardless of what
  // access mode this call asked for.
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
  bool writable = (fi.flags & O_ACCMODE) != O_RDONLY;
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  ASSIGN_OR_RETURN(NewChild child,
                   CreateChild(
                       parent, name,
                       [&](const FileDescriptor &parent_fd) -> absl::Status {
                         return CreateAt(ctx_, caller, parent_fd, name,
                                         fi.flags, mode)
                             .status();
                       },
                       writable));
  absl::StatusOr<BackingFile> made = MakeBackingFile(child.id);
  if (!made.ok()) return CreatedButNotCompleted(parent, name, made.status());
  BackingFile backing_file = *std::move(made);
  backing_file.refs = 1;
  if (writable) backing_file.writable_refs = 1;
  int backing_id = backing_file.backing_id;
  auto registered =
      backing_files_.emplace(child.id, std::move(backing_file)).first;
  open_files_held_.insert(child.id);
  // The create is failing after this point, so no Release will ever come
  // for this open. The name may be an adopted file's (CreateAt does not
  // force O_EXCL), though the kernel sends CREATE only for a name it found
  // absent with the parent's i_rwsem held from the LOOKUP on
  // (fs/namei.c:open_last_lookups and lookup_open, fs/fuse/dir.c:
  // fuse_atomic_open; Linux v6.18): a link made on the backing filesystem
  // behind dcfs meanwhile.
  auto undo = [&] {
    if (writable) EndFailedWriter(child.id, registered->second);
    if (backing_id > 0) req.PassthroughClose(backing_id).IgnoreError();
    backing_files_.erase(child.id);
    open_files_held_.erase(child.id);
    // The held_inodes row a read-only create's HoldInode wrote goes with
    // the hold; if it cannot, the hold stays (as a failed last release's).
    if (absl::Status ended = ReconcileHold(child.id); !ended.ok()) {
      open_files_held_.insert(child.id);
      LOG(WARNING) << "Create: could not end the hold of inode " << child.id
                   << ", left held: " << ended;
    }
  };
  // Phase 1 for every write the kernel will make through the passthrough
  // fd, as in Open(), right after the BackingFile is registered; a
  // read-only create holds the file as a cold read-only open does
  // (OpenInode: unknown on read).
  if (absl::Status status =
          writable ? BeginWriting(child.id) : HoldInode(ctx_, child.id);
      !status.ok()) {
    undo();
    return CreatedButNotCompleted(parent, name, status);
  }
  // After the BackingFile exists, so a writable create's still-unknown
  // attributes are served from its fd (RefreshAttrsOf), not a reopen; a
  // refresh that fails falls back to the probe's attributes.
  absl::StatusOr<fuse_entry_param> entry =
      EntryAfterPhase2(child.id, /*fetched=*/{}, child.stx);
  if (!entry.ok()) {
    undo();
    return CreatedButNotCompleted(parent, name, entry.status());
  }

  if (backing_id > 0) fi.backing_id = backing_id;
  fi.keep_cache = 0;

  uint64_t handle = next_handle_++;
  open_files_.emplace(handle, OpenFile{.ino = child.id, .writable = writable});
  fi.fh = handle;

  RETURN_IF_ERROR(req.ReplyCreate(*entry, fi));
  ++lookups_[child.id];
  // The revalidation model's OpenF (formal/reval.tla), of a new file.
  ctx_.events->FileOpened(ctx_, child.id, fi.flags, /*shared=*/false,
                          absl::OkStatus(), SharedFdOf(child.id));
  // The lifetime model's Create (formal/lifetime.tla).
  NoteLifetime(child.id, LifetimeStep::kCreated, writable ? 1 : 0);
  return absl::OkStatus();
}

absl::Status DirCacheFS::Fallocate(FuseRequest &req, fuse_ino_t ino, int mode,
                                   off_t offset, off_t length,
                                   fuse_file_info &fi) {
  InodeId id = static_cast<InodeId>(ino);
  auto backing_it = backing_files_.find(id);
  RET_CHECK(backing_it != backing_files_.end())
      << "Fallocate on inode " << id << " with no BackingFile";
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  const FileDescriptor &fd = backing_it->second.WriteFd();

  // Phase 1 (none for a removed object, which has no row: see Setattr).
  const bool removed = removed_.Contains(id);
  std::optional<Mutation> mutation;
  // The side-effect xattrs phase 1 forgot, which phase 3 reads back.
  std::vector<std::string_view> read_back;
  if (!removed) {
    ASSIGN_OR_RETURN(
        Mutation begun,
        BeginAttrChange(ctx_, id,
                        SideEffectXattrs{.removed = kXattrsRemovedByWrite,
                                         .forgotten = &read_back}));
    mutation.emplace(std::move(begun));
  }
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  RETURN_IF_ERROR(CheckInterrupted(ctx_, InterruptionPoint("a fallocate")));

  // Phase 2. The shared fd is O_RDONLY only when this inode could not be
  // opened O_RDWR (see MakeBackingFile); fallocate on it then fails EBADF,
  // exactly as the kernel would report for any write-family syscall on a
  // read-only fd -- no special-casing needed here.
  BackingCall("FallocateFd");
  absl::Status status = FallocateFd(caller, fd, mode, offset, length);
  if (removed) {
    RETURN_IF_ERROR(status);
    return req.ReplyErrno(0);
  }
  if (!status.ok()) {
    // A failure's refresh runs as an ordinary fill, after End() (hence
    // status is carried across it).
    mutation->End();
    NoteBestEffort("refresh after a failed fallocate",
                   RefreshAttrsFromFd(ctx_, id, fd));
    return status;
  }

  // Phase 3, at most one transaction (row F1513; AttrChangePhase3): the
  // attributes and the xattrs phase 1 forgot, read through `fd`; none while
  // the file is open for writing and phase 1 forgot none. Failures are
  // logged, never replied (audit-races F7).
  AttrChangePhase3(*mutation, id, fd, read_back, "Fallocate");
  return req.ReplyErrno(0);
}

absl::Status DirCacheFS::Lseek(FuseRequest &req, fuse_ino_t ino, off_t offset,
                               int whence, fuse_file_info &fi) {
  // An open file's request: its handle's inode has the shared backing fd,
  // which also serves a file removed while open (Release closes it, not
  // Unlink). It is not a mutation: no phase, no refresh; lseek changes
  // nothing the cache holds.
  auto open = open_files_.find(fi.fh);
  RET_CHECK(open != open_files_.end()) << "Lseek on unknown handle " << fi.fh;
  RET_CHECK_EQ(open->second.ino, static_cast<InodeId>(ino))
      << "Lseek on handle " << fi.fh << " of another inode";
  auto backing_it = backing_files_.find(open->second.ino);
  RET_CHECK(backing_it != backing_files_.end())
      << "Lseek on inode " << open->second.ino << " with no BackingFile";
  const BackingFile &backing_file = backing_it->second;
  if ((whence == SEEK_DATA || whence == SEEK_HOLE) &&
      backing_file.backing_id == 0 && backing_file.writable_refs > 0) {
    // No passthrough and a writer: its stores through a shared mapping sit
    // in the kernel's page cache and reach the backing at writeback or at
    // the unmap (fs/fuse/file.c: fuse_vma_close), so the backing's holes may
    // hold data the file has, and a copy by data ranges would lose it. Answer
    // as the kernel does for a daemon with no lseek operation (fuse_lseek's
    // fallback to generic_file_llseek): the file is all data, to its size.
    BackingCall("StatFd");
    ASSIGN_OR_RETURN(struct statx stx, StatFd(backing_file.fd));
    off_t size = static_cast<off_t>(stx.stx_size);
    if (offset < 0) return ErrnoToStatus(EINVAL, "lseek");
    if (offset >= size) return ErrnoToStatus(ENXIO, "lseek");
    return req.ReplyLseek(whence == SEEK_DATA ? offset : size);
  }
  BackingCall("LseekFd");
  ASSIGN_OR_RETURN(off_t result, LseekFd(backing_file.fd, offset, whence));
  return req.ReplyLseek(result);
}

absl::Status DirCacheFS::CopyFileRange(FuseRequest &req, fuse_ino_t ino_in,
                                       off_t off_in, fuse_file_info &fi_in,
                                       fuse_ino_t ino_out, off_t off_out,
                                       fuse_file_info &fi_out, size_t len,
                                       int flags) {
  auto in_it = open_files_.find(fi_in.fh);
  auto out_it = open_files_.find(fi_out.fh);
  RET_CHECK(in_it != open_files_.end())
      << "CopyFileRange from unknown handle " << fi_in.fh;
  RET_CHECK(out_it != open_files_.end())
      << "CopyFileRange to unknown handle " << fi_out.fh;
  const InodeId out = out_it->second.ino;
  auto in_backing = backing_files_.find(in_it->second.ino);
  auto out_backing = backing_files_.find(out);
  RET_CHECK(in_backing != backing_files_.end() &&
            out_backing != backing_files_.end())
      << "CopyFileRange on an inode with no BackingFile";
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  const FileDescriptor &out_fd = out_backing->second.WriteFd();

  // Phase 1, as a declined Write: the destination's attributes and the
  // xattrs a write removes (none for a removed object, which has no row:
  // see Setattr). The destination is open for writing, so its attributes
  // stay unknown until its last release anyway.
  const bool removed = removed_.Contains(out);
  std::optional<Mutation> mutation;
  // The side-effect xattrs phase 1 forgot, which phase 3 reads back.
  std::vector<std::string_view> read_back;
  if (!removed) {
    ASSIGN_OR_RETURN(
        Mutation begun,
        BeginAttrChange(ctx_, out,
                        SideEffectXattrs{.removed = kXattrsRemovedByWrite,
                                         .forgotten = &read_back}));
    mutation.emplace(std::move(begun));
  }
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted =
          CheckInterrupted(ctx_, InterruptionPoint("a copy_file_range"));
      !interrupted.ok()) {
    if (mutation.has_value()) mutation->End();
    return interrupted;
  }
  // Phase 2. Whatever the backing filesystem says is replied (EBADF for a
  // destination it could only open read-only, EINVAL for overlapping
  // ranges of one file, ...); the kernel falls back to copying the data
  // itself for EOPNOTSUPP and EXDEV.
  BackingCall("CopyFileRangeFd");
  absl::StatusOr<size_t> copied =
      CopyFileRangeFd(caller, in_backing->second.fd, off_in, out_fd, off_out,
                      len, static_cast<unsigned int>(flags));
  if (removed) {
    RETURN_IF_ERROR(copied.status());
    return req.ReplyWrite(*copied);
  }
  if (!copied.ok()) {
    mutation->End();
    NoteBestEffort("refresh after a failed copy_file_range",
                   RefreshAttrsFromFd(ctx_, out, out_fd));
    return copied.status();
  }
  // Phase 3, at most one transaction (row F1513; AttrChangePhase3): the
  // destination's attributes (kept unknown while it is open for writing)
  // and the xattrs phase 1 forgot, read through `out_fd`; none while it is
  // open for writing and phase 1 forgot none. Failures are logged, never
  // replied.
  AttrChangePhase3(*mutation, out, out_fd, read_back, "CopyFileRange");
  return req.ReplyWrite(*copied);
}

namespace {

// What a forwarded ioctl is to the object it is sent on, and to dcfs.
enum class IoctlEffect {
  // Reads the object (its flags, its generation): forwarded as root.
  kReadsObject,
  // Changes the object's flags and its ctime: a mutation of its attributes,
  // made as the caller.
  kChangesObject,
  // Addresses the backing filesystem, not the object (FITRIM discards its
  // free space; the label is its superblock's): no object changes and
  // nothing dcfs records does (formal/README.md, "What is modelled, and
  // what is not"), so no mutation, no refresh and no drop. Made as the
  // caller, so that the backing filesystem's own check of CAP_SYS_ADMIN
  // decides as natively.
  kAddressesFilesystem,
  // F1442: stops the backing filesystem (FS_IOC_SHUTDOWN), as
  // kAddressesFilesystem goes, with the flag the caller's memory holds at
  // the request's pointer. Nothing dcfs records changes: what the stop
  // costs the backing filesystem is what a crash at that instant costs it,
  // which the dirty set already covers, and the sync points that follow
  // fail (formal/dcfs_steps.tla's BackingStop, StopSafe).
  kStopsFilesystem,
};

// The ioctls Ioctl forwards (FITRIM, the label and FS_IOC_SHUTDOWN: russ,
// 2026-12-11, "Behave like the backing"). Their arguments are plain buffers,
// framed by the kernel from their _IOC direction and size (fs/fuse/ioctl.c:
// fuse_do_ioctl; Linux v6.12 and v7.3-rc7; docs/design.md, "Ioctls" and
// "Discard and the label", has each one's), which leaves FS_IOC_SHUTDOWN's
// flag out (StopBacking reads it). `same_in_compat`: the layout is the same
// for a 32-bit caller (three __u64, a char array, a u32), so its ioctl is
// forwarded as it is.
struct ForwardedIoctl {
  unsigned int cmd;
  IoctlEffect effect;
  bool same_in_compat;
};
constexpr ForwardedIoctl kForwardedIoctls[] = {
    {.cmd = FS_IOC_GETFLAGS,
     .effect = IoctlEffect::kReadsObject,
     .same_in_compat = false},
    {.cmd = FS_IOC_SETFLAGS,
     .effect = IoctlEffect::kChangesObject,
     .same_in_compat = false},
    {.cmd = FS_IOC_FSGETXATTR,
     .effect = IoctlEffect::kReadsObject,
     .same_in_compat = false},
    {.cmd = FS_IOC_FSSETXATTR,
     .effect = IoctlEffect::kChangesObject,
     .same_in_compat = false},
    {.cmd = FS_IOC_GETVERSION,
     .effect = IoctlEffect::kReadsObject,
     .same_in_compat = false},
    {.cmd = FITRIM,
     .effect = IoctlEffect::kAddressesFilesystem,
     .same_in_compat = true},
    {.cmd = FS_IOC_GETFSLABEL,
     .effect = IoctlEffect::kAddressesFilesystem,
     .same_in_compat = true},
    {.cmd = FS_IOC_SETFSLABEL,
     .effect = IoctlEffect::kAddressesFilesystem,
     .same_in_compat = true},
    {.cmd = static_cast<unsigned int>(kFsIocShutdown),
     .effect = IoctlEffect::kStopsFilesystem,
     .same_in_compat = true},
};

}  // namespace

absl::Status DirCacheFS::Ioctl(FuseRequest &req, fuse_ino_t ino,
                               unsigned int cmd, uint64_t arg,
                               fuse_file_info *fi, unsigned int flags,
                               std::string_view in, size_t out_size) {
  const InodeId id = static_cast<InodeId>(ino);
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
  absl::optional_ref<const FileDescriptor> shared = OpenFdOf(id);
  if (!shared.has_value()) {
    if (auto it = removed_.Find(id); it != removed_.end()) {
      BackingCall("ReopenFd");
      ASSIGN_OR_RETURN(
          opened, ReopenFd(it->second.fd, O_RDONLY | O_NONBLOCK | O_NOCTTY));
    } else {
      RETURN_IF_ERROR(RequireAttr(id).status());
      ASSIGN_OR_RETURN(opened,
                       OpenNode(ctx_, id, O_RDONLY | O_NONBLOCK | O_NOCTTY));
    }
  }
  const FileDescriptor &fd = shared.has_value() ? *shared : *opened;

  if (forwarded->effect == IoctlEffect::kReadsObject) {
    BackingCall("IoctlFd");
    ASSIGN_OR_RETURN(std::string out, IoctlFd(fd, cmd, in, out_size));
    return req.ReplyIoctl(0, out);
  }
  if (forwarded->effect == IoctlEffect::kStopsFilesystem) {
    return StopBacking(req, fd, arg);
  }
  if (forwarded->effect == IoctlEffect::kAddressesFilesystem) {
    // As the caller, with the capabilities /proc shows for it, root's
    // included (FilesystemIoctlFd), so that the backing's own
    // checks answer as natively: CAP_SYS_ADMIN, the mount's write access for
    // a label set, its limits on the range and the label's length.
    ASSIGN_OR_RETURN(Credentials caller,
                     req.CallerWithItsCapabilities(opts_.proc_dir));
    BackingCall("IoctlFd");
    ASSIGN_OR_RETURN(IoctlAnswer answer,
                     FilesystemIoctlFd(caller, fd, cmd, in, out_size));
    // A failure's errno with the buffer as the filesystem left it, where it
    // wrote into the caller's own input (btrfs writes FITRIM's range back
    // after a failed trim; fs/fuse/ioctl.c:fuse_do_ioctl copies a reply's
    // bytes out before it returns its result). Unchanged, or output-only, it
    // goes back empty: natively an early refusal copies nothing out, and
    // dcfs's zeros would overwrite the caller's buffer.
    if (answer.result != 0 &&
        (in.size() < out_size || answer.out == in.substr(0, out_size))) {
      answer.out.clear();
    }
    RETURN_IF_ERROR(req.ReplyIoctl(answer.result, answer.out));
    // Replied already: the failure is returned for the request's log and its
    // end (fuse_ops.cc's Serve), not to be sent again.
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
    int wanted = 0;
    std::memcpy(&wanted, in.data(), std::min(in.size(), sizeof(wanted)));
    BackingCall("IoctlFd");
    ASSIGN_OR_RETURN(std::string current,
                     IoctlFd(fd, FS_IOC_GETFLAGS, "", sizeof(int)));
    int now = 0;
    std::memcpy(&now, current.data(), sizeof(now));
    if ((wanted ^ now) & FS_CASEFOLD_FL) return req.ReplyErrno(EOPNOTSUPP);
  }
  // The set goes as the caller: the backing filesystem's own checks on the
  // caller's capabilities (ext4's journal-data flag, xfs's setuid on
  // FS_IOC_FSSETXATTR) must not see the daemon's. A FS_IOC_SETFLAGS reads
  // root's own capabilities too, for its CAP_SYS_RESOURCE alone
  // (FlagsSetFd); whether FS_IOC_FSSETXATTR should do the same for
  // CAP_FSETID is undecided (F1471: overlayfs forwards it with its mounter's
  // credentials, fs/overlayfs/inode.c:ovl_fileattr_set (Linux v7.3-rc7)).
  bool sets_flags = cmd == FS_IOC_SETFLAGS;
  ASSIGN_OR_RETURN(Credentials caller,
                   sets_flags ? req.CallerWithItsCapabilities(opts_.proc_dir)
                              : req.Caller(opts_.proc_dir));
  // A set changes the inode's flags and its ctime: a mutation of its
  // attributes (none for a removed object, which has no row: see Setattr).
  const bool removed = removed_.Contains(id);
  std::optional<Mutation> mutation;
  if (!removed) {
    ASSIGN_OR_RETURN(Mutation begun, BeginAttrChange(ctx_, id));
    mutation.emplace(std::move(begun));
  }
  // An interruption point before the backing syscall
  // (dcfs/interruption_point.h; formal/dcfs.tla's Interrupt): interrupted,
  // phase 1's unknown records stay.
  if (absl::Status interrupted =
          CheckInterrupted(ctx_, InterruptionPoint("an ioctl's syscall"));
      !interrupted.ok()) {
    if (mutation.has_value()) mutation->End();
    return interrupted;
  }
  BackingCall("IoctlFd");
  if (mutation.has_value()) ctx_.events->MutationSyscallStarting(ctx_);
  absl::StatusOr<std::string> out =
      sets_flags ? FlagsSetFd(caller, fd, in, out_size)
                 : IoctlFd(caller, fd, cmd, in, out_size);
  // Model: AttrChangeSyscall (of a mutation; none for a removed object).
  if (mutation.has_value()) ctx_.events->MutationSyscall(ctx_, out.status());
  if (mutation.has_value() && out.ok()) {
    // Phase 3, one transaction (row F1513; AttrChangePhase3): the
    // attributes, read through `fd`. Failures are logged, never replied.
    AttrChangePhase3(*mutation, id, fd, {}, "Ioctl",
                     [] { return absl::OkStatus(); });
  } else if (mutation.has_value()) {
    // After a failure, best effort: a refresh, as a fill, after End().
    mutation->End();
    NoteBestEffort("refresh after a failed ioctl",
                   RefreshAttrsFromFd(ctx_, id, fd));
  }
  RETURN_IF_ERROR(out.status());
  // The kernel keeps the attributes it cached of `ino` after a fileattr set
  // (fs/fuse/ioctl.c:fuse_fileattr_set (Linux v7.3-rc7)), so a stat(2) right
  // after would show the ctime, and on xfs the setuid and setgid bits, from
  // before it. They are dropped before the reply, so that the caller's
  // ioctl(2) returns only once its next stat(2) asks dcfs (removed object
  // or not: the kernel's inode is the same).
  DropKernelAttrs(std::to_array({id}), "Ioctl");
  return req.ReplyIoctl(0, *out);
}

absl::Status DirCacheFS::StopBacking(FuseRequest &req, const FileDescriptor &fd,
                                     uint64_t arg) {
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
    uint32_t flag = 0;
    absl::Status read = req.ReadCallerMemory(
        arg, std::span<char>(reinterpret_cast<char *>(&flag), sizeof(flag)));
    // A kernel without CONFIG_CROSS_MEMORY_ATTACH has no process_vm_readv:
    // dcfs cannot read the flag, so it does not forward the ioctl, and
    // answers what it answered before it forwarded it, ENOTTY.
    if (StatusToErrno(read) == ENOSYS) {
      if (!no_process_vm_readv_logged_) {
        no_process_vm_readv_logged_ = true;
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
    if (!read.ok() && !absl::IsOutOfRange(read)) return read;
    if (read.ok()) sent = flag;
  }
  BackingCall("StopFilesystemFd");
  ASSIGN_OR_RETURN(int result, StopFilesystemFd(caller, fd, sent));
  // No bytes: natively nothing is written to the caller's u32
  // (fs/fuse/ioctl.c:fuse_do_ioctl copies only what the reply carries).
  RETURN_IF_ERROR(req.ReplyIoctl(result, ""));
  // Replied already: the failure is returned for the request's log and its
  // end (fuse_ops.cc's Serve), not to be sent again.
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

absl::Status DirCacheFS::Tmpfile(FuseRequest &req, fuse_ino_t parent_ino,
                                 mode_t mode, fuse_file_info &fi) {
  const InodeId parent = static_cast<InodeId>(parent_ino);
  if (IsStub(parent)) return RefuseStub(req, parent, "tmpfile");
  // Missing row -> ESTALE; see RequireAttr().
  RETURN_IF_ERROR(RequireAttr(parent).status());
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  ASSIGN_OR_RETURN(FileDescriptor parent_fd,
                   OpenNode(ctx_, parent, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   TmpfileAt(ctx_, caller, parent_fd, fi.flags, mode));
  ASSIGN_OR_RETURN(NewChild child, RecordTmpfile(ctx_, parent, fd));
  // The descriptor is the file's shared backing file (it is O_RDWR, and a
  // brand new inode cannot have another): registered once, as Create's.
  int backing_id = RegisterBackingFile(fd);
  const bool writable = (fi.flags & O_ACCMODE) != O_RDONLY;
  backing_files_.emplace(child.id,
                         BackingFile{.fd = std::move(fd),
                                     .backing_id = backing_id,
                                     .writable = true,
                                     .writable_refs = writable ? 1 : 0,
                                     .refs = 1});
  open_files_held_.insert(child.id);
  tmpfiles_.insert(child.id);
  auto undo = [&] {
    if (writable) EndWriting(child.id);
    if (backing_id > 0) req.PassthroughClose(backing_id).IgnoreError();
    backing_files_.erase(child.id);
    open_files_held_.erase(child.id);
    tmpfiles_.erase(child.id);
    written_.Take(child.id);
    // The file goes with its only descriptor; so does its row (review L5).
    LogPhase3Failure("Tmpfile undo", ForgetRemoved(child.id));
  };
  // Phase 1 for the writes the kernel will make through the passthrough
  // fd, as in Create (O_TMPFILE always asks for write access).
  if (writable) {
    if (absl::Status status = BeginWriting(child.id); !status.ok()) {
      undo();
      return status;
    }
  }
  absl::StatusOr<fuse_entry_param> entry = EntryFor(child.id);
  if (!entry.ok()) {
    undo();
    return entry.status();
  }
  if (backing_id > 0) fi.backing_id = backing_id;
  fi.keep_cache = 0;
  uint64_t handle = next_handle_++;
  open_files_.emplace(handle, OpenFile{.ino = child.id, .writable = writable});
  fi.fh = handle;
  RETURN_IF_ERROR(req.ReplyCreate(*entry, fi));
  ++lookups_[child.id];
  ctx_.events->FileOpened(ctx_, child.id, fi.flags, /*shared=*/false,
                          absl::OkStatus(), SharedFdOf(child.id));
  // The lifetime model's Tmpfile (formal/lifetime.tla).
  NoteLifetime(child.id, LifetimeStep::kTmpfile);
  return absl::OkStatus();
}

bool DirCacheFS::IsUnnamedTmpfile(fuse_ino_t ino) const {
  return tmpfiles_.contains(static_cast<InodeId>(ino));
}

bool DirCacheFS::HasOpenFiles(InodeId id) const {
  return backing_files_.contains(id);
}

absl::optional_ref<const FileDescriptor> DirCacheFS::OpenFdOf(
    InodeId id) const {
  auto it = backing_files_.find(id);
  if (it == backing_files_.end()) return std::nullopt;
  return it->second.fd;
}

SharedFd DirCacheFS::SharedFdOf(InodeId id) const {
  auto it = backing_files_.find(id);
  if (it == backing_files_.end()) return {};
  const BackingFile &file = it->second;
  using WriteFd = SharedFd::WriteFd;
  return {.held = true,
          .writable = file.writable,
          .write_fd = !file.write_fd.has_value() ? WriteFd::kNone
                      : file.write_fd_appends    ? WriteFd::kAppend
                                                 : WriteFd::kPlain,
          .refs = file.refs,
          .writable_refs = file.writable_refs};
}

Lifetime DirCacheFS::LifetimeOf(InodeId id) const {
  Lifetime kept;
  if (auto it = lookups_.find(id); it != lookups_.end()) {
    kept.lookups = it->second;
  }
  kept.removed = removed_.Contains(id);
  if (written_.Contains(id)) {
    kept.written = written_.Holds(id) ? Lifetime::Written::kHeld
                                      : Lifetime::Written::kNoFd;
  }
  if (auto it = backing_files_.find(id); it != backing_files_.end()) {
    kept.refs = it->second.refs;
  }
  return kept;
}

void DirCacheFS::NoteLifetime(InodeId id, LifetimeStep step, uint64_t arg) {
  ctx_.events->LifetimeChanged(ctx_, id, step, arg,
                               [&] { return LifetimeOf(id); });
}

std::optional<uint64_t> DirCacheFS::Lookups(Ino id) const {
  auto it = lookups_.find(id);
  if (it == lookups_.end()) return std::nullopt;
  return it->second;
}

void DirCacheFS::ForEachLookup(
    absl::FunctionRef<void(Ino, uint64_t)> each) const {
  for (const auto &[id, count] : lookups_) each(id, count);
}

void DirCacheFS::ForEachWritten(absl::FunctionRef<void(Ino, bool)> each) const {
  written_.ForEach(each);
}

void DirCacheFS::ForEachOpenForWrite(absl::FunctionRef<void(Ino)> each) const {
  for (int64_t id : open_for_write_) each(id);
}

void DirCacheFS::ForEachRemoved(absl::FunctionRef<void(Ino)> each) const {
  for (const auto &[id, removed] : removed_) each(id);
}

std::optional<Bookkeeping::SharedFile> DirCacheFS::SharedFileOf(Ino id) const {
  auto it = backing_files_.find(id);
  if (it == backing_files_.end()) return std::nullopt;
  return Bookkeeping::SharedFile{.refs = it->second.refs,
                                 .writable_refs = it->second.writable_refs};
}

void DirCacheFS::ForEachSharedFile(
    absl::FunctionRef<void(Ino, const Bookkeeping::SharedFile &)> each) const {
  for (const auto &[id, file] : backing_files_) {
    each(id, Bookkeeping::SharedFile{.refs = file.refs,
                                     .writable_refs = file.writable_refs});
  }
}

}  // namespace dcfs
