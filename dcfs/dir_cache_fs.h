// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DIR_CACHE_FS_H_
#define DCFS_DIR_CACHE_FS_H_

#include <sys/inotify.h>
#include <sys/resource.h>
#include <sys/types.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "absl/types/source_location.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_walks.h"
#include "dcfs/interruption_point.h"
#include "dcfs/lifetime_table.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_options.h"
#include "dcfs/mounts_below.h"
#include "dcfs/protocol_events.h"
#include "dcfs/rename_plan.h"
#include "dcfs/sync_point.h"
#include "dcfs/written_files.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/proc_dir.h"

namespace dcfs {

// The daemon's lifetime table: its descriptors and its removed rows.
using DaemonLifetimes = LifetimeTable<FileDescriptor, CachedAttr>;

// DirCacheFS is the low-level FUSE filesystem: every op below reads and
// writes through the metadata cache and backing.h against `ctx_`, never
// touching the backing filesystem or ctx_.mounts directly itself -- that is
// backing.cc's job. Every op has its own DirCacheFS method, which
// FuseDispatch (fuse_dispatch.h) calls for its request.
class DirCacheFS : private Bookkeeping {
 public:
  struct Options {
    // At most how many written files hold a descriptor until their last
    // FORGET (written_; design.md "mmap after close" (held-fd workaround)).
    // Beyond it a written file holds none and its FORGET is the phase 1
    // alone (attributes unknown, no I/O), so that the held descriptors
    // never take the ones requests need (a backing open, a removed
    // object's hold, SQLite's files). nullopt: DefaultMaxHeldFds of the
    // soft RLIMIT_NOFILE when the DirCacheFS is made (after main.cc
    // raised it).
    std::optional<size_t> max_held_fds = std::nullopt;

    // The mount options dcfs gave libfuse (main.cc; the names are in
    // dcfs/mount_options.h). Init() refuses the mount (SessionLoop then
    // refuses the INIT, and the daemon exits) unless they include
    // default_permissions: without it the kernel would leave permission
    // checks to dcfs, which makes none (see Access()). Empty by default, so
    // a caller that forgets them is refused too.
    std::vector<std::string> mount_options;

    // The stack depth of the backing filesystem's superblock, worked out at
    // startup (BackingStackDepth in dcfs/mounts_below.h), which Init()
    // declares to the kernel for passthrough (F169).
    StackDepth backing_stack_depth;

    // The daemon's /proc, opened at startup (ProcDir::Open, which
    // main.cc runs before the mount): where a request's caller credentials
    // are read (FuseRequest::Caller). By default none, which leaves every
    // caller without supplementary groups and capabilities.
    ProcDir proc_dir;
  };

  // The default Options::max_held_fds for a soft descriptor limit: what
  // is left after a reserve of half the limit, but at least 16Ki and at
  // most 64Ki descriptors: 0 up to 16Ki (so at the usual 1024), 32768 at
  // 65536, and 983040 at fs.nr_open's default 1048576 (main.cc raises the
  // limit to it).
  static size_t DefaultMaxHeldFds(rlim_t soft_limit);

  // `ctx` must outlive this DirCacheFS, which points ctx.open_for_write at
  // its own set of inodes with a writable open outstanding.
  // `started`, the time of the start, is what the first periodic sync point
  // waits from.
  DirCacheFS(Context &ctx, const Options &opts, absl::Time started);
  ~DirCacheFS() override;
  DirCacheFS(const DirCacheFS &) = delete;
  DirCacheFS &operator=(const DirCacheFS &) = delete;
  DirCacheFS(DirCacheFS &&) = delete;
  DirCacheFS &operator=(DirCacheFS &&) = delete;

  // The Context it serves from (FuseDispatch reaches the protocol events,
  // Context::events, through it).
  Context &context() { return ctx_; }

  // The FUSE device serving this DirCacheFS, which registers backing files
  // for passthrough (RegisterBackingFile); not owned, and it must outlive
  // the serving. main.cc sets it before the loop serves (the mount opens
  // the device after the DirCacheFS is made, so it cannot be a
  // constructor argument); an open without one fails its RET_CHECK.
  void set_device(const FileDescriptor &device) { device_ = &device; }

  // The reply to the kernel's INIT `offer` (fuse_init_policy.h's ChooseInit
  // for the backing's stack depth), or FailedPrecondition, naming it, for a
  // mount dcfs refuses: options without default_permissions, an offer
  // without a flag dcfs requires.
  absl::StatusOr<InitChoice> Init(const InitOffer &offer);
  void Destroy();
  // The failure of the cache's storage its connection holds
  // (sqlite3::Connection::StorageFailure), or that of the hidden names' notes
  // beside it, without which no removal can be done as it should: OK while
  // there is none.
  absl::Status CacheFailure() const;

  // Row F1630, option 1: the FUSE connections of earlier runs of this cache
  // that the start found alive (main.cc's LiveDeadConnections), each a
  // directory in `fusectl` (dcfs's own fusectl mount, which must outlive
  // this DirCacheFS; ConnectionLives), for which the start kept the files
  // open when those runs ended (Context::dead_held); CheckDeadConnections
  // lets them go once every connection has. Called once, before dcfs
  // serves; watches for the goings if it can (DeadConnectionEvents). With
  // no file kept (none was open, or the machine rebooted: StartRun) nothing
  // is tracked, and the connections' held_mounts rows go now.
  void KeepForDeadConnections(std::vector<DeadConnection> connections,
                              const FileDescriptor &fusectl);
  // This run's own connection's number, once mounted (main.cc): a tracked
  // dead connection that shows it has gone (ConnectionLives), and its
  // held_mounts row is this run's own.
  void NoteOwnConnection(uint32_t number);
  // Before Destroy, once this mount's superblock is proven gone
  // (dcfs/superblock_probe.h): no file is open and nothing is mapped through
  // it, whatever RELEASE never came (EndOpensNoProgramHas).
  void NoteMountGone() { mount_gone_ = true; }
  // Once the session loop serves no more, before the connection ends (after
  // it the device can no longer be asked), and Destroy's: ends the kernel's
  // passthrough registration of every file still counted open. The
  // registration has the file open itself, so while it stands no question
  // whether a program has (NoProgramHasOpen) can be answered; the programs'
  // opens go on without it (fs/fuse/passthrough.c:fuse_passthrough_open gave
  // each a backing file of its own). An OPEN dcfs has answered and the kernel
  // not yet finished either has the registered file by now, and counts as an
  // open one from then on, or finds none and fails with EIO.
  // Pinned: FusePassthroughFactsTest.AnOpenGoesOnAfterItsRegistrationEnds
  void EndPassthrough();
  // Readable when an entry of the fusectl mount went (IN_DELETE, which
  // Linux sends from 6.17 on and 6.12 does not: kernel_facts_fusectl_test):
  // SessionLoop polls it beside /dev/fuse and calls OnDeadConnectionEvents;
  // the loop's end check then calls CheckDeadConnections. Invalid when no
  // connection is tracked or the watch could not be made.
  const FileDescriptor &DeadConnectionEvents() const { return dead_events_; }
  // Takes the queued events: they only wake the loop.
  void OnDeadConnectionEvents();
  // At each of the session loop's end checks (main.cc), while a connection
  // is tracked: drops each that is gone (ConnectionLives: one fstatat each
  // in the fusectl mount, no backing I/O, at each end check, which the loop
  // makes twice a request, after its wait and after the request:
  // session_loop.cc; its held_mounts row too, unless the number is now this
  // run's), and once none is left, DeadGone (formal/dcfs_steps.tla): each
  // inode kept for them is let go, its guard advanced, and, unless this run
  // holds it now (its own last release records then), its late close
  // (LateClose). No timer: a going is noticed at the next wake-up.
  void CheckDeadConnections();

  absl::Status Getattr(FuseRequest &req, InodeId id);
  // The request's handle (SetattrRequest::fh) is not read: a SETATTR is by
  // inode.
  absl::Status Setattr(FuseRequest &req, InodeId id,
                       const SetattrRequest &request);

  absl::Status Lookup(FuseRequest &req, InodeId parent, std::string_view name);
  // Drop `nlookup` of the kernel's lookups of `id` (see lookups_). Inode
  // rows persist across restarts (that is what keeps NFS handles valid) and
  // are not touched; only a removed object's in-memory record (removed_)
  // goes with its last lookup.
  void Forget(FuseRequest &req, InodeId id, uint64_t nlookup);
  void ForgetMulti(FuseRequest &req, std::span<const ForgetOne> forgets);

  absl::Status Readlink(FuseRequest &req, InodeId id);
  absl::Status Mknod(FuseRequest &req, InodeId parent, std::string_view name,
                     mode_t mode, dev_t rdev);
  absl::Status Mkdir(FuseRequest &req, InodeId parent, std::string_view name,
                     mode_t mode);
  absl::Status Unlink(FuseRequest &req, InodeId parent, std::string_view name);
  absl::Status Rmdir(FuseRequest &req, InodeId parent, std::string_view name);
  absl::Status Symlink(FuseRequest &req, std::string_view link, InodeId parent,
                       std::string_view name);
  absl::Status Rename(FuseRequest &req, InodeId parent, std::string_view name,
                      InodeId newparent, std::string_view newname,
                      unsigned int flags);
  absl::Status Link(FuseRequest &req, InodeId src, InodeId newparent,
                    std::string_view newname);

  absl::Status Open(FuseRequest &req, InodeId id, const OpenRequest &request);
  absl::Status Read(FuseRequest &req, InodeId ino, const ReadRequest &request);
  absl::Status Write(FuseRequest &req, InodeId ino,
                     const WriteRequest &request);
  absl::Status Flush(FuseRequest &req, InodeId ino,
                     const FlushRequest &request);
  absl::Status Release(FuseRequest &req, InodeId ino,
                       const ReleaseRequest &request);
  absl::Status Fsync(FuseRequest &req, InodeId ino,
                     const FsyncRequest &request);

  absl::Status Opendir(FuseRequest &req, InodeId id,
                       const OpendirRequest &request);
  // (`fh`: the open directory's, as Opendir gave it.)
  absl::Status Readdir(FuseRequest &req, InodeId dir, uint64_t fh, size_t size,
                       off_t off);
  absl::Status Readdirplus(FuseRequest &req, InodeId dir, uint64_t fh,
                           size_t size, off_t off);
  absl::Status Releasedir(FuseRequest &req, InodeId id,
                          const ReleasedirRequest &request);
  absl::Status Fsyncdir(FuseRequest &req, InodeId id,
                        const FsyncdirRequest &request);

  absl::Status Statfs(FuseRequest &req, InodeId id);

  absl::Status Setxattr(FuseRequest &req, InodeId id, std::string_view name,
                        std::string_view value, int flags);
  absl::Status Getxattr(FuseRequest &req, InodeId id, std::string_view name,
                        size_t size);
  absl::Status Listxattr(FuseRequest &req, InodeId id, size_t size);
  absl::Status Removexattr(FuseRequest &req, InodeId id, std::string_view name);

  // The mount is started with -o default_permissions (Init() refuses it
  // otherwise), so the kernel checks permissions itself against the cached
  // attributes Getattr/Lookup report and never sends ACCESS. One arriving
  // anyway is denied (EACCES) and logged at ERROR: fail closed.
  absl::Status Access(FuseRequest &req, InodeId ino, int mask);

  // The umask the request carries is applied by the backing create, from the
  // Credentials FuseRequest::Caller builds (Credentials::umask);
  // CreateRequest::umask is not read here. When dcfs decodes the wire itself
  // (slice d), Caller() takes its umask from the decoded request: one source,
  // never both.
  absl::Status Create(FuseRequest &req, InodeId parent,
                      const CreateRequest &request);

  absl::Status Fallocate(FuseRequest &req, InodeId id,
                         const FallocateRequest &request);

  // Step 23.4. copy_file_range(2) between two open files: the backing
  // filesystem's own copy on their shared backing fds (on btrfs and xfs, a
  // reflink where it can), with the destination's write-through
  // bookkeeping (as a declined Write: phase 1, the copy, refreshes).
  absl::Status CopyFileRange(FuseRequest &req, InodeId ino_in,
                             const CopyFileRangeRequest &request);

  // lseek(2) of an open file with SEEK_DATA or SEEK_HOLE (the only whence
  // the kernel sends: it answers SEEK_SET, SEEK_CUR and SEEK_END itself, and
  // every directory's lseek, from the attributes it holds): the backing
  // filesystem's answer on the file's shared backing fd, so that a sparse
  // file has the holes it has there. Its error, ENXIO past the last data
  // included, is the reply's. Except for an inode that has no passthrough
  // and is open for writing: a store through a shared mapping may then sit
  // in the kernel's page cache, not yet in the backing's holes, so it is
  // answered as the kernel does without this operation, from the size
  // alone (fs/fuse/file.c: fuse_lseek): all data, ENXIO at the size.
  absl::Status Lseek(FuseRequest &req, InodeId ino,
                     const LseekRequest &request);

  // Step 23.4. The ioctls forwarded to the backing file, an allowlist (see
  // dir_cache_fs.cc's kForwardedIoctls, which says what each one is to dcfs:
  // the fileattr ones, FS_IOC_GETVERSION, FITRIM and the label's, and
  // FS_IOC_SHUTDOWN, whose flag is read at `arg` in the caller's memory).
  // Anything else: ENOTTY. (FICLONE, FICLONERANGE and FIDEDUPERANGE never
  // arrive: the VFS handles them itself, and FUSE has no remap_file_range.)
  absl::Status Ioctl(FuseRequest &req, InodeId id, unsigned int cmd,
                     uint64_t arg, unsigned int flags, std::string_view in,
                     size_t out_size);

  // Step 23.4. O_TMPFILE: an unnamed file in `parent`'s backing directory,
  // opened (like Create) and recorded as a row with no dentry
  // (RecordTmpfile). Not a mutation of `parent`: the backing
  // filesystem changes neither its entries nor its attributes. If it is
  // linked into a name (Link), it gets a dentry; if not, its last release
  // retires its row (nlink 0, the row-lifetime rule).
  // The umask: as Create's, applied by the backing layer from Caller's
  // credentials; TmpfileRequest::umask is not read here. In slice d
  // Caller() takes it from the decoded request: one source, never both.
  absl::Status Tmpfile(FuseRequest &req, InodeId parent,
                       const TmpfileRequest &request);

  // Whether `id` is an unnamed file Tmpfile made and nothing has linked
  // yet: a LINK of it is, to its new parent, a create (fuse_dispatch.cc reports
  // it as one to the protocol events: the model's "linkcreate").
  bool IsUnnamedTmpfile(InodeId id) const;

  // Called after every request, once it is answered (FuseDispatch::
  // AfterRequest), so that none waits for a syncfs but one that comes while
  // it runs: once the kernel's writeback period (Context::writeback) has
  // passed since the last one, runs a sync point: the backing filesystems'
  // syncfs and the dirty set's clearing (if a row is due, SyncDue), then the
  // cache's durable point, whose failure is logged at ERROR and held by the
  // connection, which ends the session loop (main.cc). With a period of
  // zero, the kernel's periodic writeback off, it runs one only for a due
  // row, at most once an expiry (after a failed syncfs with an expiry of
  // zero, not until a row is added). Logs a failure at WARNING
  // (WarnFailedSync): no request may fail over it. dcfs is single-threaded
  // inside SessionLoop, which runs nothing while idle, so there is no timer:
  // an idle daemon keeps a non-empty dirty set and its unsynced cache
  // commits until its next request or a clean shutdown. That is safe; it only
  // makes the re-read after a crash larger. The bound (step 25.28b,
  // formal/durability.tla's BoundAtRequestEnd): a request that starts while
  // a cache commit a power cut could lose is one period old ends with
  // every commit durable (no bound with no period); a durable point that
  // fails ends the daemon with the cache discarded.
  //
  // One step of it at a time, requests served between two (SyncPoint):
  // whether there is more to do.
  bool RunDueSyncPoint();
  // Whether a removed file has a hidden name, which goes with the kernel's
  // FORGET of the file: that moves the directory's change time, so no request
  // that began after the FORGET may be served before it (formal/
  // nfs_removal.tla, rule 6).
  bool AwaitsForgets() const {
    return ctx_.hidden_files.has_value() && ctx_.hidden_files->HasNames();
  }
  // The sync timer (docs/rules/style/no-timers.md; russ, 2026-12-23: "Yes, I
  // approve that one timer."): `set` makes OnSyncTimer be called once, that
  // long from then, in place of any time set before, and RunDueSyncPoint after
  // it. It decides when a point begins, never what one may clear.
  void UseSyncTimer(absl::AnyInvocable<void(absl::Duration after)> set) {
    set_timer_ = std::move(set);
  }
  void OnSyncTimer();
  // DCFS_IOC_SYNC (dcfs/dcfs_ioctl.h; formal/app_sync.tla's Ioctl, and the
  // read-only remount's RemountSync): a sync point a program asks for, now
  // and whatever is due: syncfs of every backing filesystem and the dirty
  // set's clearing (SyncBacking), then the cache's durable point. OK only
  // once both succeeded: then everything written through dcfs before the
  // request is durable on the backing (and every cache commit so far in
  // the cache). A failed durable point poisons the run, as
  // RunDueSyncPoint's does. Run between requests, as RunDueSyncPoint is
  // (fuse_dispatch.cc): it is no step of a request on a node.
  absl::Status SyncNow();
  // At the end of every request (see fuse_dispatch.cc), and before an entry
  // reply hands a nodeid out: lets go the removed record of each nodeid
  // UpsertInode gave its row back to in this request (row F1632;
  // RemovedIdentities::NoteReinstated), now that the row's transaction has
  // committed or rolled back, read from the row: there, the record goes
  // (as a recorded LINK's would: LinkRemoved); not there, it stays and
  // answers for the nodeid. Nothing to do, and no query, if none was.
  void SettleReinstated();
  // At every request's end, after SettleReinstated: ReconcileHold of each
  // hold whose held_inodes row could not be written (unmarked_holds_).
  // Nothing to do, and no query, if none is.
  void ReconcileUnmarked();
  // Whether a sync point's backing half has a reason to run now: a dirty
  // row past the kernel's expiry for its kind (see RunDueSyncPoint).
  bool SyncDue(const DirtyBounds &old) const;
  // Begins a sync point if one is due: whether it did.
  bool GoOnWithSyncPoint(absl::Time now);
  bool BeginDueSyncPoint(absl::Time now);
  // The next step of the one under way, or its end: whether more is left.
  bool StepSyncPoint(absl::Time now);
  // Counts and logs what `point`, which ended with `synced` or awaits its
  // proof, has done.
  void EndSyncPoint(absl::Time now, const SyncPoint &point,
                    absl::Status synced);
  // Logs, for the objects a point `met` that may be gone (SyncPoint::
  // may_be_gone), one line if there is one it has not said yet.
  void SayWhatMayBeGone(std::span<const InodeId> met);
  // Sets the timer for the oldest row that drives a point, if one does.
  void SetSyncTimer(absl::Time now);
  // What is left to sync after it.
  absl::Status CountLeft(const SyncPoint &point, bool ended);
  // The syscall of `mutation` has returned `status`; `journaled` as NoteProof
  // wants it: one that succeeds did so over a working journal, if there is one.
  // Not a setattr (Linux v6.18's ext4_dirty_inode ignores a refused handle).
  //
  // After every error the kernel's attributes of all it names are dropped: an
  // error cannot say that nothing changed, the kernel keeps them on most errors
  // and judges access by them (formal/kcache.tla's error_paths).
  // Pinned: KernelFactsFailedChangesTest.AChmodThatFailsCanHaveChangedTheMode
  void MutationReturned(const Mutation &mutation, const absl::Status &status,
                        bool journaled);
  // RunDueSyncPoint's WARNING for a sync point that failed at `now` with
  // `failed`, before failed_at_seq_ records it: how many dirty rows are
  // kept and how long since the last sync point that succeeded (or the
  // start). The first failure after a success, or of the run, is logged,
  // and one whose errno differs from the last line's; a later one at most
  // once kFailedSyncWarningInterval.
  void WarnFailedSync(absl::Time now, const absl::Status &failed);

  // Called by the request handler after a request that reached the backing
  // filesystem (fuse_dispatch.cc): logs at INFO if the one before it was more
  // than kIdleThreshold before `at`, when the request first reached the
  // backing (Context::first_backing_at; "idle": see docs/design.md,
  // "Logging").
  void NoteBackingAccess(std::string_view what, absl::Time at);
  static constexpr absl::Duration kIdleThreshold = absl::Seconds(60);

  // Whether any Open()/Create() handle for `id` is still outstanding (has
  // not gone through Release()). A file whose last link is removed keeps
  // its row while this is true (see ReadRemoval).
  bool HasOpenFiles(InodeId id) const;

  // The in-memory bookkeeping (lookup counts, written files, held
  // descriptors, removed records, shared backing files) as a read-only
  // view: what fuse_dispatch.cc hands the runtime invariant checks' hooks
  // (ProtocolEvents::CheckRequestEnd and the others; docs/design.md,
  // "Runtime invariant checks").
  const Bookkeeping &bookkeeping() const { return *this; }

  // mountpoints= (Context::mountpoints): the mountpoint name `request`
  // reaches, if any: on a mountpoint's nodeid, or a change of the name
  // itself in SOURCE's root (its LOOKUP is any name's, answered with its
  // empty directory by EntryFor).
  std::optional<std::string> MountpointOf(const ProtocolRequest &request) const;
  // The error to answer `req` with in place of serving it, if it is what the
  // thread of failed_make_ sends for that make again: a LOOKUP of the name, or
  // the same make (overlayfs repeats it with no LOOKUP before it). Taken once.
  // Whatever else that thread asks drops failed_make_, but for what the
  // repeated call's walk to the name sends.
  // Pinned: FuseUnderOverlayFactsTest.AFailedCreateIsMadeAgainWithNoLookup
  std::optional<absl::Status> TakeFailedMake(const FuseRequest &req,
                                             const ProtocolRequest &request);
  // LookAtSide of the directories of `request`, before it is served; only
  // where MountpointNames::MarksFirstRecords.
  void LookAtSides(const ProtocolRequest &request);
  // On an idmapped source, before a request is served: forgets every owner if
  // the ids by which a stat shows one that has no mapping are others than when
  // the rows were read (Context::overflow_ids), so that the request answers
  // from no such row. A held placeholder's attributes become not valid, by
  // which it takes its parent's owner again (PlaceholderAttr). An error if the
  // change could not be recorded: the request fails, unless it ends an open.
  absl::Status FollowOverflowIds() {
    // Here, as every request of any other source passes it.
    if (!ctx_.mounts.source_is_idmapped()) return absl::OkStatus();
    return FollowOverflowIdsOfIdmappedSource();
  }
  // Serves `request`, which reaches mountpoint `name` (MountpointOf), as an
  // empty directory (MountpointEntry; russ, 2026-12-18: "Empty
  // dir, refuse changes"): every change at or below it EROFS, reads answered
  // here, or by `handler` (the request's own) for the few whose handlers
  // answer a mountpoint themselves. The first request on each name in this
  // run is logged at INFO (mountpoints_logged_).
  absl::Status ServeMountpoint(FuseRequest &req, const ProtocolRequest &request,
                               std::string_view name,
                               absl::FunctionRef<absl::Status()> handler);

 private:
  // Ioctl's FS_IOC_SHUTDOWN (F1442) on `fd`, the object's descriptor, with
  // the flag at `arg` in the caller's memory.
  absl::Status StopBacking(FuseRequest &req, const FileDescriptor &fd,
                           uint64_t arg);
  // Bookkeeping, over the members below.
  std::optional<uint64_t> Lookups(Ino id) const override;
  size_t LookupEntries() const override { return lookups_.Counts().size(); }
  void ForEachLookup(
      absl::FunctionRef<void(Ino, uint64_t)> each) const override;
  bool IsWritten(Ino id) const override { return written_.Contains(id); }
  size_t WrittenEntries() const override { return written_.entries(); }
  void ForEachWritten(absl::FunctionRef<void(Ino, bool)> each) const override;
  size_t HeldFdCount() const override { return written_.held(); }
  size_t HeldFdLimit() const override { return written_.max_held(); }
  bool IsOpenForWrite(Ino id) const override {
    return open_for_write_.contains(id);
  }
  size_t OpenForWriteEntries() const override { return open_for_write_.size(); }
  void ForEachOpenForWrite(absl::FunctionRef<void(Ino)> each) const override;
  const void *absl_nonnull OpenForWriteSet() const override {
    return &open_for_write_;
  }
  bool IsRemoved(Ino id) const override { return removed_.Contains(id); }
  size_t RemovedEntries() const override { return removed_.size(); }
  void ForEachRemoved(absl::FunctionRef<void(Ino)> each) const override;
  std::optional<Bookkeeping::SharedFile> SharedFileOf(Ino id) const override;
  void ForEachSharedFile(
      absl::FunctionRef<void(Ino, const Bookkeeping::SharedFile &)> each)
      const override;
  void ForEachOpenFile(
      absl::FunctionRef<void(Ino, bool writable)> each) const override;

  // The runtime invariant checks' hook (ProtocolEvents::BackingCall), called
  // right before each backing.h helper that takes only a descriptor
  // (backing.cc checks the calls it makes itself).
  void BackingCall(
      std::string_view what,
      absl::SourceLocation site = absl::SourceLocation::current()) const {
    ctx_.NoteBackingCall(what);
    ctx_.events->BackingCall(ctx_, what, site);
  }

  // FollowOverflowIds, of an idmapped source.
  absl::Status FollowOverflowIdsOfIdmappedSource();

  // GetAttr(ctx_, id), except that NotFound from a non-root id is
  // reported as ESTALE, not NotFound: that is what a nodeid the kernel is
  // still holding, but this cache no longer has a row for (e.g. its
  // backing inode number was recycled and invalidated the row, or the
  // kernel's automatic LOOKUP_REVAL retry of an open that already failed
  // ESTALE once), means to the kernel -- not ENOENT. Every op that starts
  // from an inode id should go through this rather than GetAttr()
  // directly.
  absl::StatusOr<CachedAttr> RequireAttr(InodeId id);

  // As RequireAttr, but also answers for a removed object the kernel still
  // references (removed_): its current attributes, read through the
  // descriptor dcfs holds on it (valid, nlink 0). For the ops that read or
  // open an object (Getattr, Open, Opendir, xattrs, Readlink, Statfs, and
  // the reply of a change: Setattr, Setxattr, Removexattr and Fsyncdir
  // apply changes to a removed object through that descriptor, step
  // 23.2); Lookup and Link keep using RequireAttr (ESTALE). A removed
  // object's statx time that is no time is in the result's raw_times.
  absl::StatusOr<ReplyAttr> RequireAttrOrRemoved(InodeId id);

  // Boundary stubs (step 23.5; docs/design.md, "Boundaries"). A refused
  // dentry is served as a stub directory (SubvolumeRow) with its
  // subvolume's nodeid, at or above 2^63 (IsStub). Its own reads
  // (GETATTR, LOOKUP of "..", STATFS, GETXATTR, LISTXATTR, ACCESS, FORGET)
  // are answered from its row and its pinned root; a subvolume's LOOKUP of
  // "." (and of ".." with no row) from its tree, below SOURCE
  // (SubvolumeEntry). Everything else -- anything inside it, and any change
  // to it -- is refused through RefuseStub: ENOTSUP, or EXDEV for a rename
  // or link across it. Every op that takes a nodeid checks IsStub before it
  // would reach the backing.

  // The entry for stub `id`: its identity from its row, its attributes its
  // root's now (PinnedRootStat), or a placeholder's made now
  // (PlaceholderAttr), with no attribute timeout, since writes inside a
  // subvolume never reach dcfs and a placeholder's GETATTR answers the
  // instance its last LOOKUP made; a placeholder's entry timeout is 0.
  // ESTALE, and its pin dropped, if it has no row any more (its dentry
  // stopped being refused).
  absl::StatusOr<EntryReply> StubEntry(InodeId id);

  // The attributes of `stub`, a snapshot's placeholder, as btrfs makes one
  // at each lookup that finds no dentry of it (fs/btrfs/inode.c:
  // new_simple_dir, Linux v6.18): mode 040755,
  // nlink 1, no size, blocks or birth time, owner and atime its parent's as
  // dcfs serves them, ctime and mtime now (russ, 2026-12-16). No disk. The
  // instance is kept in placeholders_ while the kernel holds the nodeid, and
  // is the answer to a LOOKUP too when the parent's attributes cannot be read.
  // Pinned: SubvolFactsTest.APlaceholderIsMadeAnewAtEachInstantiation
  absl::StatusOr<ReplyAttr> PlaceholderAttr(const SubvolumeRow &stub);

  // Whether stub `id` is such a placeholder, and not an automount point, whose
  // attributes are its row's: which of the two a filesystem has is its type's.
  bool IsMadePlaceholder(InodeId id) const;

  // The entry for subvolume stub `id` (IsSubvolumeStub) as its
  // subvolume is now, row or none: the answer to LOOKUP(id, "."), the decode
  // of an NFS handle (FindSubvolume; formal/ident.tla, DotAnswer).
  // ESTALE if no subvolume of its tree id lies below SOURCE.
  absl::StatusOr<EntryReply> SubvolumeEntry(InodeId id);

  // A statx of `stub`'s root through its pin (pins_), pinning it first if
  // it has none (PinBoundary). A pin is first checked live
  // (CheckPinLive; russ, 2026-12-15: "Check on each stat, accept
  // residue"), and dropped if its subvolume is gone (ESTALE). Neither the
  // check nor the pin's statx reads the disk, and the pin outlives the
  // kernel's nodeid (russ, 2026-12-16: "Pin for dcfs's lifetime"): a LOOKUP
  // after the last FORGET reuses it, so that a stat after the host evicted
  // the root's inode reads nothing.
  absl::StatusOr<struct statx> PinnedRootStat(const SubvolumeRow &stub);

  // Lets go of the pin of each stub that has no row (a relisting, or the
  // cascade of its parent's inode row, dropped it after the kernel forgot
  // the nodeid, so that no request names it) whose subvolume is deleted: its
  // space is freed then (fs/btrfs/inode.c:btrfs_del_inode_from_root, Linux
  // v6.18), and the descriptors do not grow. A live subvolume's pin stays,
  // as a row made again derives the same nodeid. Reads no disk (a pinned
  // root's handle reopens from memory), and makes one point read, and no
  // lookup of a pin, unless a row was dropped since the last sweep. Run at
  // each sync point (RunDueSyncPoint), which comes with a request;
  // formal/subvol_pins.tla, Sweep.
  void SweepPins();

  // Phase 1 of a set or removal of `id`'s xattr `name`; phase 3 reads back
  // what it adds to `read_back`.
  absl::StatusOr<Mutation> BeginChangeOfXattr(
      InodeId id, std::string_view name,
      std::vector<std::string_view> &read_back);

  // Drops `id`'s placeholder instance if the kernel holds no lookup of it: a
  // reply that made it did not reach the kernel. A pin stays.
  void SettlePlaceholder(InodeId id);

  // Replies `err` to `op` on or inside stub `id`, logging it at ERROR the
  // first time per stub in this run (stubs_logged_), naming the boundary;
  // ESTALE instead if the stub's row is gone.
  // A refusal is an answer, not a failure of dcfs's: replied with
  // ReplyErrno, which logs nothing more.
  absl::Status RefuseStub(FuseRequest &req, InodeId id, std::string_view op,
                          int err = ENOTSUP);

  // Whether a rename of `src` from `parent` to `newparent` takes a directory
  // below a mountpoint name, or out from there: refused with EXDEV, as the
  // kernel does between two mounts (formal/README.md, "The names below model").
  // No path leads below through dcfs, but an NFS client's handles do. An
  // answer, before the rename has marked anything: ENOENT for a name that is
  // not there and ESTALE for a parent come first, as on the backing.
  absl::StatusOr<bool> TakesDirectoryAcross(InodeId parent, InodeId newparent,
                                            InodeId src,
                                            const RenamePlan &plan);

  // A rename's two names, with what they held.
  struct RenameCall {
    InodeId parent = 0;
    std::string_view name;
    InodeId newparent = 0;
    std::string_view newname;
    InodeId src = 0;
    InodeId dst = 0;  // 0: nothing.
  };
  // The phase 3 of `rename`, which has happened, and the end of `mutation`.
  void RecordRename(const RenameCall &rename, const RenamePlan &plan,
                    std::optional<FileDescriptor> held_dst, Mutation &mutation);
  // The files that a rename (TakesDirectoryAcross has let it go on) takes
  // below a mountpoint name, or out, or may: not known to be outside from its
  // phase 1 on. None if both directories are outside.
  std::vector<InodeId> MovedAcross(InodeId parent, InodeId newparent,
                                   InodeId src, const RenamePlan &plan) const;
  // RecordRename of one that moved some across. It records nothing of what the
  // call was meant to do: native programs may have changed it already.
  void RecordCrossing(const RenameCall &rename, const RenamePlan &plan,
                      std::optional<FileDescriptor> held_dst,
                      Mutation &mutation);
  // Its record of `id`, which it replaced in `parent`, after `ended`, its
  // mutation. `held` is its descriptor (HoldForRemoval).
  void RecordReplaced(InodeId id, InodeId parent,
                      std::optional<FileDescriptor> held, std::string_view op,
                      const Mutation &ended);

  // Replies the positive entry `entry` and, once the kernel has accepted
  // it, counts the lookup it now holds (lookups_). Every reply that hands
  // the kernel a nodeid goes through this (or counts readdirplus entries
  // itself), or lookups_ undercounts.
  absl::Status ReplyEntry(FuseRequest &req, EntryReply entry);
  // As ReplyEntry, for a READDIRPLUS's `entries`.
  absl::Status ReplyListed(FuseRequest &req,
                           std::vector<FuseDirEntryPlus> &entries, size_t size);
  // READDIR and READDIRPLUS of a directory at or below a mountpoint name: from
  // the backing each time, with its own offsets, as nothing of it is recorded.
  absl::Status ReaddirBelow(FuseRequest &req, InodeId dir, size_t size,
                            off_t off);
  // The entry of `name` in such a directory; without a nodeid if it is gone.
  absl::StatusOr<EntryReply> EntryBelow(InodeId dir, std::string_view name);
  // The listing of a mountpoint for the kernel's own walk to a child it holds
  // (HandleWalks): "." and "..", and of the names those of such children, each
  // with the inode number that its attributes show, by which the kernel finds
  // it. The child's name can then be looked up.
  absl::Status ReaddirOfWalk(FuseRequest &req, InodeId mountpoint, size_t size,
                             off_t off, bool plus);
  // What a listing of `dir`, below a mountpoint name, has of `dirent`: with
  // what it leads to, or the name alone.
  EntryReply ListedBelow(InodeId dir, const BackingDirent &dirent);
  // `dirent` as ReaddirOfWalk lists it, if it does.
  std::optional<FuseDirEntryPlus> EntryOfWalk(InodeId mountpoint,
                                              const BackingDirent &dirent);
  // The nodeid and inode number shown of the child `dirent` of `mountpoint`, if
  // the kernel holds it. Asks the backing of such a one only.
  absl::StatusOr<std::optional<std::pair<InodeId, ino_t>>> HeldChild(
      InodeId mountpoint, const BackingDirent &dirent);
  absl::Status ReaddirplusBelow(FuseRequest &req, InodeId dir, size_t size,
                                off_t off);

  // The row-lifetime rule's last step, for an object known to be gone from
  // the backing filesystem (nlink 0, or its directory removed) with no dcfs
  // open on it: deletes its row (DeleteRemovedRow). If the kernel still
  // holds its nodeid and `held` is a descriptor on it, the object becomes a
  // removed_ record, kept until the kernel's last FORGET (RetiredInMemory).
  // `held` is moved from only if the row is gone: a refused delete is tried
  // again with it (refused_deletes_).
  absl::Status RetireRemoved(InodeId id, std::optional<FileDescriptor> &held);

  // An O_PATH descriptor on `id` to hold across its removal, if the kernel
  // holds its nodeid (otherwise nothing will ask about it afterwards);
  // nullopt if not, or if it cannot be opened (logged; the removal goes
  // ahead without it, and the object is then gone at once). None where the
  // removal of a held file only renames it
  // (BackingFilesystem::removal_renames_held_files): there written_ lets go of
  // its one until the last FORGET, whatever the removal then answers.
  std::optional<FileDescriptor> HoldForRemoval(InodeId id);

  // The unlinkat of `name`, `child`'s; or where the server forgets a file with
  // its last name, the rename to a hidden name that keeps it, with a descriptor
  // on that in `held` (`before`: its row from before phase 1).
  absl::Status RemoveName(const Credentials &caller, InodeId parent,
                          std::string_view name, InodeId child, bool is_dir,
                          absl::optional_ref<const FileLosingName> file,
                          std::optional<FileDescriptor> &held);
  // `remove`, a call that removes `directory`, which `parent` holds. If the
  // server says that it is not empty, over the hidden names of removed files
  // alone, those go or move to `parent`, and it is called again
  // (formal/nfs_removal.tla, rule 14).
  absl::Status RemoveDirectory(
      InodeId parent, absl::optional_ref<const FileLosingName> directory,
      absl::FunctionRef<absl::Status()> remove);
  // Whether nothing is left in it: false if it has another name.
  absl::StatusOr<bool> EmptyOfHiddenNames(HiddenFiles &hidden_files,
                                          InodeId parent,
                                          const FileLosingName &directory);
  // The renameat2 of a rename as `plan` says, whose new name is `dst`'s; the
  // same for a file that it replaces.
  absl::Status RenameName(const Credentials &caller, const RenamedNames &names,
                          unsigned int flags, const RenamePlan &plan,
                          absl::optional_ref<const FileLosingName> dst,
                          std::optional<FileDescriptor> &held_dst);
  // `id`, which has a name in `directory`, for RemoveName and RenameName,
  // before phase 1: nullopt if it has no row, or no removed file is hidden
  // here.
  std::optional<FileLosingName> BeforeRemoval(InodeId directory, InodeId id);
  // A descriptor on a hidden name of `file`, in `held`, if it has one and the
  // kernel has the nodeid.
  void HoldByHiddenName(const HiddenFiles &hidden_files,
                        const FileLosingName &file,
                        std::optional<FileDescriptor> &held);

  // Before phase 1 of a change that a program makes to `names`: an error if a
  // directory of them has no row (RequireAttr) or if dcfs could not give back a
  // name that it took in it. The hidden names that wait for such a change go,
  // and one that a program names itself gives way: the program is to find
  // nothing by it, and must not replace the file.
  struct NameToChange {
    InodeId directory = 0;
    std::string_view name;
  };
  absl::Status PrepareNames(std::initializer_list<NameToChange> names);
  absl::Status GiveWay(HiddenFiles &hidden_files, const NameToChange &name);
  // After it, or a set of a modification time: the directories' times are of
  // that change.
  void NamesChanged(std::initializer_list<InodeId> directories);
  // The hidden names of the file `ino`, which no program has any more, go. No
  // program changed their directories, whose times move (formal/nfs_removal.
  // tla, rules 5 and 7).
  void RemoveHiddenNames(uint64_t ino);
  // After a call that removes a name in `directory`, of one of `files`, or
  // that failed: whether the NFS client has kept the file by a name of its own
  // (HiddenFiles::Suspect).
  void AskForNameOfClient(InodeId directory, std::span<const InodeId> files);
  // Those that runs before this one left on this boot, once none of their
  // connections lives.
  bool HasPriorHiddenNames() const;
  void EndPriorHiddenNames();
  // DESTROY's: with the mount gone, no program has any file, and the hidden
  // names go. Else they stay for the next start. The directories get their
  // times back.
  void LeaveHiddenNames();
  // One of them. If it cannot be removed, it waits.
  void RemoveHiddenName(HiddenFiles &hidden_files,
                        const HiddenFiles::HiddenName &hidden);
  // `change`, a rename or a removal of `hidden` in its directory that no
  // program asked for: the directory gets its modification time back.
  absl::Status ChangeHiddenName(HiddenFiles &hidden_files,
                                const HiddenFiles::HiddenName &hidden,
                                absl::FunctionRef<absl::Status()> change);
  absl::Status TryRemoveHiddenName(HiddenFiles &hidden_files,
                                   const HiddenFiles::HiddenName &hidden);

  // The EntryReply for `id`: current cached attributes (refreshed
  // first if not valid), nodeid = id, generation = the row's fuse_gen, and
  // timeouts from opts_. See RequireAttr() for the NotFound -> ESTALE
  // conversion. `interruption_point`: as for FreshAttr.
  // A mountpoint's entry (Context::mountpoints): an empty directory with the
  // owner, group and mode that its directory has now. They are read from the
  // backing each time, and the kernel asks each time: the mount over the name
  // changes them with no request. (A LOOKUP of a subvolume's name:
  // EntryAtName.)
  absl::StatusOr<EntryReply> MountpointEntry(InodeId id);
  // The inode number that a mountpoint shows. Reads no backing.
  absl::StatusOr<ino_t> MountpointIno(InodeId id);

  absl::StatusOr<EntryReply> EntryFor(
      InodeId id,
      std::optional<InterruptionPoint> interruption_point = std::nullopt);
  // A READDIRPLUS's entry for `id`: EntryFor's or, if the attributes cannot be
  // read, the row's inode number and type, as READDIR gives them, with nodeid
  // 0, for which the kernel links nothing (fs/fuse/readdir.c:
  // fuse_direntplus_link, Linux v7.3). The backing's getdents64 reads no inode
  // of what it names, so no error of reading one is a listing's, ENOMEM
  // included: it lists such a name too. An interrupt (EINTR) is not about the
  // name, and still the caller's to answer.
  // Pinned: KernelFactsFuseRequestsTest.AnEntryWithNoNodeIdIsAskedForWhenUsed
  // Pinned: BlockedCallTest.AListingWaitsForNoInodeOnExt4
  absl::StatusOr<EntryReply> EntryToList(
      InodeId id, std::optional<InterruptionPoint> interruption_point);
  // The ACL that the server decides by about `id` (ReadAclFd), from the cache,
  // or read and recorded.
  absl::StatusOr<std::string> AclOf(InodeId id);

  // OK if the server lets `req`'s caller do `mode` (R_OK, W_OK, X_OK) with
  // `id`, asked as the caller, or if the source has no server that decides
  // (BackingFilesystem::checks_the_requester).
  absl::Status AskAsCaller(FuseRequest &req, InodeId id, int mode);

  // The same for reading what the cache has of `id`, where a question could
  // wake the server's disk: not asked if its yes is sure
  // (ServerSurelyLetsRead).
  absl::Status AskToRead(FuseRequest &req, InodeId id, const CachedAttr &attr);

  // Whether the kernel, by the mode and the ACL that dcfs gives it of `dir`,
  // lets nobody walk through it whom the server refuses
  // (KernelSearchesAsServer): false too where the cache cannot say.
  bool KernelSearchesRightly(InodeId dir);

  // Whether the server refuses `req`'s caller, a LOOKUP's, the walk to `name`
  // in `dir`, where the kernel may not know it: then `req` is replied.
  absl::StatusOr<bool> RefusesTheWalk(FuseRequest &req, InodeId dir,
                                      std::string_view name);

  // Getxattr of the ACL that the kernel checks by, of an object whose mode the
  // kernel was told as `mode`: ENODATA if that says as much (ModeSaysAll).
  absl::Status ReplyAcl(FuseRequest &req, InodeId id, size_t size, mode_t mode);

  // `id`'s xattr `name` for a getxattr(2) of `size` bytes, from the cache or
  // resolved: nullopt if there is none.
  absl::StatusOr<std::optional<XattrBytes>> ReadKnownXattr(
      InodeId id, std::string_view name, size_t size);

  // Getxattr of one that is the backing's own (IsDerivedXattr), as the caller:
  // the cache has none of them (XattrsOf in backing.cc).
  absl::Status ReplyDerivedXattr(FuseRequest &req, InodeId id,
                                 std::string_view name, size_t size);

  // EntryFor with `id`'s row already read (`attr`): the same reply, the
  // same getattr events, without the second read.
  absl::StatusOr<EntryReply> EntryForAttr(
      InodeId id, CachedAttr attr,
      std::optional<InterruptionPoint> interruption_point);

  // Refreshes `id`'s cached attributes when they are not valid: from the
  // shared backing fd if `id` is open (a statx on an fd already open -- no
  // reopen by handle, no disk access), else via RefreshAttrs. An
  // inode with a writable open outstanding always takes the first path,
  // since its attributes stay unknown for as long as that open lasts.
  absl::Status RefreshAttrsOf(InodeId id,
                              struct statx *absl_nullable fetched = nullptr);

  // The entry to reply for `id` after its mutation: from `fetched` (phase
  // 3's statx, if it got one: stx_mask nonzero) whether or not the cache
  // recorded it, else EntryFor, else with attr_timeout 0 from `probed` (a
  // create's probe of the new object, which is what the backing reported
  // of it, a time that is no time included: its row holds no times for
  // that) or, with none, the row's last known attributes; a row with no
  // times (CachedAttr::times empty) returns the read's error instead, until
  // row F1358 replies the raw times. Fails otherwise only if `id` has no
  // row at all.
  absl::StatusOr<EntryReply> EntryAfterPhase2(
      InodeId id, const struct statx &fetched = {},
      absl::optional_ref<const struct statx> probed = std::nullopt);

  // The entry of `id` with `reply`'s attributes, which may be old: with
  // attr_timeout 0, so that the kernel serves nobody from them.
  static absl::StatusOr<EntryReply> EntryForThisReply(InodeId id,
                                                      const ReplyAttr &reply);

  // The entry a LOOKUP gets though the attributes of its object `id`, which its
  // name led to, could not be read (`unread` says why): the row's last known
  // ones, for this reply alone. An error would have the kernel drop the name
  // and detach what is mounted on it (docs/design.md, "A name whose attributes
  // cannot be read"; formal/kcache.tla, LookupUnread). Returns `unread` for
  // what is no known directory, or whose object is gone (ESTALE), and where the
  // kernel keeps the name anyway (EINTR, ENOMEM).
  absl::StatusOr<EntryReply> EntryOfKnownDirectory(InodeId id,
                                                   const absl::Status &unread);
  // The entry a LOOKUP of a name that leads to `id` gets.
  absl::StatusOr<EntryReply> EntryAtName(InodeId id);
  // The entry of `id`, a directory, by its `row`, for this reply alone.
  absl::StatusOr<EntryReply> LastKnownEntry(InodeId id, CachedAttr row) const;

  // Whether the kernel may write to `id` with no request: a writable open
  // of it is outstanding (open_for_write_), or one was during this run and
  // its last FORGET has not come (written_), so a MAP_SHARED mapping that
  // outlived the open may still store (formal/kcache.tla's
  // unknown_until_forget). dcfs cannot see
  // the mapping: mmap and munmap of a passthrough file send nothing, and
  // the mapping holds dcfs's dentry, so the last FORGET is the first event
  // after which none can be left. Context::written is the same set for the
  // backing layer. (Whether its attributes stay unknown is the cache's
  // MayStoreUnseen, which also covers a hold: unknown on read.)
  bool KernelMayWrite(InodeId id) const;
  // Whether `id` is a written file whose written hold stands to the
  // kernel's last FORGET (row F3014; formal/dcfs_atime.tla, FOpenW's
  // WrittenHoldMark): in written_, or a removed record whose row a resolve
  // gave back, written hold and all (ReinstateInode: a relinked object is
  // a written file), while the settle that puts it in written_ has not
  // come (RemovedIdentities::Reinstated: until a request's end, or later
  // if SettleReinstated could not read the row).
  bool IsWrittenFile(InodeId id) const;
  // Whether `id`'s last release reads and records its xattr set (row F3014;
  // formal/dcfs_atime.tla, ReleaseCap; ReadReleasedXattrs decides whether
  // the read can learn anything): a written file (IsWrittenFile) that is
  // no removed record. Not a relinked object whose settle has not come
  // (review F2 of F3014): a mapping of a relinked object is in no model
  // (dcfs_atime.tla's ASSUME), and its probe records no set either
  // (RecordXattrs); reached when the settle cannot read the row (a failed
  // cache read), until a later request's settle puts it in written_.
  bool ReleasedXattrsWanted(InodeId id) const;
  // The last writer's release, a reader left or not: reads written file
  // `id`'s whole xattr set through `fd` and records it, while the disk is
  // up, so that no xattr request after it reads the backing and its FORGET
  // reads none (design.md, "mmap after close"; formal/dcfs_atime.tla,
  // WriterCap), once (ReadReleasedXattrs reads only what it can learn).
  // Before EndWriting, for MayRecordCapability. A record that fails leaves
  // the set as it was, for a later release to read again: a reader's last
  // one does so in its own record (FillReleasedAttrs).
  void RecordReleasedXattrs(InodeId id, const FileDescriptor &fd);
  // What a last writer's release that is the last of all reads of `id` through
  // `fd`, still open. stx_mask 0: a removed file's, which has no row to tell of
  // it, or one that could not be read.
  struct statx AttrsAtLastWriterEnd(InodeId id, const FileDescriptor &fd);
  // The end of `id`'s last open, whose shared descriptor is `fd`: ends the
  // hold, and unless it was a writer's (`writes`) records what is read
  // through `fd` (FillReleasedAttrs; design.md, "Access times"), its xattrs
  // too if `xattrs`. `released` is what a writer's release read of the file,
  // and gets what is read here. What fails is logged, and leaves `id` in
  // open_files_held_.
  void EndLastOpen(InodeId id, const FileDescriptor &fd, bool writes,
                   bool xattrs, struct statx &released);
  // Gives written file `id`, whose shared descriptor `fd` is about to be
  // closed, the O_PATH one that written_ holds until its last FORGET.
  void HoldUntilForget(InodeId id, const FileDescriptor &fd);
  // The descriptor to read `id`'s attributes from while the cache's
  // MayStoreUnseen holds: the shared one while it is open, else the O_PATH
  // one written_ holds from its last close. None otherwise, or past the
  // cap (FreshAttr then stats it by handle, recording nothing).
  absl::optional_ref<const FileDescriptor> UnseenFdOf(InodeId id) const;

  // The attribute timeout to reply for `id`: 0 while KernelMayWrite holds
  // or it is a removed object (removed_), else kKernelCacheTimeout.
  absl::Duration AttrTimeoutFor(InodeId id) const;
  // Whether `id` is known to be outside every mountpoint name (KnownOutside),
  // or there is none. False if the cache cannot say.
  bool IsKnownOutside(InodeId id) const;
  // How long the kernel may keep the name of `entry` in directory `dir`: its
  // own timeout, but 0 for one that may be below a mountpoint name, or go
  // there, and for each in a directory where the kernel may let in one whom
  // the server refuses (KernelSearchesRightly).
  absl::Duration NameTimeoutIn(InodeId dir, const EntryReply &entry);
  // The same, of a `dir` of which KernelSearchesRightly is known.
  absl::Duration NameTimeoutIn(InodeId dir, const EntryReply &entry,
                               bool searched_rightly) const;
  // The same for "there is no such name".
  absl::Duration NegativeTimeoutIn(InodeId dir);
  // Of the entry `name`, or of its absence: none for a name of the form of the
  // NFS client's own.
  absl::Duration EntryTimeoutFor(std::string_view name) const;

  // WithStatx of inode `id`'s row, logging a time that is no time
  // (LogBadTimes); the reply carries it as reported, uncached.
  ReplyAttr WithStatxLogged(InodeId id, CachedAttr attr,
                            const struct statx &stx);

  // Warns when `reply` carries raw_times (a statx time that is no time),
  // naming the inode, the fields and the raw values: once per lookup
  // lifetime of the inode (bad_time_warned_), and at every stat of an inode
  // the kernel holds no lookup of, which is not recorded; and never more
  // than the daemon's limit allows (MayWarnUncached).
  void LogBadTimes(InodeId id, const ReplyAttr &reply);

  // LogPhase3Failure of `status`, for a reply made from what dcfs could not
  // record (EntryAfterPhase2's fallback, a relink's), under the daemon's
  // limit (MayWarnUncached): a failing cache logs no line per request. At
  // ERROR, not WARNING: the cache failed (docs/rules/design/
  // error-worse-than-miss.md).
  void LogUncachedReply(std::string_view op, const absl::Status &status);

  // Warns that a reply has what dcfs had of `id`, since its attributes could
  // not be read again (`unread`), under a limit of its own (MayWarnUnread).
  // Nothing of ESTALE: the backing did answer.
  void LogUnread(InodeId id, const absl::Status &unread);

  // AttrTimeoutFor, but none for a reply of times as the backing reported
  // them, uncached (ReplyAttr::raw_times).
  absl::Duration ReplyTimeoutFor(InodeId id, const ReplyAttr &reply) const;

  // Whether a stat may show `attr`'s owner otherwise at any time, with no
  // change of the object: on an idmapped source, if it may have no mapping.
  bool OwnerMayShowOtherwise(const CachedAttr &attr) const;

  // One reply's worth of `dir`'s entries after `cursor` (a ListDir cursor), as
  // many as fit in `budget` bytes by `entry_size`, populating `dir` first if
  // its listing is not complete (once, then EAGAIN) and resolving the unknown
  // names among them. Fewer if one could not be read or the request is
  // interrupted, but none only at the end of the listing. Taken from the cache
  // with no backing syscall after the last look for unknown names (see the
  // definition): callers do everything that needs a syscall ("." and "..",
  // EntryFor) afterwards.
  struct Listed {
    std::string name;
    InodeId child = 0;
    int64_t next_cursor = 0;
    // The child's attributes if the cache had them valid (read with the
    // dentry), else nullopt: the caller reads them its own way.
    std::optional<CachedAttr> attr;
  };
  absl::StatusOr<std::vector<Listed>> ListCached(
      InodeId dir, int64_t cursor, size_t budget,
      absl::FunctionRef<size_t(std::string_view)> entry_size);
  // ListCached's walk: the known entries after `cursor` and before the row
  // `end`, until one does not fit in `room` bytes (`full`); what is left of it.
  struct KnownRows {
    std::vector<Listed> listed;
    size_t room = 0;
    bool full = false;
  };
  absl::StatusOr<KnownRows> ListKnown(
      InodeId dir, int64_t cursor, int64_t end, size_t room,
      absl::FunctionRef<size_t(std::string_view)> entry_size);
  // How far a request has come with the unknown names of its listing.
  struct Resolved {
    // The row of the last one resolved, which the listing may go past: it is
    // known now, or was just found gone.
    int64_t asked = 0;
    // Why it resolves no more.
    absl::Status stopped = absl::OkStatus();
  };
  // Resolves `unknown`, the next unknown names of a listing of `dir`, in
  // order, until those that are there fill `room` bytes. Stops at one that
  // could not be read, or is there and could not be recorded, and, once the
  // listing has an entry (`has_entry`, or one resolved here), at an interrupt,
  // with EINTR. An error if the listing can give no name at all: the backing
  // cannot read the directory.
  absl::Status ResolveForListing(
      InodeId dir, const std::vector<UnknownRow> &unknown, size_t room,
      absl::FunctionRef<size_t(std::string_view)> entry_size, bool has_entry,
      Resolved &resolved);
  // The listing's state after that. If the names resolved showed that `dir` has
  // changed, it is read again first, which is then why the listing has stopped,
  // if it has, and what was `asked` goes back to `cursor`.
  absl::StatusOr<ListingState> StateAfterResolving(InodeId dir, int64_t cursor,
                                                   Resolved &resolved);
  // A READDIR's (READDIRPLUS's) entries from offset `off`: "." and ".." if
  // due, then `listed`, appended to `entries` one by one. An interruption
  // point, which the first entry never passes, stops it with EINTR, the
  // entries built so far kept (docs/design.md, "Cancellation").
  absl::Status AppendDirEntries(InodeId dir, off_t off,
                                const std::vector<Listed> &listed,
                                std::vector<FuseDirEntry> &entries);
  // READDIRPLUS's end early, OK, before a name whose object it finds gone: the
  // name is unknown then, and the next listing from there resolves it.
  absl::Status AppendDirEntriesPlus(InodeId dir, off_t off,
                                    const std::vector<Listed> &listed,
                                    std::vector<FuseDirEntryPlus> &entries);
  // A READDIRPLUS's entries from offset `off`, `size` bytes at most, into the
  // empty `entries`: none only at the end of the listing.
  absl::Status ListPlus(InodeId dir, size_t size, off_t off,
                        std::vector<FuseDirEntryPlus> &entries);

  // `current` (id's row, or a removed object's statx) if valid, else
  // refreshed (RefreshAttrsOf) and answered from the fresh statx itself,
  // whether or not the cache recorded it (see CanFill). While dcfs holds
  // `id` open (its row is unknown then: unknown on read, HeldUnknown), or
  // the kernel may store to it unseen (MayStoreUnseen), the attributes are
  // read through a descriptor dcfs holds (UnseenFdOf) and not recorded
  // (ReadAttrsFromFd; formal/dcfs_atime.tla, HeldRead).
  // `interruption_point`, if any, is the interruption point
  // (CheckInterrupted, dcfs/interruption_point.h) before either's backing
  // reads, for a request whose refresh is its own work (GETATTR, OPENDIR, a
  // LOOKUP of "." or "..", READDIRPLUS's entries after the first); none
  // (std::nullopt) for one that must not stop there (a mutation past its
  // syscall: EntryAfterPhase2) or whose model request has replied before it
  // (a LOOKUP's reply entry).
  absl::StatusOr<ReplyAttr> FreshAttr(
      InodeId id, ReplyAttr current,
      std::optional<InterruptionPoint> interruption_point = std::nullopt);

  // Directory or symlink `id` was read by a program (READDIR, READDIRPLUS,
  // READLINK), from the cache or not: the access time that read natively gives
  // it, recorded in the cache only (TouchAtime). dcfs's own reads of the
  // backing move none. If the cache cannot record it, which is logged, the
  // object is read once more so that the source takes it (StampOnSource).
  void StampAtime(InodeId id);

  // Registers a writable open of `id` (phase 1 of the write-through rule
  // for writes the kernel makes through the passthrough fd, which dcfs
  // never sees): adds it to open_for_write_ and marks its cached attributes
  // and the xattrs a write removes as a side effect (kXattrsRemovedByWrite)
  // unknown, before the open is replied to. Phase 3 is Release() of the
  // last writable open.
  absl::Status BeginWriting(InodeId id);

  // Drops the kernel's cached attributes of each of `ids`
  // (Context::kernel_cache; formal/README.md, "The gaps, and the fixes").
  // Callers keep the order formal/kcache.tla's getattr_race and
  // known_bugs/kcache_drop_before_change rest on: after the change it covers
  // (the backing call, its record, its writer state), so a GETATTR answered
  // after the drop reads the changed object, and before the reply, so the
  // caller's next stat asks dcfs; it matters once serving is concurrent
  // (row F1552). A failed drop is logged at ERROR with `op`, never replied.
  void DropKernelAttrs(std::span<const InodeId> ids, std::string_view op) const;

  // `status`, an error replied after the backing may have changed `id`, once
  // the kernel's cached attributes of `id` are dropped (DropKernelAttrs, `op`):
  // MutationReturned's, for a removed object, whose changes are no mutation,
  // and for a reply that cannot be made.
  absl::Status DropAfterChange(InodeId id, std::string_view op,
                               absl::Status status) const;

  // Whether a call that was to make `name` in `parent`, and returned `failed`,
  // made it, where a server does such calls (Context::hidden_files): then the
  // kernel must drop its negative entry of the name, and what it has of
  // `parent`, which this drops. That, and any time kept for `parent`, goes also
  // where it is not known, or EEXIST may be the answer to a call sent twice.
  bool MadeAllTheSame(InodeId parent, std::string_view name,
                      const absl::Status &failed);

  // A link of `src` as `newname` in `newparent` that happened but whose
  // entry cannot be replied, for `why`: EEXIST, after a drop of src's
  // attributes.
  absl::Status LinkNotCompleted(InodeId src, InodeId newparent,
                                std::string_view newname,
                                const absl::Status &why) const;

  // Setattr's reply after its backing call and phase 3 (`stx`, what phase 3
  // read), or the error that keeps it from being made (DropAfterChange).
  absl::Status ReplyAfterSet(FuseRequest &req, InodeId id,
                             const struct statx &stx);

  // Ioctl's end after its backing call failed with `status`, which it returns;
  // `mutation` is none for a removed object.
  absl::Status AfterFailedIoctl(InodeId id, const FileDescriptor &fd,
                                std::optional<Mutation> &mutation,
                                absl::Status status);
  // Puts back the access-time stamp of `before`, `id`'s row before phase 1 of a
  // SETATTR of `update`, which dropped it if it sets an access time (else there
  // is nothing to put back). Best effort, as the refresh it comes with: if it
  // fails, the row records the backing's earlier access time, an advance dcfs
  // had recorded lost, never a later time than the backing's. A crash after
  // phase 1's durable drop, before the syscall, loses it the same way, as a
  // power loss loses any cache-only stamp.
  void RestoreStamp(InodeId id, const AttrUpdate &update,
                    const CachedAttr &before);
  // The same after the syscall failed, unless the backing took the time.
  void RestoreStampUnlessTaken(InodeId id, const AttrUpdate &update,
                               const CachedAttr &before);

  // Setattr's end after its backing call failed with `set_status`, which it
  // returns.
  absl::Status AfterFailedSet(InodeId id, absl::Status set_status);

  // See design.md "mmap after close" (held-fd workaround).
  //
  // FORGET reconciliation (steps 23.1, 23.6). With passthrough, a shared
  // writable mapping holds only the backing file, so the last close sends
  // RELEASE while the mapping can still store, and those stores change the
  // backing size, mtime, ctime and blocks with no request at all. The only
  // later request about the file is the kernel's last FORGET of it, which
  // cannot come before munmap (the mapping's backing file holds the dcfs
  // file's path). So an inode that had a writable open during this run
  // (written_) keeps its attributes unknown until then (MayStoreUnseen,
  // formal/kcache.tla), and its last FORGET -- or DESTROY, once no open file
  // of it is left (EndHoldsNothingCanStoreTo) -- re-reads them through the
  // descriptor held since its last close (a statx the kernel answers from
  // the pinned inode: no disk read, so a sleeping backing disk stays
  // asleep), records them as a fill, and ends the written hold. Its dirty
  // row, marked an unseen store's if a sync point cleared it since the open,
  // keeps a power loss from keeping the new attributes while losing the
  // stores, until a sync point's syncfs has covered them. Without a held
  // descriptor (none could be opened, or the cap) nothing is read: the next
  // access re-reads them. The inode leaves written_, and its descriptor is
  // closed, either way. `ids` (each once; those not in written_ are
  // skipped) are reconciled together, in one transaction, so a FORGET batch
  // or DESTROY costs one, not one per file.
  void ReconcileWritten(std::span<const InodeId> ids);

  // The other end: the last writable open of `id` is going away (Release,
  // or an open or create that fails after BeginWriting). Tells the fill
  // guards the writes are over (EndWrites) and removes `id` from
  // open_for_write_, with nothing in between, before anything about `id`
  // is recorded: a fill or sync point snapshot taken while the open was
  // outstanding then cannot record or clear anything about it.
  void EndWriting(InodeId id, bool stored);

  // DESTROY with files still open for writing: each gets its held_inodes
  // row if it has none, with no copy (formal/dcfs_atime.tla,
  // WriterLeavesMarkCode). A failure is logged; the attributes stay
  // unknown either way.
  void KeepHolds();
  // DESTROY's: ends each open dcfs still counts that no program has any more,
  // as its last RELEASE would have (EndLastOpen, HoldUntilForget), but reads
  // no xattr, which may need the disk. The RELEASE never came: dropped with
  // the connection once the mount is gone (NoteMountGone: then every open;
  // fs/fuse/inode.c:fuse_conn_destroy; formal/dcfs_steps.tla, GoneRow), or
  // queued and unread when a signal or an abort stopped the daemon
  // (NoProgramHasOpen; StopEndsHold). A file kept for an earlier run's dead
  // connection stays that one's.
  void EndOpensNoProgramHas();
  // DESTROY's, after any stop (row F3038; formal/dcfs_steps.tla,
  // StopEndsHold): ends the written hold of each file that no program can
  // store to any more, as its last FORGET would, so that the next start has
  // nothing to distrust: each once the mount is gone, else those with no open
  // file left in the kernel (NoOpenFileLeft; the connection is dead, so none
  // can come). Its statx after that is final. Reads memory only (design.md,
  // "The stop's proof"). A file with no descriptor, or whose record fails,
  // stays held.
  void EndHoldsNothingCanStoreTo();
  // Makes `id`'s held_inodes row what its holds want (the rule is at the
  // definition): writes it, with no copy, or deletes it, or nothing.
  // Idempotent; called where the holds of `id` change. Keeps
  // unmarked_holds_: in it while a hold for reading's row could not be
  // written.
  absl::Status ReconcileHold(InodeId id);
  // ReconcileHold's rule, applied.
  absl::Status ReconcileHoldRow(InodeId id);

  // The cache's durable point (step 25.28b): if anything committed since the
  // last one, fsyncs the cache database's WAL (sqlite3::Connection::
  // MakeDurable), after which a power cut loses no commit made so far. The
  // periodic sync point's (RunDueSyncPoint), and an FSYNC's or FSYNCDIR's
  // before its reply.
  absl::Status MakeCacheDurable();

  // A REMOVEXATTR of `name` from `id` succeeded, or was put off to the change
  // that it comes before: if it was security.capability and `id` is open for
  // writing, sets its BackingFile's capability_removed.
  void NoteXattrRemoved(InodeId id, std::string_view name);

  // Shared phase-1/2/3 wiring for Create/Mkdir/Mknod/Symlink (see
  // dir_cache_fs.cc's "write-through op" rule for what those phases are):
  // checks the parent row exists (NotFound -> ESTALE, the same pattern
  // EntryFor uses), runs MarkUnknown(parent, {name}) (phase 1), opens
  // the parent directory once and hands its fd to `do_create` -- the
  // op-specific backing syscall (mkdirat/mknodat/symlinkat/openat), phase 2
  // -- and, if that succeeds, probes and records the newly created child in
  // one transaction via RecordNewChild (phase 3). On any failure
  // the (parent, name) state is left unknown, to repopulate on the next
  // lookup, and the failing status (with its errno payload intact) is
  // returned unchanged, unless `asked_again` is given and AskedAgain says
  // else. Link does not go through this: it links an
  // *existing* inode, so there is no new child to probe.
  // `open_for_write` is passed through to RecordNewChild (Create() with a
  // writable access mode).
  absl::StatusOr<NewChild> CreateChild(
      InodeId parent, std::string_view name,
      absl::FunctionRef<absl::Status(const FileDescriptor &parent_fd)>
          do_create,
      const FuseRequest *absl_nullable asked_again,
      bool open_for_write = false);

  // The error to reply to a make of `name` in `parent`, a create's or a link's,
  // that the backing failed with `failed`: resolves the name again, and reads
  // again the attributes that phase 1 made unknown: `parent`'s and, of a link,
  // those of `linked`, if it has a row. An interrupt of the resolve takes the
  // place of `failed`, and leaves the name unknown. If the name is not found
  // absent, and `asked_again` is given, what AskedAgain says. Where a server
  // made it (MadeAllTheSame) and nobody makes the call again, EEXIST
  // (CreatedButNotCompleted).
  absl::Status AnswerToFailedMake(const FuseRequest *absl_nullable asked_again,
                                  InodeId parent, std::string_view name,
                                  absl::Status failed,
                                  std::optional<InodeId> linked = std::nullopt);

  // The error to reply to `req`, a make that the backing failed with `failed`,
  // of `name` in `parent`, which may be there: ESTALE, with `failed` kept in
  // failed_make_ (docs/design.md, "The write-through protocol"); where nobody
  // would make the call again (a kernel thread, one that /proc does not show,
  // ENOENT), and for EEXIST, `failed`.
  // Pinned: FuseAbsentNameFactsTest.EstaleMakesTheKernelAskOnceMoreAndGiveThatError
  // Pinned: FuseUnderNfsdFactsTest.AFailedCreateLeavesTheNameAbsentForClients
  absl::Status AskedAgain(const FuseRequest &req, InodeId parent,
                          std::string_view name, absl::Status failed);

  // Unlink (is_dir false) / Rmdir (true) of (parent, name): the shared
  // phase-1/2/3 wiring, including the removed child's row lifetime.
  absl::Status RemoveChild(FuseRequest &req, InodeId parent,
                           std::string_view name, bool is_dir);

  // After a failed phase 2 (the backing syscall) of a change of names:
  // re-resolves `names` in `parent` (LookupOrPopulate) so that the state
  // phase 1 made unknown is known again. Errors are ignored, except an
  // interrupt (EINTR, dcfs/interruption_point.h), which stops it and is
  // returned: the request replies it.
  absl::Status ReresolveAfterFailure(InodeId parent,
                                     std::span<const std::string> names);
  // The same for one name: what it is found to be.
  absl::StatusOr<LookupResult> ReresolveName(InodeId parent,
                                             std::string_view name);

  // Before that, as it reads attributes: the answer to a removal or a rename
  // that failed as `failed`. Where a server may have done it
  // (Context::hidden_files), and one of `entries`, which the kernel has, is not
  // known to be right still, the time kept for its directory goes, and the
  // answer is EINTR: on that the kernel looks the names up again, but for one
  // that it knows to be of no file (fs/fuse/dir.c: fuse_unlink, fuse_rmdir,
  // fuse_rename_common).
  // Pinned: FusePresentNameFactsTest.EintrAndEnoentMakeTheKernelAskAgain
  struct KernelEntry {
    InodeId directory = 0;
    std::string_view name;
    LookupResult is;
  };
  absl::Status AnswerToFailedChange(absl::Status failed,
                                    std::initializer_list<KernelEntry> entries);

  // Then, for every name: reads the attributes of `parents` again, which
  // phase 1 made unknown too. The kernel has dropped its own of them, so that
  // the next stat would otherwise come here, and wake the disk. Best effort.
  void RefreshAfterFailure(std::span<const InodeId> parents);

  // DeleteInode(id), treating an already-missing row as success.
  // For an object known to be gone from the backing filesystem.
  absl::Status ForgetRemoved(InodeId id);

  // --- A mutation's phase 3, one transaction (row F1513) -----------------
  //
  // As backing.h's "A mutation's phase 3" says: every backing read first,
  // with the mutation in flight; then one transaction recording, each
  // record a Phase3Step, the names and, under Mutation::Owns, what
  // was read (each object under its own guard); then Mutation::End; then
  // the in-memory state that mirrors a record (removed_, written_,
  // tmpfiles_), only if the transaction committed. A transaction that
  // fails whole records nothing, as a crash right after the syscall would
  // leave the cache: what phase 1 made unknown stays unknown. Failures are
  // logged, never replied (audit-races F7), but for a create's (EEXIST:
  // CreatedButNotCompleted).

  // The attributes phase 3 read of one object (ReadPhase3Attrs).
  struct AttrsRead {
    InodeId id = 0;
    struct statx stx{};
  };
  // Reads `id`'s attributes into `reads` (through `fd` if given); a failed
  // read is logged, and its attributes stay unknown.
  void ReadAttrs(InodeId id, absl::optional_ref<const FileDescriptor> fd,
                 std::string_view op, std::vector<AttrsRead> &reads);
  // Inside phase 3's transaction: each of `reads`, a Phase3Step each.
  absl::Status RecordAttrs(const Mutation &mutation,
                           std::span<const AttrsRead> reads,
                           std::string_view op);

  // The most links that a removal of a name of `id` can have left: on NFS one
  // less than the row has. A count that is read after it may have a name that
  // the NFS client gave the file instead (formal/nfs_removal.tla, rule 9).
  uint32_t MostLinksAfterRemoval(InodeId id) const;
  // Whether a removal left the row of `id` no link.
  bool HasNoName(InodeId id) const;

  // What phase 3 makes of an object one of whose names a backing unlink or
  // rename-over removed (the row-lifetime rule), read before the
  // transaction (ReadRemoval): its row retired (a directory, or a file gone
  // or with nlink 0 and no dcfs open), its attributes recorded (a dcfs open
  // keeps the row until Release retires it once the last open closes with
  // nlink 0; or links remain), or, if it could not be read, one link counted
  // off. kNothing: ReadRemoval did not run, or nothing could be read and the
  // row's count says nothing: it may be from after the removal
  // (RecordReplaced), or is a directory's.
  struct Removal {
    enum class Fate { kNothing, kRetire, kAttrs, kCountOff };
    InodeId id = 0;
    Fate fate = Fate::kNothing;
    struct statx stx{};  // kAttrs
    // HoldForRemoval's descriptor, taken before the backing syscall.
    std::optional<FileDescriptor> held = std::nullopt;
    // Set inside the transaction when the row was deleted, with the row it
    // had (nullopt: already gone): for the removed record, after the commit.
    bool retired = false;
    std::optional<CachedAttr> retired_row = std::nullopt;
    // Whether its handle no longer decoded (ReadRemovedAttrs).
    bool stale = false;
  };
  // Decides the fate of `removal`, whose name was in `parent`, from its reads,
  // with the mutation in flight. A failed read is logged.
  void ReadRemoval(Removal &removal, InodeId parent, bool is_dir,
                   std::string_view op);
  // What ReadRemoval has from the reads alone: false, with the fate still
  // kNothing, if there is no answer. A count above `most_links` is taken for
  // that.
  bool ReadRemoved(Removal &removal, InodeId parent, bool is_dir,
                   std::string_view op, uint32_t most_links);
  // Inside phase 3's transaction: the row deleted or its attributes
  // recorded, as `removal` says (a Phase3Step).
  absl::Status RecordRemoval(const Mutation &mutation, Removal &removal,
                             std::string_view op);
  // After phase 3's transaction, committed (`recorded`) or not: a retired
  // row's in-memory state (RetiredInMemory). A delete that the database
  // refused is kept in refused_deletes_, an object that could not be read in
  // unread_removals_, and the ones kept before are tried again.
  void SettleRemoval(Removal &removal, bool recorded);
  // Reads the objects of unread_removals_ again, then tries the deletes of
  // refused_deletes_ again, each once: at the next removal and at the stop.
  void RetryRefusedDeletes();
  // One of them, unless the descriptor held on the file says that it has a name
  // again (a link behind dcfs), or cannot say: then it waits.
  void RetryRefusedDelete(InodeId id);

  // RetireRemoved's two halves. In the cache: `id`'s row deleted, with the
  // row it had (nullopt: already gone) in `removal`.
  absl::Status DeleteRemovedRow(InodeId id, Removal &removal);
  // In memory, once that deletion committed: `id` is no unnamed file and
  // no written file, and becomes a removed record if `held` and `row` and
  // the kernel still holds its nodeid.
  void RetiredInMemory(InodeId id, const std::optional<CachedAttr> &row,
                       std::optional<FileDescriptor> held);

  // Phase 3 of a change of `id`'s attributes (Setattr, Setxattr,
  // Removexattr, Fallocate, CopyFileRange, Ioctl), after a syscall that
  // succeeded: reads first (the statx of `id`, through `fd` if given, and
  // each xattr of `xattrs`, the side-effect ones), then one transaction
  // recording, under Owns(id), `own` (the request's own records, run first,
  // as a Phase3Step), the attributes and the xattrs; then End. Returns the
  // statx read (stx_mask 0 if it failed), for the reply.
  struct statx AttrChangePhase3(Mutation &mutation, InodeId id,
                                absl::optional_ref<const FileDescriptor> fd,
                                std::span<const std::string_view> xattrs,
                                std::string_view op,
                                absl::FunctionRef<absl::Status()> own);
  // AttrChangePhase3 of a change with no records of its own (Setattr,
  // Fallocate, CopyFileRange), `xattrs` being those its phase 1 forgot
  // (SideEffectXattrs's `forgotten`). While `id` is open for
  // writing with none to read back, it records nothing and begins no
  // transaction: it reads the statx, for the reply, and ends the mutation.
  struct statx AttrChangePhase3(Mutation &mutation, InodeId id,
                                absl::optional_ref<const FileDescriptor> fd,
                                std::span<const std::string_view> xattrs,
                                std::string_view op);

  // The last FORGET of `id` lets its removed record go, if it has one
  // (Forget, ForgetMulti); a `named` one gives the nodeid its row back
  // first (RecordNamedRemoved), so that an NFS handle of it still reaches
  // the object, which has a name. `hold` is the row's (kNone at a last
  // FORGET: ReinstatedHold).
  void ForgetRecord(InodeId id, ReinstatedHold hold);
  // The same at a last FORGET, where the hidden names that kept the file go
  // with its record.
  void ForgetRemovedFile(InodeId id);
  // DESTROY's: the kernel lets go of every nodeid with no FORGET, so each
  // removed record goes as at its last one (ForgetRecord), in nodeid order
  // (EraseInOrder's), before FinishRun; the row it gives back stays dirty
  // until a later sync point makes it, and its link, durable, and keeps its
  // written hold: a mapping may outlive the dead mount.
  void ForgetEveryRecord();
  // Step 23.9: LINK of removed object `src` (its record holds a
  // descriptor) as (newparent, newname): the backing filesystem's answer;
  // a link that succeeds (a closed, unnamed O_TMPFILE file) gives the
  // object its row back under its nodeid.
  absl::Status LinkRemoved(FuseRequest &req, InodeId src, InodeId newparent,
                           std::string_view newname);

  // The fd of some outstanding open of `id`, if any: a reference into
  // backing_files_, valid until that map next changes.
  absl::optional_ref<const FileDescriptor> OpenFdOf(InodeId id) const;
  // `id`'s shared backing descriptor, for the protocol events.
  SharedFd SharedFdOf(InodeId id) const;
  // What dcfs keeps for nodeid `id` (lookups_, removed_, written_, open
  // files), for the protocol events.
  Lifetime LifetimeOf(InodeId id) const;
  // The lifetime model's step `step` of `id` (formal/lifetime.tla): the
  // protocol event, with what dcfs keeps for it now.
  void NoteLifetime(InodeId id, LifetimeStep step, uint64_t arg = 0);
  // Open() of a file that is not a boundary stub.
  absl::Status OpenInode(FuseRequest &req, InodeId id,
                         const OpenRequest &request);

  // One shared backing descriptor per inode with at least one dcfs open on
  // it. The kernel refuses a second, different backing file for one inode
  // (fs/fuse/iomode.c fuse_inode_uncached_io_start: EBUSY if the fuse_backing
  // registered for a FUSE OPEN's fi.backing_id differs from the one already
  // associated with the inode), and fuse_passthrough_open() -- the ioctl
  // that registers a backing fd and hands back a fresh backing_id --
  // allocates a brand new kernel-side fuse_backing every time it is called,
  // even for the very same fd number (fs/fuse/backing.c fuse_backing_open).
  // So passthrough only works for two concurrent opens of one inode if both
  // report the *same* backing_id, which means fuse_passthrough_open() may be
  // called at most once per inode: this struct is that one registration,
  // shared by every OpenFile of the inode regardless of each open's own
  // access mode.
  // Pinned: FusePassthroughFactsTest.AnInodeHasOneRegistrationWhileItIsOpen
  struct BackingFile {
    // O_RDONLY, whatever the opens ask: an open file that may write keeps a
    // program from starting from the backing's own path (ETXTBSY:
    // include/linux/fs.h:get_write_access, Linux v7.3-rc7), as natively only a
    // program that has the file open for writing does.
    // Pinned: WritableOpenFactsTest.NoProgramStartsFromAFileOpenForWriting
    FileDescriptor fd;
    // The registration made when this BackingFile was, whose id every open of
    // the inode is answered with; none if the kernel did not grant
    // FUSE_PASSTHROUGH or refused the file -- every open of this inode is
    // then declined, and Read()/Write() serve the data themselves, through
    // `fd` (`write_fd` for a write) or the open's own descriptor (IoFd).
    std::optional<BackingId> backing_id;
    // Whether EndPassthrough has ended the registration: the kernel opened
    // the backing file itself for each open of this one.
    bool passthrough_ended = false;
    // Number of writable OpenFile handles currently referencing this
    // BackingFile (a subset of `refs`). While it is nonzero the inode is in
    // open_for_write_ and its cached attributes stay unknown (see
    // BeginWriting); the Release() that takes it to 0 records them, still
    // unknown until the last FORGET (MayStoreUnseen, ReconcileWritten).
    int writable_refs = 0;
    // Number of OpenFile handles currently referencing this inode's shared
    // fd. Reaches 0 exactly when the Release() of the last of them runs,
    // which is when this BackingFile itself is torn down.
    int refs = 0;
    // While there is a writable open and KeepsWriteFd: the descriptor of such
    // an open, for what dcfs writes itself (review L1). The first one's,
    // unless it was opened O_APPEND and a later one was not (review L-a);
    // dropped when writable_refs reaches 0.
    std::optional<FileDescriptor> write_fd = std::nullopt;
    bool write_fd_appends = false;
    // Whether the last REMOVEXATTR of this inode while writable_refs > 0
    // was of security.capability and did not fail, and no SETATTR came since
    // (Removexattr sets it, Setattr consumes it): the kernel's sign that the
    // next SETATTR may be the write removal of a writer holding CAP_FSETID.
    // docs/design.md, "Caller credentials", gives the kernel's order and what
    // else sets it.
    bool capability_removed = false;
    // The file as the first of the writable opens there are now found it, for
    // whether they have stored anything (Release).
    std::optional<struct statx> before_writes = std::nullopt;
    // The descriptor for what dcfs writes for an open that may write, where
    // KeepsWriteFd: a reference into this entry, valid until its map next
    // changes. (`fd`, which a write answers EBADF, for any other: the kernel
    // sends no write of one.)
    const FileDescriptor &WriteFd() const {
      return write_fd.has_value() ? *write_fd : fd;
    }
    // writable_refs reached 0: what only writers use goes.
    void DropWriterState() {
      write_fd.reset();
      write_fd_appends = false;
      capability_removed = false;
    }
  };
  // Whether no program has `file`, `id`'s, open: none once the mount is gone;
  // else no open file of it is left in the kernel (NoOpenFileLeft) once dcfs
  // has let go of its own (EndPassthrough, and here the descriptors: `file.fd`
  // is an O_PATH one from then on). The connection serves no more, so none can
  // come and a statx after a yes is final. Waits for nothing and reads memory
  // only: the descriptors pin the inode. false too where it cannot tell.
  bool NoProgramHasOpen(InodeId id, BackingFile &file);
  // Whether `none`, NoOpenFileLeft's answer for `id`, is yes. An answer that
  // failed is not, and is said: the file stays held.
  bool SaysNoOpenFile(InodeId id, const absl::StatusOr<bool> &none);
  // The writes of `id` end, at a RELEASE or without one: takes from `fd`, open
  // since before the first, what a program alone was told of them (O_SYNC, an
  // msync: past dcfs). A sync point's new descriptor would hear nothing
  // (lib/errseq.c:errseq_sample), and the row, all that says the grown size is
  // not on the disk, would go. The other opens are told too (WriteError),
  // unless this was the `last`. (Not of a mapping that outlives the last close:
  // docs/limitations.md.) No I/O.
  void HearWriteError(InodeId id, const FileDescriptor &fd, bool last);
  // The same of an error heard already, `unheard`; OK does nothing.
  void RecordWriteError(InodeId id, const absl::Status &unheard, bool last);
  // The undo of a failing writable open (OPEN's or CREATE's) whose
  // BackingFile `file` has no writable ref of this run left: no Release
  // will come for it, so its writes end as a last release's would, and
  // this run's writer state goes.
  void EndFailedWriter(InodeId id, BackingFile &file);

  // One fi.fh handle: which inode's BackingFile it uses, and whether this
  // particular open asked for write access (Open() computes it from the
  // kernel's requested flags; Create() likewise). Flush/Fsync consult this
  // because they act at a specific open's close/sync time, and Release()
  // uses it to maintain BackingFile::writable_refs.
  struct OpenFile {
    InodeId ino = 0;
    bool writable = false;
    // The open's own backing descriptor, made by IoFd for a declined READ
    // or WRITE whose flags carry one of kOwnFdFlags, and the request flags
    // it was opened with.
    std::optional<FileDescriptor> own_fd = std::nullopt;
    int own_fd_flags = 0;
    // O_SYNC or O_DSYNC if the program asked for it: no F_SETFL changes that
    // (fs/fcntl.c:setfl).
    // Pinned: FuseSyncOpenFactsTest.FSetflChangesNeitherSyncFlag
    int sync_flags = 0;
    // How far this open has been told of writes that failed (WriteError).
    uint64_t write_errors_seen = 0;
  };
  // The fsync(2), or fdatasync(2), of `open`: through the descriptor that all
  // opens of the file share. A failure is of what any of them wrote: it marks
  // the file's row, and each open is told of it once, this one now.
  absl::Status SyncOpenFile(OpenFile &open, bool datasync);
  // The same if `sync_flags` ask for it, of a copy_file_range or an fallocate
  // that `open` has just made. The kernel sends an FSYNC after a write on such
  // an open (fs/fuse/file.c:fuse_cache_write_iter), and none after these.
  // Pinned: FuseSyncOpenFactsTest.NoFsyncFollowsACopyOrAnAllocation
  absl::Status SyncIfAsked(OpenFile &open, int sync_flags);

  // The opens of directories, by handle: how far each has been told of writes
  // that failed (WriteError). In order, for a walk.
  struct OpenDirectory {
    InodeId ino = 0;
    uint64_t write_errors_seen = 0;
  };
  absl::btree_map<uint64_t, OpenDirectory> open_directories_;

  // The descriptor a declined READ or WRITE of `open` goes through, given
  // the request's flags (fi.flags, the file's f_flags then). With none of
  // kOwnFdFlags, the inode's shared descriptor (write_fd for a write); with
  // some, `open`'s own, reopened from the shared one with them, the request's
  // access mode and O_APPEND, as the kernel opens its backing file on the
  // passthrough path (fs/fuse/passthrough.c:fuse_passthrough_open, Linux
  // v7.3-rc7), and again when an F_SETFL changed them. The reopen is at the
  // request, so a backing that refuses it fails the READ or WRITE, not the
  // open (docs/plan/notes/per-open-flags.md, "A reopen the backing refuses").
  // Pinned: FuseRequestFactsTest.AReadOrWriteCarriesTheFlagsTheFileHasThen
  absl::StatusOr<std::reference_wrapper<const FileDescriptor>> IoFd(
      OpenFile &open, const BackingFile &backing, int request_flags,
      bool write);

  // Opens a fresh shared backing descriptor for `id` (not yet in
  // backing_files_), O_RDONLY, and registers it for passthrough. The returned
  // BackingFile has refs == 0 and writable_refs == 0; the caller
  // (Open()/Create()) sets those.
  absl::StatusOr<BackingFile> MakeBackingFile(InodeId id);

  // What an open's reply says of `file`'s registration: its id, or none.
  static std::optional<int32_t> IdOf(const BackingFile &file);

  // Whether dcfs keeps a write descriptor of `file` while it is open for
  // writing. Not with passthrough: each writer then has an open file of the
  // kernel's, which goes before its close(2) returns (fs/fuse/file.c:
  // fuse_prepare_release, Linux v7.3-rc7), where dcfs's would stay until the
  // RELEASE, which close(2) does not wait for, and keep the program just
  // written from starting. Without passthrough it is all that tells the
  // backing of a writer; and where the backing tells a write's error at the
  // close, all that hears it (Flush).
  // Pinned: FusePassthroughFactsTest.AWritersCloseLetsTheProgramStart
  bool KeepsWriteFd(const BackingFile &file) const;

  // `shared` opened again for writing with `flags` (O_ACCMODE, O_APPEND and
  // O_NONBLOCK, not to wait for a lease's holder, are looked at): the same
  // object, with the backing filesystem's own open-time checks (may_open).
  absl::StatusOr<FileDescriptor> OpenToWrite(const BackingFile &shared,
                                             int flags);

  // `refused`, what a writable open of `fd`'s file got, saying for the log
  // which flag of the file refuses it (fs/namei.c:may_open, Linux v7.3-rc7), if
  // the backing says that one does.
  // Pinned: WritableOpenFactsTest.AnOpenKeepsItsRightsWhenTheFlagsChange
  absl::Status NameRefusingFlag(const FileDescriptor &fd,
                                const absl::Status &refused);

  // For a writable OPEN with `flags`: whether the backing filesystem allows it
  // now. The descriptor that says so becomes the inode's write descriptor if
  // one is kept (KeepsWriteFd) and there is none yet, or the one there
  // appends and this one does not. (On a filesystem without the flags that
  // could refuse a later one, only the first asks:
  // BackingFilesystem::has_inode_flags.)
  absl::Status ReopenToWrite(InodeId id, BackingFile &shared, int flags);

  // One more open of `file` writes; the first notes what the file was before
  // (BackingFile::before_writes).
  void CountWriter(InodeId id, BackingFile &file);

  // A CREATE of `id` with `flags`, after RecordNewChild: a new shared
  // backing file for it (MakeBackingFile), or, if `joins`, the one other
  // opens hold (a name a hard link made behind dcfs's back; row F3013),
  // given a write descriptor if one is kept (ReopenToWrite); then its reference
  // counted: the passthrough backing id the reply carries, and whether
  // this create put `id` in open_files_held_ (GiveBackFailedOpen's
  // `held_here`).
  struct CountedOpen {
    std::optional<int32_t> backing_id;
    bool held_here = false;
  };
  absl::StatusOr<CountedOpen> CountCreatedOpen(InodeId id, int flags,
                                               bool joins);

  // The hold of that create's open: phase 1 of a writable one's writes
  // (BeginWriting), or a read-only one's hold, new (HoldInode) or joined.
  absl::Status HoldCreatedOpen(InodeId id, bool writable, bool joins);

  // Whether a failing open may have written its hold's held_inodes row:
  // a CREATE may (a read-only one's HoldInode, after its reference was
  // counted); an OPEN may not (its only give-back follows a writable open's
  // BeginWriting, which writes no such row and rolled back, and its cold
  // read-only HoldInode runs, and is undone, before it counts).
  enum class HoldRow { kNotWritten, kMaybeWritten };

  // An OPEN or CREATE of `id` (`writable` or not) failing after it counted
  // its reference in backing_files_: no Release will ever come for it, so
  // the reference goes back, and only the last one takes the entry and its
  // passthrough registration, and the hold if this open put it there
  // (`held_here`; a hold a failed record kept goes on), with its
  // held_inodes row if `row` says it may exist.
  void GiveBackFailedOpen(InodeId id, bool writable, bool held_here,
                          HoldRow row);

  // Asks the kernel to serve `fd`'s object's reads and writes itself
  // (FUSE_DEV_IOC_BACKING_OPEN on the session's device): its backing id, or
  // none for dcfs to serve them. Never an error: a refusal is a fallback. Needs
  // the device: its callers ask CheckDevice first.
  std::optional<BackingId> RegisterBackingFile(const FileDescriptor &fd);
  // A failed RET_CHECK if the DirCacheFS has no device (set_device), which
  // main.cc rules out: it sets one before the loop serves.
  absl::Status CheckDevice() const;

  Context &ctx_;
  Options opts_;
  // set_device's; null until then.
  const FileDescriptor *absl_nullable device_ = nullptr;
  // Set by the first registration the kernel refuses with EPERM: dcfs holds
  // CAP_SYS_ADMIN (main.cc refuses to start without it), so the connection
  // has passthrough off (fs/fuse/backing.c:fuse_backing_open, Linux
  // v7.3-rc7), for good. No registration is asked for after it. Atomic:
  // opens on several threads read it, and the one exchange that sets it is
  // the one that logs.
  // Pinned: FusePassthroughFactsTest.ARegistrationWithoutTheGrantIsEperm
  std::atomic<bool> passthrough_off_ = false;
  // Set by the first registration refused for its file alone (ELOOP, or
  // anything else); the exchange that sets it logs, once: they recur per
  // file.
  std::atomic<bool> told_file_refused_ = false;

  // fi.fh handles: never a raw pointer (fi.fh crosses the kernel boundary
  // and outlives nothing we control), just a small monotonically
  // increasing counter indexing open_files_.
  uint64_t next_handle_ = 1;
  absl::flat_hash_map<uint64_t, OpenFile> open_files_;
  // Keyed by inode, not by fi.fh: see BackingFile's comment.
  absl::flat_hash_map<InodeId, BackingFile> backing_files_;
  // The inodes whose BackingFile has writable_refs > 0; ctx_.open_for_write
  // points here (see Context::open_for_write).
  absl::flat_hash_set<int64_t> open_for_write_;
  // The keys of backing_files_, but for the read-only ones Destroy drops
  // (step 23.8); ctx_.open_files points here (see
  // Context::open_files).
  absl::flat_hash_set<int64_t> open_files_held_;
  // The holds whose held_inodes row ReconcileHold wanted and could not
  // write; ctx_.unmarked_holds points here (see Context::unmarked_holds).
  // Each is reconciled again at every request's end (ReconcileUnmarked).
  // A writer's whose row DESTROY could not write too (KeepHolds), which
  // keeps the stop from being clean (FinishRun).
  absl::flat_hash_set<int64_t> unmarked_holds_;
  // Row F1630: the dead connections still tracked (KeepForDeadConnections),
  // the fusectl mount they are looked up in (null until then), and the
  // inotify descriptor that wakes the loop when one may have gone.
  std::vector<DeadConnection> dead_connections_;
  std::optional<uint32_t> own_connection_;
  bool mount_gone_ = false;  // NoteMountGone
  const FileDescriptor *absl_nullable connections_dir_ = nullptr;
  FileDescriptor dead_events_;
  // The kept inodes whose late close at the going has failed and been
  // logged: a failure again is not (each end check tries it again).
  absl::flat_hash_set<int64_t> late_close_warned_;
  // When this DirCacheFS was made, for WarnFailedSync's "since the start".
  absl::Time started_;
  // When the last sync point that ran a syncfs succeeded; none yet at
  // first (WarnFailedSync).
  std::optional<absl::Time> last_good_sync_;
  // When WarnFailedSync last logged, and the errno of the failure it
  // logged (StatusToErrno); none yet at first.
  absl::Time last_sync_warning_ = absl::InfinitePast();
  int last_sync_warning_errno_ = 0;
  // What SayWhatMayBeGone has said.
  absl::flat_hash_set<int64_t> said_may_be_gone_;
  // When the last sync point ran (or was attempted); see RunDueSyncPoint.
  // Set only by RunDueSyncPoint, which ends with a durable point: a reset
  // without one would let commits older than one period wait
  // (formal/known_bugs/durability_sync_point_skips_checkpoint.tla).
  absl::Time last_sync_;
  // The dirty table's clock (Context::dirty.seq) when the last sync
  // point's failed syncfs began, nullopt if it did not fail: with no
  // period and an expiry of zero, RunDueSyncPoint runs none again until a row
  // is added.
  std::optional<uint64_t> failed_at_seq_;
  // The sync point under way, if it syncs any object and not the cache alone;
  // and Context::dirty.seq when the last began.
  std::optional<SyncPoint> sync_point_;
  // The sync timer, if the daemon has given one: when it is set for, by
  // Context::now, or never; and whether it has come since the last point
  // began.
  absl::AnyInvocable<void(absl::Duration after)> set_timer_;
  absl::Time timer_due_ = absl::InfiniteFuture();
  bool timer_came_ = false;
  // One that has committed and waits for a proof (SyncPoint::AwaitsProof).
  std::optional<SyncPoint> unproved_;
  // sync_point_ was that one, and goes on.
  bool point_was_proved_ = false;
  uint64_t point_began_at_seq_ = 0;
  // When a request last reached the backing filesystem; InfinitePast before
  // the first (the start's own reads are not requests).
  absl::Time last_backing_access_ = absl::InfinitePast();

  // The kernel's lookup count (FUSE's nlookup) of every nodeid it holds:
  // +1 for each entry reply carrying it (lookup, mknod, mkdir, symlink,
  // link, create, and each readdirplus entry other than "." and "..",
  // which the kernel does not count), -n for each FORGET of n. Rebuilt from
  // nothing at every start: a new mount's kernel holds no nodeids. Counted
  // by the lifetime table (dcfs/lifetime_table.h), which holds only these
  // counts so far: written_ and removed_ below stay the written files and
  // removed records until they move into it (row F2004, slice 1), so its
  // Of(id) shows only `lookups`.
  DaemonLifetimes lookups_;

  // Objects removed from the backing filesystem (no link left, no dcfs
  // open) whose nodeid the kernel still holds: a process's removed working
  // directory, an O_PATH descriptor on an unlinked file. Their rows are
  // already deleted, so nothing about them is in the cache, survives a
  // restart or resolves an NFS handle (which must fail ESTALE: the object
  // is gone); but until the kernel's last FORGET, the requests it still
  // sends for them (GETATTR, OPEN, OPENDIR, xattrs, READLINK, and changes:
  // SETATTR, SETXATTR, REMOVEXATTR, FSYNCDIR) are served through `fd`,
  // which also keeps the backing object alive exactly as the kernel's
  // reference would on a local filesystem. `row` is the deleted row, for
  // its nodeid generation and identity, and the access time dcfs keeps of a
  // directory or symlink (WithStatx; until one is set: SetattrRemoved), and
  // nothing else: the record caches no other attribute or xattr (every read
  // goes to `fd`), so a change through `fd` leaves nothing stale and needs no
  // unknown state (23.2).
  //
  // `named`: a LINK gave the object a name again but could not record it
  // (LinkRemoved, RecordRelinked failing after the linkat; row F1632). The
  // object then has a name and no row: a resolve of the name gives the
  // nodeid its row back (UpsertInode, through ctx_.removed), and so does
  // the record's last FORGET if none has (RecordNamedRemoved).
  struct Removed {
    CachedAttr row;
    FileDescriptor fd;
    bool named = false;
  };
  // The records and the identities of the objects they hold
  // (RemovedIdentities, ctx_.removed), changed only together, here: each
  // record's object is a holder of the identities, each holder a record's.
  class RemovedRecords {
   public:
    using Table = absl::flat_hash_map<InodeId, Removed>;
    Table::const_iterator Find(InodeId id) const { return table_.find(id); }
    // For a change of the record found: any but one of its object, which
    // `identities_` follows (Keep).
    Table::iterator Find(InodeId id) { return table_.find(id); }
    // The end() that Find() answers are compared with. There is no begin():
    // a walk of the records takes Ids().
    Table::const_iterator end() const { return table_.end(); }
    // The ids of the records, in ascending order: the table's own order
    // follows a hash seeded by an address, and what a caller does for each
    // record may be I/O (a close, a request to the backing filesystem).
    std::vector<InodeId> Ids() const;
    bool Contains(InodeId id) const { return table_.contains(id); }
    size_t size() const { return table_.size(); }
    // Keeps `removed` as id's record, in place of any it had.
    void Keep(InodeId id, Removed removed);
    // Lets id's record go, if it has one: closes its descriptor.
    void Erase(InodeId id);
    // Lets every record go, closing their descriptors in nodeid order
    // (EraseInOrder: a close may evict an unlinked file, which is I/O).
    void EraseInOrder();
    RemovedIdentities &identities() { return identities_; }

   private:
    Table table_;
    RemovedIdentities identities_;
  };
  RemovedRecords removed_;
  // Setattr of a removed object, `id`, through the descriptor that its record
  // holds, `removed`.
  absl::Status SetattrRemoved(FuseRequest &req, InodeId id, Removed &removed,
                              const AttrUpdate &update, Credentials &caller);
  // ForgetRecord's for a `named` record: gives `id` its row back
  // (RecordNamedRemoved, with `hold`) unless it has one; a failure is
  // logged at ERROR.
  void RecordNamedRow(InodeId id, const Removed &removed, ReinstatedHold hold);
  // Removed object `id` has its row back (a link, a resolve's settle),
  // before its record goes: a written file again (written_), holding an
  // O_PATH descriptor of the record's object if there is room, so that
  // its last FORGET reconciles it. (Its written hold came with the row:
  // ReinstateInode.)
  void NoteRowBack(InodeId id, const Removed &removed);

  // The unnamed files Tmpfile made that no link has named yet (see
  // IsUnnamedTmpfile).
  absl::flat_hash_set<InodeId> tmpfiles_;

  // Removed objects whose row's delete the database refused
  // (RetryRefusedDeletes), each with the descriptor held on it, if any: it may
  // be all that keeps the object, which the row's handle reaches until the
  // retry, and a removed record after it. The last FORGET drops the descriptor
  // (ForgetRecord). A crash loses them: the next start then probes the rows,
  // which are dirty (dcfs/backing.cc, ProbeRecoveredRows).
  absl::flat_hash_map<InodeId, std::optional<FileDescriptor>> refused_deletes_;
  // Objects one of whose names is gone, which nobody could read since
  // (Removal's kNothing), each by the descriptor held on it: whether it has a
  // name is read at the next retry (RetryRefusedDeletes). Until then the
  // descriptor keeps the object for its row's handle. The last FORGET drops it.
  absl::flat_hash_map<InodeId, FileDescriptor> unread_removals_;

  // See design.md "mmap after close" (held-fd workaround).
  //
  // The inodes that had a writable open during this run and whose last
  // FORGET has not come since (see ReconcileWritten), each with an O_PATH
  // descriptor held from its last close (Release) until then: it pins the
  // backing inode in memory so that the reconciliation reads no disk.
  // None while the file is still open, once the cap (written_.max_held(),
  // set once, by the constructor) of files hold one (review M-1), or if no
  // descriptor could be opened (EMFILE: main.cc raises RLIMIT_NOFILE for
  // these). Bounded by the kernel's inode cache, as lookups_ is, and its
  // descriptors by the cap. A file whose row is retired (its last link
  // gone: RetireRemoved) leaves it (the removed record, if the kernel still
  // holds the nodeid, holds its own descriptor until the last FORGET). The
  // entries and the count of the ones holding a descriptor change together,
  // in WrittenFiles' operations alone.
  WrittenFiles written_;
  bool held_cap_logged_ = false;

  // The kernel's walks to what is below a mountpoint name.
  HandleWalks walks_;
  // The mountpoint names ServeMountpoint has logged in this run.
  absl::flat_hash_set<std::string> mountpoints_logged_;
  // The stubs whose refusal RefuseStub has logged in this run.
  absl::flat_hash_set<InodeId> stubs_logged_;
  // F1442: whether StopBacking has said, in this run, that the kernel has no
  // process_vm_readv(2) (CONFIG_CROSS_MEMORY_ATTACH), once.
  bool no_process_vm_readv_logged_ = false;

  // An O_PATH descriptor on the root of each stub dcfs has handed out
  // (PinnedRootStat; formal/subvol_pins.tla): writes inside a subvolume
  // never pass through dcfs, and the pinned inode, which the pin keeps in
  // memory, is the one they change. Invariant (PinsKept): a pin stays from
  // the first reply that made it until DESTROY, a stub with no row any more
  // (StubEntry, RefuseStub) or a check that finds its subvolume deleted
  // (PinnedRootStat); the kernel's FORGETs do not drop it. So there is at
  // most one descriptor per subvolume dcfs has seen, which RaiseFileLimit's
  // limit (dcfs/main.cc) bounds as it does the held written files'.
  struct Pin {
    FileDescriptor fd;
    FileHandle handle;  // its root's, which CheckPinLive reopens
  };
  absl::flat_hash_map<InodeId, Pin> pins_;
  // cache_state.subvolume_rows_dropped as of the last complete sweep
  // (SweepPins).
  int64_t rows_dropped_at_sweep_ = 0;

  // The instance of each placeholder the kernel holds (PlaceholderAttr):
  // btrfs keeps a held one (AHeldPlaceholderIsNotMadeAnew). A LOOKUP of its
  // name makes a new one, which replaces it once the reply reaches the
  // kernel: each walk looks the name up again (entry timeout 0), and FUSE
  // has no other sign that the dentry went unused (fs/fuse/dir.c:
  // fuse_dentry_settime keeps an unused one unless delete_stale). The
  // bounded gap: a walk of a name the kernel holds makes a new one where
  // btrfs finds the held one, and a held descriptor then follows it. Kept
  // and dropped with the kernel's last lookup of the nodeid.
  absl::flat_hash_map<InodeId, ReplyAttr> placeholders_;

  // The last make of a name that was answered ESTALE (AskedAgain), until
  // TakeFailedMake: one for the whole daemon, for a disk's error is rare and
  // the kernel's repeat comes at once. A newer one replaces it, and the older
  // make's repeat then finds the name made.
  struct FailedMake {
    uint32_t thread = 0;
    uint32_t opcode = 0;
    InodeId parent = 0;
    std::string name;
    absl::Status error;
  };
  std::optional<FailedMake> failed_make_;

  // The placeholder a LOOKUP of its name is making anew (Lookup), and the
  // instance PlaceholderAttr made for it, not yet replied.
  std::optional<InodeId> remaking_placeholder_;
  std::optional<ReplyAttr> remade_placeholder_;

  // The inodes whose backing has reported a time that is no time, warned
  // about since their last lookup began (LogBadTimes): once each, so a
  // backing that always reports one does not log on every stat. LogBadTimes
  // records only an inode the kernel holds a lookup of, and its last FORGET
  // erases it, which bounds the set by the live inodes.
  absl::flat_hash_set<InodeId> bad_time_warned_;
};

}  // namespace dcfs

#endif  // DCFS_DIR_CACHE_FS_H_
