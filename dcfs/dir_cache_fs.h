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

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "absl/types/source_location.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dead_holder_scan.h"
#include "dcfs/dead_holders.h"
#include "dcfs/fd.h"
#include "dcfs/file_handle.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_options.h"
#include "dcfs/mounts_below.h"
#include "dcfs/protocol_events.h"
#include "dcfs/written_files.h"
#include "fuse_lowlevel.h"

namespace dcfs {

// DirCacheFS is the low-level FUSE filesystem: every op below reads and
// writes through the metadata cache and backing.h against `ctx_`, never
// touching the backing filesystem or ctx_.mounts directly itself -- that is
// backing.cc's job. Every op has its own DirCacheFS method and an entry in the
// ops table (see fuse_ops.h); none reply ENOSYS any more as of step 4.4.
class DirCacheFS : private Bookkeeping {
 public:
  struct Options {
    // The value of a "-o max_read=N" mount option, if the caller passed
    // one via dcfs.fuse_opt. libfuse's fuse_apply_conn_info_opts() does not
    // cover max_read (unlike max_write/max_readahead/etc.), and
    // fuse_session_new() never populates conn.max_read itself -- it stays
    // zero-initialized until Init() sets it. do_init() then requires it to
    // equal the max_read mount option it parsed independently, so Init()
    // must set conn.max_read to this same value or the mount fails with
    // "init() and fuse_session_new() requested different maximum read
    // size".
    std::optional<unsigned int> max_read;

    // At most how many written files hold a descriptor until their last
    // FORGET (written_; design.md "mmap after close" (held-fd workaround)).
    // Beyond it a written file holds none and its FORGET is the phase 1
    // alone (attributes unknown, no I/O), so that the held descriptors
    // never take the ones requests need (a backing open, a removed
    // object's hold, SQLite's files). nullopt: DefaultMaxHeldFds of the
    // soft RLIMIT_NOFILE when the DirCacheFS is made (after main.cc
    // raised it).
    std::optional<size_t> max_held_fds;

    // The mount options dcfs gave libfuse (BuildMountOptions in
    // dcfs/mount_options.h). Init() refuses the mount (libfuse then refuses
    // the INIT, and the daemon exits) unless they include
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
  DirCacheFS(Context &ctx, const Options &opts);
  ~DirCacheFS() override;
  DirCacheFS(const DirCacheFS &) = delete;
  DirCacheFS &operator=(const DirCacheFS &) = delete;
  DirCacheFS(DirCacheFS &&) = delete;
  DirCacheFS &operator=(DirCacheFS &&) = delete;

  // The Context it serves from (fuse_ops.cc reaches the protocol events,
  // Context::events, through it).
  Context &context() { return ctx_; }

  // The session serving this DirCacheFS, whose FUSE device registers backing
  // files for passthrough (RegisterBackingFile). main.cc sets it once
  // fuse_session_new has made the session; without one, nothing is
  // registered and dcfs serves every file's I/O itself.
  void set_session(struct fuse_session *session) { session_ = session; }

  absl::Status Init(struct fuse_conn_info &conn);
  // F1596: first waits for the running scan of /proc, if one runs, and
  // makes the one the closes seen since need, applying both: so it must
  // run once the FUSE connection has ended (main.cc, AbortConnection: no
  // lock holder waits for this daemon then).
  absl::Status Destroy();
  // Destroy's stand-in for a poisoned cache (its connection
  // holds a failed fsync of the WAL: CacheFailure), which main.cc renames
  // aside: nothing Destroy would record could last. It ends and joins the
  // helper thread (DeadHolderScan) without applying its scan, so it too
  // must run once the FUSE connection has ended. ~DirCacheFS joins the
  // thread when no DESTROY came (an INIT never answered).
  void Discard() { scan_.reset(); }
  // The failure of the cache's storage its connection holds
  // (sqlite3::Connection::StorageFailure): OK while there is none.
  absl::Status CacheFailure() const { return ctx_.db.StorageFailure(); }

  // F1555 (docs/design.md, "Access times"; formal/dcfs_steps.tla, Adopt):
  // the writable opens dead dcfs mounts of earlier runs (`mounts`) still
  // hold, found in /proc (FindDeadHolders), become this run's: each inode
  // gets BeginWriting's phase 1, stays in open_for_write_, and gets an
  // IN_CLOSE_WRITE watch on its backing object; then the scan comes again,
  // so that an open closed before its watch is ended (EndUnheld). `proc`
  // is the /proc this and every later scan reads (main.cc: the daemon's
  // own, Options::proc_dir's); it must outlive this DirCacheFS. Called
  // once, before dcfs serves; an error is the start's failure.
  absl::Status Adopt(const std::vector<HeldMount> &mounts,
                     const ProcReader &proc);
  // The inotify descriptor of the adopted opens' watches, readable when one
  // of their backing files was closed: SessionLoop polls it beside
  // /dev/fuse and calls OnAdoptedCloses. Invalid when Adopt adopted none.
  const FileDescriptor &AdoptedCloses() const { return adopted_closes_; }
  // Reads the queued events, and has the helper thread scan /proc again for
  // their inodes (F1596: a scan on this thread could wait for a lock that a
  // process waiting for this thread holds; DeadHolderScan). A close seen
  // while a scan runs waits for the next one.
  void OnAdoptedCloses();
  // The descriptor readable when the helper thread's scan has ended:
  // SessionLoop polls it too and calls OnScanDone. Invalid when Adopt
  // adopted none.
  const FileDescriptor &ScanDone() const { return scan_done_; }
  // Ends each adopted open of a close the scan began after that no dead
  // mount holds any more (EndUnheld): its writes end (EndWriting, unless
  // this run has a writable open of its own), and its attributes are
  // recorded afresh. Then starts the scan of the closes seen meanwhile.
  void OnScanDone();
  // Whether a writable open may be left on this run's mount, this run's or
  // an adopted one: what Destroy found, or, without a DESTROY (a signal
  // before the INIT was answered), what is open now. main.cc then keeps
  // the held mounts for the next start.
  bool WritersLeft() const {
    // (An adopted inode is in open_for_write_ until its end.)
    return writers_left_ || !open_for_write_.empty();
  }

  absl::Status Getattr(FuseRequest &req, fuse_ino_t ino, fuse_file_info *fi);
  absl::Status Setattr(FuseRequest &req, fuse_ino_t ino, struct stat *attr,
                       int to_set, fuse_file_info *fi);

  absl::Status Lookup(FuseRequest &req, fuse_ino_t parent_ino,
                      std::string_view name);
  // Drop `nlookup` of the kernel's lookups of `ino` (see lookups_). Inode
  // rows persist across restarts (that is what keeps NFS handles valid) and
  // are not touched; only a removed object's in-memory record (removed_)
  // goes with its last lookup.
  void Forget(FuseRequest &req, fuse_ino_t ino, uint64_t nlookup);
  void ForgetMulti(FuseRequest &req, std::span<const fuse_forget_data> forgets);

  absl::Status Readlink(FuseRequest &req, fuse_ino_t ino);
  absl::Status Mknod(FuseRequest &req, fuse_ino_t parent, std::string_view name,
                     mode_t mode, dev_t rdev);
  absl::Status Mkdir(FuseRequest &req, fuse_ino_t parent, std::string_view name,
                     mode_t mode);
  absl::Status Unlink(FuseRequest &req, fuse_ino_t parent,
                      std::string_view name);
  absl::Status Rmdir(FuseRequest &req, fuse_ino_t parent,
                     std::string_view name);
  absl::Status Symlink(FuseRequest &req, std::string_view link,
                       fuse_ino_t parent, std::string_view name);
  absl::Status Rename(FuseRequest &req, fuse_ino_t parent,
                      std::string_view name, fuse_ino_t newparent,
                      std::string_view newname, unsigned int flags);
  absl::Status Link(FuseRequest &req, fuse_ino_t ino, fuse_ino_t newparent,
                    std::string_view newname);

  absl::Status Open(FuseRequest &req, fuse_ino_t ino, fuse_file_info &fi);
  absl::Status Read(FuseRequest &req, fuse_ino_t ino, size_t size, off_t off,
                    fuse_file_info &fi);
  absl::Status Write(FuseRequest &req, fuse_ino_t ino,
                     std::span<const char> buf, off_t off, fuse_file_info &fi);
  absl::Status Flush(FuseRequest &req, fuse_ino_t ino, fuse_file_info &fi);
  absl::Status Release(FuseRequest &req, fuse_ino_t ino, fuse_file_info &fi);
  absl::Status Fsync(FuseRequest &req, fuse_ino_t ino, int datasync,
                     fuse_file_info &fi);

  absl::Status Opendir(FuseRequest &req, fuse_ino_t ino, fuse_file_info &fi);
  absl::Status Readdir(FuseRequest &req, fuse_ino_t ino, size_t size, off_t off,
                       fuse_file_info &fi);
  absl::Status Readdirplus(FuseRequest &req, fuse_ino_t ino, size_t size,
                           off_t off, fuse_file_info &fi);
  absl::Status Releasedir(FuseRequest &req, fuse_ino_t ino, fuse_file_info &fi);
  absl::Status Fsyncdir(FuseRequest &req, fuse_ino_t ino, int datasync,
                        fuse_file_info &fi);

  absl::Status Statfs(FuseRequest &req, fuse_ino_t ino);

  absl::Status Setxattr(FuseRequest &req, fuse_ino_t ino, std::string_view name,
                        std::string_view value, int flags);
  absl::Status Getxattr(FuseRequest &req, fuse_ino_t ino, std::string_view name,
                        size_t size);
  absl::Status Listxattr(FuseRequest &req, fuse_ino_t ino, size_t size);
  absl::Status Removexattr(FuseRequest &req, fuse_ino_t ino,
                           std::string_view name);

  // The mount is started with -o default_permissions (Init() refuses it
  // otherwise), so the kernel checks permissions itself against the cached
  // attributes Getattr/Lookup report and never sends ACCESS. One arriving
  // anyway is denied (EACCES) and logged at ERROR: fail closed.
  absl::Status Access(FuseRequest &req, fuse_ino_t ino, int mask);

  absl::Status Create(FuseRequest &req, fuse_ino_t parent,
                      std::string_view name, mode_t mode, fuse_file_info &fi);

  absl::Status Fallocate(FuseRequest &req, fuse_ino_t ino, int mode,
                         off_t offset, off_t length, fuse_file_info &fi);

  // Step 23.4. copy_file_range(2) between two open files: the backing
  // filesystem's own copy on their shared backing fds (on btrfs and xfs, a
  // reflink where it can), with the destination's write-through
  // bookkeeping (as a declined Write: phase 1, the copy, refreshes).
  absl::Status CopyFileRange(FuseRequest &req, fuse_ino_t ino_in, off_t off_in,
                             fuse_file_info &fi_in, fuse_ino_t ino_out,
                             off_t off_out, fuse_file_info &fi_out, size_t len,
                             int flags);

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
  absl::Status Lseek(FuseRequest &req, fuse_ino_t ino, off_t offset, int whence,
                     fuse_file_info &fi);

  // Step 23.4. The ioctls forwarded to the backing file, an allowlist (see
  // dir_cache_fs.cc's kForwardedIoctls, which says what each one is to dcfs:
  // the fileattr ones, FS_IOC_GETVERSION, FITRIM and the label's, and
  // FS_IOC_SHUTDOWN, whose flag is read at `arg` in the caller's memory).
  // Anything else: ENOTTY. (FICLONE, FICLONERANGE and FIDEDUPERANGE never
  // arrive: the VFS handles them itself, and FUSE has no remap_file_range.)
  absl::Status Ioctl(FuseRequest &req, fuse_ino_t ino, unsigned int cmd,
                     uint64_t arg, fuse_file_info *fi, unsigned int flags,
                     std::string_view in, size_t out_size);

  // Step 23.4. O_TMPFILE: an unnamed file in `parent`'s backing directory,
  // opened (like Create) and recorded as a row with no dentry
  // (RecordTmpfile). Not a mutation of `parent`: the backing
  // filesystem changes neither its entries nor its attributes. If it is
  // linked into a name (Link), it gets a dentry; if not, its last release
  // retires its row (nlink 0, the row-lifetime rule).
  absl::Status Tmpfile(FuseRequest &req, fuse_ino_t parent, mode_t mode,
                       fuse_file_info &fi);

  // Whether `ino` is an unnamed file Tmpfile made and nothing has linked
  // yet: a LINK of it is, to its new parent, a create (fuse_ops.cc reports
  // it as one to the protocol events: the model's "linkcreate").
  bool IsUnnamedTmpfile(fuse_ino_t ino) const;

  // Called at the start of every request (see fuse_ops.cc): once the
  // kernel's writeback period (Context::writeback) has passed since the
  // last one, runs a sync point: the backing filesystems' syncfs and the
  // dirty set's clearing (if a row is due, SyncDue), and leaves the cache's
  // durable point due after the reply (FinishSyncPoint). With a period of
  // zero, the kernel's periodic writeback off, it runs one only for a due
  // row, at most once an expiry (after a failed syncfs with an expiry of
  // zero, not until a row is added). Logs a failure at WARNING
  // (WarnFailedSync): no request may fail over it. dcfs is single-threaded
  // inside libfuse's blocking session loop, which offers no idle hook, so
  // there is no timer: an idle daemon
  // keeps a non-empty dirty set and its unsynced cache commits until its
  // next request or a clean shutdown. That is safe; it only makes the
  // re-read after a crash larger. The bound (step 25.28b,
  // formal/durability.tla's BoundAtRequestEnd): a request that starts while
  // a cache commit a power cut could lose is one period old ends with
  // every commit durable (no bound with no period); a durable point that
  // fails ends the daemon with the cache discarded.
  void MaybeSyncNow();
  // The sync point's last step, after the request's reply and before the
  // next request is served (see fuse_ops.cc): the durable point
  // MaybeSyncNow left due. A failure is logged at ERROR, and the connection
  // holds it, which ends the session loop (main.cc).
  void FinishSyncPoint();
  // DCFS_IOC_SYNC (dcfs/dcfs_ioctl.h; formal/app_sync.tla's Ioctl, and the
  // read-only remount's RemountSync): a sync point a program asks for, now
  // and whatever is due: syncfs of every backing filesystem and the dirty
  // set's clearing (SyncBacking), then the cache's durable point. OK only
  // once both succeeded: then everything written through dcfs before the
  // request is durable on the backing (and every cache commit so far in
  // the cache). A failed durable point poisons the run, as
  // FinishSyncPoint's does. Run between requests, as MaybeSyncNow is
  // (fuse_ops.cc): it is no step of a request on a node.
  absl::Status SyncNow();
  // At the end of every request (see fuse_ops.cc), and before an entry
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
  // row past the kernel's expiry for its kind (see MaybeSyncNow).
  bool SyncDue(absl::Time now) const;
  // MaybeSyncNow's WARNING for a sync point that failed at `now` with
  // `failed`, before failed_at_seq_ records it: how many dirty rows are
  // kept and how long since the last sync point that succeeded (or the
  // start). The first failure after a success, or of the run, is logged,
  // and one whose errno differs from the last line's; a later one at most
  // once kFailedSyncWarningInterval.
  void WarnFailedSync(absl::Time now, const absl::Status &failed);

  // Called by the request handler after a request that reached the backing
  // filesystem (fuse_ops.cc): logs at INFO if the one before it was more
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
  // view: what fuse_ops.cc hands the runtime invariant checks' hooks
  // (ProtocolEvents::CheckRequestEnd and the others; docs/design.md,
  // "Runtime invariant checks").
  const Bookkeeping &bookkeeping() const { return *this; }

  // dcfs.mountpoints (Context::mountpoints): the mountpoint name `request`
  // reaches, if any: on a mountpoint's nodeid, or a change of the name
  // itself in SOURCE's root (its LOOKUP is any name's, answered with its
  // empty directory by EntryFor).
  std::optional<std::string> MountpointOf(const ProtocolRequest &request) const;
  // Serves `request`, which reaches mountpoint `name` (MountpointOf), as an
  // empty directory of dcfs's own (MountpointEntry; russ, 2026-12-18: "Empty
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
  size_t LookupEntries() const override { return lookups_.size(); }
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
  bool IsAdopted(Ino id) const override { return adopted_.contains(id); }
  size_t OpenForWriteEntries() const override { return open_for_write_.size(); }
  void ForEachOpenForWrite(absl::FunctionRef<void(Ino)> each) const override;
  const void *OpenForWriteSet() const override { return &open_for_write_; }
  bool IsRemoved(Ino id) const override { return removed_.Contains(id); }
  size_t RemovedEntries() const override { return removed_.size(); }
  void ForEachRemoved(absl::FunctionRef<void(Ino)> each) const override;
  std::optional<Bookkeeping::SharedFile> SharedFileOf(Ino id) const override;
  void ForEachSharedFile(
      absl::FunctionRef<void(Ino, const Bookkeeping::SharedFile &)> each)
      const override;

  // The runtime invariant checks' hook (ProtocolEvents::BackingCall), called
  // right before each backing.h helper that takes only a descriptor
  // (backing.cc checks the calls it makes itself).
  void BackingCall(
      std::string_view what,
      absl::SourceLocation site = absl::SourceLocation::current()) const {
    ctx_.NoteBackingCall(what);
    ctx_.events->BackingCall(ctx_, what, site);
  }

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
  absl::StatusOr<fuse_entry_param> StubEntry(InodeId id);

  // The attributes of `stub`, a snapshot's placeholder, as btrfs makes one
  // at each lookup that finds no dentry of it (fs/btrfs/inode.c:
  // new_simple_dir; APlaceholderIsMadeAnewAtEachInstantiation): mode 040755,
  // nlink 1, no size, blocks or birth time, owner and atime its parent's as
  // dcfs serves them, ctime and mtime now (russ, 2026-12-16). No disk. The
  // instance is kept in placeholders_ while the kernel holds the nodeid.
  absl::StatusOr<ReplyAttr> PlaceholderAttr(const SubvolumeRow &stub);

  // The entry for subvolume stub `id` (IsSubvolumeStub) as its
  // subvolume is now, row or none: the answer to LOOKUP(id, "."), the decode
  // of an NFS handle (FindSubvolume; formal/ident.tla, DotAnswer).
  // ESTALE if no subvolume of its tree id lies below SOURCE.
  absl::StatusOr<fuse_entry_param> SubvolumeEntry(InodeId id);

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
  // each sync point (MaybeSyncNow), which comes with a request;
  // formal/subvol_pins.tla, Sweep.
  void SweepPins();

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

  // Replies the positive entry `entry` and, once the kernel has accepted
  // it, counts the lookup it now holds (lookups_). Every reply that hands
  // the kernel a nodeid goes through this (or counts readdirplus entries
  // itself), or lookups_ undercounts.
  absl::Status ReplyEntry(FuseRequest &req, const fuse_entry_param &entry);

  // The row-lifetime rule's last step, for an object known to be gone from
  // the backing filesystem (nlink 0, or its directory removed) with no dcfs
  // open on it: deletes its row (DeleteRemovedRow). If the kernel still
  // holds its nodeid and `held` is a descriptor on it, the object becomes a
  // removed_ record, kept until the kernel's last FORGET (RetiredInMemory).
  absl::Status RetireRemoved(InodeId id, std::optional<FileDescriptor> held);

  // An O_PATH descriptor on `id` to hold across its removal, if the kernel
  // holds its nodeid (otherwise nothing will ask about it afterwards);
  // nullopt if not, or if it cannot be opened (logged; the removal goes
  // ahead without it, and the object is then gone at once).
  std::optional<FileDescriptor> HoldForRemoval(InodeId id);

  // The fuse_entry_param for `id`: current cached attributes (refreshed
  // first if not valid), nodeid = id, generation = the row's fuse_gen, and
  // timeouts from opts_. See RequireAttr() for the NotFound -> ESTALE
  // conversion. `interruption_point`: as for FreshAttr.
  // A mountpoint's entry (Context::mountpoints): an empty directory of
  // dcfs's own, read from its row's identity alone, never the backing.
  absl::StatusOr<fuse_entry_param> MountpointEntry(InodeId id);

  absl::StatusOr<fuse_entry_param> EntryFor(
      InodeId id,
      std::optional<InterruptionPoint> interruption_point = std::nullopt);
  // EntryFor with `id`'s row already read (`attr`): the same reply, the
  // same getattr events, without the second read.
  absl::StatusOr<fuse_entry_param> EntryForAttr(
      InodeId id, CachedAttr attr,
      std::optional<InterruptionPoint> interruption_point);

  // Refreshes `id`'s cached attributes when they are not valid: from the
  // shared backing fd if `id` is open (a statx on an fd already open -- no
  // reopen by handle, no disk access), else via RefreshAttrs. An
  // inode with a writable open outstanding always takes the first path,
  // since its attributes stay unknown for as long as that open lasts.
  absl::Status RefreshAttrsOf(InodeId id, struct statx *fetched = nullptr);

  // The entry to reply for `id` after its mutation: from `fetched` (phase
  // 3's statx, if it got one: stx_mask nonzero) whether or not the cache
  // recorded it, else EntryFor, else with attr_timeout 0 from `probed` (a
  // create's probe of the new object, which is what the backing reported
  // of it, a time that is no time included: its row holds no times for
  // that) or, with none, the row's last known attributes; a row with no
  // times (CachedAttr::times empty) returns the read's error instead, until
  // row F1358 replies the raw times. Fails otherwise only if `id` has no
  // row at all.
  absl::StatusOr<fuse_entry_param> EntryAfterPhase2(
      InodeId id, const struct statx &fetched = {},
      absl::optional_ref<const struct statx> probed = std::nullopt);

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
  // The descriptor to read `id`'s attributes from while the cache's
  // MayStoreUnseen holds: the shared one while it is open, else the O_PATH
  // one written_ holds from its last close. None otherwise, or past the
  // cap (FreshAttr then stats it by handle, recording nothing).
  absl::optional_ref<const FileDescriptor> UnseenFdOf(InodeId id) const;

  // The attribute timeout to reply for `id`: 0 while KernelMayWrite holds
  // or it is a removed object (removed_), else kKernelCacheTimeout.
  absl::Duration AttrTimeoutFor(InodeId id) const;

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

  // Whether a warning that dcfs served something uncached may be logged now,
  // by the one limit for the whole daemon (kUncachedWarningInterval, by
  // Context::clock); true counts it as logged.
  bool MayWarnUncached();

  // AttrTimeoutFor, but none for a reply of times as the backing reported
  // them, uncached (ReplyAttr::raw_times).
  absl::Duration ReplyTimeoutFor(InodeId id, const ReplyAttr &reply) const;

  // One reply's worth of `dir`'s cached entries after `cursor` (a ListDir
  // cursor), as many as fit in `budget` bytes by `entry_size`, populating
  // `dir` first if its listing is not complete (a few attempts, then
  // EAGAIN). Taken from the cache with no backing syscall between the
  // completeness check and the listing (see the definition): callers do
  // everything that needs a syscall ("." and "..", EntryFor) afterwards.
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
  // A READDIR's (READDIRPLUS's) entries from offset `off`: "." and ".." if
  // due, then `listed`, appended to `entries` one by one. An interruption
  // point, which the first entry never passes, stops it with EINTR, the
  // entries built so far kept (docs/design.md, "Cancellation").
  absl::Status AppendDirEntries(InodeId dir, off_t off,
                                const std::vector<Listed> &listed,
                                std::vector<FuseDirEntry> &entries);
  absl::Status AppendDirEntriesPlus(InodeId dir, off_t off,
                                    const std::vector<Listed> &listed,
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

  // Step 23.8: directory or symlink `id` was read from the cache (READDIR,
  // READDIRPLUS, READLINK): the access time a backing read would have given
  // it, recorded in the cache only (TouchAtime). A failure is logged.
  void StampAtime(InodeId id);

  // Phase 3 for the side-effect xattrs `names` of a mutation of `id` (see
  // XattrsChangedBySetattr in dir_cache_fs.cc): RefreshXattr of
  // each, through `fd` if given. A failure is logged at ERROR and leaves
  // that name unknown (phase 1's state), never failing the op, whose
  // backing change already happened. `op` names the caller in the log line.
  void ResolveSideEffectXattrs(InodeId id,
                               std::span<const std::string_view> names,
                               absl::optional_ref<const FileDescriptor> fd,
                               std::string_view op);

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

  // `status`, an error replied after the backing changed `id`, once the
  // kernel's cached attributes of `id` are dropped (DropKernelAttrs, `op`).
  absl::Status DropAfterChange(InodeId id, std::string_view op,
                               absl::Status status) const;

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

  // Setattr's end after its backing call failed with `set_status`, which it
  // returns, `changed` saying whether a step changed the object first.
  absl::Status AfterFailedSet(InodeId id, absl::Status set_status,
                              bool changed);

  // Setattr of a removed object, `id`, through the descriptor
  // its record holds, `fd`.
  absl::Status SetattrRemoved(FuseRequest &req, InodeId id,
                              const FileDescriptor &fd, const struct stat &attr,
                              int to_set, Credentials &caller);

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
  // formal/kcache.tla), and its last FORGET -- and DESTROY, since the kernel
  // sends no FORGETs at unmount -- re-reads them through the descriptor
  // held since its last close (a statx the kernel answers from the pinned
  // inode: no disk read, so a sleeping backing disk stays asleep). If the
  // row is current and matches, nothing happens: only a file whose open
  // failed after BeginWriting gave it its entry, so that no write came.
  // Otherwise the row is unknown since the open's phase 1. If the fields a
  // store changes are what the last writable release read (written_'s
  // StoreFields: nothing stored since), a fill through the descriptor
  // records them. Otherwise they are recorded as a mutation records: a
  // phase 1 (attributes unknown, durably dirty), then a refresh as a fill
  // through the same descriptor;
  // the dirty row keeps a power loss from keeping the new attributes while
  // losing the stores, until a sync point's syncfs has covered them.
  // Without a held descriptor (none could be opened, or the cap) it is
  // the phase 1 alone, no I/O: the next access re-reads them. The inode
  // leaves written_, and its descriptor is closed, either way. `ids` (each
  // once; those not in written_ are skipped) are reconciled together: the
  // ones that need a phase 1 share one (review M-1), so a FORGET batch or
  // DESTROY costs one durable transaction, not one per file.
  void ReconcileWritten(std::span<const InodeId> ids);

  // The other end: the last writable open of `id` is going away (Release,
  // or an open or create that fails after BeginWriting). Tells the fill
  // guards the writes are over (EndWrites) and removes `id` from
  // open_for_write_, with nothing in between, before anything about `id`
  // is recorded: a fill or sync point snapshot taken while the open was
  // outstanding then cannot record or clear anything about it.
  void EndWriting(InodeId id);

  // DESTROY with `id` still open for writing (F1555): the phase 1 of a
  // write through the dead mount, which may remove security.capability on
  // the backing filesystem alone (its file_remove_privs of the FUSE file
  // gets ENOTCONN): the capability unknown unless held absent, and the
  // attributes unknown (they are already). The mutation ends at once.
  absl::Status DestroyPhase1(InodeId id);
  // DESTROY with files still open for writing: each gets its held_inodes
  // row if it has none, with no copy (formal/dcfs_atime.tla,
  // WriterLeavesMarkCode). A failure is logged; the attributes stay
  // unknown either way.
  void KeepHolds();
  // Makes `id`'s held_inodes row what its holds want (the rule is at the
  // definition): writes it, with no copy, or deletes it, or nothing.
  // Idempotent; called where the holds of `id` change. Keeps
  // unmarked_holds_: in it while a hold for reading's row could not be
  // written.
  absl::Status ReconcileHold(InodeId id);
  // ReconcileHold's rule, applied.
  absl::Status ReconcileHoldRow(InodeId id);

  // F1555, F1596: the adopted inodes a scan is to look at again, because
  // their backing file was closed since the last scan began: `ids`, or
  // every one (`all`: an inotify overflow, a failed read of the events).
  struct Closes {
    bool all = false;
    absl::flat_hash_set<InodeId> ids;

    bool empty() const { return !all && ids.empty(); }
    bool Has(InodeId id) const { return all || ids.contains(id); }
  };
  // F1555: ends the adopted opens of the inodes `closed` names that
  // `holders`, a scan of /proc begun after their close, no longer finds on
  // a held mount (a failed scan ends none). Judged against the state now
  // (F1596): an inode no longer adopted is skipped, and this run's own
  // writable open keeps the writes going. The scan can miss a holder that
  // still has the open (a fork and close during it, SCM_RIGHTS in flight,
  // a leader gone while its threads live: docs/design.md, "Access times";
  // formal/limitations/scan_misses_a_holder, row F1605).
  void EndUnheld(const absl::StatusOr<std::vector<DeadHolder>> &holders,
                 const Closes &closed);
  // Reads the events queued for the adopted opens' watches into `closed`
  // (the inodes whose backing file was closed; all of them after an
  // overflow or a failed read).
  void TakeAdoptedCloses(Closes &closed);
  // One such event: its inode goes into `closed`, and a watch that went
  // (IN_IGNORED) out of the maps.
  void NoteAdoptedClose(const struct inotify_event &event, Closes &closed);
  // F1596: starts a scan for the closes waiting (waiting_closes_) unless
  // one runs, which then answers the closes it began after
  // (scanning_closes_).
  void StartWaitingScan();
  // DESTROY's: the running scan's result, and a scan of the closes still
  // waiting (unread ones included), applied.
  void FinishScans();
  // The end of `id`'s adopted opens: EndWriting and a refresh of its
  // attributes, unless this run has a writable open of its own (whose last
  // release then does both).
  void EndAdopted(InodeId id);

  // The cache's durable point (step 25.28b): if anything committed since the
  // last one, fsyncs the cache database's WAL (sqlite3::Connection::
  // MakeDurable), after which a power cut loses no commit made so far. The
  // periodic sync point's (FinishSyncPoint), and an FSYNC's or FSYNCDIR's
  // before its reply.
  absl::Status MakeCacheDurable();

  // A REMOVEXATTR of `name` from `id` succeeded: if it was
  // security.capability and `id` is open for writing, sets its
  // BackingFile's capability_removed.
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
  // returned unchanged. Link does not go through this: it links an
  // *existing* inode, so there is no new child to probe.
  // `open_for_write` is passed through to RecordNewChild (Create() with a
  // writable access mode).
  absl::StatusOr<NewChild> CreateChild(
      InodeId parent, std::string_view name,
      absl::FunctionRef<absl::Status(const FileDescriptor &parent_fd)>
          do_create,
      bool open_for_write = false);

  // Unlink (is_dir false) / Rmdir (true) of (parent, name): the shared
  // phase-1/2/3 wiring, including the removed child's row lifetime.
  absl::Status RemoveChild(FuseRequest &req, InodeId parent,
                           std::string_view name, bool is_dir);

  // After a failed phase 2 (the backing syscall) of Unlink/Rmdir/Rename:
  // re-resolves `names` in `parent` (LookupOrPopulate) so that the state
  // phase 1 made unknown is known again. Errors are ignored, except an
  // interrupt (EINTR, dcfs/interruption_point.h), which stops it and is
  // returned: the request replies it.
  absl::Status ReresolveAfterFailure(InodeId parent,
                                     std::span<const std::string> names);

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

  // What phase 3 makes of an object one of whose names a backing unlink or
  // rename-over removed (the row-lifetime rule), read before the
  // transaction (ReadRemoval): nothing (its read failed), its row retired
  // (a directory, or a file gone or with nlink 0 and no dcfs open), or its
  // attributes recorded (a dcfs open keeps the row until Release retires
  // it once the last open closes with nlink 0; or links remain).
  struct Removal {
    enum class Fate { kNothing, kRetire, kAttrs };
    InodeId id = 0;
    Fate fate = Fate::kNothing;
    struct statx stx{};  // kAttrs
    // HoldForRemoval's descriptor, taken before the backing syscall.
    std::optional<FileDescriptor> held;
    // Set inside the transaction when the row was deleted, with the row it
    // had (nullopt: already gone): for the removed record, after the commit.
    bool retired = false;
    std::optional<CachedAttr> retired_row;
    // Whether the row knew, before phase 1 made its attributes unknown,
    // that the removed name was the object's last link (KnownLastLink).
    bool last_link = false;
    // Whether its handle no longer decoded (ReadRemovedAttrs).
    bool stale = false;
  };
  // Whether `id`'s row knows it has one link left (valid attributes,
  // nlink 1), read before a removal's phase 1: what lets a stale handle in
  // its phase 3 retire the row. Read only where phase 3 will read the
  // object by its handle: neither held (the kernel holds no nodeid of it)
  // nor open. A nodeid the kernel holds whose HoldForRemoval failed (its
  // OpenNode, logged) also reaches ReadRemovedAttrs, with this false: the
  // conservative side, a stale handle then leaves the row unknown.
  bool KnownLastLink(InodeId id);
  // Decides `removal`'s fate from its reads, with the mutation in flight.
  // A failed read is logged and leaves kNothing.
  void ReadRemoval(Removal &removal, bool is_dir, std::string_view op);
  // Inside phase 3's transaction: the row deleted or its attributes
  // recorded, as `removal` says (a Phase3Step).
  absl::Status RecordRemoval(const Mutation &mutation, Removal &removal,
                             std::string_view op);
  // After phase 3 committed: a retired row's in-memory state
  // (RetiredInMemory).
  void SettleRemoval(Removal &removal);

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
  // the object, which has a name.
  void ForgetRecord(InodeId id);
  // DESTROY's: the kernel lets go of every nodeid with no FORGET, so each
  // removed record goes as at its last one (ForgetRecord), in nodeid order
  // (EraseInOrder's), before FinishRun's sync point makes a row it gives
  // back, and its link, durable.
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
  absl::Status OpenInode(FuseRequest &req, InodeId id, fuse_file_info &fi);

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
  struct BackingFile {
    FileDescriptor fd;
    // The passthrough backing id fuse_passthrough_open() returned when this
    // BackingFile was created (0 if the kernel did not grant
    // FUSE_CAP_PASSTHROUGH, or the open otherwise failed to register one --
    // every open of this inode is then declined, and Read()/Write() serve
    // the data themselves, through `fd` (WriteFd() for a write) or the
    // open's own descriptor (IoFd)).
    int backing_id = 0;
    // Whether `fd` was opened O_RDWR (true) or MakeBackingFile had to fall
    // back to O_RDONLY (false: an immutable/append-only file, or a
    // read-only backing filesystem -- see MakeBackingFile). A write through
    // a read-only `fd` (a declined write without kOwnFdFlags, or
    // Fallocate()) then fails with whatever the real syscall reports
    // (typically EBADF), exactly as it would against the backing filesystem
    // directly; a declined Write() through the open's own descriptor (IoFd,
    // for O_DIRECT or O_NOATIME) has that open's access mode.
    bool writable = false;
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
    // When `fd` is read-only but a later writable open was allowed (the
    // file was immutable when `fd` was opened, or is append-only): the
    // descriptor of such an open, for what dcfs writes itself (review L1).
    // The first one's, unless it was opened O_APPEND and a later one was
    // not (review L-a); dropped when writable_refs reaches 0.
    std::optional<FileDescriptor> write_fd;
    bool write_fd_appends = false;
    // Whether the last REMOVEXATTR of this inode while writable_refs > 0
    // took security.capability away, and no SETATTR has come since
    // (Removexattr sets it, Setattr consumes it): the kernel's sign that the
    // next SETATTR may be the write removal of a writer holding CAP_FSETID.
    // docs/design.md, "Caller credentials", gives the kernel's order and what
    // else sets it.
    bool capability_removed = false;
    // The descriptor for declined writes without kOwnFdFlags, fallocate and
    // copy_file_range: a reference into this entry, valid until its map
    // next changes.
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
  // The undo of a failing writable open (OPEN's or CREATE's) whose
  // BackingFile `file` has no writable ref of this run left: no Release
  // will come for it, so its writes end as a last release's would, but for
  // an adopted open of a dead mount (Adopt), which keeps them going
  // (EndAdopted ends them); this run's writer state goes either way.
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
    std::optional<FileDescriptor> own_fd;
    int own_fd_flags = 0;
  };

  // The descriptor a declined READ or WRITE of `open` goes through, given
  // the request's flags (fi.flags, the file's f_flags at the request:
  // test/qemu/guest/kernel_facts_test.cc:FuseRequestFactsTest). With none of
  // kOwnFdFlags, the inode's shared descriptor (WriteFd for a write); with
  // some, `open`'s own, reopened from the shared one with them, the request's
  // access mode and O_APPEND, as the kernel opens its backing file on the
  // passthrough path (fs/fuse/passthrough.c:fuse_passthrough_open, Linux
  // v7.3-rc7), and again when an F_SETFL changed them. The reopen is at the
  // request, so a backing that refuses it fails the READ or WRITE, not the
  // open (docs/plan/notes/per-open-flags.md, "A reopen the backing refuses").
  absl::StatusOr<std::reference_wrapper<const FileDescriptor>> IoFd(
      OpenFile &open, const BackingFile &backing, int request_flags,
      bool write);

  // Opens a fresh shared backing descriptor for `id` (not yet in
  // backing_files_) and registers it for passthrough: O_RDWR if possible,
  // falling back to O_RDONLY only for a failure that specifically means
  // "this object cannot be opened for writing" (EACCES/EROFS/EPERM) --
  // anything else (e.g. ESTALE) is returned unchanged, exactly as a single
  // OpenNode call would report it. The returned BackingFile has refs == 0
  // and writable_refs == 0; the caller (Open()/Create()) sets those.
  absl::StatusOr<BackingFile> MakeBackingFile(InodeId id);

  // Asks the kernel to serve `fd`'s object's reads and writes itself
  // (FUSE_DEV_IOC_BACKING_OPEN on the session's device): its backing id, or 0
  // for dcfs to serve them. Never an error: a refusal is a fallback.
  int RegisterBackingFile(const FileDescriptor &fd);

  Context &ctx_;
  Options opts_;
  struct fuse_session *session_ = nullptr;
  // Set by the first registration the kernel refuses with EPERM: dcfs holds
  // CAP_SYS_ADMIN (main.cc refuses to start without it), so the connection
  // has passthrough off (fs/fuse/backing.c:fuse_backing_open, Linux
  // v7.3-rc7), for good. No registration is asked for after it. Atomic:
  // opens on several threads read it, and the one exchange that sets it is
  // the one that logs.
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
  absl::flat_hash_set<int64_t> unmarked_holds_;
  // F1555: the inodes with adopted writable opens of a dead mount (Adopt),
  // which ctx_.adopted points to, each with its inotify watch (-1 for none:
  // its watch could not be added, or went with its inode); the watches'
  // inotify descriptor; and whether Destroy found a writable open left.
  absl::flat_hash_set<int64_t> adopted_;
  absl::flat_hash_map<InodeId, int> adopted_watch_;
  absl::flat_hash_map<int, InodeId> watched_;
  FileDescriptor adopted_closes_;
  bool writers_left_ = false;
  // F1596: the helper thread that scans /proc for the held mounts Adopt was
  // given (made by Adopt when it adopts an open), the closes its running
  // scan began after, and those seen since, for the next scan: one scan at
  // a time, and every close waits for at most one more.
  // (scan_done_ is the eventfd scan_ signals: declared first, so that it
  // outlives the thread, which the destruction of scan_ joins.)
  FileDescriptor scan_done_;
  std::unique_ptr<DeadHolderScan> scan_;
  Closes scanning_closes_;
  Closes waiting_closes_;
  // When this DirCacheFS was made, for WarnFailedSync's "since the start".
  absl::Time started_;
  // When the last sync point that ran a syncfs succeeded; none yet at
  // first (WarnFailedSync).
  std::optional<absl::Time> last_good_sync_;
  // When WarnFailedSync last logged, and the errno of the failure it
  // logged (StatusToErrno); none yet at first.
  absl::Time last_sync_warning_ = absl::InfinitePast();
  int last_sync_warning_errno_ = 0;
  // When the last sync point ran (or was attempted); see MaybeSyncNow.
  // Set only by MaybeSyncNow, which leaves a durable point due: a reset
  // without one would let commits older than one period wait
  // (formal/known_bugs/durability_sync_point_skips_checkpoint.tla).
  absl::Time last_sync_;
  // The dirty table's clock (Context::dirty.seq) when the last sync
  // point's failed syncfs began, nullopt if it did not fail: with no
  // period and an expiry of zero, MaybeSyncNow runs none again until a row
  // is added.
  std::optional<uint64_t> failed_at_seq_;
  // A sync point ran in this request, and its durable point is due after
  // the reply (FinishSyncPoint).
  bool durable_point_due_ = false;
  // When a request last reached the backing filesystem; InfinitePast before
  // the first (the start's own reads are not requests).
  absl::Time last_backing_access_ = absl::InfinitePast();

  // The kernel's lookup count (FUSE's nlookup) of every nodeid it holds:
  // +1 for each entry reply carrying it (lookup, mknod, mkdir, symlink,
  // link, create, and each readdirplus entry other than "." and "..",
  // which the kernel does not count), -n for each FORGET of n. Rebuilt from
  // nothing at every start: a new mount's kernel holds no nodeids.
  absl::flat_hash_map<InodeId, uint64_t> lookups_;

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
  // its nodeid generation and identity, and nothing else: the record
  // caches no attribute or xattr (every read goes to `fd`), so a change
  // through `fd` leaves nothing stale and needs no unknown state (23.2).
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
    Table::const_iterator begin() const { return table_.begin(); }
    Table::const_iterator end() const { return table_.end(); }
    bool Contains(InodeId id) const { return table_.contains(id); }
    size_t size() const { return table_.size(); }
    // Keeps `removed` as id's record, in place of any it had.
    void Keep(InodeId id, Removed removed);
    // A LINK named id's object again, unrecorded (see Removed::named).
    void NoteNamed(InodeId id);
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
  // ForgetRecord's for a `named` record: gives `id` its row back
  // (RecordNamedRemoved) unless it has one; a failure is logged at ERROR.
  void RecordNamedRow(InodeId id, const Removed &removed);
  // Removed object `id` has its row back (a link, a resolve's settle),
  // before its record goes: a written file again (written_), holding an
  // O_PATH descriptor of the record's object if there is room, so that
  // its last FORGET reconciles it. (Its hold's row, if any, came with the
  // row: cache::ReinstateInode.)
  void NoteRowBack(InodeId id, const Removed &removed);

  // The unnamed files Tmpfile made that no link has named yet (see
  // IsUnnamedTmpfile).
  absl::flat_hash_set<InodeId> tmpfiles_;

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

  // When MayWarnUncached last allowed a warning; none yet at first.
  absl::Time last_uncached_warning_ = absl::InfinitePast();
};

}  // namespace dcfs

#endif  // DCFS_DIR_CACHE_FS_H_
