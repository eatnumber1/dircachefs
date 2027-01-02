// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_BACKING_H_
#define DCFS_BACKING_H_

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/proc_status.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mount_flags.h"
#include "dcfs/subvolume.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"
#include "ringwork/co.h"

// The backing layer: the layering rule is that the cache (metadata_cache.h)
// and the FUSE-op layer (dir_cache_fs*.cc) never touch the backing
// filesystem directly -- they call backing.h and read the cache. This file
// is where the population policy lives, and where ctx.mounts is used for
// I/O; it does its I/O first and then records the result in ONE short
// cache transaction, never issuing a syscall inside a transaction.
//
// backing.cc is not the only code that calls dcfs::syscalls:: directly:
// file_handle.cc (resolving/opening backing objects by handle),
// device_id.cc (identifying SOURCE's filesystem) and fd.cc (the
// FileDescriptor RAII type syscalls.h itself is built on) are lower-level
// modules backing.cc is built on top of, not application logic, so they
// are peers of backing.cc rather than violations of the rule above.
// main.cc also opens --source directly, once, at startup, before any
// Context exists for backing.h's functions to take.
//
// Backing syscalls whose outcome depends on who makes them -- creating an
// object (its owner and group), removing or renaming an entry (sticky
// directories), chown, utimes, truncate, setxattr/removexattr -- are made
// with the thread's filesystem credentials switched to the FUSE caller's
// (the `caller` argument; see as_caller.h's AsCaller); everything else,
// including reaching the object by handle, runs as root.
//
// After startup no paths are used: objects are reopened from their cached
// file handles (FileHandle::Open) and children are reached with openat()
// relative to an fd on their directory. Filesystem identity always comes
// from IdentifySource (dcfs requires a kernel with FS_IOC_GETFSUUID and runs
// as root; see the project's root/kernel design decision).
namespace dcfs {

// What a SETATTR changes: the request's fields and the bits it selects
// (SetattrRequest::changes), and dcfs's own "remove privileges" marker,
// which no kernel bit stands for: the clearing of the setuid and setgid
// bits (and of what a write by the caller would clear) that a write's
// removal or a truncate by a caller without CAP_FSETID asks for.
struct AttrUpdate {
  SetattrRequest request;
  bool kill_priv = false;
  // The same marker for security.capability, which a write's removal takes away
  // where DirCacheFS::Removexattr put that off to it. (A truncate and a chown
  // of the backing do so themselves.)
  bool remove_capability = false;
  // BackingFilesystem::checks_the_requester: a truncate(2) goes with the
  // caller's own rights alone.
  bool filesystem_checks_caller = false;
  // The size is a truncate(2)'s, which leaves the times where the file has that
  // size already (xfs, btrfs; an ftruncate(2) sets them): set the same way.
  bool truncates_by_path = false;
  // The size is an ftruncate(2)'s and dcfs holds this descriptor of a writer's
  // (BackingFile::write_fd): it goes through it, which may write where a new
  // open may not, if the file became immutable since.
  absl::optional_ref<const FileDescriptor> writer = std::nullopt;
};

// The capabilities a caller holds in a user namespace of its own over an inode
// of owner `uid` and group `gid`
// (FuseRequest::CallerModeCapabilitiesOver).
using NamespacedCapabilitiesOver =
    absl::FunctionRef<CapabilitySet(uid_t uid, gid_t gid)>;

// What RecordNewChild learns about (and records for) a freshly created
// child: its nodeid, the fuse_gen of the row it now has (0 if it already
// existed -- see UpsertInode -- which a truly fresh child never does, but
// RecordNewChild does not assume that), and its fresh attributes.
struct NewChild {
  InodeId id = 0;
  uint32_t fuse_gen = 0;
  struct statx stx{};
};

// The nosuid, nodev and noexec of the mount `source_fd` (the clone's root) is
// on, from fstatvfs: the flags the dcfs mount has (russ, 2026-12-21: "yes we
// should mirror the backing's no-suid no-dev and no-exec"), read once, before
// any state is touched.
absl::StatusOr<MountFlags> SourceMountFlags(const FileDescriptor &source_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Probes the source root `source_fd` (any fd on the source directory,
// including O_PATH) for the identity Migrate() seeds a fresh cache with, and
// sets ctx.filesystem, which the start uses before InitRoot.
absl::StatusOr<RootIdentity> ProbeRoot(Context &ctx, Request &request,
                                       const FileDescriptor &source_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Looks for `object`, a row's, on SOURCE by its handle, through `source_fd`
// (not O_PATH); for StartFacts::look_at. An ESTALE does not say that it is
// gone: open_by_handle_at has that errno for every failure of the filesystem's
// decode but ENOMEM (fs/fhandle.c:do_handle_to_path, Linux v6.12 and v6.18),
// and an NFS client's is a request to the server (fs/nfs/export.c:
// nfs_fh_to_dentry), so an EIO of one that is away is among them. Nor does the
// ESTALE of the statx, of an inode the client still had.
// Pinned: CloneFactsTest.ASubvolumesHandleOfNoSubvolumeIsStale
// Pinned: NfsFactsTest.OpenByHandleWithNothingCachedOnEachVersion
// Pinned: NfsFactsTest.ADirectoryIsSearchedAsWhoSendsTheHandleOfWhatIsInIt
absl::StatusOr<ObjectNow> LookAtObject(Context &ctx, Request &request,
                                       const FileDescriptor &source_fd,
                                       const CachedObject &object)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether `child`, an entry of directory `parent`, is another filesystem's:
// the root of a btrfs subvolume, a directory with its own st_dev, or an
// automount point. No mount can be one: the backing tree is read through a
// private clone of SOURCE's mount, made in a namespace of its own, which has no
// mounts below it and gets none (CloneSource; formal/ident.tla, NoMountServed).
bool IsBoundary(const struct statx &parent, const struct statx &child);

// Why the names in the directory `fd` (O_PATH or not; `stx` its statx) are none
// that dcfs can keep, for a message, or nullopt if they are. A cache of names
// is right only where a name is the same bytes to everyone and at all times:
//  - in a case-insensitive directory (FS_CASEFOLD_FL) one entry answers to many
//    names, of which a listing gives one;
//  - in an encrypted one the names change when its key is added or removed,
//    which changes nothing that dcfs could see.
// Such a directory is served as a boundary's stub, and refused as SOURCE.
// Pinned: UnkeptNamesFactsTest.ACaseInsensitiveDirectoryHasNamesItDoesNotList
// Pinned: UnkeptNamesFactsTest.TheNamesInAnEncryptedDirectoryChangeWithItsKey
absl::StatusOr<std::optional<std::string_view>> WhyNamesCannotBeKept(
    const BackingFilesystem &filesystem, const FileDescriptor &fd,
    const struct statx &stx) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Binds a cache that Migrate() found to be the source's to its root:
// registers `source_fd` as the source filesystem's mount fd, pays the
// sync a fresh database owes (cache_state.sync_owed), and only then
// refreshes the root row's handle and attributes. `source_fd` must be a
// real (non-O_PATH) fd on the source directory: open_by_handle_at's mount
// fd argument is resolved via the kernel's non-raw fd class
// (fs/fhandle.c:get_path_anchor, Linux v6.18, named get_path_from_fd in
// v6.12), which rejects O_PATH descriptors with EBADF. Read, not pinned:
// nothing rests on it.
absl::Status InitRoot(Context &ctx, Request &request, FileDescriptor source_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The inode generation (FS_IOC_GETVERSION) of the object `opath_fd` refers
// to, whose file type is `mode & S_IFMT`. 0 means "unknown": the
// filesystem has no generations, or the object cannot be reopened to ask
// (no read permission). Only regular files and directories are asked;
// symlinks, FIFOs, sockets and devices cannot be safely reopened for an
// ioctl, so they are always 0 and recycled-inode detection does not cover
// them.
absl::StatusOr<uint64_t> ReadGeneration(const FileDescriptor &opath_fd,
                                        mode_t mode)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The same, for a coroutine.
co::Co<absl::StatusOr<uint64_t>> CoReadGeneration(
    const FileDescriptor &opath_fd, mode_t mode)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The generation of the object `fd`, whose handle is `handle`, as
// ReadGeneration says it, but with no question where the filesystem has none
// (BackingFilesystem::has_generations) or the handle holds it
// (BackingFilesystem::handle_format). The question opens the object once more,
// at which ext4 writes its superblock, once for each mount
// (fs/ext4/file.c:ext4_sample_last_mounted, Linux v6.18).
// Read, not pinned: SpinupRatchetTest.EveryAsleepWindowIsAsTheTableSays, which
// needs dcfs, counts the writes of a start.
absl::StatusOr<uint64_t> GenerationOf(const BackingFilesystem &filesystem,
                                      const FileHandle &handle,
                                      const FileDescriptor &fd, mode_t mode)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The same, for a coroutine.
co::Co<absl::StatusOr<uint64_t>> CoGenerationOf(
    const BackingFilesystem &filesystem, const FileHandle &handle,
    const FileDescriptor &fd, mode_t mode)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Out-of-band change detection (docs/design.md, the section of that name):
// if `cached` (id's cache row, as read before `fresh` was taken) is valid and
// disagrees
// with `fresh` -- a statx of the same backing object the caller already
// had in hand -- in mode, uid, gid, nlink, size, mtime or ctime, logs one
// WARNING naming the differing fields and adopts `fresh` (as RefreshAttrs
// would record it). A directory whose mtime or ctime changed additionally
// loses its negative dentries and is marked incomplete, so the next lookup
// or readdir relists it; any object whose ctime changed has its cached
// xattrs marked unknown. A time of `fresh` that is no time (a nanosecond
// field of a second or more) differs and is named alone, as "not a time",
// the atime included; the row is then left unknown, not adopted. Issues no
// syscall of its own; a no-op when
// `cached` is not valid, or when a mutation of `id` may explain the
// difference (!CanFill(ctx, snapshot, id), `snapshot` taken before
// `cached` was read).
absl::Status ReconcileAttrs(Context &ctx, CacheFill snapshot, InodeId id,
                            const CachedAttr &cached,
                            const struct statx &fresh);

// Reopens inode `id` with open(2) `flags`, after checking that the object
// reached is still the one the row describes (VerifyBackingIdentity). ESTALE
// means that the row went: another object was reached, or the handle is stale
// and the object's cached name holds it no more. Or, if MayBeGone, that the
// object has no cached name: its row stays, its attributes unknown. A stale
// handle whose name still holds the object, or cannot be checked, is EIO, the
// row kept the same way; so is an ESTALE of the root. The check's
// statx fetches every cached attribute, so a matching object is also passed
// through ReconcileAttrs.
absl::StatusOr<FileDescriptor> OpenNode(Context &ctx, Request &request,
                                        InodeId id, int flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The same for the descriptor that serves programs' opens. Where the removal of
// a held file renames it (BackingFilesystem::removal_renames_held_files), which
// the backing knows by the name that it is held by, it is opened by the name
// that the cache has, if that leads to it: so the program keeps the file when
// the name goes. If the cache has none, it first asks for the names that it has
// lost (AskForLostNames). Else by its handle.
absl::StatusOr<FileDescriptor> OpenNodeToServe(Context &ctx, Request &request,
                                               InodeId id, int flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Where the cache has no name of `id`: looks up the names that it holds as
// unknown, as after a change whose outcome it could not record, until one leads
// to `id`. Each is recorded, so none is asked for twice, and a directory that
// cannot be listed is tried once. EINTR, and nothing recorded that was not
// read, after an interrupt by a signal that ends the program
// (Interrupts::Killed); any other signal is no matter. Nor is what cannot be
// read: the open that follows tells what is wrong with the object.
absl::Status AskForLostNames(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Whether OpenNode's error `status` is of an object that may be gone: its
// handle is stale, and no name in the cache can tell. (Not one whose name still
// holds it, or could not be read: that is there, or the backing filesystem has
// failed.)
bool MayBeGone(const absl::Status &status);
// Whether the directory `dir`, a call on which answered ESTALE, is gone: its
// row is, or the directory above has its name no more, or is gone too. False
// also where that cannot be told: ESTALE alone does not say it. The client asks
// the server for each name anew, and no row changes, so this may run inside an
// open of another object.
bool IsGoneOnServer(Context &ctx, Request &request, InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Whether OpenNode's error `status` comes of a stale handle whose row it kept.
bool OfAStaleHandle(const absl::Status &status);

// Fresh attributes of `id` from the backing filesystem (STATX_BASIC_STATS
// and STATX_BTIME). Does not update the cache. Its errors are OpenNode's.
absl::StatusOr<struct statx> StatNode(Context &ctx, Request &request,
                                      InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// What a handle reaches now: a descriptor on it, its attributes, every one the
// cache stores, and its generation, 0 if that cannot be told or the inode
// number says already that it is another object than its row's.
struct ReachedObject {
  FileDescriptor fd;
  struct statx stx = {};
  uint64_t generation = 0;
};

// StatNode in three parts, of which the first and the last use the database.
// The second is system calls alone, so a request may wait for it while others
// are served.
//
//   ASSIGN_OR_RETURN(AttrsQuestion question, BeginReadAttrs(ctx, id, held));
//   absl::StatusOr<ReachedObject> answer = co_await AskAttrs(ctx, question);
//   return EndReadAttrs(ctx, std::move(question), std::move(answer));
//
// What `held` is on, if it is given, is read through that, and with no row:
// it stays open until the last part.
struct AttrsQuestion {
  InodeId id = 0;
  // From before `row` was read.
  CacheFill snapshot;
  const FileDescriptor *absl_nullable held = nullptr;
  // None of the root or with `held`.
  AttrAndHandle row;
};
absl::StatusOr<AttrsQuestion> BeginReadAttrs(
    Context &ctx, Request &request, InodeId id,
    absl::optional_ref<const FileDescriptor> held)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// (Its descriptor is none if the question has `held`.)
co::Co<absl::StatusOr<ReachedObject>> AskAttrs(Context &ctx,
                                               const AttrsQuestion &question)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// `answer` is told only if it is of the object of the question's row.
absl::StatusOr<struct statx> EndReadAttrs(Context &ctx, Request &request,
                                          AttrsQuestion question,
                                          absl::StatusOr<ReachedObject> answer)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// OpenNode with O_PATH | O_NOFOLLOW, for a coroutine.
co::Co<absl::StatusOr<FileDescriptor>> CoOpenNode(Context &ctx,
                                                  Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether the kernel may change `id` with no request, the one statement of
// it: dcfs holds it open (Context::open_files: unknown on read,
// formal/dcfs.tla's HeldUnknown); a writable open of it was outstanding
// this run and its last FORGET has not come (Context::written: a mapping
// may store); or it got its row back as a removed object in this request
// (RemovedIdentities::Reinstated); or it is a regular file (`mode`) and an
// earlier run did not record which ones its dead mount's programs may read
// (Context::files_unseen). Every record keeps its attributes
// unknown, and DirCacheFS::FreshAttr reads them, recording nothing.
bool MayStoreUnseen(const Context &ctx, InodeId id, mode_t mode);

// Whether the NFS client may change `id` when it will: a directory that may
// have a name of the client's, or a file that may have one
// (HiddenFiles::Suspect).
bool IsSuspect(const Context &ctx, InodeId id);
// Whether `name` is of the form of those: no reply lets the kernel keep it, or
// its absence.
bool MayHaveNameOfClient(const Context &ctx, std::string_view name);
// Has the names of the client's that were found in directory `dir` be unknown
// again, before a reply that may have one.
absl::Status AskAgainForNamesOfClient(Context &ctx, InodeId dir);

// Refreshes `id`'s cached attributes from the backing filesystem (StatNode
// followed by UpdateAttr). Called when CachedAttr.valid is false.
// If the kernel may store to `id` unseen (ctx.open_for_write, ctx.written),
// the fresh values are stored but stay marked unknown, in the same
// transaction (RefreshAttrsFromFd, RecordPhase3Attrs, PopulateDirectory too).
//
// A fill (see CanFill): if a mutation of `id` began, ended or is in
// flight while the statx was under way, nothing is recorded. Either way,
// if `fetched` is given it receives the statx, for the caller to answer
// from (so it never depends on the cache having recorded it).
absl::Status RefreshAttrs(Context &ctx, Request &request, InodeId id,
                          struct statx *absl_nullable fetched = nullptr)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// As RefreshAttrs, but statx's an fd the caller already has open on `id`
// (a real, non-O_PATH fd is not required -- AT_EMPTY_PATH works on O_PATH
// too) instead of reopening it via OpenNode. Used by DirCacheFS::Release
// when the open being released was writable, to pick up the passthrough
// writes' effect on size/mtime/etc. before the fd closes.
absl::Status RefreshAttrsFromFd(Context &ctx, Request &request, InodeId id,
                                const FileDescriptor &fd,
                                struct statx *absl_nullable fetched = nullptr)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// --- A mutation's phase 3 (row F1513) ----------------------------------------
//
// A mutation's phase 3 is one transaction (russ, 2026-12-13, row F1513;
// formal/dcfs.tla's Phase3OneCommit). Every backing read it needs comes
// first, with the mutation in flight, so that no write of another request
// can come between a read and its record unseen; then one transaction
// records the names and, under Mutation::Owns, what was read, each record
// a step of its own (Phase3Step); then the caller ends the mutation, and
// changes its in-memory state only once the transaction has committed.

// The statx of `id` for its mutation's phase 3, with the mutation in
// flight: through `fd` if given (any descriptor on `id`, O_PATH included),
// else StatNode. Records nothing (RecordPhase3Attrs does). Model: the
// mutations' dstat steps (C_dstat, U_dstat, R_dstat, R_estat, A_dstat).
// As RefreshAttrsFromFd, with the statx the caller made after taking
// `snapshot` (BeginFill): DirCacheFS::ReconcileWritten's, read through
// the held descriptor, so that recording it costs no second statx.
absl::Status FillAttrsFromStatx(Context &ctx, InodeId id, CacheFill snapshot,
                                const struct statx &stx);

absl::StatusOr<struct statx> ReadPhase3Attrs(
    Context &ctx, Request &request, InodeId id,
    absl::optional_ref<const FileDescriptor> fd = std::nullopt)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Inside a mutation's phase-3 transaction: `stx` (ReadPhase3Attrs') as
// `id`'s attributes, if `mutation` Owns `id` (as WriteAttrs: kept unknown
// while MayStoreUnseen, or with no link left); else nothing, and they
// stay unknown, as phase 1 left them (another mutation of `id` overlapped
// this one, and `stx` may predate its change). Model: Phase3DAttrs under
// Owned.
absl::Status RecordPhase3Attrs(Context &ctx, const Mutation &mutation,
                               InodeId id, const struct statx &stx);

// Xattr `name` of `id` for its mutation's phase 3, with the mutation in
// flight, as RefreshXattr reads it (through `open_fd` if given), recording
// nothing: its value, or nullopt if it does not exist. ERANGE: it changed
// between its sizing and its read.
absl::StatusOr<std::optional<std::string>> ReadPhase3Xattr(
    Context &ctx, Request &request, InodeId id, std::string_view name,
    absl::optional_ref<const FileDescriptor> open_fd = std::nullopt)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Inside a mutation's phase-3 transaction: `value` (ReadPhase3Xattr's) as
// xattr `name` of `id`, present or absent, if `mutation` Owns `id`.
absl::Status RecordPhase3Xattr(Context &ctx, const Mutation &mutation,
                               InodeId id, std::string_view name,
                               const std::optional<std::string> &value);

// Logs a failure to record a backing change that happened (`op` names the
// request): the record stays unknown (phase 1). NotFound (the row is gone,
// invalidated meanwhile: nothing to record) is not logged. Once a
// mutation's backing change has happened (phase 2 succeeded), a failure of
// its bookkeeping must not be replied as the operation failing
// (audit-races F7): the caller would believe nothing happened, and the
// kernel would keep its old dentries.
void LogPhase3Failure(std::string_view op, const absl::Status &status);

// Whether LogPhase3Failure logs `status`: a failure, but not NotFound.
bool IsPhase3Failure(const absl::Status &status);

// Whether a warning that dcfs served something uncached may be logged now,
// by the one limit for the whole daemon (kUncachedWarningInterval, by
// Context::now); true counts it as logged.
bool MayWarnUncached(Context &ctx);
// The same, by a limit of its own, of a warning that a request was answered
// though the backing could not be read: it holds back no line of a cache that
// fails.
bool MayWarnUnread(Context &ctx);

// Logs `status`, if a failure, as a warning about `id` under that limit; `what`
// is what failed and what follows from it.
void WarnUncached(Context &ctx, InodeId id, const absl::Status &status,
                  std::string_view what);

// A request that read `what` of `id` from the backing answers with it,
// whether or not the cache could record it (`recorded`, the fill's status):
// an error would be worse for the caller than a miss at the next request
// (docs/rules/design/error-worse-than-miss.md). After a failure, reports it
// (ProtocolEvents::AnsweredUnrecorded; an ERROR under MayWarnUncached).
// Invariant: a fill that failed left the record unknown, never wrong (its
// transaction is undone whole).
void AnswerUnrecorded(Context &ctx, InodeId id, std::string_view what,
                      const absl::Status &recorded);

// One step of a mutation's phase-3 transaction (inside it): a failure is
// undone alone and logged (LogPhase3Failure), and OK returned. `step` must
// be atomic: one statement, or one call whose writes run in a Transaction
// of their own (a savepoint here), as every metadata cache write does. A
// failure that rolled the whole transaction back (SQLITE_FULL, an I/O error,
// RAISE(ROLLBACK): https://sqlite.org/lang_transaction.html, "Response To
// Errors Within A Transaction") is returned, not logged: phase 3 stops and
// records nothing (the model's CRecFailed, U3Failed, R3Failed, A3Failed).
absl::Status Phase3Step(Context &ctx, std::string_view op,
                        absl::FunctionRef<absl::Status()> step);

// `id`'s attributes from `fd`, a descriptor dcfs holds on an inode the
// kernel may change unseen (the shared backing descriptor of its opens,
// through which it may read or write, or a written file's held O_PATH
// one), recording nothing: its row is unknown from the cold open
// (cache::HoldInode) or the writable open's phase 1 until its last release
// or last FORGET (DirCacheFS::Release, ReconcileWritten), so a record
// would store values marked unknown that nothing reads as current
// (formal/dcfs_atime.tla: HeldRead, WritingFill). The inode is pinned, so
// the statx needs no disk access.
absl::StatusOr<struct statx> ReadAttrsFromFd(Context &ctx, Request &request,
                                             InodeId id,
                                             const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Tells the protocol events of such a read, which gave `stx`.
void NoteHeldAttrsRead(Context &ctx, InodeId id, const struct statx &stx);

// The last release's record (formal/dcfs_atime.tla, HeldFill): `id`'s
// attributes from `fd`, the descriptor of its opens, which no kernel file
// holds any more, so the statx sees every read and write the kernel made
// through passthrough. The caller has ended the hold (Context::open_files
// no longer has `id`). In one transaction: the attributes (as WriteAttrs:
// kept unknown while MayStoreUnseen, or with no link left) if CanFill
// holds for the snapshot taken before the statx, else the attributes
// marked unknown; unless the statx is what the cold open copied into the
// held_inodes row (ReleaseClean: then nothing else), the row dirty, atime
// only, with a guard touch
// (MarkAtimeDirty: the backing filesystem writes the access time back
// lazily, so only a later sync point's syncfs makes it durable); and the
// held_inodes row deleted (cache::EndHold). A failed statx records the
// attributes unknown in that transaction (`fetched` says so). An error is a
// record that did not commit: the hold did not end. `fetched`, if given,
// receives the statx. No row (a removed object, or one invalidated
// meanwhile): nothing recorded. `written`: `id` was written during this run
// and the kernel has not forgotten it (DirCacheFS::written_, which the
// caller owns): then the row is marked and the held_inodes row stays, its
// written hold, which the kernel's last FORGET ends (row F3014). With
// `xattrs` too (a written file that is no removed record: the caller
// knows), its xattr set, read after the statx (ReadReleasedXattrs; none
// when the statx failed or found no link) and recorded in the same
// transaction (FillXattrs, a savepoint in it, under the same snapshot:
// formal/dcfs_atime.tla, HeldFill's "in the same record"); a record of
// them that fails fails the transaction, as any part of it does. `end_hold`
// takes `id` out of Context::open_files, once the backing has been read: false
// if the file has another open by then, and then nothing is recorded.
absl::Status FillReleasedAttrs(Context &ctx, Request &request, InodeId id,
                               const FileDescriptor &fd, bool written,
                               bool xattrs, absl::FunctionRef<bool()> end_hold,
                               struct statx *absl_nullable fetched = nullptr)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// How ReadFile and WriteFile move the bytes (docs/design.md, "A count short of
// what was asked", says why each). kBuffered loops for a read, up to EOF or an
// error, and makes one call for a write, whose count is returned as it is.
// kWriteback, a write alone, is all of `buf` or the error. kDirect, for an
// O_DIRECT descriptor, makes one call through a buffer aligned for any block
// device, and returns a short transfer as it is.
enum class FileIo { kBuffered, kWriteback, kDirect };

// Reads up to `size` bytes at `offset` from `fd`. The caller is the declined
// path's DirCacheFS::Read, used when the kernel registered no passthrough for
// this open; it gets `fd` from DirCacheFS::IoFd. `fd` is not reopened here:
// the caller already has it open and identity-verified.
absl::StatusOr<std::string> ReadFile(const FileDescriptor &fd, size_t size,
                                     off_t offset, FileIo io)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Has the kernel start reading `size` bytes at `offset` of `fd`'s file into the
// page cache (posix_fadvise(2), POSIX_FADV_WILLNEED). Does not wait for them,
// but may for the file system's metadata that says where they are.
absl::Status ReadAhead(const FileDescriptor &fd, size_t size, off_t offset)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// As ReadFile, for the write side: writes `buf` to `fd` at `offset`. The
// caller is the declined path's DirCacheFS::Write, which gets `fd` from
// DirCacheFS::IoFd; with passthrough the kernel writes through its own
// backing file and this is never called. Returns the number of bytes
// written, which may be fewer than `buf` has, but not with kWriteback (FileIo).
// It writes at `offset`
// even through an O_APPEND `fd` (an append-only file: see WriteAt). Runs as
// the caller keeping CAP_FSETID (as_caller.h:AsCallerKeepingCapFsetid), so it
// removes no setuid or setgid itself: the SETATTR before it did. `mutation`, as
// of the two below, is that of the file that is written.
absl::StatusOr<size_t> WriteFile(const Mutation &mutation,
                                 const Credentials &caller,
                                 const FileDescriptor &fd,
                                 std::span<const char> buf, off_t offset,
                                 FileIo io)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// fallocate(2) on `fd` (as ReadFile/WriteFile, an already-open, identity
// verified real fd -- DirCacheFS::Fallocate's shared per-inode backing fd).
// Runs as the caller keeping CAP_FSETID, as WriteFile does.
absl::Status FallocateFd(const Mutation &mutation, const Credentials &caller,
                         const FileDescriptor &fd, int mode, off_t offset,
                         off_t length)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// lseek(2) of a real fd (DirCacheFS::Lseek): the offset the backing
// filesystem answers for SEEK_DATA and SEEK_HOLE (ENXIO when no data follows
// `offset`, EINVAL for an `offset` past the end where the filesystem says so),
// or any other whence it knows, as it answers them. The fd's own position
// moves; dcfs reads and writes at explicit offsets and passthrough I/O
// carries its own, so nothing depends on it.
absl::StatusOr<off_t> LseekFd(const FileDescriptor &fd, off_t offset,
                              int whence)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// copy_file_range(2) between two such fds (DirCacheFS::CopyFileRange, step
// 23.4): the backing filesystem's own copy, which on btrfs and xfs shares
// the extents (a reflink) where it can. Returns how many bytes it copied.
// Runs as the caller keeping CAP_FSETID, as WriteFile does.
absl::StatusOr<size_t> CopyFileRangeFd(
    const Mutation &mutation, const Credentials &caller,
    const FileDescriptor &fd_in, off_t off_in, const FileDescriptor &fd_out,
    off_t off_out, size_t len, unsigned int flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// A file registered with the kernel for passthrough, by the id it gave
// (fs/fuse/backing.c:fuse_backing_open, Linux v7.3-rc7). The registration ends
// with it, once: a reply may say the id of one that is there, and there is none
// that the kernel did not give.
// Pinned: BackingCallsFactsTest.FusePassthroughRegistersRegularFilesOnly
class BackingId {
 public:
  // Registers `backing` on `device`, the FUSE device, which outlives the result
  // (FUSE_DEV_IOC_BACKING_OPEN): or the kernel's errno.
  static absl::StatusOr<BackingId> Register(const FileDescriptor &device,
                                            const FileDescriptor &backing);

  BackingId(BackingId &&other) noexcept;
  BackingId &operator=(BackingId &&other) = delete;
  BackingId(const BackingId &) = delete;
  BackingId &operator=(const BackingId &) = delete;
  // Ends the registration (FUSE_DEV_IOC_BACKING_CLOSE;
  // fs/fuse/backing.c:fuse_backing_close). A failure is logged at ERROR, as
  // libfuse 3.18.2's fuse_passthrough_close logged it.
  // Pinned: FusePassthroughFactsTest.AnOpenGoesOnAfterItsRegistrationEnds
  ~BackingId();

  int32_t value() const { return value_; }

 private:
  BackingId(const FileDescriptor &device, int32_t value)
      : device_(device), value_(value) {}

  const FileDescriptor &device_;
  int32_t value_;
  bool moved_from_ = false;
};

// The ioctls DirCacheFS::Ioctl forwards (step 23.4), on a real fd on the
// object: `cmd` with `in` as its input and an output buffer of `out_size`
// bytes (zeroed first), which it returns. Only for the allowlist in
// dir_cache_fs.cc, whose arguments are plain buffers (no pointers), and only
// for one that changes nothing.
absl::StatusOr<std::string> IoctlFd(const FileDescriptor &fd, unsigned int cmd,
                                    std::string_view in, size_t out_size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// An ioctl that changes the object, under its `mutation`, as `caller`
// (AsCaller): for FS_IOC_FSSETXATTR, whose checks the backing filesystem makes
// on the caller's capabilities beyond those the kernel made on the FUSE side
// (xfs's keeps setuid only for CAP_FSETID; a uid-0 caller keeps the daemon's:
// F1471). FS_IOC_SETFLAGS goes through FlagsSetFd. `fd` is opened before, by
// root, as for the other calls on a descriptor.
absl::StatusOr<std::string> IoctlFd(const Mutation &mutation,
                                    const Credentials &caller,
                                    const FileDescriptor &fd, unsigned int cmd,
                                    std::string_view in, size_t out_size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// IoctlFd of FS_IOC_SETFLAGS as `caller`, with CAP_SYS_RESOURCE only if
// `caller.capabilities` holds it, root included: only the backing checks it,
// for ext4's journal-data flag (fs/ext4/ioctl.c:ext4_ioctl_setflags (Linux
// v7.3-rc7)). Root keeps the daemon's others, for the backing's repeat of
// the ownership and immutable checks the kernel made on the FUSE side,
// which overlayfs passes with its mounter's credentials inside a caller whose
// /proc shows none (docs/design.md, "Caller credentials";
// overlay_over_dcfs_test.cc:AnUpperOnDcfsTakesFileFlagsAsOnTheDisk).
// Read, not pinned: the backing makes whatever check ext4 has on the
// caller's credentials, and its answer reaches the caller as it does natively.
absl::StatusOr<std::string> FlagsSetFd(const Mutation &mutation,
                                       const Credentials &caller,
                                       const FileDescriptor &fd,
                                       std::string_view in, size_t out_size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// What a forwarded ioctl answered: `result`, 0 or the backing's -errno, and
// the output buffer as the backing filesystem left it, or of a label the bytes
// of it that it wrote. A filesystem may have written it on a failure too (btrfs
// copies FITRIM's range back before it returns btrfs_trim_fs's error,
// fs/btrfs/ioctl.c:btrfs_ioctl_fitrim, Linux v7.3-rc7). Read, not pinned:
// nothing rests on it
struct IoctlAnswer {
  int result = 0;
  std::string out;
};

// IoctlFd as `caller`, with the capabilities /proc shows for it whatever
// its uid, root's included (FuseRequest::CallerWithItsCapabilities), for
// FITRIM and the label ioctls: their one check is the caller's
// CAP_SYS_ADMIN, which the kernel does not make on the FUSE side
// (fs/fuse/ioctl.c:fuse_do_ioctl), so a root that dropped it must not trim
// or relabel with the daemon's. The backing's failure is an answer, with
// its buffer; an error Status is dcfs's own (the switch).
// Pinned: FuseCheckedCapabilityFactsTest.FitrimAndSetLabelReachTheServer
absl::StatusOr<IoctlAnswer> FilesystemIoctlFd(const Credentials &caller,
                                              const FileDescriptor &fd,
                                              unsigned int cmd,
                                              std::string_view in,
                                              size_t out_size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// F1442: FS_IOC_SHUTDOWN of the filesystem of `fd` as `caller`, with its
// capabilities as FilesystemIoctlFd's are (CAP_SYS_ADMIN is the one check,
// which FUSE does not make: fs/ext4/ioctl.c:ext4_ioctl_shutdown,
// fs/xfs/xfs_ioctl.c:xfs_file_ioctl, fs/btrfs/ioctl.c:btrfs_ioctl_shutdown,
// Linux v7.3-rc7), with `flag`, or with a null pointer for a flag the
// caller's memory did not give: each filesystem checks the capability
// before it reads the flag and stops nothing on a pointer it cannot read,
// so it answers as it does natively for a bad pointer. The backing's answer:
// 0 or its -errno; an error Status is dcfs's own (the switch).
// Pinned: StoppedFilesystemFactsTest.TheCapabilityIsCheckedBeforeTheFlagIsRead, FuseShutdownFactsTest.TheServerGetsOnlyThePointerAndReadsTheFlagThere
absl::StatusOr<int> StopFilesystemFd(const Credentials &caller,
                                     const FileDescriptor &fd,
                                     std::optional<uint32_t> flag)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// An unnamed regular file in the already-open directory `parent_fd`
// (openat(".", O_TMPFILE | O_RDWR), plus O_EXCL if `flags` has it, which
// makes it unlinkable), as `caller` (its owner, group, umask and default
// ACL rules as for a create; see MkdirAt). Always O_RDWR, whatever the
// caller asked for: the descriptor becomes the file's one shared backing
// file (BackingFile), and creating the file needs no
// permission on it.
absl::StatusOr<FileDescriptor> TmpfileAt(Context &ctx, Request &request,
                                         const Credentials &caller,
                                         const FileDescriptor &parent_fd,
                                         int flags, mode_t mode)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Records the unnamed file `fd` (from TmpfileAt) as a row
// (DirCacheFS::Tmpfile): probed as RecordNewChild probes a new child
// (statx, handle, generation, xattrs), in one transaction: UpsertInode,
// its xattrs, MarkDirty, and its attributes left unknown (it is open for
// writing, and its link count is 0). No dentry: it has no name, until a
// link gives it one (DirCacheFS::Link, recorded by RecordNewLink).
absl::StatusOr<NewChild> RecordTmpfile(Context &ctx, Request &request,
                                       const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether the source's filesystem lets `caller` do `mode` (R_OK, W_OK, X_OK)
// with `fd`'s object, or `id`'s: asked as the caller (AsCaller), of an NFS
// client, which asks the server and remembers the answer for these credentials
// (fs/nfs/dir.c:nfs_do_access). EACCES if not.
// Pinned: NfsFactsTest.AccessThroughADescriptorIsTheServersAnswerForTheCaller
absl::Status AccessFdAs(const Credentials &caller, const FileDescriptor &fd,
                        int mode)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::Status AccessAs(Context &ctx, Request &request, const Credentials &caller,
                      InodeId id, int mode,
                      absl::optional_ref<const FileDescriptor> open_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Says once, at ERROR, that the server refuses root (`status` is EACCES of
// something that dcfs did as root), as root_squash makes it.
void NoteIfRootIsRefused(Context &ctx, const absl::Status &status);

// What close(2) of a program's descriptor of `fd`'s file does on the backing
// filesystem (BackingFilesystem::flushes_at_close): a dup of `fd`, which has to
// be open for writing, is closed, and its error is the answer.
absl::Status FlushFd(const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// fsync(2) (datasync false) or fdatasync(2) (true) on `fd`. Backing
// durability is the backing filesystem's own job; this simply passes the
// request through.
absl::Status FsyncFd(const FileDescriptor &fd, bool datasync)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// As FsyncFd, for a directory: opens `id` O_RDONLY|O_DIRECTORY via OpenNode
// (a plain read is enough; fsync needs no write access) and syncs it. dcfs
// tracks no separate directory state that would need flushing first.
absl::Status FsyncDir(Context &ctx, Request &request, InodeId id, bool datasync)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The target of symlink `id`, read from the backing filesystem, in three parts:
//
//   ASSIGN_OR_RETURN(SymlinkQuestion question, BeginReadSymlink(ctx, id));
//   SymlinkAnswer answer = co_await AskSymlink(ctx, question);
//   return EndReadSymlink(ctx, std::move(question), std::move(answer));
//
// The first and the last use the database. The second is system calls alone, so
// a request may wait for it while others are served.
struct SymlinkQuestion {
  InodeId id = 0;
  // From before `row` was read.
  CacheFill snapshot;
  AttrAndHandle row;
};
struct SymlinkAnswer {
  absl::StatusOr<ReachedObject> reached;
  // Says nothing if nothing was reached.
  absl::StatusOr<std::string> target;
};
absl::StatusOr<SymlinkQuestion> BeginReadSymlink(Context &ctx, Request &request,
                                                 InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
co::Co<SymlinkAnswer> AskSymlink(Context &ctx, const SymlinkQuestion &question)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// `answer` is told only if it is of the object of the question's row.
absl::StatusOr<std::string> EndReadSymlink(Context &ctx, Request &request,
                                           SymlinkQuestion question,
                                           SymlinkAnswer answer)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// What a getxattr(2) or listxattr(2) answered: the length of the value or of
// the list, and its bytes unless the call only asked for the length (size 0).
// The list is the names, NUL-terminated, back to back, in the backing
// filesystem's order.
struct XattrBytes {
  size_t length = 0;
  std::string bytes = {};
};

// The bytes of a listxattr(2) answer for `names`: sorted, each followed by a
// NUL.
std::string XattrListBytes(std::vector<std::string> names);

// All extended attributes of `id` as (name, value), read from the backing
// filesystem; empty if the filesystem does not support xattrs. The list and
// each value are sized once and read once: ERANGE if one grew in between
// (getxattr(2), listxattr(2)), which the callers answer for.
co::Co<absl::StatusOr<std::vector<std::pair<std::string, std::string>>>>
ReadXattrs(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The same with blocking calls through `fd`, any descriptor on the object
// (O_PATH included):
// DirCacheFS::Release's read of a written file's xattrs through the shared
// descriptor, which reopens nothing.
absl::StatusOr<std::vector<std::pair<std::string, std::string>>> ReadXattrs(
    Context &ctx, Request &request, const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The last release's read of written file `id`'s whole xattr set through
// `fd` (row F3014: while the disk is up, so that no request after it reads
// the backing), for the release's record (FillXattrs), when it can learn
// something: nullopt, with no read, while a dead connection keeps `id` (no
// fill records then: CanFillXattrs) or once the set is recorded whole
// (XattrsRecordedWhole: the read is made once, not at every later last
// release, which may come long after the disk was last used); nullopt too
// when the read fails (logged: ERANGE is a list or value that grew between
// its sizing and its read), which leaves the set as it is, for the next
// last release to read again. formal/dcfs_atime.tla, ReleaseCap.
std::optional<std::vector<std::pair<std::string, std::string>>>
ReadReleasedXattrs(Context &ctx, Request &request, InodeId id,
                   const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Refreshes `id`'s cached xattr set from the backing filesystem (ReadXattrs
// followed by FillXattrs, as a fill: see CanFill). Called when
// the cached set is unknown (ListXattrs returned nullopt). ERANGE if the
// backing changed between its sizing and its read, which records nothing and
// leaves the set unknown.
absl::Status RefreshXattrs(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The names of `id`'s xattrs for `caller`'s listxattr(2) that offers a
// buffer of `size` bytes (0: only the length), from one call on the backing
// filesystem with that size, made as `caller` (AsCaller) on an O_PATH
// descriptor root opens: what DirCacheFS asks when RefreshXattrs got
// ERANGE, and for a caller the backing filesystem may list fewer names than
// root (trusted.*). A list longer than `size` is ERANGE, as it is natively
// (listxattr(2): the program asks again, with a bigger buffer); no retry
// here. Empty on a filesystem without xattrs. Records nothing.
co::Co<absl::StatusOr<XattrBytes>> ListXattrsSized(Context &ctx,
                                                   Request &request,
                                                   const Credentials &caller,
                                                   InodeId id, size_t size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Reads xattr `name` of `id` from the backing filesystem and records it in
// the cache as present or absent (CachedSetXattr/RemoveXattr), resolving
// just that one name; returns what it read (nullopt: absent, including on
// a filesystem without xattrs). Reads through `open_fd` if given (any fd
// on `id`, O_PATH included), else through an O_PATH OpenNode. Used when
// the cached state of `name` is unknown, and by phase 3 of the mutations
// that change `name` as a side effect (DirCacheFS's side-effect xattrs).
// The value is read whole, sized once and read once: ERANGE if it grew in
// between, which the callers log, leaving `name` unknown.
co::Co<absl::StatusOr<std::optional<std::string>>> RefreshXattr(
    Context &ctx, Request &request, InodeId id, std::string_view name,
    absl::optional_ref<const FileDescriptor> open_fd = std::nullopt)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Xattr `name` of `id` for a client's getxattr(2) that offers a buffer of
// `size` bytes (0: only the length), from one call on the backing filesystem
// with that size: what DirCacheFS asks when RefreshXattr got ERANGE. Nullopt
// if it does not exist, as RefreshXattr. A value longer than `size` is
// ERANGE, as it is natively; no retry here. Records nothing.
co::Co<absl::StatusOr<std::optional<XattrBytes>>> ReadXattrSized(
    Context &ctx, Request &request, InodeId id, std::string_view name,
    size_t size,
    absl::optional_ref<const FileDescriptor> open_fd = std::nullopt)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The derived ones (BackingFilesystem::derived_xattrs) that `fd`'s object
// lists: none where the filesystem has no xattrs at all.
absl::StatusOr<std::vector<std::string>> DerivedXattrNames(
    const BackingFilesystem &filesystem, const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Context::unsupported_xattrs by what a getxattr of `fd`'s object, the root,
// says of each kind. A kind without a handler is known by its bare prefix, from
// memory (fs/xattr.c:xattr_resolve_name). An NFS client has a handler for what
// its server may lack, so there a name of each kind is asked for; of security.*
// only the capability, as the others are each their own.
// Pinned: BackingCallsFactsTest.ABarePrefixTellsWhetherXattrsHaveAHandler
absl::StatusOr<std::vector<std::string>> UnsupportedXattrs(
    const BackingFilesystem &filesystem, const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether objects of the source have POSIX ACLs, by
// Context::unsupported_xattrs.
bool HasPosixAcls(const Context &ctx);

// The errno of a getxattr of `name` that no object of the source has, whatever
// the object: EOPNOTSUPP where the filesystem has no handler for it, EINVAL for
// a bare prefix that it has one for, and 0 for a name that an object may have.
// Asks the source's root: KnownErrnoWithoutXattrHandler says first whether that
// is needed.
co::Co<absl::StatusOr<int>> ErrnoWithoutXattrHandler(Context &ctx,
                                                     std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The same of the names in common use, of which Context::unsupported_xattrs
// says it, and nullopt of any other.
std::optional<int> KnownErrnoWithoutXattrHandler(const Context &ctx,
                                                 std::string_view name);

// As ReadXattrSized, of a derived one (BackingFilesystem::derived_xattrs), with
// the backing's own error where there is none, ENODATA or EOPNOTSUPP, or where
// it refuses `caller`.
co::Co<absl::StatusOr<XattrBytes>> ReadDerivedXattr(
    Context &ctx, Request &request, const Credentials &caller, InodeId id,
    std::string_view name, size_t size,
    absl::optional_ref<const FileDescriptor> open_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Xattr `name` of `id` for a client's getxattr(2) that offers `size` bytes,
// the cache not knowing it: RefreshXattr (sized once, read once, recorded),
// answered with the whole value; if that gets ERANGE (the value changed
// between its sizing and its read) nothing is recorded and the client's own
// request goes to the backing once, as ReadXattrSized. Nullopt if it does not
// exist. The caller checks the value against `size`.
co::Co<absl::StatusOr<std::optional<XattrBytes>>> ResolveXattrForClient(
    Context &ctx, Request &request, InodeId id, std::string_view name,
    size_t size,
    absl::optional_ref<const FileDescriptor> open_fd = std::nullopt)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// What the backing filesystem stores under an xattr's name right after a
// successful setxattr, read back through the same object: its value,
// nullopt if it stored nothing, or the read-back's own error. The two can
// differ: e.g. ext4 (like xfs and btrfs) stores a system.posix_acl_access
// ACL that is exactly equivalent to the file mode as no xattr at all, and
// only updates the mode (posix_acl_update_mode).
using XattrReadBack = absl::StatusOr<std::optional<std::string>>;

// Applies setxattr(2)/removexattr(2) for `id` -- phase 2 of
// DirCacheFS::Setxattr/Removexattr's write-through rule, run between their
// own ForgetXattr (phase 1) and CachedSetXattr/RemoveXattr (phase
// 3); does not touch the cache. If `open_fd` is given (an already-open,
// identity-verified fd on `id`, e.g. DirCacheFS's shared per-inode backing
// fd), it is used directly -- any access mode works, fsetxattr/fremovexattr
// need no particular open mode on the fd. Otherwise: a regular file or
// directory is reopened via /proc (ReopenFd); a symlink or
// other special file -- which cannot be safely reopened for a real fd, and
// which fsetxattr/fremovexattr reject as an O_PATH fd regardless -- goes
// through SetXattrOPath/RemoveXattrOPath instead, following the magic
// link the same way the reads of xattrs do. The kernel itself rejects a
// "user." xattr on a symlink or special file with EPERM; that happens inside
// the real syscall here and needs no special casing.
//
// The setxattr/removexattr itself runs as `caller` (AsCaller): the kernel
// checks the user.* write permission and, for an access ACL, clears setgid
// from the mode for a caller outside the file's group without CAP_FSETID
// over it, by the caller's credentials; that set has CAP_FSETID exactly
// where `caller.cap_fsetid_wrt_inode` says the caller holds it, root
// included. Reaching the object and the read-back run as root.
//
// SetXattr's error is the setxattr's; on success it returns the read-back
// (see XattrReadBack), which phase 3 records instead of `value`.
absl::StatusOr<XattrReadBack> SetXattr(
    Context &ctx, Request &request, const Mutation &mutation,
    const Credentials &caller, InodeId id, std::string_view name,
    std::string_view value, int flags,
    absl::optional_ref<const FileDescriptor> open_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::Status RemoveXattr(Context &ctx, Request &request,
                         const Mutation &mutation, const Credentials &caller,
                         InodeId id, std::string_view name,
                         absl::optional_ref<const FileDescriptor> open_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The statvfs of the source's filesystem, which every object dcfs serves is
// on, from its mount fd.
co::Co<absl::StatusOr<struct statvfs>> StatFilesystem(Context &ctx,
                                                      Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// What a population of a directory did.
struct Populated {
  // Whether what it read was recorded (and the directory is now complete,
  // unless it `waits`): only if no mutation of the directory began, ended or is
  // in flight during the I/O and nothing cleared its completeness meanwhile
  // (CanFill).
  bool cached = false;
  // Whether there may be names after those that it read.
  bool waits = false;
};
// Reads the next part of `dir`'s names on the backing filesystem, one
// getdents64 (ReadPart), and records them, those that the cache does not know
// as unknown: it probes none. If names may be left, its place waits for the
// next population of `dir` (Context::interrupted_readings). It moves no access
// time there: a program's READDIR is stamped in the cache
// (DirCacheFS::StampAtime), and nothing else that lists would natively move
// one.
absl::StatusOr<Populated> PopulateDirectory(Context &ctx, Request &request,
                                            InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// A readdir's first steps (formal/dcfs.tla, RDFrom and ReaddirStep): whether
// every name of `dir` has a row (ChildrenComplete, the list check); if not, one
// population and the check again. OK once each has one, though some may be
// unknown; EAGAIN if another request kept the population from being recorded
// (not populated again). False if names are left to read: each one read has its
// row.
absl::StatusOr<bool> ListUntilComplete(Context &ctx, Request &request,
                                       InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The epoch of `dir` if the reading of its names, begun at that, waits for the
// next request: each name that it has come to has its row.
absl::StatusOr<std::optional<int64_t>> ReadingWaits(Context &ctx, InodeId dir);

// Looks `name` up in `parent`, resolving it from the backing filesystem if
// the cache cannot answer: by ResolveName, which reads that name alone. It
// never lists `parent`. A name longer than ctx.name_max is resolved whatever
// the cache holds; the backing's ENAMETOOLONG is returned and recorded
// nowhere (docs/design.md, "Name limits are the
// backing's"; pjdfstest chmod/02.t). Never returns kUnknown. A refused boundary
// is kRefused with its stub; if its stub could not be recorded (a concurrent
// mutation of `parent` kept the probe from recording anything),
// EAGAIN.
//
// Every object it records is checked against the backing inode numbers
// reserved for stubs (>= 2^63): one in that range fails the lookup (and
// the listing that met it) with ENOTSUP, logged at ERROR.
absl::StatusOr<LookupResult> LookupOrPopulate(Context &ctx, Request &request,
                                              InodeId parent,
                                              std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// A name as the backing lists it.
struct BackingDirent {
  std::string name;
  uint64_t ino = 0;
  mode_t type = 0;  // S_IFMT's bits; 0 if the listing does not say
  off_t next = 0;   // the offset after it
};
// The names in directory `id` from offset `off` on, "." and ".." among them, as
// many as one getdents64 into `size` bytes gives; none at the end.
absl::StatusOr<std::vector<BackingDirent>> ReadDirectoryFrom(
    Context &ctx, Request &request, InodeId id, off_t off, size_t size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Before anything of directory `id` is served or recorded for a request: if
// nothing is known yet, finds out whether it is at or below a name of
// mountpoints= (Context::mountpoints), asking the backing for its way to
// the root where the cache has none. If not, it is known to be outside from
// here on. No directory, or none of these names: nothing. If that fails, or its
// attributes cannot be recorded, an error, and it is taken for one that is
// below, so that nothing is recorded, until a later call for it succeeds.
absl::Status LookAtSide(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The directory containing directory `dir` (the root is its own parent).
// From the cache when `dir`'s own dentry is cached present; otherwise
// resolved from the backing filesystem: `dir`'s ".." is opened and
// identified (handle, inode number, generation), and found among -- or,
// if it has none, added to -- the cached rows (not linked into its own
// parent: nothing here knows its name). NotFound only if `dir` has no row.
// `interruption_point`, if any, comes before the backing reads: there,
// EINTR and nothing recorded, for a listing that has entries to reply.
absl::StatusOr<InodeId> ParentOf(
    Context &ctx, Request &request, InodeId dir,
    std::optional<InterruptionPoint> interruption_point = std::nullopt)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Makes the row of the object that `id`, a derived nodeid with no row, names:
// an NFS client's handle outlives the cache
// (docs/plan/phases/14-identity-from-backing-fs.md). Whatever object has the
// inode number now is found, so the caller replies its generation, for the
// kernel to compare with the handle's. ESTALE if there is none, or if it is
// SOURCE's root or a directory outside SOURCE. Whether a file is outside
// cannot be told: nothing is recorded of it until the cache has a name for it
// (Context::unnamed_rows), unless SOURCE is the whole filesystem. `proc` is for
// OpenUnmapped.
absl::Status RecordByNumber(Context &ctx, Request &request, const ProcDir &proc,
                            InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The decode of a subvolume stub's nodeid (an NFS handle's LOOKUP(nodeid,
// "."); formal/ident.tla, DotLookup; the plan's slice S5b): the btrfs handle
// of tree `id` - 2^63's root directory (objectid 256, generation 0) is
// opened through the clone, and its subvolume is answered only if it lies
// below SOURCE with no other subvolume between (Below, OnlySourceDecoded).
// ESTALE for any other: none of that tree id (deleted, or off btrfs),
// outside SOURCE, nested in another subvolume, or the one SOURCE is in. A
// failure to read (EMFILE, ENOMEM, EIO) is returned as it is: it is no
// evidence that the subvolume is gone.
struct FoundSubvolume {
  SubvolumeIdentity identity;  // `id` and the generation of its uuid
  ReplyAttr attr;              // the stub's: its root's statx, as SetRefused's
  FileDescriptor holder;       // O_PATH, the directory holding its root,
                               // on SOURCE's own st_dev
};
// `id` is a subvolume stub's (IsSubvolumeStub).
absl::StatusOr<FoundSubvolume> FindSubvolume(Context &ctx, Request &request,
                                             InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The directory holding subvolume stub `id` (its ".."), found by
// FindSubvolume and identified and recorded as ParentOf records one.
absl::StatusOr<InodeId> SubvolumeParent(Context &ctx, Request &request,
                                        InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Probes just `name` in `parent` on the backing filesystem (as
// PopulateDirectory probes each child) and records it as present, absent
// or refused -- a fill (see CanFill): nothing is recorded about
// `parent`'s dentry if a mutation of `parent` ran concurrently. Returns
// kFound, kNegative or kRefused (with its stub, or 0 if nothing could be
// recorded). Used for an unknown name in an otherwise complete listing
// (audit F7).
absl::StatusOr<LookupResult> ResolveName(Context &ctx, Request &request,
                                         InodeId parent, std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// What ResolveNames found.
struct ResolvedNames {
  // What the first of the names are, in their order: those before `stopped`.
  std::vector<LookupResult> results = {};
  // A change of the directory overlapped the probes: nothing is recorded, and
  // each of `results` may be the old one.
  bool changed = false;
  // Why it resolved no more. An error of one name's probe; EINTR; or that the
  // names could not be recorded, if one is there: that needs its row.
  absl::Status stopped = absl::OkStatus();
};
// ResolveName for the unknown `names`, one or more, of the complete listing
// `parent`, for a listing: the probes first, then one transaction for all of
// them, since each writes some ten pages to the log however little it records.
// Stops at a name whose probe fails, and, once the listing has an entry
// (`has_entry`, or a name found here), at an interrupt. What it has probed by
// then is recorded. An error if the directory itself cannot be opened.
//
// Each name's object is held open until that transaction. So a page of a
// listing holds as many descriptors as it has room for entries, at most
// (NamesToProbe), which the RLIMIT_NOFILE that main.cc raises allows.
absl::StatusOr<ResolvedNames> ResolveNames(Context &ctx, Request &request,
                                           InodeId parent,
                                           std::span<const std::string> names,
                                           bool has_entry)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether `status` is the backing filesystem's failure to read something: not
// dcfs's own, and no interrupt.
bool IsReadFailure(const absl::Status &status);

// A directory's own listing, as getdents64 gives it now: names, and no inode
// read for any.
struct DirectoryReading {
  // The inode number of "..", if it was given.
  std::optional<uint64_t> dot_dot = std::nullopt;
  absl::flat_hash_map<std::string, BackingDirent> names = {};
  // OK at the directory's end, or the error that came after `names`.
  absl::Status end = absl::OkStatus();
};
// Reads `dir`'s names to the end or to an error, and gives each that has no row
// one that says it is unknown: a listing's offsets are the rows' numbers. An
// error of its own for an interrupt, for a directory that is gone, and if the
// rows cannot be recorded. If an error cut the reading short, the rows after
// `cursor` that it lacks go behind those it has: the listing that it is for
// would pass over them, and is to come to them if it goes on in another open,
// as nfsd's does.
absl::StatusOr<DirectoryReading> ReadNamesAlone(Context &ctx, Request &request,
                                                InodeId dir, int64_t cursor)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// --- Create-family ops (step 4.2) ------------------------------------------
//
// Each pairs with a DirCacheFS write-through op: the op's phase 2 (the
// backing syscall(s), below) followed by its phase 3 (RecordNewChild /
// RecordNewLink). Every one of these does its own I/O directly -- callers
// never issue a syscall inside a cache transaction (see backing.cc's file
// comment).

// Probes the child `parent_fd`/`name` names -- which the caller has just
// created via MkdirAt/MknodAt/SymlinkAt/CreateAt -- exactly like ProbeChild
// probes an existing directory entry (open O_PATH|O_NOFOLLOW, statx
// including mount id, handle, inode generation, symlink target, xattrs),
// skipping only the mount-boundary check (a freshly created object cannot
// already have something mounted on it), and then, in ONE transaction:
// UpsertInode, EnsureDirectory (if a directory), LinkDentry, SetSymlink (if
// a symlink), and ReplaceXattrs. `parent_fd` must already be open on
// `parent` (O_RDONLY|O_DIRECTORY is enough); reusing it here, rather than
// reopening `parent`, is why every MkdirAt/MknodAt/SymlinkAt/CreateAt below
// takes a `parent_fd` instead of resolving `parent` itself.
//
// `open_for_write` (Create with a writable access mode): the new row's
// attributes are marked unknown again in that same transaction, since the
// caller is about to hand the kernel a writable passthrough fd on it.
//
// `mutation` is the create's (from BeginCreate): the dentry is
// linked only if it Owns(parent); the new row's own state is a fill (see
// CanFill). The create's whole phase 3 (row F1513): after the probe,
// `parent`'s statx through `parent_fd` (ReadPhase3Attrs), recorded in the
// same transaction if it Owns(parent) (RecordPhase3Attrs, a Phase3Step).
//
// `probed` (if given) is set once the probe has found the object, before
// anything is recorded: a failure with it set is a failure to record an
// object that exists (DirCacheFS replies EEXIST then, step 11.4), one
// without it is the probe's own (ENOENT: the name is gone; EIO: the backing
// filesystem fails).
absl::StatusOr<NewChild> RecordNewChild(
    Context &ctx, Request &request, const Mutation &mutation, InodeId parent,
    const FileDescriptor &parent_fd, std::string_view name,
    bool open_for_write = false, bool *absl_nullable probed = nullptr)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// mkdirat(2)/mknodat(2)/symlinkat(2) of `name` inside the already-open
// `parent_fd`, as `caller` (AsCaller): the new object is the caller's, with
// the caller's fsgid as its group unless the parent is setgid, and the
// caller needs write and search permission on the parent. `mode` arrives
// unmasked (FUSE_CAP_DONT_MASK) and the syscall runs with caller.umask, so
// the backing filesystem applies the umask, or a parent's default ACL
// instead, as it would for a local create.
absl::Status MkdirAt(Context &ctx, Request &request, const Mutation &mutation,
                     const Credentials &caller, const FileDescriptor &parent_fd,
                     std::string_view name, mode_t mode)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::Status MknodAt(Context &ctx, Request &request, const Mutation &mutation,
                     const Credentials &caller, const FileDescriptor &parent_fd,
                     std::string_view name, mode_t mode, dev_t rdev)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::Status SymlinkAt(Context &ctx, Request &request, const Mutation &mutation,
                       const Credentials &caller,
                       const FileDescriptor &parent_fd, std::string_view name,
                       std::string_view target)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// openat(2) of `name` inside the already-open `parent_fd`, as `caller`, with
// O_CREAT and O_EXCL added to `flags`: EEXIST if anything is there. On NFS
// (BackingFilesystem::exclusive_create_keeps_times) O_EXCL is not added: a
// regular file that is there is opened, and of anything else it is EEXIST,
// without a wait at a FIFO. Where `flags` has O_EXCL, O_DIRECT is added: the
// client then takes no delegation of the file with the create, which would have
// its times moved later, and O_APPEND, which it refuses beside that, is left
// out unless `flags` has both. So the fd is to be closed, not written through.
absl::StatusOr<FileDescriptor> CreateAt(Context &ctx, Request &request,
                                        const Mutation &mutation,
                                        const Credentials &caller,
                                        const FileDescriptor &parent_fd,
                                        std::string_view name, int flags,
                                        mode_t mode)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The regular file at `name` in the already-open `parent_fd`, opened with
// `flags` and the caller's permissions: what a CREATE without O_EXCL finds if
// something behind dcfs made it. EEXIST of anything else there, which is not
// opened: a symlink would be followed in dcfs's own namespace, a FIFO waits for
// its other end, and the open of a device may do anything. EEXIST too with
// O_TRUNC of a file that the kernel may refuse to create over
// (fs.protected_regular; fs/namei.c:may_create_in_sticky, Linux v7.3-rc7): it
// judges that after dcfs's reply, when the file would be empty already.
// Read, not pinned: a rule that refuses more files would empty those first.
// `kill_suidgid`: the caller lacks CAP_FSETID (CreateRequest::kill_suidgid).
absl::StatusOr<FileDescriptor> OpenFileAt(Context &ctx, Request &request,
                                          const Mutation &mutation,
                                          const Credentials &caller,
                                          const FileDescriptor &parent_fd,
                                          std::string_view name, int flags,
                                          bool kill_suidgid)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// linkat(2) of `src` as `newname` inside `newparent`, as `caller`: the new name
// can take a block, which ext4 gives out of root's reserve to root alone and a
// quota charges.
//
// It runs with three capabilities, whoever the caller is. CAP_DAC_OVERRIDE and
// CAP_FOWNER are for the checks that the kernel has made on the FUSE side, by
// groups and by capabilities of a user namespace that dcfs may not know: of the
// right to change `newparent`, and of what protected_hardlinks lets the caller
// link (fs/namei.c:may_linkat, Linux v6.12, v6.18 and v7.3), which it does not
// ask of nfsd's client. CAP_DAC_READ_SEARCH is for AT_EMPTY_PATH, by which
// `src` is named: without it the call takes a descriptor only from the
// credentials that opened it. None lets the caller into the reserve or past a
// quota. An error of linkat(2) is returned unchanged.
// Pinned: RelinkFactsTest.AUserLinksWhatRootOpenedByItsProcLinkAlone
// Pinned: PassthroughRightsFactsTest.ALinkMadePastTheChecksKeepsToTheQuota
absl::Status LinkAt(Context &ctx, Request &request, const Mutation &mutation,
                    const Credentials &caller, InodeId src, InodeId newparent,
                    std::string_view newname)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Step 23.9: as LinkAt, for an object that has no row (a removed object:
// DirCacheFS::removed_), through the descriptor `fd` its record holds. The
// answer is the backing filesystem's own (ENOENT for a file with no link left,
// EPERM for a directory).
absl::Status LinkFd(Context &ctx, Request &request, const Mutation &mutation,
                    const Credentials &caller, const FileDescriptor &fd,
                    InodeId newparent, std::string_view newname)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Step 23.9, phase 3 of a LinkFd that succeeded: the removed object (its
// record's descriptor `fd`) has a name again. Its row comes back with its
// nodeid `id` and FUSE generation `fuse_gen` (ReinstateInode, from a
// statx and probe of `fd`), newname links to it if `mutation` still Owns
// newparent, and the row is dirty, all in one transaction, as
// RecordNewChild records a created object, with newparent's attributes
// (its statx read before, with the mutation in flight; recorded if
// `mutation` Owns newparent). The name and newparent's attributes are each
// a Phase3Step. Returns the statx. `mark` names `id`.
absl::StatusOr<struct statx> RecordRelinked(
    Context &ctx, Request &request, const Mutation &mutation,
    const AnswerMark &mark, InodeId id, uint32_t fuse_gen,
    const FileDescriptor &fd, InodeId newparent, std::string_view newname)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Row F1632: the last FORGET of a removed object that a LinkFd named again
// but whose RecordRelinked failed (DirCacheFS::Removed::named). Its row
// comes back with its nodeid `id` and FUSE generation `fuse_gen`
// (ReinstateInode, from a statx and probe of the record's descriptor `fd`),
// dirty, in one transaction, as RecordRelinked's would have,
// with no dentry (the name stays unknown, as the failed link left it), so
// that an NFS handle of the nodeid still reaches the object. Also at
// DESTROY, while the kernel may still hold the nodeid: `hold` says which
// (ReinstateInode). `mark` names `id`.
absl::Status RecordNamedRemoved(Context &ctx, Request &request,
                                const AnswerMark &mark, InodeId id,
                                uint32_t fuse_gen, const FileDescriptor &fd,
                                ReinstatedHold hold)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// After LinkAt(src, newparent, newname) has succeeded, the link's phase 3
// (row F1513): the statx of `src` (its nlink just changed) and of
// `newparent`, with the mutation in flight (ReadPhase3Attrs), and then, in
// one transaction, LinkDentry(newparent, newname, src) and the attributes
// of both (RecordPhase3Attrs), each a Phase3Step, so the new dentry and the
// bumped nlink land together -- each only if `mutation` (the link's, from
// BeginLink) Owns the inode it writes. Returns src's statx.
absl::StatusOr<struct statx> RecordNewLink(Context &ctx, Request &request,
                                           const Mutation &mutation,
                                           InodeId src, InodeId newparent,
                                           std::string_view newname)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// --- Remove/rename ops (step 4.3) -------------------------------------------
//
// Phase 2 of DirCacheFS::Unlink/Rmdir/Rename. None of these touches the
// cache (beyond OpenNode's own stale-row invalidation); the caller brackets
// each with its phase-1 MarkUnknown and phase-3 record transactions.

// unlinkat(2) of `name` inside `parent` (opened O_RDONLY|O_DIRECTORY via
// OpenNode), as `caller` (AsCaller: write permission on `parent`, and the
// sticky-directory rule, are the caller's). `flags` is 0 or AT_REMOVEDIR.
// Whatever unlinkat(2) returns is returned unchanged (ENOTEMPTY, EBUSY for
// a mount point, ...).
absl::Status UnlinkAt(Context &ctx, Request &request, const Mutation &mutation,
                      const Credentials &caller, InodeId parent,
                      std::string_view name, int flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether the server has `name` in `dir` now, whatever its client remembers.
absl::StatusOr<bool> ServerHasName(Context &ctx, Request &request, InodeId dir,
                                   std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Whether that name holds what the lookup `before` found, or nothing as then.
absl::StatusOr<bool> ServerHasAsBefore(Context &ctx, Request &request,
                                       InodeId dir, std::string_view name,
                                       const LookupResult &before)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// `answered`, which a call that takes `name` out of `parent` returned; or
// success where a server does such calls (Context::hidden_files) and `name` is
// gone: the server did it, and the answer was lost or is of the client's second
// try, as only dcfs changes SOURCE (rule 6).
absl::Status UnlessDone(Context &ctx, Request &request, InodeId parent,
                        std::string_view name, absl::Status answered)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether `name` in `parent` can go by an unlinkat where the server forgets a
// file with its last name (Context::hidden_files): its file, `id` with the row
// `child` from before the removal, has another name, and nothing has it by this
// one (formal/nfs_removal.tla, rule 3).
bool MayUnlinkPlainly(const HiddenFiles &hidden_files, InodeId parent,
                      std::string_view name, const CachedAttr &child,
                      InodeId id);
// A file that is about to lose a name.
struct FileLosingName {
  InodeId id = 0;
  // Its row, and that of the name's directory, from before phase 1.
  CachedAttr before;
  CachedAttr directory;
  bool is_open = false;
};
// Else it is renamed to a hidden name, as `caller`. False if that cannot be
// done and `name` is there still: the unlinkat then does what it may. An error
// if it is not known what has become of the name.
absl::StatusOr<bool> HideAt(Context &ctx, Request &request,
                            const Mutation &mutation, HiddenFiles &hidden_files,
                            const Credentials &caller, InodeId parent,
                            std::string_view name, const FileLosingName &file)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The file of the hidden name `hidden` on the dentry of that name (rule 1),
// O_PATH.
absl::StatusOr<FileDescriptor> OpenHidden(Context &ctx, Request &request,
                                          const NameInDirectory &hidden)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Gives back a name that a rename took from its file and could not return
// (rule 4), whichever directory it is in, or the one in `dir`. An error if the
// server does not answer: what needs the directory fails too, and is told of no
// name that it is not there. It holds a Mutation of the directory and the
// file over the rename.
absl::Status SettleTakenName(Context &ctx, Request &request,
                             HiddenFiles &hidden_files)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::Status SettleNamesIn(Context &ctx, Request &request, InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// SettleTakenName for the start, where nothing is served yet, so with guards
// alone: of the name that HiddenFiles::Resume was given.
absl::Status SettleNameTakenBefore(Context &ctx, Request &request,
                                   HiddenFiles &hidden_files)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Removes the hidden name `name` of the file `ino`, as dcfs itself. After an
// error the name is still known.
absl::Status RemoveHiddenAt(Context &ctx, Request &request,
                            const Mutation &mutation, HiddenFiles &hidden_files,
                            uint64_t ino, const NameInDirectory &name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The hidden names in directory `dir`, or nullopt if the server has another
// name there.
absl::StatusOr<std::optional<std::vector<HiddenFiles::HiddenName>>>
OnlyHiddenNamesIn(Context &ctx, Request &request, InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Renames the hidden name `hidden` to one in directory `to`, as dcfs itself
// (rule 14). After an error it is where it was, or that is not known.
absl::Status MoveHiddenTo(Context &ctx, Request &request,
                          const Mutation &mutation, HiddenFiles &hidden_files,
                          const HiddenFiles::HiddenName &hidden, InodeId to)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Before that, or another change of dcfs's own: keeps the directory's
// modification time, which StatFd gives back before it tells of it (rule 7).
// `before` is its row from before phase 1.
absl::Status KeepTimeOf(Context &ctx, Request &request,
                        HiddenFiles &hidden_files, InodeId dir,
                        const CachedAttr &before)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Startup's: gives back the name that a run before this one took from its file
// (rule 4), and takes in the hidden names that such runs left in the
// directories that they noted (rules 5 and 8). One of this boot may be of a
// file that a program has (HiddenFiles::KeepPrior). Then, after a run on this
// boot, lists the directories that may have names of the NFS client's (rules 8
// and 10): the dirty ones. After an error a program could be told a wrong link
// count, so the start fails.
absl::Status FindNamesOfEarlierRuns(Context &ctx, Request &request,
                                    HiddenFiles &hidden_files,
                                    std::string_view boot_id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Whether the file of `hidden` has a name that programs are told of.
absl::StatusOr<bool> HasShownName(Context &ctx, Request &request,
                                  const HiddenFiles::HiddenName &hidden)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// What a rename moves, and to where.
struct RenamedNames {
  InodeId parent = 0;
  std::string_view name;
  InodeId newparent = 0;
  std::string_view newname;
};
// RenameAt, without flags, over the name of `file` where the server forgets a
// file with its last name (rule 4): it has a hidden name after, unless it has
// another, or the server refuses that. If a program may have it open by the
// name, it loses that first, for a moment.
absl::Status ReplaceAt(Context &ctx, Request &request, const Mutation &mutation,
                       HiddenFiles &hidden_files, const Credentials &caller,
                       const RenamedNames &names, const FileLosingName &file)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// renameat2(2) of `parent`/`name` to `newparent`/`newname`, with both
// parents opened O_RDONLY|O_DIRECTORY via OpenNode, as `caller` (as
// UnlinkAt, for both directories). `flags` is passed
// through unchanged (the caller lets through 0, RENAME_NOREPLACE,
// RENAME_EXCHANGE, RENAME_WHITEOUT and RENAME_WHITEOUT | RENAME_NOREPLACE).
// Whatever renameat2(2) returns is returned unchanged, including EXDEV when the
// two parents are on different filesystems.
absl::Status RenameAt(Context &ctx, Request &request, const Mutation &mutation,
                      const Credentials &caller, InodeId parent,
                      std::string_view name, InodeId newparent,
                      std::string_view newname, unsigned flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// For the start's probe of a recovered row: the backing link count of `id`, or
// nullopt if its handle answers ESTALE. That is no proof that the object is
// gone, and the row stays, but for one whose handle reached another object,
// whose row went (VerifyBackingIdentity). Does not update the cache otherwise.
absl::StatusOr<std::optional<uint64_t>> BackingNlink(Context &ctx,
                                                     Request &request,
                                                     InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// What ReadRemovedAttrs learned: the attributes, if the handle decoded;
// `stale` if it did not.
struct RemovedRead {
  std::optional<struct statx> stx;
  bool stale = false;
};

// Row F1513: for the phase 3 of a backing unlink or rename that removed a
// name of `id`, its attributes read by its handle, with the mutation in
// flight, writing nothing and telling nothing (as ReadPhase3Attrs), or that
// the handle no longer decodes (ESTALE, ENOENT). What a stale handle means
// is the caller's to decide: xfs and btrfs also answer ESTALE for an inode
// they cannot read (see OpenNode). Unlike OpenNode no name is asked whether
// it still holds the object (its name is gone, and the kernel holds the
// parent's lock until the reply).
absl::StatusOr<RemovedRead> ReadRemovedAttrs(Context &ctx, Request &request,
                                             InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// --- Pinned subvolume roots -----------------------------------------------
//
// A stub's attributes are its subvolume root's as they are now, read
// through a descriptor held on the root (DirCacheFS::PinnedRootStat;
// formal/subvol_pins.tla).

// A descriptor on a boundary's root, its statx, and its handle, which
// CheckPinLive reopens.
struct PinnedRoot {
  FileDescriptor fd;
  struct statx stx{};
  FileHandle handle;
};

// Opens `stub`'s root by its name (O_PATH) and checks that it is still the
// subvolume the row stands for (IdentifyBoundary: the same tree id and
// generation). One that is gone or holds another object is an out-of-band
// change: the name is marked unknown, so that the kernel's LOOKUP_REVAL
// retry probes it again, and the result is ESTALE.
absl::StatusOr<PinnedRoot> PinBoundary(Context &ctx, Request &request,
                                       const SubvolumeRow &stub)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// OK while `stub`'s pinned root lives: `handle` (PinnedRoot::handle)
// reopens through the clone of SOURCE, which reads no disk for a pinned
// root, and the reopened descriptor is closed at once. ESTALE once the
// subvolume is deleted, with the name marked unknown, as PinBoundary does.
// Any other error comes back as it is: it says nothing of the subvolume.
absl::Status CheckPinLive(Context &ctx, Request &request,
                          const SubvolumeRow &stub, const FileHandle &handle)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether the subvolume `handle` (PinnedRoot::handle) names is deleted:
// the reopen CheckPinLive makes, for a pin whose stub has no row any more,
// so that nothing is marked unknown. True on ESTALE; any other error comes
// back as it is.
absl::StatusOr<bool> PinGone(Context &ctx, Request &request,
                             const FileHandle &handle)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// --- Removed objects the kernel still references --------------------------
//
// Reads through a descriptor dcfs holds on an object that no longer has a
// cache row: it was removed from the backing filesystem while the kernel
// still held its nodeid (see DirCacheFS::removed_). `fd` is any descriptor
// on the object, O_PATH included. None of these touches the cache.

// statx of `fd` (the attributes RefreshAttrs would record), its hidden links
// not counted.
absl::StatusOr<struct statx> StatFd(Context &ctx, Request &request,
                                    const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The same, for a coroutine, and the backing call is noted.
co::Co<absl::StatusOr<struct statx>> CoStatFd(Context &ctx, Request &request,
                                              const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The rest of StatFd, once its statx(2) of `fd` has answered `stx`: what dcfs
// itself did to the object is taken out of that.
absl::StatusOr<struct statx> SettleStat(Context &ctx, Request &request,
                                        const FileDescriptor &fd,
                                        struct statx stx)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Xattr `name` of `fd`'s object, and the names of its xattrs, for a client's
// getxattr(2) or listxattr(2) that offers `size` bytes (as ReadXattrSized and
// ListXattrsSized): nullopt if `name` is absent.
co::Co<absl::StatusOr<std::optional<XattrBytes>>> ReadXattrFdSized(
    const FileDescriptor &fd, std::string_view name, size_t size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The same for a request, whose backing call is noted.
co::Co<absl::StatusOr<std::optional<XattrBytes>>> ReadXattrFdSized(
    Context &ctx, Request &request, const FileDescriptor &fd,
    std::string_view name, size_t size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The ACL that a server decides by about `fd`'s object, as a POSIX one
// (PosixAclOf; BackingFilesystem::nfs4_acls): empty where it has none.
absl::StatusOr<std::string> ReadAclFd(const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::StatusOr<XattrBytes> ListXattrsFdSized(const FileDescriptor &fd,
                                             size_t size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The same as `caller` (AsCaller), for a client's listxattr(2), whose backing
// call is noted.
co::Co<absl::StatusOr<XattrBytes>> ListXattrsFdSized(Context &ctx,
                                                     Request &request,
                                                     const Credentials &caller,
                                                     const FileDescriptor &fd,
                                                     size_t size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// The target of the symlink `fd` refers to.
co::Co<absl::StatusOr<std::string>> ReadSymlinkFd(Context &ctx,
                                                  Request &request,
                                                  const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Reads the directory or symlink `id` once on the mount that dcfs serves from,
// for no other purpose than that the source stamps its access time, by its own
// rule: for a program's read of which the cache cannot tell whether the source
// stamps it (SourceStamps), or could not record the time
// (DirCacheFS::StampAtime). Of its row the type alone is used, which is known
// where the other attributes are not. It holds a Mutation that only moves the
// fill guards of `id`.
absl::Status StampOnSource(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Changes to such an object (step 23.2), through `fd` instead of a handle
// (open_by_handle_at cannot reach an object that has no row): as SetAttr,
// SetXattr (without the read-back: nothing caches the value) and
// RemoveXattr, with the same credentials rules; an fsync of a directory
// (reopened O_RDONLY through /proc/self/fd); and a reopen with open(2)
// `flags` through /proc/self/fd (an open of /proc/<pid>/fd/<n> of an
// O_PATH descriptor on an unlinked file, or an open of a removed working
// directory, which the kernel sends as OPEN or OPENDIR of the nodeid).
absl::Status SetAttrFd(
    const Mutation &mutation, const Credentials &caller,
    const FileDescriptor &fd, const AttrUpdate &update,
    NamespacedCapabilitiesOver in_own_namespace,
    std::optional<StatxTimeSet> *absl_nullable times_before = nullptr)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::Status SetXattrFd(const Mutation &mutation, const Credentials &caller,
                        const FileDescriptor &fd, std::string_view name,
                        std::string_view value, int flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::Status RemoveXattrFd(const Mutation &mutation, const Credentials &caller,
                           const FileDescriptor &fd, std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::Status FsyncDirFd(const FileDescriptor &fd, bool datasync)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Only OpenFileAt may give O_TRUNC, which changes the object: it has a
// Mutation.
absl::StatusOr<FileDescriptor> ReopenFd(const FileDescriptor &fd, int flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether no open file, and so no mapping, of the regular file `path_fd` (an
// O_PATH descriptor) is left in the kernel, whoever has it: a write lease
// (fcntl(2), F_SETLEASE) is granted only then
// (test/qemu/guest/kernel_facts_lease_test.cc; design.md, "The stop's
// proof"). False: one is left (EAGAIN). A failure: it cannot be told (no
// leases on this filesystem or kernel, the open failed). The lease ends with
// this call; an open of the file meanwhile, by a program that goes behind
// dcfs, would wait for that. Reads no disk: the descriptor pins the inode.
absl::StatusOr<bool> NoOpenFileLeft(const FileDescriptor &path_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Its two halves, for what has to happen between them: the open file that is to
// take the lease; and whether it is the file's only one, which it stays until
// it is closed.
absl::StatusOr<FileDescriptor> OpenToAsk(const FileDescriptor &path_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
absl::StatusOr<bool> NoOpenFileBeside(const FileDescriptor &reader)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// OK if this thread's effective and permitted sets hold every capability the
// kernel headers name (kEveryCapability): dcfs requires a fully privileged
// root (russ, 2026-12-10). Otherwise FAILED_PRECONDITION naming each one
// missing and the sets it is missing from; capget(2)'s error where it fails.
// Every one, not those dcfs asks for itself, and not the bounding set:
// docs/design.md, "Caller credentials", says why.
absl::Status RequireFullPrivileges(std::string_view program);

// --- Durability: sync points and unclean-shutdown recovery (step 4.10) -----
//
// See docs/design.md, "Crashes, power loss and recovery", and schema.sql's
// `dirty` table.

// A sync point: syncfs(2) on every backing filesystem (every fd in
// ctx.mounts), each checked for the two known successes that made nothing
// durable (a filesystem that went read-only during the run, and a stopped
// ext4 on Linux 6.12 or a stopped f2fs, whose root then fails fsync(2), and
// so is fsynced unless the source is an ext4 on Linux 6.13 or later or an xfs
// on 5.17 or later: Context::syncfs_fails_if_stopped), then, once all of them
// succeeded, empties the dirty set in one transaction -- except for inodes in
// ctx.open_for_write when the first syncfs began or now, which the kernel may
// have written to (or may still be writing to) through a passthrough fd after
// the syncfs began, so a later crash could still leave the backing file behind
// the attributes the last Release records -- and except for inodes a mutation
// was changing while the sync point ran (in flight, or begun or ended since
// just before the first syncfs), or whose writable open ended meanwhile
// (BeginSync/ClearDirty, EndWrites), whose backing syscall or
// writes the syncfs may not cover. On a failure nothing is cleared (the dirty
// entries only cost a larger re-read after a crash) and the error is returned.
// Logs the sync point at INFO, or at VLOG(1) when `log` says so: a sync point
// a program asks for (DCFS_IOC_SYNC) may come in any number, and the periodic
// one's line would then flood the log. Only a running daemon makes one: the
// stop and the start make none (FinishRun, StartRun).
enum class SyncPointLog { kInfo, kVerbose };
absl::Status SyncBacking(Context &ctx, Request &request,
                         SyncPointLog log = SyncPointLog::kInfo)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// No program is left that may read through a dead mount: ends
// Context::files_unseen, after a sync of the backing filesystem, since the
// access times that such reads moved are recorded from here on with no dirty
// row (formal/full_cache.tla, DeadGone). If that fails, nothing changes.
absl::Status EndUnseenReads(Context &ctx, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Asked after an fsync: fails if the backing filesystem has stopped, so that a
// 0 may mean nothing, and a failure is not one object's: it went read-only by
// itself, or has shut down (SyncScheme::kEachObjectAndAsk). With no I/O.
absl::Status CheckStillRunning(Context &ctx, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// On NFS, after a sync point's fsyncs: one syncfs, which hears of a COMMIT that
// failed once the client had let go of the file. If it fails, every written
// file is marked, as it does not say whose data it was.
absl::Status SyncfsAfterFsyncs(Context &ctx, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// SyncScheme::kOneCommit and kOneCommitProvedLater: one commit of all that has
// changed. Its success alone clears nothing: a commit that fails under the
// calls, or had failed before, may leave them 0. FilesystemHasNotFailed, begun
// later, tells of the first; the next change, of the second.
absl::Status CommitAll(Context &ctx, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Whether a failed fsync of an object of this `mode` may be the kernel's word
// on data it could not write, which it says once, with any errno, the block
// layer's many among them (lib/errseq.c, block/blk-core.c:blk_errors, Linux
// v6.18). Of a directory on the generic scheme alone: a filesystem with no
// journal (ext2, an ext4 without one) writes its blocks like a file's
// (fs/buffer.c:generic_buffers_fsync_noflush; at v7.3
// fs/libfs.c:simple_fsync_noflush); the others' fsync of one is a commit, whose
// failure is the whole filesystem's.
// Pinned: Ext4NoJournalFactsTest.AFailedWriteIsReportedOncePerDescription
bool FsyncTellsOnce(const Context &ctx, mode_t mode);
// The error of an earlier write of the file's data that `fd` was not told of
// yet, once (BackingUnheardError).
absl::Status UnheardWriteError(Context &ctx, Request &request,
                               const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Whether the source may be mounted with lazytime, so that times that change
// alone stay in memory till a file's own fsync: as statmount(2) says now, or if
// it cannot. The access times' wait follows (WritebackSettings::AtimeWait).
bool LookForHeldTimes(Context &ctx);
absl::Status FilesystemHasNotFailed(Context &ctx, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Startup, after Migrate() and before InitRoot(). After a
// clean stop on the same boot (cache_state.boot_id is `boot_id`, the current
// /proc/sys/kernel/random/boot_id) over the same instance of the backing
// filesystem (cache_state.mount_id is `mount_id`), with no FUSE connection
// of an earlier run alive, carries the dirty set as it is (CarryDirty) and
// makes no request to the backing device. Otherwise (the last run did not
// shut down cleanly, cache_state.clean_shutdown 0; the machine rebooted; the
// backing was mounted again; a dead connection lives) runs RecoverDirty
// and logs at WARNING how many entries it recovered and why. Sweeps the
// unnamed rows (ForgetUnnamedRows) at every start. Then records
// clean_shutdown 0, `boot_id` and `mount_id` (the unique mount id of
// SOURCE's mount: SourceMountId), durably (Durability::kSync), so a crash
// from here on is detected at the next start. Before that, each hold the
// last run left (a held_inodes row): with `dead_connection_lives` (a FUSE
// connection of an earlier run of this cache lives, main.cc's
// LiveDeadConnections) on the same boot, kept for it (RecoverDirty's
// dead-open rows, Context::dead_held); else closed (LateClose, through the
// mount fd Startup registers). After a reboot, every held_mounts row goes
// in the commit that records `boot_id`: no connection of an earlier boot
// lives. Returns the rows it recovered (none if it carried them), as they
// were before: Startup probes them and reads again what was forgotten, once
// the mount fds exist.
absl::StatusOr<RowsToRecover> StartRun(Context &ctx, Request &request,
                                       std::string_view boot_id,
                                       uint64_t mount_id,
                                       bool dead_connection_lives = false)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The late close of `id`, a hold an earlier run left (formal/dcfs_steps.tla,
// LateClose): the last release that never came, delivered once no open of
// that run is left (the caller's to know: the start with no dead
// connection alive, or DeadGone with `rebooted` false). Its attributes are
// unknown already: every commit that writes a held_inodes row makes them
// unknown or finds them so (HoldInode, MarkHeld's callers), and none makes
// them current while the row stands (KnownCopyOnlyWhenHeld, HeldUnknown).
// One transaction, after the statx if one is made. A failure is the
// cache's: the hold stays, for the caller to try again.
absl::Status LateClose(Context &ctx, Request &request, InodeId id,
                       bool rebooted)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// What CheckMountpointsOnBacking found of a mountpoint on the backing: its
// identity as the cache records one (UpsertInode's), if it is on SOURCE's
// own device. A subvolume or a mount there is a stub or a covered
// directory, which has no inode row.
struct MountpointOnBacking {
  FileHandle handle;
  uint64_t backing_gen = 0;
  struct statx stx = {};
};

// What CheckMountpointsOnBacking found, by name: ordered, so that the start's
// writes for them go in the order of the names, not of a hash seed (an absl
// hash table is seeded with an address, and so follows ASLR).
using MountpointsOnBacking =
    absl::btree_map<std::string, std::optional<MountpointOnBacking>>;

// cache_state.source_id_map for a mount that maps ids so: with the ids by which
// a stat shows those that it does not map, `shown`, if it maps any.
std::string IdMapRecord(const SourceIdMap &id_map, const OverflowIds &shown);

// On an idmapped source: makes `now` the ids by which the rows show owners and
// groups that have no mapping (Context::overflow_ids), and forgets every owner
// that was read when they were others, both or neither.
absl::Status ChangeOverflowIds(Context &ctx, const AllAnswerMark &mark,
                               const OverflowIds &now);

// The whole start, after Migrate(), in the one order main.cc and the tests
// use: StartRun, InitRoot(source_fd) (with the sync a fresh database owes),
// the probe of the rows StartRun recovered (by handle: the source's mount fd
// must be set), which deletes those whose object is gone or has no
// link left (a removal a crash cut before its phase 3), then the re-read of
// what the recovery forgot (RereadRecovered in backing.cc), so that no later
// request spins the disk up for it; what fails there is logged and stays
// unknown. `mountpoints` are the names in Context::mountpoints, as
// CheckMountpointsOnBacking found them; their rows are noted before anything is
// read. (What may be below them StartRun has forgotten: ForgetForMountpoints.)
absl::Status Startup(Context &ctx, Request &request, FileDescriptor source_fd,
                     std::string_view boot_id, uint64_t mount_id,
                     bool dead_connection_lives = false,
                     const MountpointsOnBacking &mountpoints = {})
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The orderly stop, once no more requests can arrive: no request to the
// backing device (no sync: the dirty set stays). Puts every commit on the
// disk, and, unless a writer may still change a dirty row's object through a
// dead mount, records clean_shutdown 1 with them. Any failure is returned, and
// leaves clean_shutdown 0, so the next start recovers. `gone_connection` is
// this run's own FUSE connection if its superblock is proven gone (dcfs/
// superblock_probe.h): its held_mounts row then goes in the flag's commit, as
// no later start need look at it, and the kernel gives the number out again
// (row F4045).
absl::Status FinishRun(Context &ctx,
                       std::optional<uint32_t> gone_connection = std::nullopt)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Applies the fields `update` selects (SetattrRequest::changes, from a
// setattr request) to `id` on the backing filesystem, via an O_PATH fd
// from OpenNode (so `id`'s identity is verified first, as everywhere
// else here). Does not touch the cache -- the caller runs this between
// its own MarkAttrsUnknown and RefreshAttrs (see the write-through rule
// in this file's top comment), and no cache write may happen in here
// since a transaction may never span a syscall.
//
// Applied in the order size, owner (uid/gid), mode, times: a failing
// truncate must not leave mode/owner already changed, and chown (which on
// some filesystems silently clears the setuid/setgid bits) is done before
// mode so an explicit mode always wins. Returns the first
// failing status (with its errno payload intact); anything already
// applied before that point stays applied on the backing filesystem -- the
// cache is left "unknown" by the caller's phase 1 regardless, so the next
// access re-reads the true (possibly partial) result rather than ever
// reporting stale data.
//
// The ctime's value is ignored: ctime cannot be set directly.
// A request with nothing else to set (no change, or the ctime alone) is a
// chown(path, -1, -1): on Linux that changes no owner but still updates
// ctime (and, like any chown, may clear setuid/setgid or drop
// security.capability), and the kernel forwards it as an otherwise empty
// SETATTR (fuse_do_setattr sends FATTR_CTIME only with writeback caching,
// which dcfs does not use). It is applied as that same fchownat(-1, -1),
// as the caller, so dcfs and the backing filesystem agree.
// Mode, owner and times of a node of any type are changed through the O_PATH
// descriptor itself, with AT_EMPTY_PATH. A symlink's mode cannot be changed
// at all on Linux (there is no lchmod): the kernel answers EOPNOTSUPP.
// `kill_priv` without a mode change
// clears from the node's mode, as root, what a write by `caller`, taken to
// lack CAP_FSETID, clears, and makes no chmod where that is nothing (but a
// truncate clears it itself);
// after it `remove_capability` removes security.capability, as root, if there
// is one;
// kill_suidgid is not acted on here (docs/design.md, "Caller
// credentials", "Setuid and setgid on writes").
// Size is only ever valid for a regular file -- EISDIR/EINVAL otherwise, as
// the kernel itself would report.
//
// Credentials: the chown, the chmod that the request asks for, the utimes and
// the ftruncate run as `caller`, so that the backing filesystem judges by the
// object's own owner and group, not by what the kernel holds of them; a
// truncate has CAP_FSETID unless `kill_priv` asks it to clear what the caller's
// would, and an ftruncate a descriptor of root's (`writer`, or a new one); the
// chown has CAP_FSETID exactly where `caller.cap_fsetid_wrt_inode` says the
// caller holds it, and root's no CAP_FOWNER where `caller.lacks_cap_fowner`
// says so; the chmod has beside `caller.capabilities` what
// `in_own_namespace` answers for that owner and group; the mode change of
// `kill_priv` runs as root (docs/design.md, "Caller credentials", "Run as the
// caller" and "Stay root"). A request that has a mode is a chmod, never a
// removal of the kernel's own.
// Pinned: FuseSetattrFactsTest.OnlyAChmodSendsAMode
//
// The steps run in that order: size, owner, mode, times. A failure says nothing
// of what changed: an earlier step may have, and so may the one that failed
// (DirCacheFS::MutationReturned).
//
// `times_before`, if given, is what the cache has of the times. Where `update`
// sets the access time and more than times, it becomes what the earlier steps
// have left of them, or nullopt if that cannot be read: a ctime that differs
// from it after a failure is of the last step.
absl::Status SetAttr(
    Context &ctx, Request &request, const Mutation &mutation,
    const Credentials &caller, InodeId id, const AttrUpdate &update,
    NamespacedCapabilitiesOver in_own_namespace,
    std::optional<StatxTimeSet> *absl_nullable times_before = nullptr)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Whether a SETATTR asks for nothing but (perhaps) the ctime, which cannot
// be set: what a chown(path, -1, -1) sends.
bool SetsNothing(const AttrUpdate &update);

// Whether `update` sets an access time, explicitly or to now.
bool SetsAtime(const AttrUpdate &update);

// Whether SetAttr runs a chown for a SETATTR: one of the owner or the group,
// or the chown(path, -1, -1) of one that sets nothing.
bool RunsAChown(const AttrUpdate &update);

// The events queued on inotify descriptor `fd` (non-blocking), read into
// `buf`: the bytes read, EAGAIN when there are none (inotify(7)). For the
// watch of dcfs's fusectl mount (DirCacheFS::OnDeadConnectionEvents) and of
// the kernel's writeback settings (WritebackWatch), read as the rest of
// backing.cc's reads.
absl::StatusOr<size_t> ReadInotifyEvents(const FileDescriptor &fd,
                                         void *absl_nonnull buf, size_t size);

// The inotify events of `bytes`, what ReadInotifyEvents read (inotify(7)'s
// records, one after another).
std::vector<const struct inotify_event *> InotifyEvents(
    std::span<const char> bytes);

// The kernel's writeback settings (Context::writeback) as /proc/sys/vm has
// them, read at startup and again on each file's IN_MODIFY, which a
// write(2) to it raises (formal/durability.tla's SeeChange). A write through
// another proc mount raises none here, and each file is held open so that
// its dentry, and the watched inode, stays the one a writer's open reaches:
// docs/rules/design/dirty-row-no-sooner.md says why, with the kernel's
// sources; SysctlInotifyTest in test/qemu/guest/kernel_facts_test.cc pins
// both.
class WritebackWatch {
 public:
  // Opens /proc/sys/vm's dirty_writeback_centisecs, dirty_expire_centisecs
  // and dirtytime_expire_seconds (by path: startup is the one time dcfs uses
  // paths), reads them into `settings`, which must outlive this, and
  // watches each. An error if one cannot be opened, read, parsed or
  // watched: dcfs requires its /proc (docs/rules/design/root-required.md).
  static absl::StatusOr<WritebackWatch> Open(WritebackSettings &settings);

  // The inotify descriptor, readable when a setting was written: SessionLoop
  // polls it beside /dev/fuse and calls OnChanges between requests.
  const FileDescriptor &Changes() const { return inotify_; }

  // Reads the queued events and the settings they name again (every one
  // after an overflow), logging each that changed at INFO. An error if one
  // cannot be read or parsed: that setting keeps its last value.
  absl::Status OnChanges();

 private:
  // One setting: its file, held open, and its watch.
  struct File {
    FileDescriptor fd;
    int watch = -1;
  };
  // The settings: backing.cc's kWritebackFiles, by whose index `files_` goes.
  static constexpr size_t kSettings = 3;

  explicit WritebackWatch(WritebackSettings &settings) : settings_(&settings) {}
  // Reads setting `which` again from its file into settings_.
  absl::Status Read(size_t which);

  WritebackSettings *absl_nonnull settings_;
  FileDescriptor inotify_;
  std::array<File, kSettings> files_;
};

// Whether the source gives `id`, a directory or a symlink whose row's
// attributes are known, an access time at all when a program reads it, now that
// one is due (TouchAtime). Not where the mount, the filesystem or the btrfs
// subvolume is read-only; not to a directory under nodiratime, or one known to
// be chattr +A; not to one whose owner or group the source's idmapped mount
// does not map. Of one that looks so and is not known it lets the source
// decide, a read of the disk, and takes its time into the row: false too, there
// is nothing left to stamp. `now`: the clock's time.
// MountRuleTest.WhereTheSourceTakesNoAccessTimeDcfsGivesNone compares each with
// the same read without dcfs.
absl::StatusOr<bool> SourceStamps(Context &ctx, Request &request,
                                  const ProcDir &proc, InodeId id,
                                  absl::Time now)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
// Asks the open directory `fd`, `id`'s, whether it is chattr +A, for
// SourceStamps: no disk access. If it cannot be told it is taken for one that
// is not. Keeps nothing unless the flags are `still_so`, asked after the read:
// no other request may have changed them.
void LearnAtimeFlag(Context &ctx, Request &request, InodeId id,
                    const FileDescriptor &fd,
                    absl::FunctionRef<bool()> still_so)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

}  // namespace dcfs

#endif  // DCFS_BACKING_H_
