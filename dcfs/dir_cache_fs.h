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
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "absl/types/source_location.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dead_connections.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/file_holds.h"
#include "dcfs/fuse_request.h"
#include "dcfs/handle_walks.h"
#include "dcfs/interruption_point.h"
#include "dcfs/lifetime_table.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_options.h"
#include "dcfs/mounts_below.h"
#include "dcfs/open_files.h"
#include "dcfs/passthrough_registrar.h"
#include "dcfs/pending_deletes.h"
#include "dcfs/periodic_sync.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "dcfs/rename_plan.h"
#include "dcfs/said_once.h"
#include "dcfs/spinup_monitor.h"
#include "dcfs/written_files.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/proc_dir.h"
#include "ringwork/co.h"

namespace dcfs {

// None opened (ProcDir's default). Stateless.
inline const ProcDir &NoProcDir() {
  static absl::NoDestructor<ProcDir> none;
  return *none;
}

// The daemon's lifetime table: its descriptors and its removed rows.
using DaemonLifetimes = LifetimeTable<FileDescriptor, CachedAttr>;

// Whether the syscall of a successful create made the name, or opened what had
// it. (Without O_TRUNC that open starts no journal handle: MutationReturned.)
enum class NameWas { kAbsent, kThere };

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
    const ProcDir &proc_dir = NoProcDir();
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
  // for passthrough (PassthroughRegistrar); not owned, and it must outlive
  // the serving. main.cc sets it before the loop serves (the mount opens
  // the device after the DirCacheFS is made, so it cannot be a
  // constructor argument); an open without one fails its RET_CHECK.
  void set_device(const FileDescriptor &device) {
    registrar_.set_device(device);
  }

  // The reply to the kernel's INIT `offer` (fuse_init_policy.h's ChooseInit
  // for the backing's stack depth), or FailedPrecondition, naming it, for a
  // mount dcfs refuses: options without default_permissions, an offer
  // without a flag dcfs requires.
  absl::StatusOr<InitChoice> Init(const InitOffer &offer);
  void Destroy(Request &request) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The failure of the cache's storage its connection holds
  // (sqlite3::Connection::StorageFailure): OK while there is none.
  absl::Status CacheFailure() const;

  // Row F1630: the FUSE connections of earlier runs of this cache that the
  // start found alive (DeadConnections), and with them the hidden names of
  // those runs. The session loop polls DeadConnectionEvents beside /dev/fuse,
  // and its end checks (main.cc) call CheckDeadConnections.
  void KeepForDeadConnections(Request &request,
                              std::vector<DeadConnection> connections,
                              const FileDescriptor &fusectl)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  void NoteOwnConnection(uint32_t number);
  const FileDescriptor &DeadConnectionEvents() const {
    return dead_connections_.Events();
  }
  void OnDeadConnectionEvents() { dead_connections_.OnEvents(); }
  void CheckDeadConnections(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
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

  absl::Status Getattr(Request &request, FuseRequest &req, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The request's handle (SetattrRequest::fh) is not read: a SETATTR is by
  // inode.
  absl::Status Setattr(Request &state, FuseRequest &req, InodeId id,
                       const SetattrRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  absl::Status Lookup(Request &request, FuseRequest &req, InodeId parent,
                      std::string_view name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Before the reply to a LOOKUP of ".", which the kernel sends when it has a
  // handle and no inode for it: the one request that may name an object the
  // cache has nothing of, as the reply's generation is compared with the
  // handle's (fs/fuse/inode.c:fuse_get_dentry). Gives it a row.
  // Pinned: FuseHandlesTest.TheAnswersToLookupOfDotDecideTheErrorOfTheHandle
  absl::Status RecordObjectOfHandle(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Drop `nlookup` of the kernel's lookups of `id` (see lookups_). Inode
  // rows persist across restarts (that is what keeps NFS handles valid) and
  // are not touched; only a removed object's in-memory record (removed_)
  // goes with its last lookup.
  void Forget(Request &request, FuseRequest &req, InodeId id, uint64_t nlookup)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  void ForgetMulti(Request &request, FuseRequest &req,
                   std::span<const ForgetOne> forgets)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  absl::Status Readlink(Request &request, FuseRequest &req, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The target of symlink `id`, for Readlink, where the cache has none: read
  // from the backing filesystem and recorded.
  co::Co<absl::StatusOr<std::string>> ReadTarget(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The same of a symlink that has its row, whose access time it leaves.
  co::Co<absl::StatusOr<std::string>> ReadTargetByRow(Request &request,
                                                      InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Mknod(Request &request, FuseRequest &req, InodeId parent,
                     std::string_view name, mode_t mode, dev_t rdev)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Mkdir(Request &request, FuseRequest &req, InodeId parent,
                     std::string_view name, mode_t mode)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Unlink(Request &request, FuseRequest &req, InodeId parent,
                      std::string_view name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Rmdir(Request &request, FuseRequest &req, InodeId parent,
                     std::string_view name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Symlink(Request &request, FuseRequest &req,
                       std::string_view link, InodeId parent,
                       std::string_view name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Rename(Request &request, FuseRequest &req, InodeId parent,
                      std::string_view name, InodeId newparent,
                      std::string_view newname, unsigned int flags)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Link(Request &request, FuseRequest &req, InodeId src,
                    InodeId newparent, std::string_view newname)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  absl::Status Open(Request &state, FuseRequest &req, InodeId id,
                    const OpenRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Read(Request &state, FuseRequest &req, InodeId ino,
                    const ReadRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Write(Request &state, FuseRequest &req, InodeId ino,
                     const WriteRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Flush(Request &state, FuseRequest &req, InodeId ino,
                     const FlushRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Release(Request &state, FuseRequest &req, InodeId ino,
                       const ReleaseRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Fsync(Request &state, FuseRequest &req, InodeId ino,
                     const FsyncRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  absl::Status Opendir(Request &state, FuseRequest &req, InodeId id,
                       const OpendirRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // (`fh`: the open directory's, as Opendir gave it.)
  absl::Status Readdir(Request &request, FuseRequest &req, InodeId dir,
                       uint64_t fh, size_t size, off_t off)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Readdirplus(Request &request, FuseRequest &req, InodeId dir,
                           uint64_t fh, size_t size, off_t off)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Releasedir(FuseRequest &req, InodeId id,
                          const ReleasedirRequest &request);
  absl::Status Fsyncdir(Request &state, FuseRequest &req, InodeId id,
                        const FsyncdirRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  absl::Status Statfs(Request &request, FuseRequest &req, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  absl::Status Setxattr(Request &request, FuseRequest &req, InodeId id,
                        std::string_view name, std::string_view value,
                        int flags)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Getxattr(Request &request, FuseRequest &req, InodeId id,
                        std::string_view name, size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Listxattr(Request &request, FuseRequest &req, InodeId id,
                         size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status Removexattr(Request &request, FuseRequest &req, InodeId id,
                           std::string_view name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
  absl::Status Create(Request &state, FuseRequest &req, InodeId parent,
                      const CreateRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  absl::Status Fallocate(Request &state, FuseRequest &req, InodeId id,
                         const FallocateRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Step 23.4. copy_file_range(2) between two open files: the backing
  // filesystem's own copy on their shared backing fds (on btrfs and xfs, a
  // reflink where it can), with the destination's write-through
  // bookkeeping (as a declined Write: phase 1, the copy, refreshes).
  absl::Status CopyFileRange(Request &state, FuseRequest &req, InodeId ino_in,
                             const CopyFileRangeRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // lseek(2) of an open file with SEEK_DATA or SEEK_HOLE (the only whence the
  // kernel sends: it answers SEEK_SET, SEEK_CUR and SEEK_END itself, and every
  // directory's lseek, from the attributes it holds): the backing filesystem's
  // answer on the file's shared backing fd, so that a sparse file has the holes
  // it has there. Its error, ENXIO past the last data included, is the reply's.
  // Except for an inode that has no passthrough and is open for writing: a
  // store through a shared mapping may then sit in the kernel's page cache, not
  // yet in the backing's holes, so it is answered as the kernel does without
  // this operation, from the size alone (fs/fuse/file.c: fuse_lseek): all data,
  // ENXIO at the size. Pinned: FuseRequestFactsTest.LseekDataAndHoleOnly
  absl::Status Lseek(Request &state, FuseRequest &req, InodeId ino,
                     const LseekRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Step 23.4. The ioctls forwarded to the backing file, an allowlist (see
  // forwarded_ioctls.h's kForwardedIoctls, which says what each one is to dcfs:
  // the fileattr ones, FS_IOC_GETVERSION, FITRIM and the label's, and
  // FS_IOC_SHUTDOWN, whose flag is read at `arg` in the caller's memory).
  // Anything else: ENOTTY. (FICLONE, FICLONERANGE and FIDEDUPERANGE never
  // arrive: the VFS handles them itself, and FUSE has no remap_file_range.)
  absl::Status Ioctl(Request &request, FuseRequest &req, InodeId id,
                     unsigned int cmd, uint64_t arg, unsigned int flags,
                     std::string_view in, size_t out_size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Step 23.4. O_TMPFILE: an unnamed file in `parent`'s backing directory,
  // opened (like Create) and recorded as a row with no dentry
  // (RecordTmpfile). Not a mutation of `parent`: the backing
  // filesystem changes neither its entries nor its attributes. If it is
  // linked into a name (Link), it gets a dentry; if not, its last release
  // retires its row (nlink 0, the row-lifetime rule).
  // The umask: as Create's, applied by the backing layer from Caller's
  // credentials; TmpfileRequest::umask is not read here. In slice d
  // Caller() takes it from the decoded request: one source, never both.
  absl::Status Tmpfile(Request &state, FuseRequest &req, InodeId parent,
                       const TmpfileRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Whether `id` is an unnamed file Tmpfile made and nothing has linked
  // yet: a LINK of it is, to its new parent, a create (fuse_dispatch.cc reports
  // it as one to the protocol events: the model's "linkcreate").
  bool IsUnnamedTmpfile(InodeId id) const;

  // Whether a removed file has a hidden name, which goes with the kernel's
  // FORGET of the file: that moves the directory's change time, so no request
  // that began after the FORGET may be served before it (formal/
  // nfs_removal.tla, rule 6).
  bool AwaitsForgets() const {
    return ctx_.hidden_files.has_value() && ctx_.hidden_files->HasNames();
  }
  // The periodic sync point, its timer and DCFS_IOC_SYNC (PeriodicSync).
  bool RunDueSyncPoint(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  void UseSyncTimer(absl::AnyInvocable<void(absl::Duration after) const> set) {
    periodic_sync_.UseSyncTimer(std::move(set));
  }
  void OnSyncTimer() { periodic_sync_.OnSyncTimer(); }
  // What `dcfs stats` reports (dcfs/spinup_monitor.h): fuse_dispatch.cc tells
  // it of each request, RunDueSyncPoint of the work after one.
  SpinupMonitor &spinups() { return spinups_; }
  absl::Status SyncNow(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // At the end of every request (see fuse_dispatch.cc), and before an entry
  // reply hands a nodeid out: lets go the removed record of each nodeid
  // UpsertInode gave its row back to in this request (row F1632;
  // RemovedIdentities::NoteReinstated), now that the row's transaction has
  // committed or rolled back, read from the row: there, the record goes
  // (as a recorded LINK's would: LinkRemoved); not there, it stays and
  // answers for the nodeid. Nothing to do, and no query, if none was. False if
  // a row could not be read, of an inode that is then settled at the next call:
  // what is asked of it before that would go past its row.
  bool SettleReinstated(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Whether that has anything to do.
  bool HasReinstated();
  // ... of those that were: kept out of the call that each request makes twice.
  ABSL_ATTRIBUTE_NOINLINE bool SettleEachReinstated(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // At every request's end, after SettleReinstated: writes the held_inodes
  // rows that could not be written (FileHolds::WriteUnmarked); once none is
  // left, RemakeMark. Nothing to do, and no query, if none is.
  void ReconcileUnmarked();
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

  // Called by the request handler after a request that reached the backing
  // filesystem (fuse_dispatch.cc): logs at INFO if the one before it was more
  // than kIdleThreshold before `at`, when the request first reached the
  // backing (Request::first_backing_at; "idle": see docs/design.md,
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
  // Whether `request` is on a nodeid that the kernel has from an object that is
  // gone, while its row is another's, which has the inode number now
  // (Context::held_generations): only a LOOKUP of "." means that one, which the
  // kernel sends for a file handle that it knows no inode of.
  bool MeansAnotherObject(const ProtocolRequest &request) const;
  // The error to answer `req` with in place of serving it, if it is what the
  // thread of a failed make sends for that make again: a LOOKUP of the name, or
  // the same make (overlayfs repeats it with no LOOKUP before it). Taken once.
  // Whatever else that thread asks drops the failed make, but for what the
  // repeated call's walk to the name sends, and what the kernel sends late for
  // the thread's calls before (formal/failed_make.tla).
  // Pinned: FuseUnderOverlayFactsTest.AFailedCreateIsMadeAgainWithNoLookup
  std::optional<absl::Status> TakeFailedMake(const FuseRequest &req,
                                             const ProtocolRequest &request);
  // What a request that failed for `failed` is answered: ESTALE where an object
  // could not be opened by its handle and the source's own answer would be that
  // (BackingFilesystem::passes_on_a_stale_handle), so that the kernel makes a
  // call by path again. That repeats no change: what fails after one was made
  // is logged, or is EEXIST (CreatedButNotCompleted).
  absl::Status AsTheSourceAnswers(absl::Status failed) const;
  // LookAtSide of the directories of `request`, before it is served; only
  // where MountpointNames::MarksFirstRecords.
  void LookAtSides(Request &state, const ProtocolRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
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
  absl::Status ServeMountpoint(Request &state, FuseRequest &req,
                               const ProtocolRequest &request,
                               std::string_view name,
                               DiskRef<absl::Status()> handler)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

 private:
  // Ioctl's FS_IOC_SHUTDOWN (F1442) on `fd`, the object's descriptor, with
  // the flag at `arg` in the caller's memory.
  absl::Status StopBacking(Request &request, FuseRequest &req,
                           const FileDescriptor &fd, uint64_t arg)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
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
  bool IsOpenForWrite(Ino id) const override { return holds_.IsWriting(id); }
  size_t OpenForWriteEntries() const override {
    return holds_.Writing().size();
  }
  void ForEachOpenForWrite(absl::FunctionRef<void(Ino)> each) const override;
  const void *absl_nonnull OpenForWriteSet() const override {
    return &holds_.Writing();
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
  void BackingCall(Request &request, std::string_view what,
                   absl::SourceLocation site = absl::SourceLocation::current())
      const ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    ctx_.NoteBackingCall(request, what);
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
  absl::StatusOr<ReplyAttr> RequireAttrOrRemoved(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The same of `removed`, the record of `id` in removed_, which stays there
  // meanwhile.
  co::Co<absl::StatusOr<ReplyAttr>> ReadRemovedAttr(Request &request,
                                                    InodeId id,
                                                    const RemovedFile &removed)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
  absl::StatusOr<EntryReply> StubEntry(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The attributes of `stub`, a snapshot's placeholder, as btrfs makes one
  // at each lookup that finds no dentry of it (fs/btrfs/inode.c:
  // new_simple_dir, Linux v6.18): mode 040755,
  // nlink 1, no size, blocks or birth time, owner and atime its parent's as
  // dcfs serves them, ctime and mtime now (russ, 2026-12-16). No disk. The
  // instance is kept in placeholders_ while the kernel holds the nodeid, and
  // is the answer to a LOOKUP too when the parent's attributes cannot be read.
  // Pinned: SubvolFactsTest.APlaceholderIsMadeAnewAtEachInstantiation
  absl::StatusOr<ReplyAttr> PlaceholderAttr(Request &request,
                                            const SubvolumeRow &stub)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Whether stub `id` is such a placeholder, and not an automount point, whose
  // attributes are its row's: which of the two a filesystem has is its type's.
  bool IsMadePlaceholder(InodeId id) const;

  // The entry for subvolume stub `id` (IsSubvolumeStub) as its
  // subvolume is now, row or none: the answer to LOOKUP(id, "."), the decode
  // of an NFS handle (FindSubvolume; formal/ident.tla, DotAnswer).
  // ESTALE if no subvolume of its tree id lies below SOURCE.
  absl::StatusOr<EntryReply> SubvolumeEntry(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // A statx of `stub`'s root through its pin (pins_), pinning it first if
  // it has none (PinBoundary). A pin is first checked live
  // (CheckPinLive; russ, 2026-12-15: "Check on each stat, accept
  // residue"), and dropped if its subvolume is gone (ESTALE). Neither the
  // check nor the pin's statx reads the disk, and the pin outlives the
  // kernel's nodeid (russ, 2026-12-16: "Pin for dcfs's lifetime"): a LOOKUP
  // after the last FORGET reuses it, so that a stat after the host evicted
  // the root's inode reads nothing.
  absl::StatusOr<struct statx> PinnedRootStat(Request &request,
                                              const SubvolumeRow &stub)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Lets go of the pin of each stub that has no row (a relisting, or the
  // cascade of its parent's inode row, dropped it after the kernel forgot the
  // nodeid, so that no request names it) whose subvolume is deleted: its space
  // is freed then (fs/btrfs/inode.c:btrfs_del_inode_from_root, Linux v6.18),
  // and the descriptors do not grow. A live subvolume's pin stays, as a row
  // made again derives the same nodeid. Reads no disk (a pinned root's handle
  // reopens from memory), and makes one point read, and no lookup of a pin,
  // unless a row was dropped since the last sweep. Read, not pinned: nothing
  // rests on it: the sweep lets go of the pins whether or not the space waits
  // for them.
  void SweepPins(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
  absl::StatusOr<bool> TakesDirectoryAcross(Request &request, InodeId parent,
                                            InodeId newparent, InodeId src,
                                            const RenamePlan &plan)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
  void RecordRename(Request &request, const RenameCall &rename,
                    const RenamePlan &plan,
                    std::optional<FileDescriptor> held_dst, Mutation &mutation)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The files that a rename (TakesDirectoryAcross has let it go on) takes
  // below a mountpoint name, or out, or may: not known to be outside from its
  // phase 1 on. None if both directories are outside.
  std::vector<InodeId> MovedAcross(InodeId parent, InodeId newparent,
                                   InodeId src, const RenamePlan &plan) const;
  // RecordRename of one that moved some across. It records nothing of what the
  // call was meant to do: native programs may have changed it already.
  void RecordCrossing(Request &request, const RenameCall &rename,
                      const RenamePlan &plan,
                      std::optional<FileDescriptor> held_dst,
                      Mutation &mutation)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Its record of `id`, which it replaced in `parent`, after `ended`, its
  // mutation. `held` is its descriptor (HoldForRemoval).
  void RecordReplaced(Request &request, InodeId id, InodeId parent,
                      std::optional<FileDescriptor> held, std::string_view op,
                      const Mutation &ended)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Replies the positive entry `entry` and, once the kernel has accepted
  // it, counts the lookup it now holds (lookups_). Every reply that hands
  // the kernel a nodeid goes through this (or counts readdirplus entries
  // itself), or lookups_ undercounts.
  absl::Status ReplyEntry(Request &request, FuseRequest &req, EntryReply entry)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // As ReplyEntry, for a READDIRPLUS's `entries`.
  absl::Status ReplyListed(Request &request, FuseRequest &req,
                           std::vector<FuseDirEntryPlus> &entries, size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // ReadDirectoryFrom, but for dcfs's own names of removed files: as many as
  // one getdents64 gives, and none at the end alone.
  absl::StatusOr<std::vector<BackingDirent>> NamesBelow(Request &request,
                                                        InodeId dir, off_t off,
                                                        size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The same of a directory that a killed run's request may still change, but
  // with the offsets of any other listing: an NFS client's reader goes on from
  // its own when that begins and when it ends (HiddenFiles::IsLate). The names
  // are read once for each open directory `fh`, and again from the start.
  absl::StatusOr<std::vector<BackingDirent>> NamesOfLate(Request &request,
                                                         InodeId dir,
                                                         uint64_t fh, off_t off,
                                                         size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The one or the other, for a directory that IsNeverRecorded.
  absl::StatusOr<std::vector<BackingDirent>> NamesUnrecorded(
      Request &request, InodeId dir, uint64_t fh, off_t off, size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // READDIR and READDIRPLUS of such a directory.
  absl::Status ReaddirBelow(Request &request, FuseRequest &req, InodeId dir,
                            uint64_t fh, size_t size, off_t off)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The entry of `name` in such a directory; without a nodeid if it is gone.
  absl::StatusOr<EntryReply> EntryBelow(Request &request, InodeId dir,
                                        std::string_view name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The listing of a mountpoint for the kernel's own walk to a child it holds
  // (HandleWalks): "." and "..", and of the names those of such children, each
  // with the inode number that its attributes show, by which the kernel finds
  // it. The child's name can then be looked up.
  absl::Status ReaddirOfWalk(Request &request, FuseRequest &req,
                             InodeId mountpoint, size_t size, off_t off,
                             bool plus)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // What a listing of `dir`, which IsNeverRecorded, has of `dirent`: with
  // what it leads to, or the name alone.
  EntryReply ListedBelow(Request &request, InodeId dir,
                         const BackingDirent &dirent)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // `dirent` as ReaddirOfWalk lists it, if it does.
  std::optional<FuseDirEntryPlus> EntryOfWalk(Request &request,
                                              InodeId mountpoint,
                                              const BackingDirent &dirent)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The nodeid and inode number shown of the child `dirent` of `mountpoint`, if
  // the kernel holds it. Asks the backing of such a one only.
  absl::StatusOr<std::optional<std::pair<InodeId, ino_t>>> HeldChild(
      Request &request, InodeId mountpoint, const BackingDirent &dirent)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status ReaddirplusBelow(Request &request, FuseRequest &req, InodeId dir,
                                uint64_t fh, size_t size, off_t off)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The row-lifetime rule's last step, for an object known to be gone from
  // the backing filesystem (nlink 0, or its directory removed) with no dcfs
  // open on it: deletes its row (DeleteRemovedRow). If the kernel still
  // holds its nodeid and `held` is a descriptor on it, the object becomes a
  // removed_ record, kept until the kernel's last FORGET (RetiredInMemory).
  // `held` is moved from only if the row is gone: a refused delete is tried
  // again with it (deletes_).
  absl::Status RetireRemoved(Request &request, InodeId id, HeldFd &held)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // An O_PATH descriptor on `id` to hold across its removal, if the kernel
  // holds its nodeid (otherwise nothing will ask about it afterwards);
  // nullopt if not, or if it cannot be opened (logged; the removal goes
  // ahead without it, and the object is then gone at once). None where the
  // removal of a held file only renames it
  // (BackingFilesystem::removal_renames_held_files): there written_ lets go of
  // its one until the last FORGET, whatever the removal then answers.
  std::optional<FileDescriptor> HoldForRemoval(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The unlinkat of `name`, `child`'s; or where the server forgets a file with
  // its last name, the rename to a hidden name that keeps it, with a descriptor
  // on that in `held` (`before`: its row from before phase 1).
  absl::Status RemoveName(Request &request, const Mutation &mutation,
                          const Credentials &caller, InodeId parent,
                          std::string_view name, InodeId child, bool is_dir,
                          absl::optional_ref<const FileLosingName> file,
                          std::optional<FileDescriptor> &held)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // `remove`, a call that removes `directory`, which `parent` holds. If the
  // server says that it is not empty, over the hidden names of removed files
  // alone, those go or move to `parent`, and it is called again
  // (formal/nfs_removal.tla, rule 14). Meanwhile no fill records a directory
  // that it read before by the number of `directory`, or by any if that is not
  // known: the server may give it to another (UpsertInode).
  absl::Status RemoveDirectory(
      Request &request, InodeId parent,
      absl::optional_ref<const FileLosingName> directory,
      DiskRef<absl::Status()> remove)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Whether nothing is left in it: false if it has another name.
  absl::StatusOr<bool> EmptyOfHiddenNames(Request &request,
                                          HiddenFiles &hidden_files,
                                          InodeId parent,
                                          const FileLosingName &directory)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The renameat2 of a rename as `plan` says, whose new name is `dst`'s; the
  // same for a file that it replaces.
  absl::Status RenameName(Request &request, const Mutation &mutation,
                          const Credentials &caller, const RenamedNames &names,
                          unsigned int flags, const RenamePlan &plan,
                          absl::optional_ref<const FileLosingName> dst,
                          std::optional<FileDescriptor> &held_dst)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // `id`, which has a name in `directory`, for RemoveName and RenameName,
  // before phase 1: nullopt if it has no row, or no removed file is hidden
  // here.
  std::optional<FileLosingName> BeforeRemoval(InodeId directory, InodeId id);
  // A descriptor on a hidden name of `file`, in `held`, if it has one and the
  // kernel has the nodeid.
  void HoldByHiddenName(Request &request, const HiddenFiles &hidden_files,
                        const FileLosingName &file,
                        std::optional<FileDescriptor> &held)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Before phase 1 of a change that a program makes to `names`: an error if a
  // directory of them has no row (RequireAttr) or if dcfs could not give back a
  // name that it took in it. The hidden names that wait for such a change go,
  // and one that a program names itself gives way: the program is to find
  // nothing by it, and must not replace the file.
  struct NameToChange {
    InodeId directory = 0;
    std::string_view name;
  };
  absl::Status PrepareNames(Request &request,
                            std::initializer_list<NameToChange> names)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status GiveWay(Request &request, HiddenFiles &hidden_files,
                       const NameToChange &name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // After it, or a set of a modification time: the directories' times are of
  // that change.
  void NamesChanged(std::initializer_list<InodeId> directories);
  // The hidden names of the file `ino`, which no program has any more, go. No
  // program changed their directories, whose times move (formal/nfs_removal.
  // tla, rules 5 and 7).
  void RemoveHiddenNames(Request &request, uint64_t ino)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // After a call that removes a name in `directory`, of one of `files`, or
  // that failed: whether the NFS client has kept the file by a name of its own
  // (HiddenFiles::Suspect). They are suspect too if a name that dcfs took in
  // the directory is still to be given back.
  void AskForNameOfClient(InodeId directory, std::span<const InodeId> files);
  // Those that runs before this one left on this boot, once none of their
  // connections lives.
  bool HasPriorHiddenNames() const;
  void EndPriorHiddenNames(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // DESTROY's: with the mount gone, no program has any file, and the hidden
  // names go. Else they stay for the next start. The directories get their
  // times back.
  void LeaveHiddenNames(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // One of them. If it cannot be removed, it waits.
  void RemoveHiddenName(Request &request, HiddenFiles &hidden_files,
                        const HiddenFiles::HiddenName &hidden)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // `change`, a rename or a removal of `hidden` in its directory that no
  // program asked for: the directory gets its modification time back.
  absl::Status ChangeHiddenName(Request &request, HiddenFiles &hidden_files,
                                const HiddenFiles::HiddenName &hidden,
                                DiskRef<absl::Status(const Mutation &)> change)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status TryRemoveHiddenName(Request &request, HiddenFiles &hidden_files,
                                   const HiddenFiles::HiddenName &hidden)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The EntryReply for `id`: current cached attributes (refreshed
  // first if not valid), nodeid = id, generation = the row's fuse_gen, and
  // timeouts from opts_. See RequireAttr() for the NotFound -> ESTALE
  // conversion. `interruption_point`: as for FreshAttr.
  // A mountpoint's entry (Context::mountpoints): an empty directory with the
  // owner, group and mode that its directory has now. They are read from the
  // backing each time, and the kernel asks each time: the mount over the name
  // changes them with no request. (A LOOKUP of a subvolume's name:
  // EntryAtName.)
  absl::StatusOr<EntryReply> MountpointEntry(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The inode number that a mountpoint shows. Reads no backing.
  absl::StatusOr<ino_t> MountpointIno(InodeId id);

  absl::StatusOr<EntryReply> EntryFor(
      Request &request, InodeId id,
      std::optional<InterruptionPoint> interruption_point = std::nullopt)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // A READDIRPLUS's entry for `id`: EntryFor's or, if the attributes cannot be
  // read, the row's inode number and type, as READDIR gives them, with nodeid
  // 0, for which the kernel links nothing (fs/fuse/readdir.c:
  // fuse_direntplus_link, Linux v7.3). The backing's getdents64 reads no inode
  // of what it names, so no error of reading one is a listing's, ENOMEM
  // included: it lists such a name too. An interrupt (EINTR) is not about the
  // name, and still the caller's to answer. After the first such failure `open`
  // reads no inode.
  // Pinned: KernelFactsFuseRequestsTest.AnEntryWithNoNodeIdIsAskedForWhenUsed
  // Pinned: BlockedCallFilesystemTest.AListingWaitsForNoInode
  absl::StatusOr<EntryReply> EntryToList(
      Request &request, InodeId id, OpenDirectory &open,
      std::optional<InterruptionPoint> interruption_point)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The ACL that the server decides by about `id` (ReadAclFd), from the cache,
  // or read and recorded.
  absl::StatusOr<std::string> AclOf(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Who asks for a call that the mode of a directory or of an object allows.
  // One whose groups dcfs does not know (nfsd's client, a program outside
  // dcfs's pid namespace) has CAP_DAC_OVERRIDE: the kernel has judged it by
  // them (default_permissions), and the backing filesystem could not. Not where
  // that judges by itself.
  absl::StatusOr<Credentials> CallerTheKernelJudged(
      const FuseRequest &req) const;
  // OK if the server lets `req`'s caller do `mode` (R_OK, W_OK, X_OK) with
  // `id`, asked as the caller, or if the source has no server that decides
  // (BackingFilesystem::checks_the_requester).
  absl::Status AskAsCaller(Request &request, FuseRequest &req, InodeId id,
                           int mode)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The same for reading what the cache has of `id`, where a question could
  // wake the server's disk: not asked if its yes is sure
  // (ServerSurelyLetsRead).
  absl::Status AskToRead(Request &request, FuseRequest &req, InodeId id,
                         const CachedAttr &attr)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Whether the kernel, by the mode and the ACL that dcfs gives it of `dir`,
  // lets nobody walk through it whom the server refuses
  // (KernelSearchesAsServer): false too where the cache cannot say.
  bool KernelSearchesRightly(Request &request, InodeId dir)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // ServeMountpoint's LOOKUP of `name` in the mountpoint `id`.
  absl::Status LookupInMountpoint(Request &state, FuseRequest &req, InodeId id,
                                  std::string_view name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Whether the server refuses `req`'s caller, a LOOKUP's, the walk to `name`
  // in `dir`, where the kernel may not know it: then `req` is replied.
  absl::StatusOr<bool> RefusesTheWalk(Request &request, FuseRequest &req,
                                      InodeId dir, std::string_view name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Getxattr of the ACL that the kernel checks by, of an object whose mode the
  // kernel was told as `mode`: ENODATA if that says as much (ModeSaysAll).
  absl::Status ReplyAcl(Request &request, FuseRequest &req, InodeId id,
                        size_t size, mode_t mode)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // What a getxattr(2) of `name` says of `id`, removed or with no such xattr in
  // the cache, whose object is read.
  co::Co<absl::StatusOr<std::optional<XattrBytes>>> ReadSourceXattr(
      Request &request, InodeId id, std::string_view name, size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // `id`'s xattr `name` for a getxattr(2) of `size` bytes, from the cache or
  // resolved: nullopt if there is none.
  absl::StatusOr<std::optional<XattrBytes>> ReadKnownXattr(
      Request &request, InodeId id, std::string_view name, size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Getxattr of one that is the backing's own (IsDerivedXattr), as the caller:
  // the cache has none of them (XattrsOf in backing.cc).
  absl::Status ReplyDerivedXattr(Request &request, FuseRequest &req, InodeId id,
                                 std::string_view name, size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // EntryFor with `id`'s row already read (`attr`): the same reply, the
  // same getattr events, without the second read.
  absl::StatusOr<EntryReply> EntryForAttr(
      Request &request, InodeId id, CachedAttr attr,
      std::optional<InterruptionPoint> interruption_point = std::nullopt)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Refreshes `id`'s cached attributes when they are not valid: from the
  // shared backing fd if `id` is open (a statx on an fd already open -- no
  // reopen by handle, no disk access), else via RefreshAttrs. An
  // inode with a writable open outstanding always takes the first path,
  // since its attributes stay unknown for as long as that open lasts.
  absl::Status RefreshAttrsOf(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
      Request &request, InodeId id, const struct statx &fetched = {},
      absl::optional_ref<const struct statx> probed = std::nullopt)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
  absl::StatusOr<EntryReply> EntryAtName(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The entry of `id`, a directory, by its `row`, for this reply alone.
  absl::StatusOr<EntryReply> LastKnownEntry(InodeId id, CachedAttr row) const;

  // Whether the kernel may write to `id` with no request: a writable open
  // of it is outstanding (holds_), or one was during this run and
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
  void RecordReleasedXattrs(Request &request, InodeId id,
                            const FileDescriptor &fd)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // What a last writer's release that is the last of all reads of `id` through
  // `fd`, still open. stx_mask 0: a removed file's, which has no row to tell of
  // it, or one that could not be read.
  struct statx AttrsAtLastWriterEnd(Request &request, InodeId id,
                                    const FileDescriptor &fd)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The end of `id`'s last open, whose shared descriptor is `fd`: ends the
  // hold, and unless it was a writer's (`writes`) records what is read
  // through `fd` (FillReleasedAttrs; design.md, "Access times"), its xattrs
  // too if `xattrs`. `released` is what a writer's release read of the file,
  // and gets what is read here. What fails is logged, and leaves `id` in
  // holds_. So does another open that came meanwhile: `still_last`, asked after
  // the last wait, says whether none did. `mark` names `id` (as
  // HoldUntilForget's).
  void EndLastOpen(Request &request, const AnswerMark &mark, InodeId id,
                   const FileDescriptor &fd, bool writes, bool xattrs,
                   absl::FunctionRef<bool()> still_last, struct statx &released)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Ends `file`, `id`'s, whose last open has just ended: its hold (EndLastOpen,
  // whose `writes` and `released` these are), its row if its last name is gone,
  // and its place in open_files_. An open that comes during a wait of this
  // keeps the file, for its own end. `attr` is the row, if it was read already.
  // Returns the descriptor that the removed object's record is to have
  // (RetireClosed), or none.
  HeldFd EndFile(Request &request, const AnswerMark &mark, InodeId id,
                 Held<BackingFile> file, bool writes, struct statx released,
                 std::optional<absl::StatusOr<CachedAttr>> attr)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Whether an open of `id` may write.
  bool HasWriter(InodeId id) const;
  // Retires `id`, of which EndFile gave `held`; nothing if it gave none.
  void RetireClosed(Request &request, InodeId id, HeldFd held)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Gives written file `id`, whose shared descriptor `fd` is about to be
  // closed, the O_PATH one that written_ holds until its last FORGET.
  void HoldUntilForget(Request &request, const AnswerMark &mark, InodeId id,
                       const FileDescriptor &fd)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The descriptor to read `id`'s attributes from while the cache's
  // MayStoreUnseen holds: the shared one while it is open (`open`, its
  // OpenFdOf), else the O_PATH one written_ holds from its last close. None
  // otherwise, or past the cap (FreshAttr then stats it by handle, recording
  // nothing).
  absl::optional_ref<const FileDescriptor> UnseenFdOf(InodeId id,
                                                      const HeldFd &open) const;

  // The attribute timeout to reply for `id`, of `mode`: 0 while KernelMayWrite
  // holds, it is a removed object (removed_), or a dead mount may read it
  // unknown to dcfs (Context::files_unseen), else kKernelCacheTimeout.
  absl::Duration AttrTimeoutFor(InodeId id, mode_t mode) const;
  // Whether `id` is known to be outside every mountpoint name (KnownOutside),
  // or there is none. False if the cache cannot say.
  bool IsKnownOutside(InodeId id) const;
  // How long the kernel may keep the name of `entry` in directory `dir`: its
  // own timeout, but 0 for one that may be below a mountpoint name, or go
  // there, and for each in a directory where the kernel may let in one whom
  // the server refuses (KernelSearchesRightly).
  absl::Duration NameTimeoutIn(Request &request, InodeId dir,
                               const EntryReply &entry)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The same, of a `dir` of which KernelSearchesRightly is known.
  absl::Duration NameTimeoutIn(InodeId dir, const EntryReply &entry,
                               bool searched_rightly) const;
  // The same for "there is no such name".
  absl::Duration NegativeTimeoutIn(Request &request, InodeId dir)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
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
  absl::Duration ReplyTimeoutFor(Request &request, InodeId id,
                                 const ReplyAttr &reply) const;

  // Whether a stat may show `attr`'s owner otherwise at any time, with no
  // change of the object: on an idmapped source, if it may have no mapping.
  bool OwnerMayShowOtherwise(Request &request, const CachedAttr &attr) const;

  // One reply's worth of `dir`'s entries after `cursor` (a ListDir cursor), as
  // many as fit in `budget` bytes by `entry_size`, populating `dir` first if
  // its listing is not complete (once, then EAGAIN) and resolving the unknown
  // names among them. Fewer if one could not be recorded or the request is
  // interrupted, but none only at the end of the listing. An error that
  // IsReadFailure if the backing could not read what it needs. Taken from the
  // cache
  // with no backing syscall after the last look for unknown names (see the
  // definition): callers do everything that needs a syscall ("." and "..",
  // EntryFor) afterwards.
  struct Listed {
    std::string name;
    InodeId child = 0;  // 0: `alone`
    int64_t next_cursor = 0;
    // The child's attributes if the cache had them valid (read with the
    // dentry), else nullopt: the caller reads them its own way.
    std::optional<CachedAttr> attr = std::nullopt;
    // What the backing's listing says of a name whose object the cache does not
    // know.
    std::optional<BackingDirent> alone = std::nullopt;
  };
  absl::StatusOr<std::vector<Listed>> ListCached(
      Request &request, InodeId dir, int64_t cursor, ListingOf of,
      size_t budget, absl::FunctionRef<size_t(std::string_view)> entry_size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // ListCached's walk: the known entries after `cursor` and before the row
  // `end`, until one does not fit in `room` bytes (`full`); what is left of it.
  // With `reading`, those that it has.
  // The listed names (schema.sql) are among them for a listing of kNames.
  struct KnownRows {
    std::vector<Listed> listed;
    size_t room = 0;
    bool full = false;
  };
  absl::StatusOr<KnownRows> ListKnown(
      InodeId dir, int64_t cursor, int64_t end, ListingOf of, size_t room,
      absl::FunctionRef<size_t(std::string_view)> entry_size,
      absl::optional_ref<const DirectoryReading> reading);
  // ListCached for a listing whose reads failed (formal/listing.tla,
  // ReadAlone): the names of `reading` after `cursor`, known or not, but for
  // the unknown ones that `leave_out` says.
  absl::StatusOr<std::vector<Listed>> ListAlone(
      InodeId dir, int64_t cursor, size_t budget,
      absl::FunctionRef<size_t(std::string_view)> entry_size,
      const DirectoryReading &reading,
      absl::FunctionRef<bool(std::string_view)> leave_out);
  // The names of `open`'s listing of `dir` from offset `off` on, the one way or
  // the other.
  absl::StatusOr<std::vector<Listed>> ListFrom(
      Request &request, InodeId dir, off_t off, ListingOf of, size_t budget,
      absl::FunctionRef<size_t(std::string_view)> entry_size,
      OpenDirectory &open) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The parent of `dir` for the ".." of a listing; none if it is not known and
  // `open`'s listing may read no inode.
  absl::StatusOr<std::optional<InodeId>> ParentToList(
      Request &request, InodeId dir, const OpenDirectory &open,
      std::optional<InterruptionPoint> interruption_point)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // How far a request has come with the unknown names of its listing.
  struct Resolved {
    ListingOf of = ListingOf::kObjects;
    // Those that it found gone, sorted. The listing goes past them, though the
    // row of one that could not be recorded still says that it is unknown. (Not
    // past every one that it probed: another request may have made the row of
    // one that is there unknown again.)
    std::vector<std::string> gone = {};
    // Why it resolves no more.
    absl::Status stopped = absl::OkStatus();
    // The directory's epoch, if the reading of its names waits: while it
    // stands, each name that was read has its row.
    std::optional<int64_t> waiting_since = std::nullopt;
    // How many names it has probed.
    size_t probed = 0;
    // Whether it has read a part of the names.
    bool has_read = false;
  };
  // The first unknown names of `dir` from `cursor` on, `limit` or more, but
  // those that `resolved` has as gone.
  absl::StatusOr<std::vector<UnknownRow>> UnknownFrom(InodeId dir,
                                                      int64_t cursor,
                                                      int64_t limit,
                                                      const Resolved &resolved);
  // The state of the listing of `dir` from `cursor` on, with the same left out.
  absl::StatusOr<ListingState> StateFrom(InodeId dir, int64_t cursor,
                                         const Resolved &resolved);
  // ListUntilComplete, for the listing that has `resolved`.
  absl::Status ReadOn(Request &request, InodeId dir, Resolved &resolved)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The state of the listing from `cursor` on once it has read on.
  absl::StatusOr<ListingState> StateAfterReading(Request &request, InodeId dir,
                                                 int64_t cursor,
                                                 Resolved &resolved)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The state of the listing of `dir` as a request from `cursor` finds it, or
  // after the first part, which it reads if nobody has.
  absl::StatusOr<ListingState> FirstListingState(Request &request, InodeId dir,
                                                 int64_t cursor,
                                                 Resolved &resolved)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The unknown names that the listing has room to resolve next, after `known`.
  absl::StatusOr<std::vector<UnknownRow>> UnknownToList(
      InodeId dir, const ListingState &state, const KnownRows &known,
      const Resolved &resolved,
      absl::FunctionRef<size_t(std::string_view)> entry_size);
  // Resolves `unknown`, the next unknown names of a listing of `dir`, in
  // order, until those that are there fill `room` bytes. Stops at one that
  // could not be read, or is there and could not be recorded, and, once the
  // listing has an entry (`has_entry`, or one resolved here), at an interrupt,
  // with EINTR. An error if the directory cannot be opened.
  absl::Status ResolveForListing(
      Request &request, InodeId dir, const std::vector<UnknownRow> &unknown,
      size_t room, absl::FunctionRef<size_t(std::string_view)> entry_size,
      bool has_entry, Resolved &resolved)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The listing's state after that. If the names resolved showed that `dir` has
  // changed, it is read again first, which is then why the listing has stopped,
  // if it has, and what was `asked` goes back to `cursor`. The error if that
  // reading fails.
  absl::StatusOr<ListingState> StateAfterResolving(Request &request,
                                                   InodeId dir, int64_t cursor,
                                                   Resolved &resolved)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // A READDIR's (READDIRPLUS's) entries from offset `off`: "." and ".." if
  // due, then `listed`, appended to `entries` one by one. An interruption
  // point, which the first entry never passes, stops it with EINTR, the
  // entries built so far kept (docs/design.md, "Cancellation").
  absl::Status AppendDirEntries(Request &request, InodeId dir, off_t off,
                                const std::vector<Listed> &listed,
                                const OpenDirectory &open,
                                std::vector<FuseDirEntry> &entries)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The first two of them, for a READDIRPLUS.
  absl::Status AppendDotsPlus(Request &request, InodeId dir, off_t off,
                              OpenDirectory &open,
                              std::vector<FuseDirEntryPlus> &entries)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // READDIRPLUS's end early, OK, before a name whose object it finds gone: the
  // name is unknown then, and the next listing from there resolves it.
  absl::Status AppendDirEntriesPlus(Request &request, InodeId dir, off_t off,
                                    const std::vector<Listed> &listed,
                                    OpenDirectory &open,
                                    std::vector<FuseDirEntryPlus> &entries)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // A READDIR's (READDIRPLUS's) entries from offset `off`, `size` bytes at
  // most, into the empty `entries`: none only at the end of the listing.
  absl::Status ListNames(Request &request, InodeId dir, size_t size, off_t off,
                         OpenDirectory &open,
                         std::vector<FuseDirEntry> &entries)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status ListPlus(Request &request, InodeId dir, size_t size, off_t off,
                        OpenDirectory &open,
                        std::vector<FuseDirEntryPlus> &entries)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Runs `list`, a READDIR's or READDIRPLUS's, for the open `fh`; once more,
  // with no inode read, if the backing fails a read that it needs.
  absl::Status ListForOpen(InodeId dir, uint64_t fh,
                           DiskRef<absl::Status(OpenDirectory &)> list)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // `current` (id's row, or a removed object's statx) if valid, else
  // refreshed (RefreshAttrsOf) and answered from the fresh statx itself,
  // whether or not the cache recorded it (see CanFill). While dcfs holds
  // `id` open (its row is unknown then: unknown on read, HeldUnknown), or
  // the kernel may store to it unseen (MayStoreUnseen), the attributes are
  // read through a descriptor dcfs holds (UnseenFdOf) and not recorded
  // (ReadAttrsFromFd; formal/dcfs_atime.tla, HeldRead).
  // `interruption_point`, if any, is the interruption point
  // (CheckInterrupted, dcfs/interruption_point.h) before either's backing
  // reads, for a READDIRPLUS's entries after the first; none for all others: no
  // request replies EINTR (docs/design.md, "Cancellation").
  absl::StatusOr<ReplyAttr> FreshAttr(
      Request &request, InodeId id, ReplyAttr current,
      std::optional<InterruptionPoint> interruption_point = std::nullopt)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The same of an unknown `current`, by reads that may be waited for.
  co::Co<absl::StatusOr<ReplyAttr>> ReadAttr(Request &request, InodeId id,
                                             ReplyAttr current)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  co::Co<absl::StatusOr<ReplyAttr>> ReadAttrOfSource(Request &request,
                                                     InodeId id,
                                                     ReplyAttr current)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The attributes of `id`, whose row is `row`, as they are, for whether a
  // caller holds a capability over its owner and group: where the row's are
  // unknown they may be those from before a chown that it has no record of.
  absl::StatusOr<StatFields> OwnerNow(Request &request, InodeId id,
                                      const CachedAttr &row)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Sets whether `caller`, who sets the access ACL of `id`, has CAP_FSETID over
  // its owner (OwnerNow). An error if that cannot be said.
  absl::Status SetCapFsetidForAcl(Request &request, const FuseRequest &req,
                                  InodeId id, const CachedAttr &row,
                                  Credentials &caller)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // What StampAtime may read of the source. A disk that fails may take seconds
  // each time.
  enum class SourceReads { kNone, kUntilOneFails, kAll };
  // Directory or symlink `id` was read by a program (READDIR, READDIRPLUS,
  // READLINK), from the cache or not: the access time that read natively gives
  // it, recorded in the cache only (TouchAtime). dcfs's own reads of the
  // backing move none. If the cache cannot record it, which is logged, the
  // object is read once more so that the source takes it (StampOnSource).
  // With kNone, a time whose rule needs the source is not recorded. False if
  // the source failed to read the attributes that it was asked for.
  bool StampAtime(Request &request, InodeId id,
                  SourceReads reads = SourceReads::kAll)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // StampAtime for a listing of `dir` through `fh`, which asks no more once a
  // read for that open directory has failed.
  void StampListing(Request &request, InodeId dir, uint64_t fh)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Registers a writable open of `id` (phase 1 of the write-through rule
  // for writes the kernel makes through the passthrough fd, which dcfs
  // never sees): adds it to holds_ and marks its cached attributes
  // and the xattrs a write removes as a side effect (kXattrsRemovedByWrite)
  // unknown, before the open is replied to. Phase 3 is Release() of the
  // last writable open.
  absl::Status BeginWriting(const AnswerMark &mark, InodeId id);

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
  bool MadeAllTheSame(Request &request, InodeId parent, std::string_view name,
                      const absl::Status &failed)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // A link of `src` as `newname` in `newparent` that happened but whose
  // entry cannot be replied, for `why`: EEXIST, after a drop of src's
  // attributes.
  absl::Status LinkNotCompleted(InodeId src, InodeId newparent,
                                std::string_view newname,
                                const absl::Status &why) const;

  // Setattr's reply after its backing call and phase 3 (`stx`, what phase 3
  // read), or the error that keeps it from being made (DropAfterChange).
  absl::Status ReplyAfterSet(Request &request, FuseRequest &req, InodeId id,
                             const struct statx &stx)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Ioctl's end after its backing call failed with `status`, which it returns.
  // `mutation`, of a removed object, has the guards alone.
  absl::Status AfterFailedIoctl(Request &request, InodeId id,
                                const FileDescriptor &fd, Mutation &mutation,
                                absl::Status status)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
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
  void RestoreStampUnlessTaken(Request &request, InodeId id,
                               const AttrUpdate &update,
                               const CachedAttr &before)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Setattr's end after its backing call failed with `set_status`, which it
  // returns.
  absl::Status AfterFailedSet(Request &request, InodeId id,
                              absl::Status set_status)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
  void ReconcileWritten(Request &request, std::span<const InodeId> ids)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The other end: the last writable open of `id` is going away (Release,
  // or an open or create that fails after BeginWriting). Tells the fill
  // guards the writes are over (EndWrites) and removes `id` from
  // holds_, with nothing in between, before anything about `id`
  // is recorded: a fill or sync point snapshot taken while the open was
  // outstanding then cannot record or clear anything about it.
  void EndWriting(const AnswerMark &mark, InodeId id, bool stored);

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
  // Pinned: FusectlFactsTest.TheProbeWaitsForAPlainUnmountsTeardown
  // Pinned: FusectlFactsTest.OpenFileAfterUmountLAfterAKill
  void EndOpensNoProgramHas(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // DESTROY's, after any stop (row F3038; formal/dcfs_steps.tla,
  // StopEndsHold): ends the written hold of each file that no program can
  // store to any more, as its last FORGET would, so that the next start has
  // nothing to distrust: each once the mount is gone, else those with no open
  // file left in the kernel (NoOpenFileLeft; the connection is dead, so none
  // can come). Its statx after that is final. Reads memory only (design.md,
  // "The stop's proof"). A file with no descriptor, or whose record fails,
  // stays held.
  void EndHoldsNothingCanStoreTo(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Makes the cache's mark again, if it is missing: every hold has its row,
  // durable first, and no dead mount may read what nothing recorded
  // (formal/full_cache.tla, SpellOver to MarkSynced). If it cannot be made, the
  // next request's end tries again.
  void RemakeMark();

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
      Request &request, InodeId parent, std::string_view name,
      DiskRef<absl::StatusOr<NameWas>(const Mutation &mutation,
                                      const FileDescriptor &parent_fd)>
          do_create,
      const FuseRequest *absl_nullable asked_again, bool open_for_write = false)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Create's syscall: makes the file, or, where a name that the kernel had as
  // absent is there and the caller did not forbid it, opens what has it.
  absl::StatusOr<NameWas> CreateOrOpen(Request &state, FuseRequest &req,
                                       const Mutation &mutation,
                                       const Credentials &caller,
                                       const FileDescriptor &parent_fd,
                                       const CreateRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The error to reply to a make of `name` in `parent`, a create's or a link's,
  // that the backing failed with `failed`: resolves the name again, and reads
  // again the attributes that phase 1 made unknown: `parent`'s and, of a link,
  // those of `linked`, if it has a row. An interrupt of the resolve takes the
  // place of `failed`, and leaves the name unknown. If the name is not found
  // absent, and `asked_again` is given, what AskedAgain says. Where a server
  // made it (MadeAllTheSame) and nobody makes the call again, EEXIST
  // (CreatedButNotCompleted).
  absl::Status AnswerToFailedMake(Request &request,
                                  const FuseRequest *absl_nullable asked_again,
                                  InodeId parent, std::string_view name,
                                  absl::Status failed,
                                  std::optional<InodeId> linked = std::nullopt)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The error to reply to `req`, a make that the backing failed with `failed`,
  // of `name` in `parent`, which may be there: ESTALE, with `failed` kept in
  // failed_makes_ (docs/design.md, "The write-through protocol"); where nobody
  // would make the call again (a kernel thread, one that /proc does not show,
  // ENOENT), and for EEXIST, `failed`.
  // Pinned: FuseAbsentNameFactsTest.EstaleMakesTheKernelAskOnceMoreAndGiveThatError
  // Pinned: FuseUnderNfsdFactsTest.AFailedCreateLeavesTheNameAbsentForClients
  absl::Status AskedAgain(const FuseRequest &req, InodeId parent,
                          std::string_view name, absl::Status failed);

  // Unlink (is_dir false) / Rmdir (true) of (parent, name): the shared
  // phase-1/2/3 wiring, including the removed child's row lifetime.
  absl::Status RemoveChild(Request &request, FuseRequest &req, InodeId parent,
                           std::string_view name, bool is_dir)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // After a failed phase 2 (the backing syscall) of a change of names:
  // re-resolves `names` in `parent` (LookupOrPopulate) so that the state
  // phase 1 made unknown is known again. Errors are ignored: the request
  // replies its own.
  void ReresolveAfterFailure(Request &request, InodeId parent,
                             std::span<const std::string> names)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The same for one name: what it is found to be.
  absl::StatusOr<LookupResult> ReresolveName(Request &request, InodeId parent,
                                             std::string_view name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
  absl::Status AnswerToFailedChange(Request &request, absl::Status failed,
                                    std::initializer_list<KernelEntry> entries)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Then, for every name: reads the attributes of `parents` again, which
  // phase 1 made unknown too. The kernel has dropped its own of them, so that
  // the next stat would otherwise come here, and wake the disk. Best effort.
  void RefreshAfterFailure(Request &request, std::span<const InodeId> parents)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
  void ReadAttrs(Request &request, InodeId id,
                 absl::optional_ref<const FileDescriptor> fd,
                 std::string_view op, std::vector<AttrsRead> &reads)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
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
  void ReadRemoval(Request &request, Removal &removal, InodeId parent,
                   bool is_dir, std::string_view op)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // What ReadRemoval has from the reads alone: false, with the fate still
  // kNothing, if there is no answer. A count above `most_links` is taken for
  // that.
  bool ReadRemoved(Request &request, Removal &removal, InodeId parent,
                   bool is_dir, std::string_view op, uint32_t most_links)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Inside phase 3's transaction: the row deleted or its attributes
  // recorded, as `removal` says (a Phase3Step).
  absl::Status RecordRemoval(const Mutation &mutation, Removal &removal,
                             std::string_view op);
  // After phase 3's transaction, committed (`recorded`) or not: a retired
  // row's in-memory state (RetiredInMemory). A delete that the database
  // refused, and an object that could not be read, are kept in deletes_, and
  // the ones kept before are tried again. `mark` names the object, if one was
  // removed, since before that transaction; it ends here.
  void SettleRemoval(AnswerMark mark, Request &request, Removal &removal,
                     bool recorded)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // PendingDeletes::Retry: at the next removal and at the stop.
  void RetryRefusedDeletes(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // RetireRemoved's two halves. In the cache: `id`'s row deleted, with the
  // row it had (nullopt: already gone) in `removal`.
  absl::Status DeleteRemovedRow(InodeId id, Removal &removal);
  // In memory, once that deletion committed: `id` is no unnamed file and
  // no written file, and becomes a removed record if `held` and `row` and
  // the kernel still holds its nodeid.
  void RetiredInMemory(const AnswerMark &mark, Request &request, InodeId id,
                       const std::optional<CachedAttr> &row, HeldFd held)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Phase 3 of a change of `id`'s attributes (Setattr, Setxattr,
  // Removexattr, Fallocate, CopyFileRange, Ioctl), after a syscall that
  // succeeded: reads first (the statx of `id`, through `fd` if given, and
  // each xattr of `xattrs`, the side-effect ones), then one transaction
  // recording, under Owns(id), `own` (the request's own records, run first,
  // as a Phase3Step), the attributes and the xattrs; then End. Returns the
  // statx read (stx_mask 0 if it failed), for the reply.
  struct statx AttrChangePhase3(Request &request, Mutation &mutation,
                                InodeId id,
                                absl::optional_ref<const FileDescriptor> fd,
                                std::span<const std::string_view> xattrs,
                                std::string_view op,
                                absl::FunctionRef<absl::Status()> own)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // AttrChangePhase3 of a change with no records of its own (Setattr,
  // Fallocate, CopyFileRange), `xattrs` being those its phase 1 forgot
  // (SideEffectXattrs's `forgotten`). While `id` is open for
  // writing with none to read back, it records nothing and begins no
  // transaction: it reads the statx, for the reply, and ends the mutation.
  struct statx AttrChangePhase3(Request &request, Mutation &mutation,
                                InodeId id,
                                absl::optional_ref<const FileDescriptor> fd,
                                std::span<const std::string_view> xattrs,
                                std::string_view op)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The last FORGET of `id` lets its removed record go, if it has one
  // (Forget, ForgetMulti); a `named` one gives the nodeid its row back
  // first (RecordNamedRemoved), so that an NFS handle of it still reaches
  // the object, which has a name. `hold` is the row's (kNone at a last
  // FORGET: ReinstatedHold).
  void ForgetRecord(Request &request, InodeId id, ReinstatedHold hold)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The same at a last FORGET, where the hidden names that kept the file go
  // with its record.
  void ForgetRemovedFile(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // DESTROY's: the kernel lets go of every nodeid with no FORGET, so each
  // removed record goes as at its last one (ForgetRecord), in nodeid order
  // (EraseInOrder's), before FinishRun; the row it gives back stays dirty
  // until a later sync point makes it, and its link, durable, and keeps its
  // written hold: a mapping may outlive the dead mount.
  void ForgetEveryRecord(Request &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Step 23.9: LINK of removed object `src` (its record holds a
  // descriptor) as (newparent, newname): the backing filesystem's answer;
  // a link that succeeds (a closed, unnamed O_TMPFILE file) gives the
  // object its row back under its nodeid.
  absl::Status LinkRemoved(Request &request, FuseRequest &req, InodeId src,
                           InodeId newparent, std::string_view newname)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The fd of some outstanding open of `id`, if any.
  HeldFd OpenFdOf(InodeId id) const;
  // `id`'s shared backing descriptor, for the protocol events.
  SharedFd SharedFdOf(InodeId id) const;
  // What dcfs keeps for nodeid `id` (lookups_, removed_, written_, open
  // files), for the protocol events.
  Lifetime LifetimeOf(InodeId id) const;
  // The lifetime model's step `step` of `id` (formal/lifetime.tla): the
  // protocol event, with what dcfs keeps for it now.
  void NoteLifetime(InodeId id, LifetimeStep step, uint64_t arg = 0);
  // The model's step of a removal of one of `id`'s names (its Remove and
  // Settle), at its end: a removed record that the request's resolve gave a row
  // back for goes first.
  void NoteRemoved(Request &request, InodeId id, bool was_held)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Open() of a file that is not a boundary stub.
  absl::Status OpenInode(Request &state, FuseRequest &req, InodeId id,
                         const OpenRequest &request)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Whether no program has `file`, `id`'s, open: none once the mount is gone;
  // else no open file of it is left in the kernel (NoOpenFileLeft) once dcfs
  // has let go of its own (EndPassthrough, and here the descriptors: `file.fd`
  // is an O_PATH one from then on). The connection serves no more, so none can
  // come and a statx after a yes is final. Waits for nothing and reads memory
  // only: the descriptors pin the inode. false too where it cannot tell.
  bool NoProgramHasOpen(Request &request, InodeId id, BackingFile &file)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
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
  void HearWriteError(Request &request, InodeId id, const FileDescriptor &fd,
                      bool last) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The same of an error heard already, `unheard`; OK does nothing.
  void RecordWriteError(InodeId id, const absl::Status &unheard, bool last);
  // The undo of a failing writable open (OPEN's or CREATE's) whose
  // BackingFile `file` has no writable ref of this run left: no Release
  // will come for it, so its writes end as a last release's would, and
  // this run's writer state goes.
  void EndFailedWriter(const AnswerMark &mark, InodeId id, BackingFile &file);

  // The fsync(2), or fdatasync(2), of the open `found`: through the descriptor
  // that all opens of the file share. A failure is of what any of them wrote:
  // it marks the file's row, and each open is told of it once, this one now.
  absl::Status SyncOpenFile(Request &request, const OpenFiles::Found &found,
                            bool datasync)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // The same if `sync_flags` ask for it, of a copy_file_range or an fallocate
  // that `found` has just made. The kernel sends an FSYNC after a write on such
  // an open (fs/fuse/file.c:fuse_cache_write_iter), and none after these.
  // Pinned: FuseSyncOpenFactsTest.NoFsyncFollowsACopyOrAnAllocation
  absl::Status SyncIfAsked(Request &request, const OpenFiles::Found &found,
                           int sync_flags)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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
      Request &request, OpenFile &open, const BackingFile &backing,
      int request_flags, bool write)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Opens a fresh shared backing descriptor for `id` (not yet in
  // open_files_), O_RDONLY, and registers it for passthrough. The returned
  // BackingFile has refs == 0 and writable_refs == 0; the caller
  // (Open()/Create()) sets those.
  absl::StatusOr<BackingFile> MakeBackingFile(Request &request, InodeId id)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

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

  // Whether a close(2) of an open is one on the backing, which can fail
  // (Flush): `writable`, whether the open may write.
  bool CloseCanFail(bool writable) const;

  // The reply to an OPEN, CREATE or TMPFILE, but for its handle: a reader's
  // asks for no FLUSH, nor does a passthrough one, of `backing_id`, where Flush
  // would do nothing.
  OpenReply OpenReplyOf(absl::optional_ref<const int32_t> backing_id,
                        bool writable) const;

  // `shared` opened again for writing with `flags` (O_ACCMODE, O_APPEND and
  // O_NONBLOCK, not to wait for a lease's holder, are looked at): the same
  // object, with the backing filesystem's own open-time checks (may_open).
  absl::StatusOr<FileDescriptor> OpenToWrite(Request &request,
                                             const BackingFile &shared,
                                             int flags)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Copies what `request` asks for from `from` to `to`; where the filesystem
  // would end a copy at a signal (BackingFilesystem::copy_ends_at_a_signal), in
  // pieces. Ends as the filesystem does: with what was copied before the
  // signal, the failure or the source's end.
  absl::StatusOr<size_t> CopyPieces(Request &state, const Mutation &mutation,
                                    const Credentials &caller,
                                    const FileDescriptor &from,
                                    const FileDescriptor &to,
                                    const CopyFileRangeRequest &request) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // `refused`, what a writable open of `fd`'s file got, saying for the log
  // which flag of the file refuses it (fs/namei.c:may_open, Linux v7.3-rc7), if
  // the backing says that one does.
  // Pinned: WritableOpenFactsTest.AnOpenKeepsItsRightsWhenTheFlagsChange
  absl::Status NameRefusingFlag(Request &request, const FileDescriptor &fd,
                                const absl::Status &refused)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // For a writable OPEN with `flags`: whether the backing filesystem allows it
  // now. The descriptor that says so becomes the inode's write descriptor if
  // one is kept (KeepsWriteFd) and there is none yet, or the one there
  // appends and this one does not. (On a filesystem without the flags that
  // could refuse a later one, only the first asks:
  // BackingFilesystem::has_inode_flags.)
  absl::Status ReopenToWrite(Request &request, InodeId id, BackingFile &shared,
                             int flags)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // One more open of `file` writes; the first notes what the file was before
  // (BackingFile::before_writes).
  void CountWriter(Request &request, InodeId id, BackingFile &file)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // A CREATE of `id` with `flags`, after RecordNewChild: a new shared
  // backing file for it (MakeBackingFile), or, if `joins`, the one other
  // opens hold (a name a hard link made behind dcfs's back; row F3013),
  // given a write descriptor if one is kept (ReopenToWrite), with its reference
  // counted. The passthrough backing id that the reply carries.
  absl::StatusOr<std::optional<int32_t>> CountCreatedOpen(Request &request,
                                                          InodeId id, int flags,
                                                          bool joins)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Counts an open of `id`, whose file is `file`, and holds `id` for it: in one
  // step, so that whoever ends the last open meanwhile finds both or neither.
  void CountOpen(const AnswerMark &mark, InodeId id, BackingFile &file);

  // The hold of that create's open: phase 1 of a writable one's writes
  // (BeginWriting), or a read-only one's hold, new (HoldInode) or joined.
  absl::Status HoldCreatedOpen(const AnswerMark &mark, InodeId id,
                               bool writable, bool joins);

  // Whether a failing open may have written its hold's held_inodes row:
  // a CREATE may (a read-only one's HoldInode, after its reference was
  // counted); an OPEN may not (a writable one's BeginWriting writes no such
  // row and rolled back, one that joins others leaves the hold theirs, and a
  // cold read-only one's HoldInode runs, and is undone, before it counts).
  enum class HoldRow { kNotWritten, kMaybeWritten };

  // An OPEN or CREATE of `id` (`writable` or not) failing after it counted
  // its reference in open_files_: no Release will ever come for it, so
  // the reference goes back, and only the last one takes the entry and its
  // passthrough registration. If an open of the file ended before it
  // (BackingFile::was_closed), this is the last close (EndFile). If not, the
  // hold goes too, unless it is older than the opens (held_before), with its
  // held_inodes row if `row` says it may exist.
  void GiveBackFailedOpen(Request &request, const AnswerMark &mark, InodeId id,
                          bool writable, HoldRow row)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  Context &ctx_;
  Options opts_;
  // The passthrough registrations of the backing files.
  PassthroughRegistrar registrar_;
  OpenFiles open_files_;
  FileHolds holds_;
  bool mount_gone_ = false;  // NoteMountGone
  DeadConnections dead_connections_;
  PeriodicSync periodic_sync_;
  SpinupMonitor spinups_;
  // When a request last reached the backing filesystem, in whole seconds since
  // 1970, since an absl::Time is too long for an atomic; InfinitePast's before
  // the first (the start's own reads are not requests).
  std::atomic<int64_t> last_backing_access_ =
      absl::ToUnixSeconds(absl::InfinitePast());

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
  // Counts an entry reply of `id`, which tells the kernel its generation too.
  void CountLookup(InodeId id);
  // The kernel is told of `id` again, or has forgotten it
  // (Context::held_generations).
  void DropHeldGeneration(InodeId id);
  // Whether the kernel holds the object of `entry`, and not one that had its
  // inode number before it.
  bool KernelHolds(const EntryReply &entry) const;

  // The removed objects whose nodeid the kernel still holds (Context::removed).
  RemovedFiles removed_;
  // Setattr of a removed object, `id`, through the descriptor that its record
  // holds, `removed`.
  absl::Status SetattrRemoved(Request &request, FuseRequest &req, InodeId id,
                              RemovedFile &removed, const AttrUpdate &update,
                              Credentials &caller)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // ForgetRecord's for a `named` record: gives `id` its row back
  // (RecordNamedRemoved, with `hold`) unless it has one: then it is a written
  // file from here on (written_), whose hold the caller's ReconcileWritten
  // ends at a last FORGET. A failure is logged at ERROR.
  void RecordNamedRow(const AnswerMark &mark, Request &request, InodeId id,
                      const RemovedFile &removed, ReinstatedHold hold)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Removed object `id` has its row back (a link, a resolve's settle),
  // before its record goes: a written file again (written_), holding an
  // O_PATH descriptor of the record's object if there is room, so that
  // its last FORGET reconciles it. (Its written hold came with the row:
  // ReinstateInode.)
  void NoteRowBack(const AnswerMark &mark, Request &request, InodeId id,
                   const RemovedFile &removed)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // The unnamed files Tmpfile made that no link has named yet (see
  // IsUnnamedTmpfile).
  absl::flat_hash_set<InodeId> tmpfiles_;

  // The rows of removed objects that are still to be deleted, or may be.
  PendingDeletes deletes_;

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
  std::atomic<bool> held_cap_logged_ = false;

  // The kernel's walks to what is below a mountpoint name.
  HandleWalks walks_;
  // The mountpoint names ServeMountpoint has logged in this run.
  SaidOnce<std::string> mountpoints_logged_;
  // The stubs whose refusal RefuseStub has logged in this run.
  SaidOnce<InodeId> stubs_logged_;
  // F1442: whether StopBacking has said, in this run, that the kernel has no
  // process_vm_readv(2) (CONFIG_CROSS_MEMORY_ATTACH), once.
  std::atomic<bool> no_process_vm_readv_logged_ = false;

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
  // Read, not pinned: nothing rests on it
  absl::flat_hash_map<InodeId, ReplyAttr> placeholders_;

  // The last make of a name by each thread that was answered ESTALE
  // (AskedAgain), until TakeFailedMake. The kernel's repeat comes at once; what
  // a thread leaves that is killed before it waits for one of its number, which
  // gets it if it asks for the same name (row F3207).
  struct FailedMake {
    uint32_t opcode = 0;
    InodeId parent = 0;
    std::string name;
    absl::Status error;
  };
  absl::flat_hash_map<uint32_t, FailedMake> failed_makes_;
  // That of the thread of `req`, or failed_makes_.end().
  auto FailedMakeOf(const FuseRequest &req) {
    // Each request asks, and a look into an empty table costs 28 instructions.
    return failed_makes_.empty() ? failed_makes_.end()
                                 : failed_makes_.find(req.caller_thread());
  }

  // The inodes whose backing has reported a time that is no time, warned
  // about since their last lookup began (LogBadTimes): once each, so a
  // backing that always reports one does not log on every stat. LogBadTimes
  // records only an inode the kernel holds a lookup of, and its last FORGET
  // erases it, which bounds the set by the live inodes.
  absl::flat_hash_set<InodeId> bad_time_warned_;
};

}  // namespace dcfs

#endif  // DCFS_DIR_CACHE_FS_H_
