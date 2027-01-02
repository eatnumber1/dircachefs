// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What more than one of the files of //dcfs:dir_cache_fs uses, beside the
// class.
#ifndef DCFS_DIR_CACHE_FS_INTERNAL_H_
#define DCFS_DIR_CACHE_FS_INTERNAL_H_

#include <string_view>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// Steps the lifetime table `table` with `input` and returns its effects.
// Step refuses an input only while a hold it asked for (OpenHold) is not
// answered, and DirCacheFS asks for none yet: the table holds only the
// counts (dir_cache_fs.h, lookups_). A refusal is a broken invariant,
// logged, and changes nothing.
DaemonLifetimes::Effects StepLifetime(DaemonLifetimes &table,
                                      DaemonLifetimes::Input input);

// The inode flags (FS_*_FL) of `bytes`, what a FS_IOC_GETFLAGS answered or a
// FS_IOC_SETFLAGS was sent: the int the kernel reads and writes there, any
// byte that is missing taken as zero.
int InodeFlagsIn(std::string_view bytes);

// A refresh made only on the way out of a failed operation, whose own error
// is what gets replied: a failure of it is logged here, where it is consumed
// (docs/style.md 1.7), at --v=1. NotFound: the row is gone, nothing to
// record.
void NoteBestEffort(std::string_view what, const absl::Status &status);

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
inline constexpr std::string_view kAclAccessXattr = "system.posix_acl_access";

inline constexpr std::string_view kXattrsRemovedByWrite[] = {kCapabilityXattr};

// How long the kernel may keep a name, a missing name or attributes dcfs
// replied: forever (russ, 2026-10-17). Every change comes through dcfs,
// which drops what it changes before it replies (formal/kcache.tla,
// MC_kcache.cfg); what may change unseen gets 0 (AttrTimeoutFor,
// ReplyTimeoutFor, StubEntry). libfuse sends ULONG_MAX s and 999999999 ns,
// which the kernel never reaches (kernel_facts_test.cc's
// TheLongestTimeoutHasNotEndedAtTheNextWalk); a finite count near 2^64
// would not do. docs/design.md, "The kernel's cache timeouts", cites the
// sources.
inline constexpr absl::Duration kKernelCacheTimeout = absl::InfiniteDuration();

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
                                    const absl::Status &why);

// Whether `status` is a read of an xattr that raced with a writer: ERANGE
// from a sizing and a read that disagree (getxattr(2)). An ordinary writer
// causes it, so it is not logged as an error.
bool IsXattrRace(const absl::Status &status);

// Logs a side-effect xattr's read (or refresh) that failed, leaving it
// unknown: at ERROR, but for a race with a writer (NoteXattrRace) and a
// row gone (NotFound: invalidated meanwhile; nothing to record).
void NoteXattrReadFailure(std::string_view op, InodeId id,
                          std::string_view name, const absl::Status &status);

}  // namespace dcfs

#endif  // DCFS_DIR_CACHE_FS_INTERNAL_H_
