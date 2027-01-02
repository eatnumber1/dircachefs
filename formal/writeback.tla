\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE writeback ------------------------------
(***************************************************************************)
(* The kernel's writeback beside dcfs's sync points (row F3061; russ,      *)
(* 2026-12-23: "Make sure the formal model properly covers the behavior    *)
(* for all possible phases of the two timers of dcfs's and the kernel's    *)
(* writeback. Also make sure that the kernel's high-water mark             *)
(* early-writeback is covered too"; "and also the model in covering those  *)
(* should reason about disk spinups"). README.md ("The writeback model")   *)
(* explains it; this comment says what is in it.                           *)
(*                                                                         *)
(* There is no clock. The kernel, other programs, dcfs, the holders of a   *)
(* file and the disk are actors whose steps interleave freely, any number  *)
(* of times, so every phase of the two timers against each other is an     *)
(* interleaving, and no property rests on when anything runs. A point is   *)
(* every backing step on its own: the kernel may write, commit or fail     *)
(* between any two of them, and between a mutation's phases.               *)
(*                                                                         *)
(* The backing. One change of an object is not kept as a value but as how  *)
(* far it has got (`st`), which is all a clean row may be wrong about; so  *)
(* the state space is finite with no bound on mutations, points or kernel  *)
(* steps:                                                                  *)
(*   "dirty"  in memory only;                                              *)
(*   "wrote"  (S, with SizeLate) its data written, its size in no          *)
(*            transaction yet;                                             *)
(*   "trans"  in the filesystem's open transaction or log;                 *)
(*   "clean"  durable.                                                     *)
(* The items, metadata all: dcfs caches no contents, so a row stands for   *)
(* none (data written over in place and lost with a drive's cache is no    *)
(* violation here).                                                        *)
(*   D, E  a directory's entries and attributes;                           *)
(*   ND,   F's name in D and in E: its entry's last change there, made or  *)
(*   NE    gone (`names`: where F is now);                                 *)
(*   M     F's mode, owner, times and xattrs;                              *)
(*   S     F's size and blocks. A delayed allocation puts them in a        *)
(*         transaction only once the data is written back;                 *)
(*   P     the ext4 test write's own transaction (a same-value xattr set). *)
(*                                                                         *)
(* The kernel (Linux v6.18).                                               *)
(*   KWrite: the flusher writes one dirty item, whatever its age. Above    *)
(*     vm.dirty_background_* every dirty inode is eligible                 *)
(*     (fs/fs-writeback.c:wb_writeback, for_background: dirtied_before =   *)
(*     jiffies) and it stops as soon as wb_over_bg_thresh is false, so a   *)
(*     partial set is normal; the write of an expired inode (for_kupdate)  *)
(*     is the same step for an old one. For safety the two are one.        *)
(*   KSizes: with SizeLate, the end of a write puts F's size in a          *)
(*     transaction in a step of its own, after the pages' writeback has    *)
(*     ended: btrfs (fs/btrfs/extent_io.c:end_bbio_data_write queues       *)
(*     btrfs_finish_one_ordered). ext4 logs the size as it maps the blocks *)
(*     and xfs before it ends the pages' writeback                         *)
(*     (fs/ext4/inode.c:mpage_map_and_submit_extent,                       *)
(*     fs/xfs/xfs_aops.c:xfs_end_ioend).                                   *)
(*   KCommit: the filesystem's own commit (jbd2's, xfs's log worker's,     *)
(*     btrfs's transaction_kthread's) makes durable some of what is in the *)
(*     transaction. Some, not all: a change made while a commit runs is in *)
(*     the next one, and leaving an item behind is the only trace of that  *)
(*     here. (More than xfs does, whose log is one order.)                 *)
(*   KCommitFails: the commit's I/O fails, at any moment, also with        *)
(*     nothing of dcfs's running. From then on nothing becomes durable     *)
(*     until the filesystem is mounted again. ext4 does not notice by      *)
(*     itself ("silent": jbd2's journal is aborted, ext4 sees it when a    *)
(*     handle next starts, fs/ext4/ext4_jbd2.c:ext4_journal_check_start:   *)
(*     KNotices); xfs and btrfs latch it at once ("latched").              *)
(*   KWriteFails: the write of F's data fails (DataCanFail). ext4 may have *)
(*     logged the size already; on xfs and btrfs it never reaches the disk *)
(*     (`lost`: fs/xfs/xfs_aops.c:xfs_end_ioend leaves xfs_setfilesize     *)
(*     out). One fsync of F is told (`ferr`), whoever makes it.            *)
(*   KDirFails: the write of a directory's block fails (DirsCanFail), on a *)
(*     filesystem with no journal (generic: ext2, ext4 without one). One   *)
(*     fsync of the directory is told ("unheard" in `st`), and what it had *)
(*     not on the disk never comes there ("lost"), nor, as nothing says    *)
(*     better, what changes in it later.                                   *)
(* What dcfs's calls answer after a failure is measured on 6.18.65 or read *)
(* from the source: docs/plan/notes/fsync-without-spinups-2026-12-23.md    *)
(* and 24.8-remembering-a-failed-sync.md, "What the kernels do" (Says).    *)
(*                                                                         *)
(* The filesystem, FS. "generic" is any Linux filesystem: only what the    *)
(* manual pages promise (fsync(2), syncfs(2)). An fsync of a file makes    *)
(* its data and attributes durable, not its name; of a directory, its      *)
(* entries; syncfs everything. An entry made durable does not bring its    *)
(* object: ext4 without a journal writes the directory's own blocks and    *)
(* inode. The others log both together, and there the object comes with    *)
(* it, no older than its creation (BornWithName).                          *)
(* Anything else may become durable at any                                 *)
(* moment or never, in any order, no object covers another, and a failure  *)
(* shows only as an error returned (FailureTold: by every sync call after  *)
(* it; one that no call reports cannot be seen,                            *)
(* limitations/writeback_generic_untold.cfg). The others are that          *)
(* filesystem with more promises, each where a scheme uses it:             *)
(*   ext4   a directory's fsync commits the whole transaction ("fsync      *)
(*          root" in Own); a failed commit refuses every later handle      *)
(*          (Proofs, NeedsProof); a size is logged before the pages'       *)
(*          writeback ends (SizeLate FALSE; "write F" in FileCovered);     *)
(*   xfs    a shut down filesystem says so with no I/O ("signal" in Says); *)
(*   btrfs  START_SYNC and WAIT_SYNC commit the whole transaction ("wait   *)
(*          commit" in Own), and START_SYNC fails once a commit has        *)
(*          (StartTells) and once it is shut down (KShutdown), which       *)
(*          statvfs does not show. But one that finds the transaction      *)
(*          committing answers 0 if that commit fails under it             *)
(*          (StartRaces), so only one begun later tells ("signal").        *)
(*                                                                         *)
(* dcfs. Phase 1, the syscall and phase 3 of a mutation; a sync point      *)
(* (SyncBegin, one step for each backing call, Clear, Durable) at any      *)
(* moment no request runs, also before the kernel has written anything and *)
(* long after; its daemon's crash and start; a power loss at any moment.   *)
(* `Scheme`:                                                               *)
(*   "syncfs"  the code: one syncfs;                                       *)
(*   "fsyncs"  the plan before 2026-12-23: an fsync of each object with a  *)
(*             row, and `Signal`, when the point asks the filesystem for   *)
(*             its failure (24.8: ext4's test write, xfs's statx);         *)
(*   "new"     the plan (docs/plan/notes/sync-timer-design-2026-12-23.md,  *)
(*             step 2).                                                    *)
(*     generic: an fsync of each object with a row (russ, 2026-12-23: "For *)
(*     syncing, I think we can still do fsync"), one object at a time,     *)
(*     requests served between two (`left`), and its row cleared at once.  *)
(*     Where BornWithName holds (xfs, NFS), a directory's clears with it   *)
(*     the rows of new objects it holds, not changed since (Needs); any    *)
(*     other object needs its own, once no                                 *)
(*     directory that holds it is dirty. One that cannot be fsynced        *)
(*     (~Openable: a symlink, a FIFO, a socket, a device node) keeps its   *)
(*     row, where BornWithName holds only if changed since its create.     *)
(*     ext4: written files' data waited for (sync_file_range), one fsync   *)
(*     of the root, a full journal commit; it answers 0 over an aborted    *)
(*     journal too, so the rows it covered are only `pend`, and go when a  *)
(*     later change of dcfs's that must start a journal handle succeeds    *)
(*     (Proofs). Requests are served between the two calls, so a file      *)
(*     changed there keeps its row: its data is in neither.                *)
(*     xfs: as generic, the signal read after each fsync. No other row is  *)
(*     covered by another object's fsync: xfs_dir_fsync forces the log to  *)
(*     that directory's last change only, and a file's size is logged at   *)
(*     its writeback, whenever that is.                                    *)
(*     btrfs: each written file's data waited for (sync_file_range);       *)
(*     START_SYNC and WAIT_SYNC, one commit; an fsync of each written      *)
(*     file, which finds nothing left to log unless its size came late or  *)
(*     it was written since; START_SYNC again. Requests are served between *)
(*     any two. The commit covers every row there is then (`pend`), names  *)
(*     and all, and a change since takes its row out again. An fsync may   *)
(*     answer 0 over a failed filesystem, so the rows go only when the     *)
(*     last START_SYNC has answered 0: a failure is for good, so it says   *)
(*     there was none before it began. What fails after that test, in the  *)
(*     last one's own race too, takes away nothing the point claims        *)
(*     (ClearedMeansSynced).                                               *)
(* A point may keep F's row and take no step for it: `c` in CallsFor. With *)
(* Asked a program may ask for a sync too, which is one syncfs on every    *)
(* filesystem.                                                             *)
(*                                                                         *)
(* Writes no request shows (row F3025): `unseen`, who may still store to F *)
(* with no request: a program with F open for writing ("writer"), or a     *)
(* mapping after its last close until the kernel's last FORGET ("map"), or *)
(* the same on a dead mount after the daemon's crash ("dead", then "gone"  *)
(* once the last has ended and dcfs has not looked). `bit` is F's row's    *)
(* written bit. With LazyTime (a lazytime mount) the times a store or an   *)
(* overwrite changes stay in memory until the inode is written for another *)
(* reason, its expiry or its own fsync (I_DIRTY_TIME).                     *)
(*                                                                         *)
(* A new cache (rows F3151 and F3226, `Deletes`): the cache is deleted and *)
(* made anew on the same boot, over a filesystem that may have told of its *)
(* failure already (NewCache). No row then says what the kernel shows and  *)
(* the disk has not. So the start asks the filesystem (MayHaveFailed), and *)
(* if that may have failed the cache itself says that it is no older than  *)
(* the boot (`fresh`): a start on another boot knows nothing it says       *)
(* (DoubtsFresh).                                                          *)
(*                                                                         *)
(* The disk (disk.tla): each step does the I/O its state asks for, with    *)
(* its cause; `Disk` FALSE leaves it out (the safety configurations).      *)
(*                                                                         *)
(* Left out, with why:                                                     *)
(*  - A kernel step that succeeds need not be there for safety: it only    *)
(*    takes away states a power loss may leave, which every property       *)
(*    quantifies over, and no step of dcfs's reads how far a change has    *)
(*    got. That is the argument for dcfs.tla's BCrash, which has no kernel *)
(*    step but KernelWriteback. It fails for a step that fails (what later *)
(*    calls answer depends on it) and for spin-ups (a call's I/O depends   *)
(*    on what is left to write), so they are all here.                     *)
(*  - The order in which a power loss keeps changes (dcfs.tla's regimes):  *)
(*    here it may keep any part of what is not durable.                    *)
(*  - The cache's commits a power loss may lose are here (`dbOpts`), but   *)
(*    not its database's failures (durability.tla).                        *)
(*  - One request at a time, as the code serves them, but for a change     *)
(*    under way of an object outside the model (`flight`, Overlap):        *)
(*    dcfs.tla interleaves mutations with a sync point.                    *)
(*  - A failed write of a block to its final place, after the commit that  *)
(*    logged it: no fsync tells it, syncfs once. No scheme covers it.      *)
(***************************************************************************)
EXTENDS FiniteSets, disk

CONSTANTS
    FS,           \* "generic", "ext4", "xfs" or "btrfs"
    Journal,      \* FALSE: ext4 mounted without one
    LazyTime,     \* a lazytime mount
    Openable,     \* F can be fsynced: a file or a directory
    SizeLate,     \* a write's size joins a transaction after its writeback
    Scheme,       \* "syncfs", "fsyncs" or "new"
    Signal,       \* "none", "before" or "after" the point's other steps
    Changes,      \* the mutations: subset of "D", "E" (a change of that
                  \* directory), "rename" (of both), "create" (F, in D),
                  \* "chmod" (of F: any change with no proof), "read" (of
                  \* F, which moves its access time), "setxattr"
                  \* (of F), "open" (F for writing), "move" (F to the
                  \* other directory), "link" (F into E too), "unlink" (the
                  \* one in D of two names)
    CommitCanFail, DataCanFail,
    Others,       \* other programs' sync calls, which take error reports
    DaemonDies,   \* crash and start of the daemon
    Asked,        \* a program may ask for a sync (DCFS_IOC_SYNC)
    Overlap,      \* a change of an object outside the model may be under
                  \* way while a point runs
    Disk,         \* count spin-ups
    \* When a point may begin (spin-ups): "any", "settled" (the kernel has
    \* written and committed everything) or "never" (the baseline).
    PointWhen,
    HoldsDirs,    \* dcfs keeps a descriptor of each object with a row
    IdleInPoint,  \* the disk may go idle between two steps of one point
    MaxChanges    \* 0: no bound

Meta == {"D", "E", "ND", "NE", "M", "P"}
Items == Meta \cup {"S"}
Rows == {"D", "E", "F"}

ASSUME /\ FS \in {"generic", "ext4", "xfs", "btrfs"}
       /\ Scheme \in {"syncfs", "fsyncs", "new"}
       /\ Signal \in {"none", "before", "after"}
       /\ Signal # "none" => FS # "generic" /\ Scheme # "syncfs"
       /\ ~Journal => FS = "ext4"
       /\ Changes \subseteq {"D", "E", "rename", "create", "chmod", "read",
                             "setxattr", "open", "move", "link", "unlink"}
       /\ ~Openable => "open" \notin Changes
       /\ {Journal, LazyTime, Openable, Asked, SizeLate, CommitCanFail,
           DataCanFail, Others, DaemonDies, Overlap, Disk, HoldsDirs,
           IdleInPoint}
            \subseteq BOOLEAN
       /\ PointWhen \in {"any", "settled", "never"} /\ MaxChanges \in Nat

VARIABLES
    st,       \* how far each item's last change has got
    names,    \* the directories that hold a name of F
    born,     \* F's metadata has not changed since its create, whose name
              \* is not durable yet
    ab,       \* the filesystem: "ok", or failed: "silent" or "latched"
    told,     \* a syncfs has been told of the failure (ext4: once)
    lost,     \* some of F's size was not written, and never will be: "no",
              \* "lost", or "evicted", the kernel has dropped the inode since
              \* and a new open shows the size the disk has
    ferr,     \* ... and no fsync of F has been told yet
    unseen,   \* who may store to F with no request
    db,       \* the cache: its dirty rows, what F's row needs (Needs), the
              \* objects whose attributes and names it knows, F's hold,
              \* whether it was made on this boot (`fresh`), and whether it
              \* has a name of F from a phase 1, and no row (`unmade`)
    dbOpts,   \* the cache's states a power loss may leave
    at,       \* where the daemon is
    op,       \* ... its mutation, or its sync point's local state
    left,     \* the point's objects still to come, a set of calls for each:
              \* requests are served between two of them
    pend,     \* the rows a point has covered, their proof still to come
              \* (ext4), or their point's last call (btrfs); on generic
              \* and xfs the directories that had no row at some moment of
              \* this point since F last changed (Tag); and Unrecorded
    flight,   \* the change of another object under way: "no", or whether
              \* it began ("new") after the last point's steps, or not
    inmem,    \* the objects whose inode the kernel still has in memory
    chg,      \* changes so far, at most MaxChanges (0 with no bound)
    seen      \* ghost of the reach witnesses (Witness)

diskVars == <<dev, spinups, causes>>
backing == <<st, names, born, ab, told, lost, ferr>>
daemon == <<db, dbOpts, at, op, left, pend, flight>>
rest == <<inmem, chg, seen>>
vars == <<backing, unseen, daemon, rest, diskVars>>

NoOp == [kind |-> "none", todo |-> {}, done |-> {}, bad |-> FALSE,
         cset |-> {}, fbad |-> FALSE, dbad |-> {}]

\* The schemes that fsync each object.
FsyncEach == \/ FS \in {"generic", "xfs"} /\ Scheme = "new"
             \/ Scheme = "fsyncs"

\* On btrfs a row waits for its point's last call (`pend`), and no change of
\* dcfs's proves anything.
WaitsForCommit == Scheme = "new" /\ FS = "btrfs"

\* In `pend`: directory d had no row at some moment of this point, and F has
\* not changed since, so the name d has of it is durable whatever came into d
\* later. (dcfs: d's row is younger than the point, and the guards show no
\* change of F since it began.)
Tag(d) == IF d = "D" THEN "D synced" ELSE "E synced"
\* ... and F's own call returned 0 in this point, and F has not changed since:
\* on btrfs its fsync after the commit, which `pend` has it for, on ext4 what
\* comes before the commit (WrittenStep).
Tags == {"D synced", "E synced", "F synced"}
TagsFor(rows) == IF FsyncEach THEN {Tag(d) : d \in {"D", "E"} \ rows} ELSE {}
\* What a change ends: known_bugs/writeback_moved_in_point (generic) and
\* writeback_changed_since_commit (btrfs) override it.
ChangeEndsCover == TRUE
\* ... on ext4 that F's own call covers it too: requests are served between
\* that call and the commit. (dcfs: no change of F since the point began, not
\* since its commit did.) known_bugs/writeback_written_between overrides it.
ChangeEndsOwnCall == TRUE
Ended == IF ChangeEndsOwnCall THEN Tags ELSE Tags \ {"F synced"}
\* A failed fsync of F whose mark the cache's database refused: the daemon
\* remembers it, and its stop is no orderly one.
\* known_bugs/writeback_failure_unrecorded forgets it.
Unrecorded == "F unrecorded"
Remembers == TRUE
\* ... and the same of a directory.
UnrecordedOf(d) == IF d = "D" THEN "D unrecorded" ELSE "E unrecorded"
DirsUnrecorded == {"D unrecorded", "E unrecorded"}
\* The rows a change of dcfs's may prove (ext4).
Provable == pend \ (Tags \cup {Unrecorded} \cup DirsUnrecorded)
\* What F's row needs, a later one covering the earlier: "created", a new
\* object not changed since; "changed"; "written", its data may have grown
\* it; "failed", an fsync of it failed, and nothing dcfs can call in this
\* instance of the filesystem says it again.
Needs == <<"created", "changed", "written", "failed">>
Rank(n) == CHOOSE i \in 1..4 : Needs[i] = n
More(a, b) == IF Rank(a) < Rank(b) THEN b ELSE a
Written(d) == Rank(d.need) >= 3

\* xfs has two flags. A log write that fails sets the log's first and then the
\* mount's (fs/xfs/xfs_log.c:xlog_force_shutdown, v6.18); between the two, a
\* few statements, an fsync may return 0 over it and the mount's flag, which
\* the signal reads, says nothing. limitations/writeback_flags_apart.cfg puts
\* a moment between them.
XfsFlagsApart == FALSE

TypeOK ==
    /\ st \in [Items -> {"clean", "trans", "wrote", "dirty", "unheard", "lost"}]
    /\ names \subseteq {"D", "E"} /\ names # {}
    /\ ab \in {"ok", "silent", "latched", "shut"}
    /\ ab = "shut" => FS = "btrfs"
    /\ ab = "silent" =>
          FS \in {"ext4", "generic"}
                 \cup (IF XfsFlagsApart THEN {"xfs"} ELSE {})
    /\ {born, told, ferr} \subseteq BOOLEAN
    /\ lost \in {"no", "lost", "evicted"}
    /\ unseen \in {"no", "writer", "map", "dead", "gone"}
    /\ \A d \in dbOpts \cup {db} :
         /\ d.rows \subseteq Rows /\ d.known \subseteq Rows
         /\ d.need \in {"created", "changed", "written", "failed"}
         /\ {d.hold, d.fresh, d.unmade} \subseteq BOOLEAN
         /\ d.unmade => "F" \notin d.rows \cup d.known
         /\ "F" \notin d.rows => d.need = "created"
         /\ d.dfail \subseteq d.rows \cap {"D", "E"}
    /\ db \in dbOpts
    /\ pend \subseteq db.rows \cup Tags \cup {Unrecorded} \cup DirsUnrecorded
    /\ at \in {"idle", "sys", "rec", "sync", "durable", "down"}
    /\ flight \in {"no", "old", "new"}
    /\ inmem \subseteq Rows /\ chg \in 0..MaxChanges
    /\ dev \in {"spun", "idle"} /\ spinups \in 0..SatMax

\* The ghost of the reach witnesses, constant but where a configuration
\* turns it on (Witness <- On): `k`, a kernel step has run; `last`, a point
\* has ended ("point"), or an object of it ("mid"), and a commit has failed
\* since a point ("failed").
Witness == FALSE
On == TRUE
Off == FALSE
Note(k, last) == seen' = IF Witness THEN [k |-> k, last |-> last] ELSE seen
KernelRan == Note(TRUE, seen.last)

IO(io, cause) ==
    IF Disk THEN DiskIO(io, cause) ELSE UNCHANGED diskVars
NoIO == UNCHANGED diskVars

\* What a sync writes: not what is lost.
Gone == {"unheard", "lost"}
Undone(set) == {i \in set : st[i] \notin {"clean"} \cup Gone}
InTrans == {i \in Items : st[i] = "trans"}
\* With F's name, F as its create left it: not what fsync(2) promises, and not
\* so on ext4 without a journal (fs/ext4/fsync.c:ext4_fsync_nojournal, v6.18).
\* MC_writeback_nfs_names.cfg turns it on.
BornWithName == FS # "generic"
With(set) == set \cup (IF BornWithName /\ born /\ "ND" \in set THEN {"M"}
                      ELSE {})
Cleaned(set) ==
    [i \in Items |-> IF i \in With(set) /\ st[i] \notin Gone THEN "clean"
                     ELSE st[i]]
\* `born` ends with the name's durability.
StillBorn(set) == born /\ "ND" \notin set
\* The states F's metadata may have after a store: its times in memory
\* alone on a lazytime mount (the inode may be written for another reason
\* too, a grown file's say), else in the transaction.
\* btrfs has no use for the option: it puts a time that changes in a
\* transaction (fs/btrfs/inode.c:btrfs_update_time, v6.18).
Lazy == LazyTime /\ FS # "btrfs"
StoreTimes == IF Lazy THEN {"dirty", "trans"} ELSE {"trans"}

-----------------------------------------------------------------------------
(* The kernel, other programs, the disk. Any of these may run at any       *)
(* moment, the daemon up or down.                                          *)

Kernel == UNCHANGED <<unseen, daemon, inmem, chg>>

KWrite ==
    /\ \E i \in {"M", "S"} :
         /\ st[i] = "dirty" /\ (i = "S" => ab = "ok")
         /\ st' = [st EXCEPT ![i] = IF i = "S" /\ SizeLate THEN "wrote"
                                    ELSE "trans"]
         /\ IO(i = "S", "write")
    /\ KernelRan /\ Kernel 
    /\ UNCHANGED <<names, born, ab, told, lost, ferr>>

KSizes ==
    /\ st["S"] = "wrote" /\ ab = "ok" /\ st' = [st EXCEPT !["S"] = "trans"]
    /\ KernelRan /\ Kernel /\ NoIO 
    /\ UNCHANGED <<names, born, ab, told, lost, ferr>>

\* limitations/writeback_error_unheard.cfg: the error reaches no fsync.
WriteErrorHeard == TRUE
KWriteFails ==
    /\ DataCanFail /\ st["S"] = "dirty"
    \* ext4 logs the size of blocks it has allocated, or could not allocate
    \* them and drops the pages (fs/ext4/inode.c:mpage_map_and_submit_extent).
    /\ \E logged \in {FALSE} \cup {FS = "ext4"} :
         /\ st' = [st EXCEPT !["S"] = IF logged THEN "trans" ELSE "clean"]
         /\ lost' = IF logged THEN lost ELSE "lost"
    /\ ferr' = WriteErrorHeard
    /\ IO(TRUE, "write") /\ KernelRan /\ Kernel
    /\ UNCHANGED <<names, born, ab, told>>

DirsCanFail == FALSE
Entry(d) == IF d = "D" THEN "ND" ELSE "NE"
KDirFails ==
    /\ DirsCanFail /\ FS = "generic" /\ ab = "ok"
    /\ \E d \in {"D", "E"} :
         LET undone == Undone({d, Entry(d)})
         IN /\ undone # {}
            /\ st' = [i \in Items |-> IF i = d THEN "unheard"
                                    ELSE IF i \in undone THEN "lost" ELSE st[i]]
    /\ IO(TRUE, "write") /\ KernelRan /\ Kernel
    /\ UNCHANGED <<names, born, ab, told, lost, ferr>>

\* The kernel drops F's inode once its data is written, or could not be, and
\* with it the error (the mapping's wb_err goes with the inode): before the last
\* FORGET too, where dcfs holds no descriptor of a written file.
KForgetsError ==
    /\ lost = "lost" /\ unseen \in {"no", "map"} /\ st["S"] = "clean"
    /\ lost' = "evicted" /\ ferr' = FALSE
    /\ Kernel /\ NoIO /\ UNCHANGED <<st, names, born, ab, told, seen>>
\* dcfs opens F or reads its attributes: it sees another size than its own if
\* the inode came back from the disk, and records that one (OpenNode,
\* ReconcileAttrs). known_bugs/writeback_evicted_size overrides it.
SeesTheDisk == TRUE
LostSeen == IF lost = "evicted" /\ SeesTheDisk THEN "no" ELSE lost

\* (With Disk, the whole transaction: a part would count commits the
\* filesystem does not make.)
KCommit ==
    /\ ab = "ok" /\ InTrans # {}
    /\ \E set \in IF Disk THEN {InTrans} ELSE (SUBSET InTrans) \ {{}} :
         /\ st' = Cleaned(set) /\ born' = StillBorn(set)
         /\ IO(TRUE, IF set = {"P"} THEN "test write" ELSE "commit")
    /\ KernelRan /\ Kernel /\ UNCHANGED <<names, ab, told, lost, ferr>>

\* Whether a generic filesystem that has failed tells every later sync
\* call. limitations/writeback_generic_untold.cfg turns it off.
FailureTold == TRUE
Failed == IF \/ FS = "ext4" \/ (FS = "generic" /\ ~FailureTold)
             \/ (FS = "xfs" /\ XfsFlagsApart)
          THEN "silent"
          ELSE "latched"
KCommitFails ==
    /\ CommitCanFail /\ ab = "ok" /\ InTrans # {}
    /\ ab' = Failed /\ told' = FALSE
    /\ IO(TRUE, "commit") /\ Kernel /\ UNCHANGED <<st, names, born, lost, ferr>>
    /\ Note(TRUE, IF seen.last = "point" THEN "failed" ELSE seen.last)

\* btrfs, from some release after 6.18: a shutdown, by its ioctl or a lost
\* device, at any moment. It fails every transaction and does not make the
\* filesystem read-only (fs/btrfs/fs.h:btrfs_force_shutdown, v7.3-rc7).
KShutdown ==
    /\ CommitCanFail /\ FS = "btrfs" /\ ab = "ok" /\ ab' = "shut"
    /\ Kernel /\ NoIO /\ UNCHANGED <<st, names, born, told, lost, ferr, seen>>

\* Some program's change starts a journal handle on the aborted journal.
KNotices ==
    /\ ab = "silent" /\ FS \in {"ext4", "xfs"} /\ Journal /\ ab' = "latched"
    /\ Kernel /\ NoIO /\ UNCHANGED <<st, names, born, told, lost, ferr, seen>>

\* Another program's syncfs, or its fsync of F, is told of the failure in
\* dcfs's place. (That its call also writes and commits is KWrite's and
\* KCommit's.)
OtherSync ==
    /\ Others
    /\ \/ ab # "ok" /\ ~told /\ told' = TRUE /\ UNCHANGED ferr
       \/ ferr /\ ferr' = FALSE /\ UNCHANGED told
    /\ Kernel /\ NoIO /\ UNCHANGED <<st, names, born, ab, lost, seen>>

\* The kernel drops an inode from memory: not one with a change it has not
\* written, nor F while a file, a mapping or dcfs's hold pins it.
ItemsOf(o) == CASE o = "D" -> {"D", "ND"} [] o = "E" -> {"E", "NE"}
                [] o = "F" -> {"M", "S"}
KEvict ==
    /\ Disk
    /\ \E o \in inmem :
         /\ \A i \in ItemsOf(o) : st[i] \in {"clean", "trans"}
         /\ o = "F" => unseen = "no"
         /\ HoldsDirs => o \notin db.rows
         /\ inmem' = inmem \ {o}
    /\ UNCHANGED <<backing, unseen, daemon, chg, seen, diskVars>>

InPoint == at = "sync" \/ left # {}
DiskIdle ==
    /\ Disk /\ DiskIdles /\ (IdleInPoint \/ ~InPoint)
    /\ UNCHANGED <<backing, unseen, daemon, rest>>

-----------------------------------------------------------------------------
(* Stores no request shows.                                                *)

Counted == IF MaxChanges = 0 THEN 0 ELSE chg + 1
MayChange == MaxChanges = 0 \/ chg < MaxChanges
\* An overwrite in place changes F's times alone. (Not inside a point that is
\* to find everything settled: its next call would make the write the kernel
\* would have made.)
Store ==
    /\ unseen \in {"writer", "map", "dead"} /\ MayChange /\ chg' = Counted
    /\ PointWhen = "settled" => ~InPoint
    /\ \E t \in StoreTimes, grows \in BOOLEAN :
         st' = [st EXCEPT !["S"] = IF grows THEN "dirty" ELSE @,
                          !["M"] = t]
    /\ born' = FALSE
    \* (A btrfs commit already started takes neither change.)
    /\ op' = [op EXCEPT !.cset = @ \ {"M", "S"}]
    /\ UNCHANGED <<names, ab, told, lost, ferr, unseen, db, dbOpts, at, left,
                   pend, flight, inmem, seen>>
    /\ NoIO

\* The last writable close: from here a mapping may be left, or none.
LastClose ==
    /\ at = "idle" /\ unseen = "writer" /\ unseen' = "map"
    /\ UNCHANGED <<backing, daemon, rest, diskVars>>
\* The dead mount's last holder ends; dcfs is not told.
DeadEnd ==
    /\ unseen = "dead" /\ unseen' = "gone"
    /\ UNCHANGED <<backing, daemon, rest, diskVars>>

-----------------------------------------------------------------------------
(* The daemon.                                                             *)

Commit(new, sync) ==
    db' = new /\ dbOpts' = IF sync THEN {new} ELSE dbOpts \cup {new}

\* The rule of row F3025: any row of F made while stores may come with no
\* request has the written bit (dcfs_atime.tla, UnseenStoresMark).
\* known_bugs/writeback_unseen_no_bit overrides it.
UnseenMark == unseen # "no"

RowsOf(k) == CASE k = "D" -> {"D"} [] k = "E" -> {"E"}
               [] k = "rename" -> {"D", "E"}
               [] k \in {"create", "unlink"} -> {"D", "F"}
               [] k = "link" -> {"E", "F"} [] k = "move" -> {"D", "E", "F"}
               [] k \in {"chmod", "setxattr", "open", "read"} -> {"F"}
               [] OTHER -> {}
ChangedBy(k) == CASE k = "D" -> {"D"} [] k = "E" -> {"E"}
                  [] k = "rename" -> {"D", "E"}
                  [] k \in {"create", "unlink"} -> {"D", "ND", "M"}
                  [] k = "link" -> {"E", "NE", "M"}
                  [] k = "move" -> {"D", "E", "ND", "NE", "M"}
                  [] k \in {"chmod", "setxattr", "read"} -> {"M"}
                  [] OTHER -> {}
\* Where F is after k.
NamesAfter(k) == CASE k = "move" -> {"D", "E"} \ names
                   [] k = "link" -> {"D", "E"} [] k = "unlink" -> {"E"}
                   [] OTHER -> names
\* (A create is a new F in the old one's place.)
Possible(k) == /\ k \in {"create", "link"} => names = {"D"}
               /\ k = "move" => Cardinality(names) = 1
               /\ k = "unlink" => names = {"D", "E"}
\* What change k makes F's row need. Every change of F after its create
\* moves its ctime at least. known_bugs/writeback_rename_leaves_created
\* overrides it.
NeedOf(k) == CASE k = "open" \/ UnseenMark -> "written"
               [] k = "create" -> "created" [] OTHER -> "changed"

\* What change k leaves of `pend`.
PendAfter(k) ==
    IF ChangeEndsCover
    THEN pend \ (RowsOf(k) \cup IF "F" \in RowsOf(k) THEN Ended ELSE {})
    ELSE pend

\* The configurations MC_writeback_new_cache_FS.cfg turn these two on. dcfs
\* stopped or dead, the cache is deleted, and the next start makes one anew on
\* the same boot: nothing known, no row. First it makes the sync that it owes
\* (SyncIfOwed), which writes what can still be written. One that hears of a
\* failure fails the start; the next may hear nothing (one step for both), or
\* fails for as long as the filesystem does. (Not while F may be stored to
\* with no request: its hold goes with the cache, cache_facts.txt, H6.)
Deletes == FALSE
\* Whether the filesystem is asked what the disk has of a file, when its row is
\* made: xfs's bulkstat and btrfs's tree have the size of the disk, while the
\* kernel shows the one that a failed write gave it (AskTheDisk in
\* dcfs/backing_filesystem.cc). known_bugs/writeback_new_file_trusted overrides
\* it.
AsksTheDisk == FS \in {"xfs", "btrfs"}
\* A change of F needs its row, which a new cache makes when F is looked up,
\* and then asks the filesystem (Fills); a create is in the place of an F that
\* was looked up and removed.
LookedUp(k) ==
    Deletes /\ AsksTheDisk /\ "F" \in RowsOf(k)
      => db.hold \/ "F" \in db.known \cup db.rows

\* Phase 1: the rows dirty and the records unknown, durably. An open for
\* writing also takes F's hold (its held_inodes row).
Phase1 ==
    /\ at = "idle" /\ MayChange /\ chg' = Counted
    /\ \E k \in Changes :
         /\ Possible(k) /\ (k = "create" => unseen = "no")
         /\ LookedUp(k)
         /\ k = "open" => unseen \in {"no", "map"}
         \* (A request for F names its row: a lookup comes first, Fills.)
         /\ db.unmade => k \in {"D", "E", "rename", "create"}
         /\ Commit([db EXCEPT
                      !.rows = @ \cup RowsOf(k), !.known = @ \ RowsOf(k),
                      !.need = IF "F" \in RowsOf(k) THEN More(@, NeedOf(k))
                               ELSE @,
                      !.unmade = @ /\ k # "create",
                      !.hold = @ \/ k = "open"], TRUE)
         /\ op' = [NoOp EXCEPT !.kind = k]
         /\ pend' = PendAfter(k)
    /\ at' = "sys"
    /\ UNCHANGED <<backing, unseen, left, flight, inmem, seen, diskVars>>

\* Which changes must start a journal handle, whose refusal they return
\* (the note of 2026-12-23, A): not a chmod, which over an aborted journal
\* returns 0 the first time (fs/ext4/inode.c:ext4_dirty_inode ignores it),
\* its change in memory alone. (An open for writing starts none.)
Proofs == {"D", "E", "rename", "create", "setxattr", "move", "link", "unlink"}
\* (Nor a rename of one name of F to another, which the VFS answers itself:
\* fs/namei.c:vfs_rename.)
\* What dcfs takes as a proof. known_bugs/writeback_chmod_proves adds chmod,
\* and writeback_open_proves an open (also of a create whose name is there).
TakenAsProof == Proofs

\* A read moves F's access time, which a lazytime mount keeps in memory.
Joins(k) == IF k = "read" /\ Lazy THEN "dirty" ELSE "trans"
\* Its syscall. It reads the inodes it needs. The filesystem failed: it
\* fails, and ext4 notices, but for a chmod before anyone has; with no
\* journal nothing notices.
Syscall ==
    /\ at = "sys" /\ at' = "rec"
    /\ LET k == op.kind
           works == \/ ab = "ok" \/ k \in {"open", "read"} \/ ~Journal
                    \/ ab = "silent" /\ FS = "generic"
                    \/ ab = "silent" /\ k \notin Proofs
       IN /\ unseen' = IF k = "open" THEN "writer" ELSE unseen
          /\ st' = IF works THEN [i \in Items |-> IF i \in ChangedBy(k)
                                                       /\ st[i] \notin Gone
                                                  THEN Joins(k) ELSE st[i]]
                   ELSE st
          /\ names' = IF works THEN NamesAfter(k) ELSE names
          /\ born' = IF works /\ "M" \in ChangedBy(k) THEN k = "create"
                     ELSE born
          /\ \/ ab' = IF ab = "silent" /\ FS = "ext4" /\ Journal /\ k # "open"
                      THEN "latched" ELSE ab
             \* (errors=continue: a refused handle leaves no mark.)
             \/ ab = "silent" /\ k \notin Proofs /\ ab' = ab
          /\ op' = [op EXCEPT !.bad = ~works]
          /\ inmem' = IF Disk THEN inmem \cup RowsOf(k) ELSE inmem
          /\ IO(~(RowsOf(k) \subseteq inmem), "change")
    /\ UNCHANGED <<told, lost, ferr, db, dbOpts, left, pend, flight, chg, seen>>

\* The cache with the rows `gone` cleared.
Without(d, gone) == [d EXCEPT !.rows = @ \ gone,
                              !.need = IF "F" \in gone THEN "created" ELSE @]

\* Phase 3: what the backing holds now is recorded, but not F's attributes
\* while stores may come unseen; and the rows whose proof this is go.
Phase3 ==
    /\ at = "rec" /\ at' = "idle" /\ op' = NoOp
    /\ LET proved == IF ~WaitsForCommit /\ op.kind \in TakenAsProof /\ ~op.bad
                     THEN Provable ELSE {}
       IN /\ Commit([Without(db, proved) EXCEPT
                       !.known = @ \cup (RowsOf(op.kind) \
                                   (IF unseen = "no" THEN {} ELSE {"F"}))],
                    FALSE)
          /\ pend' = pend \ proved
    /\ lost' = IF "F" \in RowsOf(op.kind) THEN LostSeen ELSE lost
    /\ UNCHANGED <<st, names, born, ab, told, ferr>>
    /\ UNCHANGED <<unseen, left, flight, rest, diskVars>>

\* A create whose phase 3 fails: nothing is recorded, so F has no row, and its
\* name stays as phase 1 left it (dcfs: CreatedButNotCompleted). Phase 1 of the
\* model makes F's row, which is taken back here. MC_writeback_*_unmade.cfg
\* turn it on.
RowsCanFail == FALSE
Phase3Fails ==
    /\ RowsCanFail /\ at = "rec" /\ at' = "idle" /\ op' = NoOp
    /\ op.kind = "create" /\ ~op.bad /\ ~db.hold
    /\ Commit([Without(db, {"F"}) EXCEPT !.unmade = TRUE], FALSE)
    /\ UNCHANGED <<backing, unseen, left, pend, flight, rest, diskVars>>

\* A change of an object outside the model, under way across a point: its
\* handle starts, and its reply comes later. It proves only if it began
\* once the point's steps had returned.
FlightStart ==
    /\ Overlap /\ flight = "no" /\ ab = "ok" /\ at # "down"
    /\ flight' = "new"
    /\ UNCHANGED <<backing, unseen, db, dbOpts, at, op, left, pend, rest,
                   diskVars>>
\* known_bugs/writeback_old_proof takes any.
IsProof(f) == f = "new"
FlightEnds ==
    /\ flight # "no" /\ flight' = "no" /\ at = "idle"
    /\ LET proved == IF ~WaitsForCommit /\ IsProof(flight) THEN Provable
                     ELSE {}
       IN /\ Commit(Without(db, proved), FALSE)
          /\ pend' = pend \ proved
    /\ UNCHANGED <<backing, unseen, at, op, left, rest, diskVars>>

\* The kernel's last FORGET of F (its mapping, if any, gone): F's
\* attributes recorded with an unseen store's row, which has the bit, if a
\* sync point has cleared F's row since the open (dcfs_atime.tla, FForget).
\* A guard event of F's: no point before it covers F's row.
Forget ==
    /\ at = "idle" /\ unseen = "map" /\ unseen' = "no"
    /\ Commit([db EXCEPT !.known = @ \cup {"F"}, !.hold = FALSE,
                         !.rows = @ \cup {"F"},
                         !.need = IF "F" \in db.rows THEN @ ELSE "written"],
              FALSE)
    /\ pend' = pend \ ({"F"} \cup Ended) /\ lost' = LostSeen
    /\ UNCHANGED <<st, names, born, ab, told, ferr>>
    /\ UNCHANGED <<at, op, left, flight, rest, diskVars>>

\* The daemon dies: the backing goes on, whoever held F holds it on the
\* dead mount.
Dies ==
    /\ DaemonDies /\ at # "down" /\ at' = "down" /\ op' = NoOp
    /\ unseen' = IF unseen \in {"writer", "map"} THEN "dead" ELSE unseen
    /\ left' = {} /\ pend' = {} /\ flight' = "no"
    /\ UNCHANGED <<backing, db, dbOpts, rest, diskVars>>
\* An fsync of a written F that failed marks its row, durably with it: the
\* kernel tells of data it could not write once (mm/filemap.c:
\* file_check_and_advance_wb_err; a new descriptor's sample hides an error
\* somebody has seen, lib/errseq.c:errseq_sample), and the next fsync
\* returns 0. (On ext4 too, though it logs a size before it writes the data:
\* not one whose blocks it could not allocate, nor that of pages which the
\* call that hears of an older error leaves alone.)
\* known_bugs/writeback_failed_forgotten overrides it.
MarksFailed == TRUE

\* The start: what a dirty row names is unknown (RecoverDirty). A created row
\* stays one: it says itself which directory holds F (KnownToHold). F's hold:
\* a written row of F (DeadOpenRow while the dead mount may still store; else
\* the late close's unseen store's mark, WrittenClose), F unknown. A written
\* row, this one and one carried from an earlier stop included, may be one
\* whose fsync failed as the daemon died, before it was marked, and
\* the next fsync would return 0: it is taken as failed
\* (known_bugs/writeback_crash_forgets_failed).
DoubtsWritten == TRUE
\* ... and a directory's row on generic, the one filesystem where its fsync may
\* tell of a write once. known_bugs/writeback_dir_crash_forgets_failed.
DoubtsDirs == FS = "generic" /\ Scheme = "new"
Recovered(need) ==
    IF need = "written" /\ DoubtsWritten THEN "failed" ELSE need
Starts ==
    /\ at = "down" /\ at' = "idle"
    /\ LET r == [db EXCEPT !.known = @ \ db.rows,
                           !.dfail = IF DoubtsDirs
                                     THEN @ \cup (db.rows \cap {"D", "E"})
                                     ELSE @,
                           !.need = IF "F" \in db.rows THEN Recovered(@)
                                    ELSE @]
       IN IF db.hold
          THEN Commit([r EXCEPT !.known = @ \ {"F"}, !.rows = @ \cup {"F"},
                                !.need = More(@, Recovered("written")),
                                !.hold = unseen = "dead"], TRUE)
          ELSE Commit(r, TRUE)
    /\ unseen' = IF unseen = "gone" THEN "no" ELSE unseen
    /\ UNCHANGED <<backing, op, left, pend, flight, rest, diskVars>>
\* An orderly stop and a start on the same boot over the same instance: the
\* rows are carried as they are (dcfs_steps.tla, StartTrusts); only what
\* was in memory goes. known_bugs/writeback_failed_in_memory overrides
\* Carried.
CarriedRows(d) == d
Carries ==
    /\ DaemonDies /\ at = "idle" /\ unseen = "no"
    /\ pend \cap ({Unrecorded} \cup DirsUnrecorded) = {}
    /\ left' = {} /\ pend' = {} /\ flight' = "no"
    /\ Commit(CarriedRows(db), TRUE)
    /\ UNCHANGED <<backing, unseen, at, op, rest, diskVars>>
\* The same, but over a new mount of SOURCE in the same boot, which may show
\* the same superblock (another mount kept it), its page cache and its errors:
\* the rows are recovered, and what F's needs stays. Only another boot
\* (PowerLoss) shows what the disk has.
\* known_bugs/writeback_remount_trusted overrides it.
RemountedNeed(need) == need
\* A start on another boot, or over another mount, knows nothing of what a
\* fresh cache says. known_bugs/writeback_fresh_trusted overrides it.
DoubtsFresh == TRUE
Kept(d) == IF d.fresh /\ DoubtsFresh THEN {} ELSE d.known \ d.rows
\* Over another mount it stays fresh, as the kernel may show the same, and is
\* asked again. known_bugs/writeback_fresh_until_remount overrides it.
RemountedFresh(fresh) == fresh
Remounts ==
    /\ DaemonDies /\ at = "idle" /\ unseen = "no"
    /\ pend \cap ({Unrecorded} \cup DirsUnrecorded) = {}
    /\ left' = {} /\ pend' = {} /\ flight' = "no"
    /\ Commit([db EXCEPT !.known = Kept(db),
                         !.need = IF "F" \in db.rows THEN RemountedNeed(@)
                                  ELSE @,
                         !.fresh = RemountedFresh(@)], TRUE)
    /\ UNCHANGED <<backing, unseen, at, op, rest, diskVars>>

\* What marks F as failed: committed, or refused and remembered.
Marks(d) ==
    \/ Commit([d EXCEPT !.rows = @ \cup {"F"}, !.need = "failed"], FALSE)
    \/ Commit(d, FALSE)
Marked == db'.need = "failed" /\ "F" \in db'.rows
PendMarked(p) == p \cup (IF ~Marked /\ Remembers THEN {Unrecorded} ELSE {})
\* What marks directories: the same.
MarksDirs == TRUE
DirMarks(d, bad, p) ==
    \/ /\ Commit([d EXCEPT !.rows = @ \cup bad, !.dfail = @ \cup bad], FALSE)
       /\ pend' = p
    \/ Commit(d, FALSE) /\ pend' = p \cup {UnrecordedOf(x) : x \in bad}
RecordsDir ==
    /\ at = "idle"
    /\ \E d \in {"D", "E"} :
         /\ UnrecordedOf(d) \in pend /\ pend' = pend \ {UnrecordedOf(d)}
         /\ Commit([db EXCEPT !.rows = @ \cup {d}, !.dfail = @ \cup {d}], FALSE)
    /\ UNCHANGED <<backing, unseen, at, op, left, flight, rest, diskVars>>
\* A program's fsync of a directory, passed on, is told.
FsyncdirTold ==
    /\ at = "idle" /\ MarksDirs
    /\ \E d \in {"D", "E"} :
         /\ st[d] = "unheard" /\ st' = [st EXCEPT ![d] = "lost"]
         /\ DirMarks(db, {d}, pend \ Tags)
    /\ UNCHANGED <<names, born, ab, told, lost, ferr, unseen, at, op, left,
                   flight, rest, diskVars>>
\* The mark is tried again before anything else is synced.
Records ==
    /\ at = "idle" /\ Unrecorded \in pend /\ pend' = pend \ {Unrecorded}
    /\ Commit([db EXCEPT !.rows = @ \cup {"F"}, !.need = "failed"], FALSE)
    /\ UNCHANGED <<backing, unseen, at, op, left, flight, rest, diskVars>>
\* A program's FSYNC of F, passed on, is told of data that was not written:
\* its row is marked as after dcfs's own.
FsyncTold ==
    /\ at = "idle" /\ ferr /\ ferr' = FALSE /\ MarksFailed
    /\ Marks(db) /\ pend' = PendMarked(pend \ {"F"})
    /\ UNCHANGED <<st, names, born, ab, told, lost, unseen, at, op, left,
                   flight, rest, diskVars>>
\* A run that kept F for a dead connection finds it gone.
DeadGone ==
    /\ at = "idle" /\ unseen = "gone" /\ unseen' = "no"
    /\ Commit([db EXCEPT !.hold = FALSE], FALSE)
    /\ UNCHANGED <<backing, at, op, left, pend, flight, rest, diskVars>>

\* The machine loses power, and starts again with a mounted, working
\* filesystem whose changes are all durable (whatever part of them that is:
\* CrashSafe judges it before), and a recovered cache. (Not with Disk: a
\* reboot wakes the disk itself.)
PowerLoss ==
    /\ ~Disk
    /\ \E d \in dbOpts :
         LET k == Kept(d) \ (IF d.hold THEN {"F"} ELSE {})
             r == [d EXCEPT !.known = k, !.hold = FALSE, !.fresh = FALSE,
                            !.dfail = {},
                            !.need = IF @ = "created" THEN @ ELSE "changed"]
         IN db' = r /\ dbOpts' = {r}
    /\ st' = [i \in Items |-> "clean"] /\ born' = FALSE
    /\ ab' = "ok" /\ told' = FALSE
    /\ lost' = "no" /\ ferr' = FALSE /\ unseen' = "no"
    /\ at' = "idle" /\ op' = NoOp /\ left' = {} /\ pend' = {}
    /\ flight' = "no" /\ inmem' = {}
    /\ UNCHANGED <<names, diskVars, chg, seen>>

-----------------------------------------------------------------------------
(* The sync point.                                                         *)

\* F's row is kept, whatever the steps (dcfs_sync.tla, SyncKeepsWriting).
KeepsF == unseen \in {"writer", "dead", "gone"}

\* What a point does first for a written F, by scheme. On a lazytime mount
\* its own fsync: nothing else writes its times (vfs_fsync_range does).
\* known_bugs/writeback_lazytime_no_fsync and writeback_commit_before_size
\* override it.
WrittenStep == IF FS = "ext4" /\ ~Lazy THEN "write F" ELSE "fsync F"
\* On such a mount any row of F needs that, one that a read made too: a time
\* that changes alone is in no commit. known_bugs/writeback_lazytime_read
\* overrides it.
NeedsOwnStep == Written(db) \/ (FS = "ext4" /\ Lazy)

\* A row it would keep whatever it did, F's while KeepsF or once an fsync of
\* it failed, gets no call and drives no point.
Clearable ==
    (db.rows \ (IF KeepsF \/ db.need = "failed" \/ Unrecorded \in pend
                THEN {"F"} ELSE {}))
    \ (db.dfail \cup {d \in {"D", "E"} : UnrecordedOf(d) \in pend})
\* The calls a point makes for the rows there are, a set for each object (or
\* one set, for a commit of the whole filesystem): `c`, whether it makes one
\* for F or keeps its row (dcfs_sync.tla, FsyncChoices). In any order here;
\* the directories first is what lets one point clear a new file too.
Of(row, call) == IF row \in Clearable THEN {{call}} ELSE {}
CallsFor(c) ==
    LET file == IF c /\ Openable THEN Of("F", "fsync F") ELSE {}
        first == IF c /\ NeedsOwnStep THEN Of("F", WrittenStep) ELSE {}
    IN CASE Scheme = "syncfs" -> {{"syncfs"}}
         [] FsyncEach -> Of("D", "fsync D") \cup Of("E", "fsync E") \cup file
         [] FS = "ext4" -> first \cup {{"fsync root"}}
         [] FS = "btrfs" ->
              {{"start commit"}}
              \cup (IF Signal = "none" THEN {} ELSE {{"signal"}})
              \cup (IF Written(db) /\ file # {}
                     THEN {{"write F"}, {WrittenStep}} ELSE {})
\* ext4: a success of the root's fsync is no proof yet.
\* known_bugs/writeback_clears_at_fsync overrides it.
NeedsProof == Scheme = "new" /\ FS = "ext4"
\* (btrfs's is an object of its own, but after a syncfs. After ext4's syncfs
\* there is none, and the rows wait for a later change's proof: dcfs makes no
\* change for that alone, since one waits for as long as the filesystem is
\* frozen, fs/super.c:sb_start_write, v6.18.)
SignalSteps(calls) ==
    IF \/ Signal = "none"
       \/ WaitsForCommit /\ calls # {"syncfs"}
    THEN {} ELSE {"signal"}
\* The order where one commit takes all.
OneCommit == Scheme = "new" /\ FS \in {"ext4", "btrfs"}
Turn(calls) == CASE \/ calls = {"write F"}
                    \/ FS = "ext4" /\ calls = {"fsync F"} -> 1
                 [] calls = {"start commit"} -> 2
                 [] calls = {"fsync F"} -> 3 [] OTHER -> 4

Settled == \A i \in Items : st[i] = "clean"
\* A row still to be proved needs no other point (`pend`), unless it is not
\* the only one.
SyncBegin ==
    /\ at = "idle" /\ left = {} /\ Clearable \ pend # {}
    /\ PointWhen # "never" /\ (PointWhen = "settled" => Settled)
    /\ \/ \E c \in BOOLEAN : left' = CallsFor(c)
       \* (A program's sync: one syncfs.)
       \/ Asked /\ left' = {{"syncfs"}}
    /\ left' # {} /\ pend' = pend \cup TagsFor(db.rows)
    /\ UNCHANGED <<backing, unseen, db, dbOpts, at, op, flight, rest, diskVars>>
\* The next object, unless what drove the call has gone meanwhile.
Driven(calls) == /\ "fsync D" \in calls => "D" \in Clearable
                 /\ "fsync E" \in calls => "E" \in Clearable
                 /\ calls \in {{"fsync F"}, {"write F"}} => "F" \in Clearable
SyncNext ==
    /\ at = "idle" /\ left # {} /\ (PointWhen = "settled" => Settled)
    /\ \E calls \in left :
         /\ OneCommit => \A other \in left : Turn(calls) <= Turn(other)
         /\ left' = left \ {calls}
         /\ IF Driven(calls)
            THEN /\ at' = "sync"
                 /\ op' = [NoOp EXCEPT !.kind = "sync",
                                       !.todo = calls \cup SignalSteps(calls)]
            ELSE /\ at' = IF left' = {} THEN "durable" ELSE "idle"
                 /\ UNCHANGED op
    /\ UNCHANGED <<backing, unseen, db, dbOpts, pend, flight, rest, diskVars>>

\* What step s answers over a failed filesystem: TRUE, success (having
\* made nothing durable). The notes of 2026-12-23 and 24.8. ext4: a
\* directory's fsync finds no transaction and returns 0
\* (__jbd2_journal_force_commit), a file's too, but for dirty pages whose
\* blocks need a journal handle; syncfs tells once. xfs: a directory's
\* fsync does not look for the shutdown, a file's does. btrfs starts no
\* transaction (start_transaction), but an fsync tells of the failure once
\* at most, whoever's it is, and then returns 0
\* (kernel_facts_btrfs_fsync_test); its signal is START_SYNC
\* (known_bugs/writeback_statvfs_signal). dcfs also takes a filesystem found
\* read-only for a failed syncfs (SyncfsMadeDurable). With no journal, only
\* the write that failed was told.
\* known_bugs/writeback_wait_alone overrides StartTells.
StartTells == TRUE
SignalIsStatvfs == FALSE
\* START_SYNC finds no transaction running while the last one commits, and
\* looks for that one only then ("join commit"): if it has failed and is off
\* the list it answers 0 with the last committed id, of which WAIT_SYNC says
\* 0 too (fs/btrfs/transaction.c:btrfs_attach_transaction_barrier,
\* cleanup_transaction, v6.12 to v7.3-rc7).
StartRaces == TRUE
Says(s) ==
    CASE ~Journal -> TRUE
      [] FS = "generic" -> ~FailureTold
      [] FS = "ext4" -> /\ ab = "silent"
                        /\ s = "syncfs" => told /\ st["S"] # "dirty"
                        /\ s \in {"fsync F", "write F"} => st["S"] # "dirty"
                        /\ s # "signal"
      [] FS = "xfs" -> s \in {"fsync D", "fsync E"} \/ ab = "silent"
      [] FS = "btrfs" -> \/ s \in {"fsync D", "fsync E", "fsync F", "join commit"}
                         \/ s = "signal" /\ SignalIsStatvfs /\ ab = "shut"
                         \/ /\ s \in {"start commit", "wait commit"}
                            /\ ~StartTells

\* What step s makes durable where it works: `Own`, what it promises, and
\* with it (`Carried`) what its commit or log force takes along: any part
\* of the transaction; with Disk, what the filesystem does:
\* ext4 all of it if the object has a part in it, xfs all, btrfs's log
\* tree the object alone, and with a directory its new entries' inodes.
Own(s) == CASE s = "fsync D" -> {"D", "ND"} [] s = "fsync E" -> {"E", "NE"}
            [] s = "fsync F" -> {"M", "S"} [] s = "syncfs" -> Items
            [] s = "fsync root" -> InTrans
            [] s \in {"wait commit", "join commit"} -> op.cset
            \* The last START_SYNC commits what has come since.
            [] s = "signal" /\ FS = "btrfs" /\ Disk -> InTrans
            [] OTHER -> {}
Carried(s) ==
    IF s \notin {"fsync D", "fsync E", "fsync F"} THEN {{}}
    ELSE IF ~Disk THEN SUBSET InTrans
    ELSE CASE FS = "ext4" /\ s # "fsync F" -> {InTrans}
           [] FS = "btrfs" ->
                {IF s = "fsync D" /\ st["ND"] # "clean" THEN {"M"} ELSE {}}
           [] OTHER -> {IF Undone(Own(s)) = {} THEN {} ELSE InTrans}

\* The I/O of a step that finds nothing to write: a cache flush for a file's
\* fsync on ext4 and xfs, and for ext4's syncfs (measured on 6.18.65: the
\* 24.8 note, "The case for the added I/O").
\* (Of a generic one nothing is known: every call may.)
FlushesAlone(s) == \/ s = "fsync F" /\ FS \in {"ext4", "xfs"}
                   \/ FS = "generic"
                   \/ s = "syncfs" /\ FS = "ext4"
\* The object it must have in memory (the root and written files dcfs holds
\* are).
Object(s) == CASE s = "fsync D" -> {"D"} [] s = "fsync E" -> {"E"}
               [] s \in {"fsync F", "write F"} -> {"F"} [] OTHER -> {}

\* An error of the call that writes the data alone counts for the file too:
\* it uses up the descriptor's (fs/sync.c:sync_file_range,
\* file_fdatawait_range), so that the fsync after it answers 0.
\* known_bugs/writeback_range_error_dropped overrides it.
RangeErrorCounts == TRUE
\* A syncfs that fails for a file's data may use its error up too (measured:
\* on Linux 6.12 with ext4, 3 runs of 10, no fsync of the file told of it
\* after), and it does not say whose data it was: after a failed syncfs every
\* written row is marked. known_bugs/writeback_syncfs_failure_unmarked
\* overrides it.
SyncfsFailureMarks == Scheme # "syncfs"
\* ... and every file held, row or none.
\* known_bugs/writeback_syncfs_failure_held overrides it.
HeldMarked == TRUE
After(s, ok) ==
  \E wait \in {"wait commit"} \cup (IF StartRaces THEN {"join commit"} ELSE {}) :
    /\ s # "start commit" => wait = "wait commit"
    /\ op' = [op EXCEPT !.todo = (@ \ {s}) \cup (IF s = "start commit" /\ ok
                                              THEN {wait} ELSE {}),
                     !.done = IF ok THEN @ \cup {s} ELSE @,
                     !.bad = @ \/ (s = "signal" /\ ~ok),
                     !.fbad = @ \/ (s = "fsync F" /\ ~ok)
                                \/ (s = "write F" /\ ~ok /\ RangeErrorCounts)
                                \/ (s = "syncfs" /\ ~ok /\ SyncfsFailureMarks),
                     !.dbad = @ \cup (IF ~ok /\ MarksDirs /\ DirsCanFail
                                      THEN Object(s) \cap {"D", "E"} ELSE {}),
                     !.cset = IF s = "start commit" /\ ok THEN InTrans
                              ELSE @]

\* May step s run now: the signal first, or last; F's step before the one
\* fsync or commit that takes its size.
InOrder(s) ==
    /\ CASE s = "signal" -> Signal = "before" \/ op.todo = {"signal"}
         [] OTHER -> ~(Signal = "before" /\ "signal" \in op.todo)
    /\ s \in {"fsync root", "start commit"} =>
          op.todo \cap {"fsync F", "write F"} = {}
    /\ s = "fsync F" => "write F" \notin op.todo

\* Call s has yet to tell that data of F was not written.
\* (Or was not written of a directory: by its own fsync, whose errors a syncfs
\* leaves, mm/filemap.c:filemap_fdatawait_keep_errors.)
DirError(s) == \E d \in {"D", "E"} : Object(s) = {d} /\ st[d] = "unheard"
HasError(s) == (s \in {"fsync F", "write F"} /\ ferr) \/ DirError(s)

LostAt(s) == IF Object(s) = {"F"} THEN LostSeen ELSE lost
SyncStep ==
    /\ at = "sync"
    /\ \E s \in op.todo :
         /\ InOrder(s)
         /\ inmem' = IF Disk THEN inmem \cup Object(s) ELSE inmem
         /\ \/ \* It works.
               /\ ab = "ok" /\ ~HasError(s)
               /\ \E more \in Carried(s) :
                    LET made == Undone(Own(s) \cup more)
                        writes == made # {}
                                  \/ (s = "write F" /\ st["S"] = "dirty")
                    IN
                    /\ born' = StillBorn(made)
                    /\ st' = CASE s = "signal" /\ FS = "ext4" ->
                                    [st EXCEPT !["P"] = "trans"]
                               [] s = "write F" /\ st["S"] = "dirty" ->
                                    [st EXCEPT !["S"] = IF SizeLate
                                                        THEN "wrote"
                                                        ELSE "trans"]
                               [] OTHER -> Cleaned(made)
                    /\ IO(~(Object(s) \subseteq inmem) \/ writes
                            \/ FlushesAlone(s),
                          IF ~(Object(s) \subseteq inmem) THEN "read"
                          ELSE IF made = {"P"} THEN "test write"
                          ELSE IF writes THEN "point's write"
                          ELSE "flush")
               /\ After(s, TRUE) /\ lost' = LostAt(s)
               /\ UNCHANGED <<names, ab, told, ferr>>
            \/ \* Its own I/O fails: it is told.
               /\ CommitCanFail /\ ab = "ok"
               /\ s \notin {"signal", "start commit", "write F"}
               /\ Undone(Own(s)) # {}
               /\ ab' = Failed /\ told' = (s = "syncfs")
               /\ After(s, FALSE) /\ IO(TRUE, "point's write")
               /\ lost' = LostAt(s)
               /\ UNCHANGED <<st, names, born, ferr>>
            \/ \* The filesystem has failed before.
               /\ ab # "ok" /\ ~HasError(s)
               /\ After(s, Says(s))
               /\ told' = (told \/ s = "syncfs")
               /\ ab' = IF ~Says(s) /\ s # "syncfs" /\ ab = "silent"
                        THEN "latched" ELSE ab
               /\ lost' = LostAt(s)
               /\ UNCHANGED <<st, names, born, ferr>> /\ NoIO
            \/ \* A syncfs is told of F's data, in the fsync's place or not.
               /\ s = "syncfs" /\ ferr /\ After(s, FALSE) /\ ferr' \in BOOLEAN
               /\ lost' = LostAt(s)
               /\ UNCHANGED <<st, names, born, ab, told>>
               /\ IO(TRUE, "flush")
            \/ \* It is told, once, of data that was not written.
               /\ HasError(s) /\ After(s, FALSE)
               /\ ferr' = (ferr /\ DirError(s))
               /\ st' = [i \in Items |-> IF DirError(s) /\ i \in Object(s)
                                        THEN "lost" ELSE st[i]]
               /\ lost' = LostAt(s)
               /\ UNCHANGED <<names, born, ab, told>>
               /\ IO(TRUE, "flush")
    /\ UNCHANGED <<unseen, db, dbOpts, at, left, pend, flight, chg, seen>>

\* What the calls that worked cover of the rows there are (nothing marks a
\* row while an object's calls run). known_bugs/ override the parts.
CommitCovers ==
    {"syncfs", "wait commit", "join commit", "fsync root"} \cap op.done # {}
CoversD == CommitCovers \/ "fsync D" \in op.done
CoversE == CommitCovers \/ "fsync E" \in op.done
\* The directories the cache knows to hold a name of F (its dentries). Of a
\* directory, whose ".." says it, the truth: MC_writeback_generic_directory.cfg
\* puts DotDot in, F being a directory there.
Holders == names \cap db.known
DotDot == names
\* F's own fsync makes no name of F durable (fsync(2)), so it clears F's row
\* only if no directory that holds one is dirty, or one is again (Tag); if the
\* cache knows of none (a recovered F), only if no directory is.
\* known_bugs/writeback_name_not_durable overrides it.
NameDurable ==
    IF Holders # {} THEN \A d \in Holders \cap db.rows : Tag(d) \in pend
    ELSE \A d \in {"D", "E"} \cap db.rows : Tag(d) \in pend
\* Whether d is the directory F was created in. A created row says which it
\* is, whatever the cache has forgotten of names, and it is still the one:
\* a rename or a link would have made the row a changed one.
\* known_bugs/writeback_holder_unknown overrides it.
KnownToHold(d) == d \in names
\* Whether dcfs takes a directory's fsync for that of the new objects it holds
\* (BackingFilesystem::name_brings_object).
\* known_bugs/writeback_name_without_object overrides it.
NewGoesWithName == BornWithName
\* No other object's step covers F's row but a commit of the whole
\* transaction and, of a new F not changed since, the fsync of the directory
\* that holds it now (NewGoesWithName).
\* known_bugs/writeback_dir_covers_file overrides it.
\* A syncfs may fail for one file's data and does not say whose, once; so a
\* program's sync leaves a written file's row to that file's own fsync,
\* which still tells it (mm/filemap.c:filemap_fdatawait_keep_errors).
\* known_bugs/writeback_syncfs_clears_written overrides it. (Today's scheme
\* does not.)
SyncfsLeavesWritten == MarksFailed /\ Scheme # "syncfs"
FileCovered ==
    \/ "syncfs" \in op.done /\ (~Written(db) \/ ~SyncfsLeavesWritten)
    \/ FsyncEach /\ "fsync F" \in op.done /\ NameDurable
    \/ CommitCovers /\ (~NeedsOwnStep \/ "F synced" \in pend)
    \/ /\ FsyncEach /\ NewGoesWithName /\ db.need = "created"
       /\ \/ "fsync D" \in op.done /\ KnownToHold("D")
          \/ "fsync E" \in op.done /\ KnownToHold("E")
Covered ==
    {r \in {"D"} : CoversD} \cup {r \in {"E"} : CoversE}
    \cup {r \in {"F"} : FileCovered}
\* btrfs: the rows go when the last START_SYNC has answered 0 (with no signal,
\* at the point's end): those that the commit covered and nothing has changed
\* since, a written file's once its own fsync has returned 0 as well.
\* known_bugs/writeback_fsync_trusted overrides it.
FsyncClears == FALSE
CommitClears ==
    LET covered == IF CommitCovers THEN pend \cup Clearable ELSE pend
        last == "signal" \in op.done \/ (Signal = "none" /\ left = {})
        synced == \/ ~Written(db) \/ WrittenStep # "fsync F"
                  \/ "F synced" \in pend \/ "fsync F" \in op.done
    IN IF "syncfs" \in op.done THEN Covered
       ELSE IF last THEN {r \in covered \cap db.rows : r = "F" => synced}
       ELSE IF FsyncClears /\ "fsync F" \in op.done THEN pend \cap {"F"} ELSE {}
SyncfsClearsNone == TRUE
\* ClearDirty, at normal durability; nothing if the signal says the
\* filesystem has failed. With NeedsProof the rows only wait for it, and a
\* change under way began too early to be it.
Clear ==
    /\ at = "sync" /\ op.todo = {} /\ op' = NoOp
    /\ at' = IF left = {} THEN "durable" ELSE "idle"
    /\ LET all == IF op.bad THEN {}
                  ELSE Clearable \cap (IF WaitsForCommit THEN CommitClears
                                       ELSE Covered)
           \* (A program's syncfs says nothing of a directory whose block could
           \* not be written, on generic: known_bugs/writeback_syncfs_clears_dirs.)
           gone == IF \/ NeedsProof
                      \/ FS = "generic" /\ Scheme = "new" /\ SyncfsClearsNone
                         /\ "syncfs" \in op.done
                   THEN {} ELSE all
           d == Without(db, gone)
           \* A file that may be stored to with no row yet too: its row, once
           \* its last FORGET makes it, would hear nothing of the error.
           marks == /\ op.fbad /\ MarksFailed
                    /\ \/ "F" \in d.rows /\ Written(d)
                       \/ d.hold /\ HeldMarked
           own == IF {"write F", "fsync F"} \cap op.done # {} THEN {"F synced"}
                  ELSE {}
           p == CASE NeedsProof -> (pend \cup all \cup own) \ gone
                  [] WaitsForCommit ->
                       (IF CommitCovers THEN pend \cup (Clearable \ gone)
                        ELSE IF "fsync F" \in op.done /\ "F" \in pend
                        THEN pend \cup {"F synced"} ELSE pend) \ gone
                  [] OTHER -> pend \cup TagsFor(d.rows)
       IN IF op.dbad # {} THEN DirMarks(d, op.dbad, p)
          ELSE IF marks THEN Marks(d) /\ pend' = PendMarked(p)
          ELSE Commit(d, FALSE) /\ pend' = p
    /\ flight' = IF flight = "new" THEN "old" ELSE flight
    /\ Note(seen.k, "mid")
    /\ UNCHANGED <<backing, unseen, left, inmem, chg, diskVars>>
\* The cache's durable point.
Durable ==
    /\ at = "durable" /\ at' = "idle" /\ dbOpts' = {db}
    /\ pend' = pend \ (Tags \cup IF WaitsForCommit THEN Rows ELSE {})
    /\ Note(seen.k, "point")
    /\ UNCHANGED <<backing, unseen, db, op, left, flight, inmem, chg, diskVars>>
\* The new objects whose directory has been fsynced since they were made go
\* together, once the point has done the directories.
SweepsCreated ==
    /\ FsyncEach /\ NewGoesWithName /\ at = "idle"
    /\ "F" \in Clearable /\ db.need = "created"
    /\ \E d \in {"D", "E"} :
         KnownToHold(d) /\ (d \notin db.rows \/ Tag(d) \in pend)
    /\ Commit(Without(db, {"F"}), FALSE)
    /\ UNCHANGED <<backing, unseen, at, op, left, pend, flight, rest, diskVars>>

-----------------------------------------------------------------------------
(* A new cache.                                                            *)

\* Whether the new cache is to be doubted after this boot. An ext4 is asked: a
\* change finds its aborted journal. It says nothing of F's data. xfs, btrfs and
\* a type that dcfs does not know tell nothing of that either, and no cache is
\* doubted for it, as every sound one would start cold: xfs and btrfs are asked
\* of each file (AsksTheDisk; limitations/writeback_new_cache_*.cfg).
MayHaveFailed == FS = "ext4" /\ ab # "ok"
NewCache ==
    /\ Deletes /\ at \in {"idle", "down"} /\ unseen = "no"
    /\ st' = IF ab = "ok" THEN Cleaned(Items) ELSE st
    /\ born' = (born /\ ab # "ok") /\ told' = (ab # "ok") /\ ferr' = FALSE
    /\ UNCHANGED <<names, ab, lost>>
    /\ ab = "ok" \/ Says("syncfs")'
    /\ Commit([rows |-> {}, need |-> "created", known |-> {}, hold |-> FALSE,
               dfail |-> {}, fresh |-> MayHaveFailed, unmade |-> FALSE], TRUE)
    /\ at' = "idle" /\ op' = NoOp /\ left' = {} /\ pend' = {}
    /\ flight' = "no"
    /\ UNCHANGED <<unseen, rest, diskVars>>
\* A new F that had no row when a point fsynced its directory was not synced
\* itself, and the directory's mark has gone. So where the name does not bring
\* it, the row is marked that is made by a name which a phase 1 left.
\* known_bugs/writeback_unmade_unmarked overrides it.
MarksUnmade == ~BornWithName
\* A read of an object that the cache knows nothing of records what the kernel
\* shows; of a file that the disk has otherwise, as one that no fsync proves. A
\* row that it makes is marked while the directory is (dcfs: MarkBorn).
Fills ==
    /\ Deletes \/ RowsCanFail
    /\ at = "idle"
    /\ \E r \in Rows \ (db.known \cup db.rows) :
         /\ r = "F" => unseen = "no" /\ ~db.hold
         /\ LET differs == r = "F" /\ AsksTheDisk /\ LostSeen # "no"
                marks == /\ r = "F" /\ db.unmade
                         /\ MarksUnmade \/ "D" \in db.rows
            IN Commit([db EXCEPT
                         !.known = @ \cup {r},
                         !.rows = IF differs \/ marks THEN @ \cup {r} ELSE @,
                         !.need = IF differs THEN "failed" ELSE @,
                         !.unmade = @ /\ r # "F"], FALSE)
         /\ lost' = IF r = "F" THEN LostSeen ELSE lost
    /\ UNCHANGED <<st, names, born, ab, told, ferr, unseen, at, op, left, pend,
                   flight, rest, diskVars>>

-----------------------------------------------------------------------------

\* The first state: nothing to write, everything known.
Init ==
    /\ st = [i \in Items |-> "clean"] /\ names = {"D"} /\ born = FALSE
    /\ ab = "ok"
    /\ told = FALSE /\ lost = "no" /\ ferr = FALSE /\ unseen = "no"
    /\ db = [rows |-> {}, need |-> "created", known |-> Rows, hold |-> FALSE,
             dfail |-> {}, fresh |-> FALSE, unmade |-> FALSE]
    /\ dbOpts = {db} /\ at = "idle" /\ op = NoOp /\ left = {} /\ pend = {}
    /\ flight = "no"
    /\ inmem = (IF Disk THEN Rows ELSE {}) /\ chg = 0
    /\ seen = [k |-> FALSE, last |-> "none"]
    /\ dev = "spun" /\ spinups = 0 /\ causes = {}

Next ==
    \/ KWrite \/ KSizes \/ KWriteFails \/ KCommit \/ KCommitFails \/ KShutdown
    \/ KForgetsError \/ KDirFails \/ Records \/ RecordsDir \/ FsyncdirTold
    \/ Remounts \/ NewCache \/ Fills
    \/ KNotices \/ OtherSync \/ KEvict \/ DiskIdle
    \/ Store \/ LastClose \/ DeadEnd
    \/ Phase1 \/ Syscall \/ Phase3 \/ Phase3Fails \/ Forget
    \/ FlightStart \/ FlightEnds
    \/ Dies \/ Starts \/ Carries \/ DeadGone \/ PowerLoss \/ FsyncTold
    \/ SyncBegin \/ SyncNext \/ SyncStep \/ Clear \/ Durable \/ SweepsCreated

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Safety.                                                                 *)

\* What a row stands for: D's and E's, their entries and attributes; F's,
\* its metadata and that F is there at all, by one name at least.
Behind(r) == CASE r = "D" -> {"D", "ND"} [] r = "E" -> {"E", "NE"}
               [] r = "F" -> {"M", "S"}
NameOf(x) == IF x = "D" THEN "ND" ELSE "NE"
Synced(r) ==
    /\ \A i \in Behind(r) : st[i] = "clean"
    /\ r = "F" => lost = "no" /\ \E x \in names : st[NameOf(x)] = "clean"

\* In every state of the cache a power loss may leave, a row that is not
\* dirty has nothing of its object's not durable, but for an F the row says
\* nothing of, with its hold there to say so (dcfs.tla, ClearedMeansSynced,
\* WrittenHeld), and but for an F with no row, and for a fresh cache, which
\* says it of every object (CrashSafe has what that is good for). Nor does a
\* new cache say anything of an F that it has no row of, and the filesystem is
\* asked when it makes one (Fills).
ClearedMeansSynced ==
    \A d \in dbOpts : \A r \in Rows \ d.rows :
        \/ Synced(r) \/ (r = "F" /\ d.hold /\ "F" \notin d.known)
        \/ d.fresh \/ (r = "F" /\ d.unmade)
        \/ r = "F" /\ Deletes /\ AsksTheDisk /\ "F" \notin d.known

\* What the recovered cache knows after a power loss is what the backing
\* kept, whatever part of what was not durable that is.
CrashSafe ==
    \A d \in dbOpts : \A r \in Kept(d) :
        Synced(r) \/ (r = "F" /\ d.hold)

\* While stores may come with no request, nothing is known of F's
\* attributes, by the running daemon or by the row a start will read.
UnseenIsUnknown == unseen \in {"writer", "map", "dead"} => "F" \notin db.known

\* Row F3025: ... and F's row, if dirty, has the written bit.
UnseenHasBit ==
    unseen # "no" /\ at # "down" /\ "F" \in db.rows => Written(db)

\* Phase 1's kSync commit: a changed object's row is dirty in every state.
DirtyBeforeChange ==
    [][\A i \in Meta \ {"P"} :
         st[i] = "clean" /\ st'[i] # "clean" /\ unseen = "no"
           => \A d \in dbOpts : \E r \in d.rows : i \in Behind(r)]_vars

-----------------------------------------------------------------------------
(* Spin-ups.                                                               *)

\* The spin-ups that would come with no dcfs sync: the kernel's writes, its
\* commits, and what a request itself reads.
KernelCauses == {"write", "commit", "change"}
PointAddsNone == causes \subseteq KernelCauses
\* One by one, what a point wakes a sleeping disk for.
NoFlushSpinup == "flush" \notin causes
NoTestWriteSpinup == "test write" \notin causes
NoReadSpinup == "read" \notin causes
AtMost(n) == spinups <= n
AtMostTwo == AtMost(2)
AtMostThree == AtMost(3)
AtMostFour == AtMost(4)
MoreSpinups == 6

-----------------------------------------------------------------------------
(* Reach witnesses: each is expected violated, the trace the phase.        *)

\* The kernel has written F, whose change is as young as can be (high-water
\* mark), but not committed it, when the point begins.
EarlyWriteUnreached ==
    [][~(SyncBegin /\ st["S"] = "trans" /\ "F" \in db.rows)]_vars
\* A commit that leaves a dirty object behind.
CommitWithoutWriteUnreached == [][~(KCommit /\ st["S"] = "dirty")]_vars
\* The kernel's write between two of a point's fsyncs.
WriteInPointUnreached ==
    [][~(KWrite /\ \/ at = "sync" /\ op.done # {} /\ op.todo \ {"signal"} # {}
                   \/ left # {} /\ seen.last = "mid")]_vars
\* A commit between a point's last fsync and its ClearDirty.
CommitBeforeClearUnreached ==
    [][~(KCommit /\ at = "sync" /\ op.todo = {} /\ op.done # {})]_vars
\* A commit that fails between two points, and the next point.
FailedBetweenUnreached == [][~(SyncBegin /\ seen.last = "failed")]_vars
\* A point before any step of the kernel's, with its work still to do.
PointFirstUnreached == [][~(SyncBegin /\ ~seen.k /\ ~Settled)]_vars
\* A point after all of them.
PointLastUnreached == [][~(SyncBegin /\ seen.k /\ Settled)]_vars
\* A point that leaves a row though everything was durable: an object that
\* cannot be fsynced (limitations/writeback_unsyncable_row.cfg).
SettledPointEmpties == ~(at = "durable" /\ Settled /\ "F" \in db.rows)
=============================================================================
