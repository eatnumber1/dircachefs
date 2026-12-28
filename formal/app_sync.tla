\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE app_sync ------------------------------
(***************************************************************************)
(* What a program gets from the calls it makes for durability through a    *)
(* dcfs mount (row F1643; README.md, "Application sync calls"). The        *)
(* contract, russ's ruling of 2026-12-19: once such a call has returned    *)
(* success, the changes it covers are durable on the backing filesystem,   *)
(* so a power loss right after it loses none of them. One action per kind  *)
(* of call, with its return; the property is over what a power loss        *)
(* takes away after an OK return.                                          *)
(*                                                                         *)
(* The calls, and what each reaches today:                                 *)
(*  - fsync(2) and fdatasync(2) of a file or a directory: passed through   *)
(*    to the backing object (DirCacheFS::Fsync, Fsyncdir; dcfs.tla's       *)
(*    FsyncOnly), so they cover what the backing's own fsync covers and no *)
(*    more (formal/no_stronger/). Here an object is what one fsync covers. *)
(*  - sync(2): a premise, the kernel's. ksys_sync syncs every superblock   *)
(*    (iterate_supers, fs/sync.c, Linux v7.3-rc7), the backing's included, *)
(*    which the daemon's clone of SOURCE keeps alive in whichever mount    *)
(*    namespace; it reports nothing (sync(2) has no failure).              *)
(*  - unmount: nothing. The stop (FinishRun) makes no request to the       *)
(*    backing's device (russ, 2026-12-22: "avoiding spinups during         *)
(*    shutdown"), so an unmount returns success with changes not yet       *)
(*    durable, as syncfs(2) does (limitations/app_sync_unmount.cfg: the    *)
(*    contract does not hold; README.md, "Making a dcfs mount durable").   *)
(*  - a read-only remount of the dcfs mount through mount.fuse.dcfs        *)
(*    (RemountDcfs): the kernel's remount first, which blocks every new    *)
(*    writer of the mount and refuses one already there                    *)
(*    (sb_prepare_remount_readonly, fs/namespace.c), then the daemon's     *)
(*    sync point asked by DCFS_IOC_SYNC (below); if that fails, the        *)
(*    remount fails, leaving the mount read-only over a read-only backing  *)
(*    and as it was otherwise. A remount by mount(2) without the helper    *)
(*    reaches no sync (limitations/app_sync_direct_remount.cfg).           *)
(*  - syncfs(2) of the dcfs mount: the kernel sends FUSE_SYNCFS only where *)
(*    fc->sync_fs is set (fs/fuse/inode.c:fuse_sync_fs, Linux v7.3-rc7),   *)
(*    never for a /dev/fuse server like dcfs, and returns 0                *)
(*    (limitations/app_sync_syncfs.cfg: the contract does not hold).       *)
(*  - DCFS_IOC_SYNC on any file of the mount (dcfs/dcfs_ioctl.h): a sync   *)
(*    point now (SyncBacking, then the cache's durable point).             *)
(*                                                                         *)
(* A write through dcfs reaches the backing before it returns: dcfs never  *)
(* grants FUSE_WRITEBACK_CACHE (fuse_init_policy_test), so a write is      *)
(* either passed through to the backing file by the kernel or served by    *)
(* the daemon's write to it. What it leaves not yet durable is the         *)
(* backing's page cache (`pending`), which the kernel's own writeback may  *)
(* write at any moment (Writeback) and a power loss drops. A writable      *)
(* shared mapping of a passthrough file holds the backing file             *)
(* (backing_file_mmap, fs/backing-file.c), not a file of the mount, so it  *)
(* writes on through a dead mount; but it counts as a writer of the mount  *)
(* (file_get_write_access, fs/open.c), so while it lasts a read-only       *)
(* remount of that mount is refused (EBUSY), as natively (MappedWrite).    *)
(*                                                                         *)
(* On Linux before 6.16, without passthrough, a shared mapping's pages go  *)
(* to the daemon as background WRITEs whose page writeback ended when they *)
(* were queued (fuse_writepage_locked's temporary folio, fs/fuse/file.c,   *)
(* v6.12; 0c58a97f919c removed it in v6.16), so a sync point the daemon    *)
(* runs before they arrive does not cover them (`queued`; QueuedWrites,    *)
(* limitations/app_sync_queued_writes.cfg).                                *)
(*                                                                         *)
(* Without passthrough, what a program stored through a shared mapping it  *)
(* still holds is in dirty pages of the FUSE inode (`queued` too;          *)
(* HeldStores). DCFS_IOC_SYNC does not start their WRITEs, on any kernel   *)
(* (limitations/app_sync_held_stores_ioctl.cfg). sync(2) starts them and   *)
(* does not wait for their replies (_sync.cfg) before Linux 6.16, in       *)
(* 6.18.68 and from 6.19 on (f9a49aa302a0, 76f9377cd2ab); the releases     *)
(* between do wait. fsync waits for them (all three:                       *)
(* kernel_facts_sync_calls_test's Declined cases), and a read-only remount *)
(* is refused while the mapping lasts (kernel_facts_fuse_cache_test,       *)
(* AMappingRefusesAReadOnlyRemount).                                       *)
(*                                                                         *)
(* Abstractions: a call that fails promises nothing and changes nothing    *)
(* here (but the remount's revert); the cache database's own durability is *)
(* durability.tla's; a failure of the cache's storage ends the run, whose  *)
(* mount then answers nothing (ENOTCONN) until it is unmounted.            *)
(*                                                                         *)
(* The Bug* constants are code the properties must catch; every real       *)
(* configuration sets them FALSE.                                          *)
(***************************************************************************)

CONSTANTS
    Objects,          \* what one fsync of the backing covers (a file, a
                      \* directory)
    CacheCanFail,     \* the cache's storage may fail (an I/O error)
    DirectRemounts,   \* a remount by mount(2) that runs no helper happens
    \* Linux before 6.16 without passthrough: a mapping's WRITEs may wait in
    \* FUSE's background queue after their writeback ended.
    QueuedWrites,
    \* Without passthrough: a mapping still held has dirty pages.
    HeldStores,
    \* Not the code: an fsync answered before what it covers is durable.
    BugFsyncAnswersEarly,
    \* Not the code: the helper's read-only remount with no sync (the code
    \* before row F1643: RemountDcfs made only the kernel's remount).
    BugRemountSkipsSync,
    \* Not the code: the sync first, then the kernel's remount, so that a
    \* write between the two is not covered.
    BugRemountSyncsBeforeFlip

ASSUME /\ Objects # {}
       /\ CacheCanFail \in BOOLEAN
       /\ DirectRemounts \in BOOLEAN
       /\ QueuedWrites \in BOOLEAN
       /\ HeldStores \in BOOLEAN
       /\ ~(QueuedWrites /\ HeldStores) \* one meaning of `queued` at a time
       /\ BugFsyncAnswersEarly \in BOOLEAN
       /\ BugRemountSkipsSync \in BOOLEAN
       /\ BugRemountSyncsBeforeFlip \in BOOLEAN

\* The kinds of call a program makes for durability.
Kinds == {"fsync", "sync", "unmount", "remount_ro", "syncfs", "ioctl"}

VARIABLES
    mounted,     \* dcfs is mounted
    ro,          \* its superblock is read-only
    \* Where the helper's read-only remount is: "none"; "flipped" (the
    \* kernel's remount done, the daemon's sync not yet); "synced" (the
    \* BugRemountSyncsBeforeFlip order: the sync done, the remount not yet).
    remount,
    cacheFailed, \* the cache's storage failed: the daemon serves nothing
    pending,     \* objects with a change not yet durable on the backing
    \* objects with a change that has not reached the daemon: a WRITE in
    \* FUSE's background queue, or with HeldStores a dirty page of a mapping
    queued,
    \* For each kind, the objects whose changes a call of it that returned
    \* OK covered, unchanged since.
    promised,
    broken       \* kinds whose promise a power loss broke (history)

vars == <<mounted, ro, remount, cacheFailed, pending, queued, promised,
          broken>>

TypeOK ==
    /\ mounted \in BOOLEAN /\ ro \in BOOLEAN /\ cacheFailed \in BOOLEAN
    /\ remount \in {"none", "flipped", "synced"}
    /\ pending \subseteq Objects /\ queued \subseteq Objects
    /\ promised \in [Kinds -> SUBSET Objects]
    /\ broken \subseteq Kinds

\* The daemon serves requests: mounted, its cache's storage sound.
Serving == mounted /\ ~cacheFailed

\* A call of kind `k` returned OK covering `objs`.
Promise(k, objs) == promised' = [promised EXCEPT ![k] = @ \cup objs]

-----------------------------------------------------------------------------
(* The program's writes, the kernel's writeback, the cache's failure.      *)

\* A change of `o` through dcfs: its backing's page cache holds it, not yet
\* durable, and no earlier call covers it. A read-only superblock refuses
\* it (mnt_want_write: EROFS), and so does a dead mount. With QueuedWrites
\* or HeldStores it may instead not have reached the daemon (`queued`).
Write(o) ==
    /\ Serving /\ ~ro
    /\ \/ /\ pending' = pending \cup {o} /\ UNCHANGED queued
       \/ /\ QueuedWrites \/ HeldStores
          /\ queued' = queued \cup {o}
          /\ UNCHANGED pending
    /\ promised' = [k \in Kinds |-> promised[k] \ {o}]
    /\ UNCHANGED <<mounted, ro, remount, cacheFailed, broken>>

\* A store through a writable shared mapping of a passthrough file: it
\* holds the backing file, so a dead mount does not stop it. A mapping made
\* through this mount refuses its read-only remount, with passthrough or
\* without (kernel_facts_fuse_cache_test, AMappingRefusesAReadOnlyRemount);
\* one made through an earlier mount, dead or unmounted lazily, does not, and
\* stores on after it. So `ro` is no guard here.
MappedWrite(o) ==
    /\ pending' = pending \cup {o}
    /\ promised' = [k \in Kinds |-> promised[k] \ {o}]
    /\ UNCHANGED <<mounted, ro, remount, cacheFailed, broken, queued>>

\* A queued WRITE reaches the daemon, which writes it to the backing.
Dequeue(o) ==
    /\ o \in queued /\ Serving
    /\ queued' = queued \ {o} /\ pending' = pending \cup {o}
    /\ UNCHANGED <<mounted, ro, remount, cacheFailed, promised, broken>>

\* The backing's own writeback makes `o`'s change durable.
Writeback(o) ==
    /\ o \in pending /\ pending' = pending \ {o}
    /\ UNCHANGED <<mounted, ro, remount, cacheFailed, promised, broken, queued>>

\* The cache's storage fails: the run is poisoned and ends; its mount is
\* dead (durability.tla's poisoned).
CacheFails ==
    /\ CacheCanFail /\ Serving
    /\ cacheFailed' = TRUE
    /\ UNCHANGED <<mounted, ro, remount, pending, promised, broken, queued>>

-----------------------------------------------------------------------------
(* The calls.                                                              *)

\* fsync or fdatasync of `o`, passed through: the backing's fsync of it,
\* after the kernel has waited for its WRITEs (fuse_sync_writes).
Fsync(o) ==
    /\ Serving
    /\ IF BugFsyncAnswersEarly
       THEN UNCHANGED <<pending, queued>>
       ELSE pending' = pending \ {o} /\ queued' = queued \ {o}
    /\ Promise("fsync", {o})
    /\ UNCHANGED <<mounted, ro, remount, cacheFailed, broken>>

\* sync(2): the kernel syncs every superblock, the backing's included,
\* whether dcfs serves or not.
Sync ==
    /\ pending' = {} /\ Promise("sync", Objects)
    /\ UNCHANGED <<mounted, ro, remount, cacheFailed, broken, queued>>

\* syncfs(2) of the dcfs mount: fuse_sync_fs returns 0 without a request.
Syncfs ==
    /\ mounted
    /\ Promise("syncfs", Objects)
    /\ UNCHANGED <<mounted, ro, remount, cacheFailed, pending, broken, queued>>

\* DCFS_IOC_SYNC: the daemon's sync point, replied OK once every backing
\* filesystem's syncfs and the cache's durable point have succeeded.
Ioctl ==
    /\ Serving
    /\ pending' = {} /\ Promise("ioctl", Objects)
    /\ UNCHANGED <<mounted, ro, remount, cacheFailed, broken, queued>>

\* umount: the daemon's stop syncs nothing (FinishRun), and no more does
\* the unmount of a dead mount, whose cache failed.
Unmount ==
    /\ mounted /\ remount = "none"
    \* (What an unmount does with queued WRITEs is not modelled.)
    /\ queued = {}
    /\ mounted' = FALSE /\ ro' = FALSE
    /\ Promise("unmount", Objects)
    /\ UNCHANGED <<remount, cacheFailed, pending, broken, queued>>

\* A new mount: a fresh run (a poisoned cache was deleted, or
\* the machine rebooted).
Mount ==
    /\ ~mounted /\ mounted' = TRUE /\ cacheFailed' = FALSE
    /\ UNCHANGED <<ro, remount, pending, promised, broken, queued>>

-----------------------------------------------------------------------------
(* The read-only remount through mount.fuse.dcfs.                          *)

\* With HeldStores: no mapping is held, and the pages of those that were are
\* in the backing file. From Linux 6.16 on an unmap waits for them
\* (fuse_vma_close); before, only until they are queued (QueuedWrites).
NoneHeld == HeldStores => queued = {}

\* The kernel's remount: no new writer from here on, and none left, no
\* writable mapping of this mount either (sb_prepare_remount_readonly refuses
\* with EBUSY otherwise: a step that changes nothing). In the bug's order it
\* comes after the sync, and the remount returns OK then.
RemountFlip ==
    /\ Serving /\ ~ro /\ NoneHeld
    /\ \/ /\ remount = "none" /\ ~BugRemountSyncsBeforeFlip
          /\ ro' = TRUE /\ remount' = "flipped"
          /\ UNCHANGED promised
       \/ /\ remount = "synced"
          /\ ro' = TRUE /\ remount' = "none"
          /\ Promise("remount_ro", Objects)
    /\ UNCHANGED <<mounted, cacheFailed, pending, broken, queued>>

\* The daemon's sync point (DCFS_IOC_SYNC). In the code's order it comes
\* after the flip, and the remount returns OK then; BugRemountSkipsSync
\* returns OK without it.
RemountSync ==
    /\ Serving
    /\ \/ /\ remount = "flipped"
          /\ pending' = IF BugRemountSkipsSync THEN pending ELSE {}
          /\ remount' = "none" /\ Promise("remount_ro", Objects)
       \/ /\ remount = "none" /\ BugRemountSyncsBeforeFlip /\ ~ro
          /\ pending' = {} /\ remount' = "synced"
          /\ UNCHANGED promised
    /\ UNCHANGED <<mounted, ro, cacheFailed, broken, queued>>

\* The sync fails (a backing's syncfs, or the cache's durable point, or a
\* dead daemon): the remount fails, promising nothing, and leaves the mount
\* read-only (a read-only backing, or a revert that failed too) or as it
\* was.
RemountSyncFails ==
    /\ remount = "flipped"
    /\ ro' \in BOOLEAN /\ remount' = "none"
    /\ UNCHANGED <<mounted, cacheFailed, pending, promised, broken, queued>>

\* A read-only remount by mount(2) with no helper: the kernel's
\* fuse_reconfigure syncs nothing below dcfs (fuse_sync_fs, as Syncfs).
DirectRemount ==
    /\ DirectRemounts /\ mounted /\ ~ro /\ remount = "none" /\ NoneHeld
    /\ ro' = TRUE /\ Promise("remount_ro", Objects)
    /\ UNCHANGED <<mounted, remount, cacheFailed, pending, broken, queued>>

\* Back to read-write: nothing to sync.
RemountRW ==
    /\ mounted /\ ro /\ remount = "none"
    /\ ro' = FALSE
    /\ UNCHANGED <<mounted, remount, cacheFailed, pending, promised, broken,
                   queued>>

-----------------------------------------------------------------------------

\* The power fails: every change not yet durable is lost, and so is every
\* promise that covered one. The machine starts again with nothing mounted.
PowerLoss ==
    /\ broken' = broken \cup {k \in Kinds :
                                promised[k] \cap (pending \cup queued) # {}}
    /\ pending' = {} /\ queued' = {} /\ promised' = [k \in Kinds |-> {}]
    /\ mounted' = FALSE /\ ro' = FALSE /\ remount' = "none"
    /\ cacheFailed' = FALSE

Init ==
    /\ mounted = TRUE /\ ro = FALSE /\ remount = "none"
    /\ cacheFailed = FALSE /\ pending = {} /\ queued = {}
    /\ promised = [k \in Kinds |-> {}] /\ broken = {}

Next ==
    \/ \E o \in Objects : \/ Write(o) \/ MappedWrite(o) \/ Dequeue(o)
                         \/ Writeback(o) \/ Fsync(o)
    \/ CacheFails \/ Sync \/ Syncfs \/ Ioctl \/ Unmount \/ Mount
    \/ RemountFlip \/ RemountSync \/ RemountSyncFails \/ DirectRemount
    \/ RemountRW \/ PowerLoss

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties: for each kind, a power loss after an OK return loses none   *)
(* of what it covered. The first four hold; SyncfsKept and UnmountKept are *)
(* the contract that syncfs(2) and an unmount do not keep.                 *)

FsyncKept == "fsync" \notin broken
SyncKept == "sync" \notin broken
\* Row F1643's fix (known_bugs/app_sync_remount_skips_sync and
\* app_sync_remount_syncs_before_flip expect it violated without it, or in
\* the other order; limitations/app_sync_direct_remount.cfg with mount(2),
\* app_sync_queued_writes.cfg with WRITEs still queued). It holds with
\* MappedWrite: a store after the remount is covered by no promise.
RemountKept == "remount_ro" \notin broken
IoctlKept == "ioctl" \notin broken
SyncfsKept == "syncfs" \notin broken
UnmountKept == "unmount" \notin broken
=============================================================================
