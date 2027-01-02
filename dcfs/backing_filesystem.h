// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs does differently for one backing file system, in one place
// (docs/rules/design/filesystem-choices-in-one-place.md, row F3062). A
// BackingFilesystem is made once, at the start, from the f_type of statfs(2).
// Its default answers are the generic ones, which work on any file system that
// meets the contract (docs/plan/notes/backing-contract-2026-12-23.md): a file
// system dcfs has never heard of gets them, with no code. A named file system
// replaces single answers.
#ifndef DCFS_BACKING_FILESYSTEM_H_
#define DCFS_BACKING_FILESYSTEM_H_

#include <linux/fs.h>
#include <linux/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/subvolume.h"  // IWYU pragma: export

namespace dcfs {

// How the file system says which one it is.
enum class DeviceIdentity {
  // FS_IOC_GETFSUUID, the generic way (Linux 6.9 on).
  kFsUuid,
  // BTRFS_IOC_FS_INFO's fsid and BTRFS_IOC_GET_SUBVOL_INFO's tree id.
  kBtrfsFsInfo,
  // The type alone: an NFS client says nothing else (SourceIdentity::Kind).
  // Its handles are the server's, which is what makes the rest of the start's
  // check possible; another type without a UUID may give every instance one
  // root handle (jfs, ntfs3), and is refused.
  kNfsType,
};

// To whom a backing file system's listxattr(2) lists trusted.* names. The VFS
// filters nothing in a listing (fs/xattr.c:vfs_listxattr); each file system
// decides (all Linux v7.3-rc7).
// Pinned: FilesystemAnswersFactsTest.OnlyBtrfsListsTrustedNamesToAnyone
enum class TrustedNamesListedTo {
  // btrfs: fs/btrfs/xattr.c:btrfs_listxattr lists every name it holds.
  // Pinned: FilesystemAnswersFactsTest.OnlyBtrfsListsTrustedNamesToAnyone
  kAnyone,
  // capable(CAP_SYS_ADMIN): ext2, ext3 and ext4, which share one magic
  // (fs/ext4/xattr_trusted.c:ext4_xattr_trusted_list,
  // fs/ext2/xattr_trusted.c:ext2_xattr_trusted_list), xfs
  // (fs/xfs/xfs_xattr.c:xfs_xattr_put_listent) and tmpfs
  // (mm/shmem.c:shmem_listxattr, fs/xattr.c:simple_xattr_list's
  // ns_capable_noaudit(&init_user_ns, CAP_SYS_ADMIN)).
  // Read, not pinned: the ext2 driver, which no kernel we build has
  // Pinned: FilesystemAnswersFactsTest.OnlyBtrfsListsTrustedNamesToAnyone
  kCapSysAdmin,
  // Any other: dcfs does not know, and asks the backing as the caller.
  kUnknown,
};

// How a sync point makes durable what dcfs changed (SyncPoint;
// docs/plan/notes/sync-timer-design-2026-12-23.md, "What a sync is").
enum class SyncScheme {
  // An fsync of each object: all that fsync(2) promises.
  kEachObject,
  // xfs: the same, and after each the filesystem is asked whether it has shut
  // down (CheckStillRunning): a directory's fsync then returns 0 all the same
  // (fs/xfs/xfs_file.c:xfs_dir_fsync, Linux v6.18).
  // Pinned: XfsLogFailureFactsTest.ADirectoryFsyncAnswersZeroAfterASyncfsFailed
  kEachObjectAndAsk,
  // btrfs: one commit of the whole filesystem (BTRFS_IOC_START_SYNC and
  // _WAIT_SYNC), and an fsync of each written file, whose size may join a
  // transaction only after its data is written; then START_SYNC again, which
  // alone tells whether the filesystem had failed (fs/btrfs/transaction.c,
  // Linux v6.12, v6.18, v7.3-rc7).
  // Pinned: BtrfsAbortFactsTest.StartSyncAndStatvfsSayStoppedWaitSyncDoesNot
  // Pinned: BtrfsAbortFactsTest.ACommitLeavesOutTheSizeOfAFileNotFsynced
  kOneCommit,
  // ext4 with a journal: the written files' data, and one fsync of the root,
  // which commits all there is; but its 0 says nothing over a journal that
  // aborted while idle, which only a later change that must start a journal
  // handle finds out (fs/ext4/ext4_jbd2.c:ext4_journal_check_start). The rows
  // wait for the next one of dcfs's own (Context::dirty.proved_at).
  // Pinned: AppendAcrossTheRootsFsyncTest.IsKept
  // Pinned: Ext4AbortFactsTest.OnlyThreeKindsOfChangeReturnZeroTheFirstTime
  kOneCommitProvedLater,
};

// The two names of one xattr: what changes the one changes the other.
struct XattrNames {
  std::string_view name;
  std::string_view other;
};

// Who says what the disk has of a file.
enum class DiskRecord {
  // xfs's bulkstat.
  kXfsBulkstat,
  // The inode's item in the tree of its btrfs subvolume.
  kBtrfsItem,
};

// What the disk has of a file, beside a stat that the kernel shows of it.
enum class StatOnDisk {
  // The same, or nobody can be asked.
  kNotKnownToDiffer,
  // Not the same: a write of its data failed, or is on its way.
  kDiffers,
};

struct BackingFilesystem {
  DeviceIdentity identity = DeviceIdentity::kFsUuid;

  // Whether syncfs(2) of the source fails once the file system is stopped
  // (FS_IOC_SHUTDOWN, or an error under errors=remount-ro), on the running
  // kernel. Generically not known to, on any release, so a sync point keeps
  // its fsync of the source's root (a stopped f2fs answers syncfs with 0:
  // f2fs_sync_fs, fs/f2fs/super.c, Linux v7.3-rc7).
  // Read, not pinned: f2fs, which no kernel we build has.
  bool syncfs_fails_when_stopped = false;

  // To whom listxattr lists trusted.* names. Generically not known, and the
  // listing is asked of the backing as the caller each time.
  TrustedNamesListedTo trusted_names = TrustedNamesListedTo::kUnknown;

  // The inode number of the empty directory that stands in for a nested
  // subvolume in a snapshot, which has no subvolume of its own to ask
  // (btrfs: BTRFS_EMPTY_SUBVOL_DIR_OBJECTID; kernel_facts_btrfs_subvol_test's
  // ASnapshotShowsAnEmptyPlaceholderForANestedSubvolume). Generically none: a
  // directory on another st_dev is then a subvolume to ask.
  std::optional<uint64_t> empty_subvolume_dir_ino = std::nullopt;

  // The inode number that the root directory of a subvolume has, and no other
  // object (btrfs: BTRFS_FIRST_FREE_OBJECTID; backing_filesystem_test's
  // TheSubvolumeRootHandleIsABtrfsHandleOfObjectid256). Generically none: a
  // filesystem without subvolumes has one root, which is its own parent.
  std::optional<uint64_t> subvolume_root_ino = std::nullopt;

  // Whether the kernel answers, from memory alone, an open for reading, a
  // write lease and a statx of an inode a descriptor pins (local ones do:
  // LeaseFactsTest.TheQuestionReadsNothingAndMovesNoAccessTime). Generically
  // not known to, and dcfs's stop, which must wait for nothing, then makes none
  // of them. A network file system asks its server, which may be away, for as
  // long as it is: NFS at the open (fs/nfs/nfs4proc.c: nfs4_run_open_task's
  // rpc_wait_for_completion_task), at the statx (fs/nfs/inode.c:nfs_getattr)
  // and at the close (nfs4_do_close), Linux v6.18.
  // Read, not pinned: if NFS did answer from memory, the stop would only leave
  // unasked what it could ask
  bool inode_answers_from_memory = false;

  // Whether a close(2) of a file that was written does something on the
  // filesystem that can fail (file_operations::flush): an NFS client writes the
  // file's pages to the server and answers with what that gave (fs/nfs/
  // nfs4file.c:nfs4_file_flush, Linux v6.12 and v6.18). Generically it may, and
  // dcfs then closes a descriptor of its own for the program's; ext4, xfs,
  // btrfs and tmpfs have no such operation.
  bool flushes_at_close = true;

  // Whether a file may be append-only or immutable (FS_APPEND_FL and
  // FS_IMMUTABLE_FL), which refuses opens for writing that its mode allows.
  // Generically it may. An NFS client has no such flags: it sets neither
  // S_APPEND nor S_IMMUTABLE (fs/nfs, Linux v6.12, v6.18, v7.3-rc7).
  bool has_inode_flags = true;

  // Whether a directory may be case-insensitive (FS_CASEFOLD_FL, chattr +F):
  // ext4 with the casefold feature, tmpfs and f2fs have such, and generically
  // it is asked of each one. xfs and btrfs have no such flag
  // (fs/xfs/xfs_ioctl.c:xfs_fileattr_get, fs/btrfs/ioctl.c:
  // btrfs_inode_flags_to_fsflags, Linux v6.18), and an NFS client no flags.
  // Read, not pinned: if one of them had it, a directory with it would be
  // served with wrong answers, as before the flag was asked for
  bool has_casefold_directories = true;

  // Whether FS_IOC_GETVERSION gives an inode's generation. Generically asked,
  // and unknown where it is no request of the filesystem's; an NFS client has
  // none, and the open that the question needs is a request to the server for
  // each object (kernel_facts_nfs_test, TheCallsOfAColdListingPerFile).
  bool has_generations = true;

  // The prefix of the names of the xattrs that the filesystem makes from an
  // object's other attributes, empty if it has none (the generic answer). They
  // change with those, so dcfs records none, and asks for one each time:
  // NFSv4's ACLs, which the server makes from the mode where there is
  // no list (fs/nfsd/nfs4acl.c:nfsd4_get_nfs4_acl, Linux v6.18). The filesystem
  // lists the same ones for every object but a symlink (Context::
  // derived_xattr_names).
  // Pinned: NfsFactsTest.EveryObjectButASymlinkListsTheAcl
  // Pinned: NfsFactsTest.TheAclChangesWithTheMode
  std::string_view derived_xattrs = {};

  // The xattrs that the filesystem shows under two names each, which the cache
  // forgets together (ForgetXattr); generically none. XFS shows root the xattr
  // it keeps an ACL in beside the ACL
  // (fs/xfs/xfs_xattr.c:xfs_xattr_put_listent, Linux v6.18).
  // Pinned: XfsAclFactsTest.AnAclHasTwoNamesOfWhichRootAloneIsShownTheSecond
  // Pinned: XfsAclFactsTest.AChangeOfEitherNameOrOfTheModeChangesBothValues
  std::span<const XattrNames> two_named_xattrs = {};

  // The xattrs that FS_IOC_SETFLAGS may set or remove, whichever flags it sets;
  // generically none. btrfs keeps FS_COMPR_FL as btrfs.compression
  // (fs/btrfs/ioctl.c:btrfs_fileattr_set, Linux v6.12, v6.18, v7.3-rc7).
  // Pinned: BtrfsPropertyFactsTest.TheCompressedFlagIsAnXattrToo
  std::span<const std::string_view> xattrs_of_flags = {};

  // How many bytes FS_IOC_GETFSLABEL writes of the caller's char[FSLABEL_MAX],
  // or nothing if it is the label alone, without a NUL (BytesWritten).
  // Generically all. ext4 and xfs write the longest label that they keep and a
  // NUL (fs/ext4/ioctl.c:ext4_ioctl_getlabel, fs/xfs/xfs_ioctl.c:
  // xfs_ioc_getlabel), btrfs the label (fs/btrfs/ioctl.c:
  // btrfs_ioctl_get_fslabel), Linux v6.12, v6.18, v7.3-rc7.
  // Pinned: TrimLabelFactsTest.ASetLabelIsGotAndAGetCopiesOnlyItsOwnSize
  std::optional<size_t> label_bytes = FSLABEL_MAX;

  // Whether the flags of the source's mount say how a read moves an access time
  // (AtimePolicy). An NFS client moves none itself (S_NOATIME, fs/nfs/inode.c:
  // nfs_fhget, Linux v6.18): the server does, by its own mount's flags.
  // Pinned: NfsFactsTest.AStatxThatNeedNotSyncAsksNothingAndAReadMovesNoAtime
  bool mount_flags_rule_atime = true;

  // Whether the attributes of a directory's children come with their names, if
  // the names read last are looked up before the next are read: an NFS client
  // asks for both only then (fs/nfs/dir.c:nfs_use_readdirplus, Linux v6.12 and
  // v6.18), and else each lookup is a request. A listing's request then reads
  // the names of one getdents64 alone, whose files the reply looks up;
  // elsewhere it looks for the end too, which costs a disk nothing.
  // Pinned: NfsFactsTest.TheCallsOfAColdListingOfManyNames
  bool attributes_come_with_names = false;

  // Whether the removal of a name of a file that a descriptor holds, dcfs's own
  // O_PATH one too, only renames it, for a later request nobody waits for to
  // remove: an NFS client's .nfsXXXX (fs/nfs/dir.c:nfs_unlink and nfs_rename,
  // Linux v6.12 and v6.18). The link count and the directory's times read after
  // the removal are then not the last (nfs_removal_test), so dcfs takes no
  // descriptor before one, and lets go of a written file's (DirCacheFS::
  // HoldForRemoval); what else refers to the object gets ESTALE.
  // Pinned: NfsFactsTest.AnUnlinkBesideAHeldNameRenamesAndTheParentChangesAtTheClose
  // Pinned: NfsFactsTest.ARenameOverAFileThatIsHeld
  bool removal_renames_held_files = false;

  // Whether the server decides who gets in by an NFSv4 ACL, which the client
  // shows as system.nfs4_acl and never checks itself: the kernel, which checks
  // by the mode alone where it has no ACL, is given it as a POSIX one
  // (dcfs/nfs4_acl.h; kernel_facts_nfs_test, AnAclBehindAModeOfTheGroupsMask).
  bool nfs4_acls = false;

  // Whether the filesystem itself decides what the requester may do, by the
  // identity that the call goes out with: an NFS server does, for which the
  // check that the kernel made of the caller is not the last word (DirCacheFS::
  // AskAsCaller), and an ftruncate goes as who opened its descriptor
  // (fs/nfs/nfs4proc.c:nfs4_proc_setattr's ATTR_FILE, Linux v6.18), so a
  // truncate(2) goes by path. On a disk the check is the last.
  // Pinned: NfsFactsTest.AnFtruncateGoesAsWhoOpenedTheDescriptor
  bool checks_the_requester = false;

  // Whether an open that is both O_DIRECT and O_APPEND is refused, EINVAL, as
  // an NFS client does (fs/nfs/file.c:nfs_check_flags, Linux v6.18). The kernel
  // opens the backing file with the program's flags, and says EIO of any
  // failure, so DirCacheFS::Open says it first.
  // Pinned: NfsFactsTest.WhichOpensGetPassthroughOnAnNfsFile
  bool refuses_direct_append = false;

  // Whether a program is told ESTALE of an object whose handle is stale though
  // its name still holds it, as an NFS client tells it while its server does
  // not find the file, for a moment perhaps: a call by path is then made again,
  // once (fs/namei.c: retry_estale, Linux v6.18). Else it is EIO, as a disk's
  // filesystem says itself of an inode that it cannot read.
  // Pinned: FuseAbsentNameFactsTest.EstaleMakesTheKernelAskOnceMoreAndGiveThatError
  bool passes_on_a_stale_handle = false;

  // Generically an fsync of each object.
  SyncScheme sync_scheme = SyncScheme::kEachObject;

  // Whether a syncfs may return 0 with a change still on its way to the disk,
  // as an NFS client's, which waits for a page's WRITE but not for the COMMIT
  // that its answer brings (formal/nfs_sync.tla).
  // Read, not pinned: if it never did, the second syncfs would be for nothing
  // The next one waits for that COMMIT, and is told if it failed.
  // Pinned: NfsFactsTest.AnEvictedInodeTakesItsCommitErrorWithIt
  bool syncfs_leaves_commits = false;

  // ext4: it can be asked whether a write has failed (AskForFailedWrites). The
  // kernel may go on showing what such a write did not bring to the disk, until
  // a reboot, and the sync that a new cache owes may say nothing of it, as
  // somebody was told before (cache_state.made_on_boot). xfs and btrfs tell of
  // no file's data. An NFS client shows a size that the server refused while it
  // holds a write delegation of the file, and else what the server has.
  // Pinned: NfsDelegationFactsTest.ARefusedWriteShowsUnderADelegation
  bool tells_of_failed_writes = false;

  // Who can be asked what the disk has of a file (AskTheDisk), where the kernel
  // may go on showing what a failed write of the file's data did not bring
  // there. Generically nobody: ext4's stat is the disk's once it is synced, and
  // an NFS client shows the server's.
  // Pinned: FailedDataTest.TheFilesystemKnowsWhatTheDiskHas
  std::optional<DiskRecord> disk_record = std::nullopt;

  // How the filesystem's file handles hold an object's inode number and
  // generation, by which alone the object opens. dcfs then makes the nodeid and
  // the generation that it gives the kernel from these, so a handle that an NFS
  // client has outlives the cache. Generically not known: the nodeids count up,
  // the generations are random, and the cache alone knows whose they are.
  // Pinned: HandleBytesTest.TheHandleHoldsTheInodeNumberAndTheGenerationOfTheFile
  std::optional<HandleFormat> handle_format = std::nullopt;
  // The inode number that the root directory of a filesystem of this type has
  // (of a btrfs subvolume). Generically not known (XfsRootInode asks xfs).
  // Pinned: HandleBytesTest.TheRootDirectoryHasItsFilesystemsNumber
  std::optional<uint64_t> root_ino = std::nullopt;

  // Whether an O_EXCL create leaves the times that it answers with. Not on NFS:
  // knfsd keeps the client's verifier in them for a while, so it may stamp them
  // anew when the file's delegation is returned (fs/nfsd/nfs4proc.c:
  // nfsd4_create_file, fs/nfsd/nfs4state.c:nfsd4_finalize_deleg_timestamps,
  // Linux v7.3.9), which dcfs would take for an out-of-band change. It costs a
  // SETATTR for each file besides. CreateAt says what a create does instead.
  // Pinned: NfsDelegationFactsTest.WhatCreateMovesTheTimesOfTheFile
  bool exclusive_create_keeps_times = true;

  // Whether a copy_file_range(2) copies the bytes one after the other, and ends
  // at any signal with what it has (fs/splice.c:splice_from_pipe_next, Linux
  // v6.18). dcfs then makes it in pieces, as the signal that it is told of is
  // its caller's and not its own. Generically not known, and the copy is made
  // whole: where the blocks are shared it takes little time, and pieces would
  // let a reader see it half done.
  // Pinned: CopyFactsTest.OnlyACopyOfTheBytesEndsAtASignal
  bool copy_ends_at_a_signal = false;

  // Whether the type has choices of its own above (and tests on them): false
  // for a type that is served the generic way, of which the start warns
  // (GenericWayWarning).
  bool has_own_choices = false;
};

// What only the source itself says of how it is synced, `fd` a descriptor of
// its root: an ext4 has a journal or none, and with none is served the generic
// way, but for what it tells of a failure. The ext2 driver tells nothing.
void AskHowToSync(int64_t f_type, const FileDescriptor &fd,
                  BackingFilesystem &filesystem);

// OK if an ext4 (tells_of_failed_writes) has no write that failed while it was
// mounted, nor an error that it counted before and no e2fsck has cleared.
// kDataLoss if it may have, with what it says. Any other error if it gave no
// answer, as a sound one may not. Asked after a syncfs, which waits
// for the writes. `root` is the root of a mount of it, not idmapped. One that
// is not `writable` is asked for the count alone. What it does not tell of is
// in docs/design.md, "The database" (made_on_boot).
// Pinned: Ext4ToldFailureTest.AFailedWriteToTheFinalPlaceFailsTheAsking
// Pinned: Ext4NoJournalToldFailureTest.TheCountTellsOfMetadataAlone
absl::Status AskForFailedWrites(const BackingFilesystem &filesystem,
                                const FileDescriptor &root, bool writable);

// Whether the disk has the same of the regular file that `shown` is the stat of
// (with its size, mtime and ctime) as far as a failed write of its data can
// tell: on xfs the size, on btrfs those three. `root` is the root of a mount of
// the filesystem, opened without O_PATH; on xfs one that is not idmapped, on
// btrfs one of the file's subvolume. Only where there is a
// BackingFilesystem::disk_record. An error if it gives no answer. st_blocks is
// left out: xfs counts the room that it reserves for an overwritten clone, with
// no failure at all.
// Pinned: FailedDataTest.TheFilesystemKnowsWhatTheDiskHas
absl::StatusOr<StatOnDisk> AskTheDisk(const BackingFilesystem &filesystem,
                                      const FileDescriptor &root,
                                      const struct statx &shown);

// The btrfs handle of the root directory of the subvolume whose tree id is
// `tree_id`: objectid 256 (BTRFS_FIRST_FREE_OBJECTID) and generation 0, which
// fs/btrfs/export.c:btrfs_get_dentry does not check. On any other file system
// the handle names no object, and the kernel answers ESTALE.
// Pinned: SubvolFactsTest.ASubvolumeRootsHandleIsInode256OfItsTree
// Pinned: CloneFactsTest.ASubvolumesHandleOfNoSubvolumeIsStale
FileHandle SubvolumeRootHandle(uint64_t tree_id);

// How the file system whose statfs(2) f_type is `f_type` identifies itself:
// the one choice that needs no kernel release (BackingFilesystemFor's
// `identity`).
DeviceIdentity DeviceIdentityFor(int64_t f_type);

// Whether xattr `name` is one of `filesystem.derived_xattrs`.
bool IsDerivedXattr(const BackingFilesystem &filesystem, std::string_view name);

// The other name of the xattr `name`, if `filesystem` shows it under two.
std::optional<std::string_view> OtherNameOfXattr(
    const BackingFilesystem &filesystem, std::string_view name);

// How many bytes of the caller's buffer `filesystem` writes for the ioctl
// `cmd`, which answered `answer`: what it wrote, and zeros to the size that the
// command's number says. That can be more than is written, and a caller's
// buffer need not have room for it. The kernel copies to the caller as many
// bytes as a reply has (fs/fuse/ioctl.c:fuse_do_ioctl, Linux v6.18), so a reply
// has these and no more.
// FS_IOC_GETVERSION's number says a long, and each filesystem writes an int
// (fs/ext4/ioctl.c:__ext4_ioctl, fs/xfs/xfs_ioctl.c:xfs_file_ioctl,
// fs/btrfs/ioctl.c:btrfs_ioctl_getversion, Linux v6.18).
// Pinned: TrimLabelFactsTest.AnIoctlWritesItsTypeAndAVersionIsAnInt
size_t BytesWritten(const BackingFilesystem &filesystem, unsigned int cmd,
                    std::string_view answer);

// The choices for the file system whose statfs(2) f_type is `f_type`, on the
// kernel whose uname(2) release is `kernel_release` (as "6.12.114-0-virt";
// what does not start with a major and a minor number is not known to have
// any change).
BackingFilesystem BackingFilesystemFor(int64_t f_type,
                                       std::string_view kernel_release);

// What the start logs, as a WARNING, of a source served the generic way (a
// type with no choices of its own, BackingFilesystem::has_own_choices): which
// type, that dcfs has no tests on it, and what dcfs then cannot see.
std::string GenericWayWarning(int64_t f_type);

// A name for statfs(2)'s f_type, e.g. "ext2/3/4", and "fstype 0x<hex>" for
// one not in the table. For log and error messages only: no answer depends on
// it.
std::string FstypeName(int64_t f_type);

// What DeviceIdentity::kBtrfsFsInfo reads: the file system's uuid and the tree
// id of the subvolume `fd` (which may be O_PATH) is in.
struct BtrfsIdentity {
  std::array<uint8_t, kUuidBytes> fsid{};
  uint64_t tree_id = 0;
  bool subvolume_read_only = false;
};
absl::StatusOr<BtrfsIdentity> GetBtrfsIdentity(const FileDescriptor &fd);

// The tree id and uuid of the btrfs subvolume `fd` (which may be O_PATH) is
// in, from BTRFS_IOC_GET_SUBVOL_INFO (fs/btrfs/ioctl.c:
// btrfs_ioctl_get_subvol_info, Linux v6.18). ENOTTY for an inode on another
// filesystem, and for a snapshot's placeholder of a nested subvolume.
// Pinned: SubvolFactsTest.GetSubvolInfoNamesTheTreeUuidAndWhereItIsLinked
// Pinned: SubvolFactsTest.ASnapshotShowsAnEmptyPlaceholderForANestedSubvolume
absl::StatusOr<SubvolumeInfo> GetSubvolumeInfo(const FileDescriptor &fd);

// SyncScheme::kOneCommit's two calls. StartFilesystemCommit starts a commit of
// the running transaction, if there is one, and returns the transaction that
// WaitFilesystemCommit is to wait for (BTRFS_IOC_START_SYNC,
// BTRFS_IOC_WAIT_SYNC). It fails once the filesystem has, for good
// (fs/btrfs/transaction.c:start_transaction, Linux v6.18), but for a commit
// that fails while it looks for it: only the 0 of one begun later says that all
// before it succeeded.
// Pinned: BtrfsAbortFactsTest.StartSyncAndStatvfsSayStoppedWaitSyncDoesNot
absl::StatusOr<uint64_t> StartFilesystemCommit(const FileDescriptor &fd);
absl::Status WaitFilesystemCommit(const FileDescriptor &fd,
                                  uint64_t transaction);

}  // namespace dcfs

#endif  // DCFS_BACKING_FILESYSTEM_H_
