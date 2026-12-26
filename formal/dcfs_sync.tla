\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE dcfs_sync ------------------------------
EXTENDS dcfs_ns_mutations
(***************************************************************************)
(* A sync point (SyncBacking), from the periodic                  *)
(* DirCacheFS::RunDueSyncPoint, or a client's FUSE_SYNCFS or FSYNC of F    *)
(* (step 25.28f). Other requests run while it waits on its backing steps,  *)
(* as they will under coroutines. The kernel's FSYNC of a file a name of D *)
(* holds and its FSYNCDIR are no sync point (step 25.28b): FsyncFrom       *)
(* below.                                                                  *)
(***************************************************************************)

(***************************************************************************)
(* Step 25.28f: the periodic sync point's arms, and what each backing step *)
(* persists.                                                               *)
(*                                                                         *)
(* SyncArm, the periodic point's backing steps: "syncfs" (the code before  *)
(* 25.28f), "A" (an fsync of each dirty directory: D if D's row is dirty,  *)
(* E if E's) or "C" (a btrfs transaction commit: BTRFS_IOC_START_SYNC,     *)
(* then BTRFS_IOC_WAIT_SYNC) or "each" (row F3061: one object at a time,   *)
(* the fsync of D, of E or of F, and ClearDirty of its row alone; a point  *)
(* here is one such step, and requests run between any two). A client's    *)
(* FUSE_SYNCFS runs syncfs on every                                        *)
(* arm; its FSYNC of F an fsync of F.                                      *)
(*                                                                         *)
(* A row of F (a regular file's row in the dirty set) stands for F's       *)
(* metadata (mode, owner, times, xattrs: a setattr's), and, if a write    *)
(* came since it was last cleared, for its size and data (through delayed  *)
(* allocation): each fset is one or the other (FSetWrites), and           *)
(* BeginWriting sets the row's written bit (fWritten) at each write, on    *)
(* its fast path too. WrittenFileSync is the open choice (russ's): "fsync" *)
(* fsyncs F at the periodic point whenever F's row is dirty and the arm's  *)
(* own step does not persist F; "keep" keeps the row dirty until a client  *)
(* FSYNC of F, a FUSE_SYNCFS or a later point; "aged" fsyncs it as         *)
(* "fsync" does, but only once F's change is older than the kernel's       *)
(* writeback horizon (the clock below), and keeps a younger row dirty      *)
(* until a later point; the model leaves its test free (FsyncChoices).     *)
(* FlushOnCommit is btrfs's mount option.                                  *)
(* SyncCanFail lets each backing step fail.                                *)
(*                                                                         *)
(* An atime-only row has no write in it (its bit is clear, and no write is *)
(* pending: WrittenBitSound), so arm C's commit covers it:                 *)
(* btrfs_update_time joins the transaction (fs/btrfs/inode.c:6297). Arm A *)
(* covers it only with an fsync of F.                                      *)
(*                                                                         *)
(* What each step persists (StepsPersist; Linux v6.18). D, E: a directory's *)
(* entries and attributes; Fm: F's metadata and access time; Fw: F's size  *)
(* and data (a write's); data: other files' contents.                      *)
(*                                                                         *)
(*   syncfs, every regime: everything. SYSCALL_DEFINE1(syncfs),            *)
(*     fs/sync.c:149, runs sync_filesystem (fs/sync.c:30): writeback of    *)
(*     every inode, then ->sync_fs.                                        *)
(*   fsync of D ("fsyncD", arm A; the kernel's FSYNCDIR passes one too):   *)
(*     D, and data only with DirFsyncPersistsFiles; no row of F. D's       *)
(*     entries include F's name, and with it F no older than its create    *)
(*     left it (one transaction: ForceKinds).                              *)
(*     ext4: ext4_sync_file (fs/ext4/fsync.c:129) calls                    *)
(*       ext4_fsync_journal (:97), which for a directory forces a full     *)
(*       journal commit (ext4_force_commit, :109): every metadata change   *)
(*       journaled so far, F's setattr among them, but no delayed          *)
(*       allocation, so not a write's size. The model gives it D alone:   *)
(*       the code clears no row of F on it.                                *)
(*     xfs: xfs_dir_fsync (fs/xfs/xfs_file.c:66) forces the log to D's     *)
(*       last change (xfs_log_force_inode): the ordered log carries every  *)
(*       earlier change, not a later setattr of F, and no unwritten data   *)
(*       or size. The model gives it D alone.                              *)
(*     btrfs: btrfs_sync_file (fs/btrfs/file.c:1558) logs D               *)
(*       (btrfs_log_dentry_safe, :1732) and syncs the log tree             *)
(*       (btrfs_sync_log, :1770; fs/btrfs/tree-log.c:3313), or commits the *)
(*       transaction where it cannot log (:1818). D alone.                 *)
(*     The journal commit or log force the first fsync of a period starts *)
(*     on ext4 and xfs is that fsync's: the later fsyncs find their        *)
(*     changes committed, and persist D (or E) as above.                   *)
(*   fsync of F ("fsyncF": WrittenFileSync's, and a client's FSYNC of F):  *)
(*     Fm and Fw (and under "metaprefix" all metadata, DFSCQ). The VFS     *)
(*     first makes lazy times dirty (vfs_fsync_range, fs/sync.c:185,      *)
(*     I_DIRTY_TIME), so the access time goes with it. ext4: data written *)
(*     and waited (file_write_and_wait_range), then the inode's            *)
(*     transaction (ext4_fc_commit, fs/ext4/fsync.c:115). xfs:             *)
(*     xfs_file_fsync (fs/xfs/xfs_file.c:122), data then                   *)
(*     xfs_fsync_flush_log (:99), a log force to the inode's sequence      *)
(*     (xfs_log_force_seq, :117). btrfs: btrfs_sync_file, the inode logged *)
(*     after its ordered extents complete.                                 *)
(*   btrfs commit ("commit", arm C): D, E and every other metadata change; *)
(*     Fm, whose setattr and time updates join the transaction            *)
(*     (btrfs_update_time, fs/btrfs/inode.c:6297, btrfs_dirty_inode); Fw   *)
(*     and data only with FlushOnCommit: btrfs_start_delalloc_flush        *)
(*     (fs/btrfs/transaction.c:2114) writes back delalloc only if          *)
(*     FLUSHONCOMMIT (:2133; fs/btrfs/fs.h:224), and without it the        *)
(*     committed inode item keeps the size of the extents already          *)
(*     written. With a write of F not yet written back (FWritePending) and *)
(*     no FlushOnCommit the model gives the commit no part of F           *)
(*     (ForceKinds: F's attributes go together); the code, which cannot    *)
(*     see the page cache, reads the row's written bit (CommitCoversF).    *)
(*     btrfs_ioctl_start_sync (fs/btrfs/ioctl.c:3090) attaches to the     *)
(*     running transaction T (btrfs_attach_transaction_barrier, :3103;    *)
(*     fs/btrfs/transaction.c:880) and starts its commit                  *)
(*     (btrfs_commit_transaction_async, :3113); a change made after the    *)
(*     attach is in T + 1. btrfs_ioctl_wait_sync (ioctl.c:3121) waits for  *)
(*     T (btrfs_wait_for_commit, transaction.c:943) and returns its abort *)
(*     status (:996).                                                      *)
(*                                                                         *)
(* So arm A persists no part of a row of F, on any regime, whatever F's   *)
(* row stands for; arm C persists F's metadata, and its size and data only *)
(* with FlushOnCommit.                                                     *)
(*                                                                         *)
(* The model takes BeginSync and every backing step of the point in one    *)
(* step (S1), each step succeeding or failing there, and ClearDirty in the *)
(* next (S2). A mutation that runs between BeginSync and a step moves the  *)
(* clock past the snapshot, so its row stays either way; the model only    *)
(* lets it run before BeginSync or after the steps. For arm C, S1 is the  *)
(* attach: a mutation whose syscall comes after S1 lands in T + 1.         *)
(*                                                                         *)
(* The clock (WritebackClock; "aged" needs it). The kernel writes a dirty  *)
(* inode back once it is older than vm.dirty_expire_centisecs              *)
(* (dirty_expire_interval, 30 s, mm/page-writeback.c:110), at a wakeup of  *)
(* the flusher every vm.dirty_writeback_centisecs                          *)
(* (dirty_writeback_interval, 5 s, :103; wb_check_old_data_flush,          *)
(* fs/fs-writeback.c:2273, with the expiry at :1938), and the backing's    *)
(* periodic commit makes what it wrote durable: ext4's jbd2 commit every   *)
(* j_commit_interval (fs/jbd2/journal.c:1558, JBD2_DEFAULT_MAX_COMMIT_AGE, *)
(* 5 s, include/linux/jbd2.h:48); xfs's log worker forcing the log every   *)
(* xfs_syncd_centisecs (xfs_log_worker, fs/xfs/xfs_log.c:1325, the force   *)
(* at :1348; 30 s, fs/xfs/xfs_globals.c:19); btrfs's transaction_kthread   *)
(* committing every commit_interval (fs/btrfs/disk-io.c:1548; 30 s,        *)
(* fs/btrfs/fs.h:307). These are constants of the kernel's clock, not dcfs *)
(* settings. The expiry and the flusher's wakeup persist nothing on their  *)
(* own (what the flusher writes is in the running transaction or the log   *)
(* until the commit), so the model takes the three as one step,            *)
(* KernelWriteback: F's attributes (its size and data with them) become    *)
(* durable, and F's change is no longer `young`. It only makes writeback   *)
(* happen: BCrash still lets a power loss keep any of it earlier, and a    *)
(* power loss may land after it and before the sync point's fsync of F and *)
(* its ClearDirty. dcfs's safety relies on nothing the clock does: "aged"  *)
(* still fsyncs F before it clears the row (no-timers: the fsync, not the  *)
(* time, is the barrier).                                                  *)
(*                                                                         *)
(* The trace events the code will emit for the trace spec that follows    *)
(* with it (Trace.tla; today's are sync_begin, syncfs, sync_clear and       *)
(* durable): sync_begin (BeginSync's snapshot, with the arm); one event per *)
(* backing step with its object and result: fsync_dir (D or E), fsync_file *)
(* (F), btrfs_start_sync (the transid) and btrfs_wait_sync, syncfs; then   *)
(* sync_clear with the rows it cleared (D, E, F, or F to atime-only) and   *)
(* durable. A client's requests begin with fuse_syncfs or fuse_fsync (F's  *)
(* nodeid) and end with their reply and its errno.                         *)
(***************************************************************************)

\* The arm, the choice and the options (overridden per configuration).
\* FSetWrites: what an fset may be, a write (TRUE) or a setattr (FALSE).
SyncArm == "syncfs"
WrittenFileSync == "keep"
FSetWrites == {FALSE}
FlushOnCommit == FALSE
SyncCanFail == FALSE
\* The kernel's writeback clock (KernelWriteback), off where nothing reads
\* it: it only narrows what a power loss may keep, so leaving it out
\* over-approximates the backing filesystem.
WritebackClock == FALSE
\* Whether "aged" decides by the clock (FsyncChoices); off, it is free.
AgedByClock == FALSE
\* Whether the ghost `clk` records the clock's steps and the periodic
\* points (MC_sync_*_clock_*.cfg, reach witnesses); off, it stays "none".
ClockWitness == FALSE

ASSUME /\ SyncArm \in {"syncfs", "A", "C", "each"}
       /\ SyncArm \in {"A", "C"} => Reorder \in {"ext4", "xfs", "btrfs"}
       /\ SyncArm = "C" => Reorder = "btrfs"
       /\ WrittenFileSync \in {"fsync", "keep", "aged"}
       /\ FSetWrites \subseteq BOOLEAN /\ FSetWrites # {}
       /\ \A b \in {FlushOnCommit, SyncCanFail, WritebackClock,
                    AgedByClock, ClockWitness} :
            b \in BOOLEAN
       /\ WrittenFileSync = "aged" => WritebackClock
       /\ AgedByClock => WrittenFileSync = "aged"
       /\ ClockWitness => WritebackClock

\* Whether a write of F is still in the page cache: some state of the
\* sequence has an older last write of F (BStates' `fw`). The backing's
\* state, whatever dcfs's rows say.
FWritePending == \E i \in 1..Len(bSeq) : bSeq[i].fw # bCur.fw
\* Whether arm C's commit persists F's attributes: always without a
\* pending write, else only with FlushOnCommit.
CommitPersistsF == ~FWritePending \/ FlushOnCommit
\* What the code takes the commit to persist of F's row: all of it if the
\* row has no write in it since it was last cleared (`written`, the row's
\* bit), else only with FlushOnCommit. The bit, not the backing's state,
\* is what the code knows.
CommitCoversF(written) == ~written \/ FlushOnCommit

\* The periodic point's choice for F: "fsync" fsyncs it, "keep" does not,
\* and "aged" may do either at each point. The code's "aged" fsyncs F once
\* F's change is older than the writeback horizon; the model leaves that
\* test free, independent of the clock (fm.young), so that no safety
\* property rests on when the code takes F to be old (no-timers). With
\* AgedByClock the test is the clock's (F's change no longer young), for
\* the dirty set's bound (SyncPointEmpties), which rests on it.
FsyncChoices ==
    CASE WrittenFileSync = "fsync" -> {TRUE}
      [] WrittenFileSync = "keep" -> {FALSE}
      [] AgedByClock -> {~fm.young}
      [] OTHER -> {TRUE, FALSE}

\* The point fsyncs F: F's row is dirty, F exists, the arm's own step does
\* not cover it, and the point's choice `c` (one of FsyncChoices) is to.
FsyncsF(c) ==
    /\ dbCur.fDirty # "no" /\ bCur.fn
    /\ ~(SyncArm = "C" /\ CommitCoversF(dbCur.fWritten))
    /\ c

\* A write or a setattr of F (FSSys, FCSys): F's change is young.
Written(f) == IF WritebackClock THEN [f EXCEPT !.young = TRUE] ELSE f
\* F's record with the ghost `clk` at `e`, under ClockWitness.
Clocked(f, e) == IF ClockWitness THEN [f EXCEPT !.clk = e] ELSE f

\* The clock: the kernel's writeback of F, the flusher's after the expiry,
\* then the backing's periodic commit (the table above). F's attributes
\* become durable, kind by kind as an fsync of F makes them (ForceKinds),
\* and F's change is no longer young. The kernel's step, whether or not
\* the daemon runs, between two steps of a request (as FRead).
KernelWriteback ==
    /\ WritebackClock /\ fm.young /\ running = None
    /\ bSeq' = ForceKinds(FALSE, FALSE, TRUE, {})
    /\ fm' = Clocked([fm EXCEPT !.young = FALSE], "kw")
    /\ UNCHANGED <<bCur, dbCur, dbOpts, mode, seq, inflight, eseq, durableD,
                   ge, running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* The backing steps a sync point of kind `kind` takes, with the choice
\* `c` for F.
SyncSteps(kind, c) ==
    CASE kind = "ffsync" -> {"fsyncF"}
      [] kind = "sync" /\ SyncArm \in {"A", "each"} ->
           (IF dbCur.dirty THEN {"fsyncD"} ELSE {})
           \cup (IF dbCur.edirty THEN {"fsyncE"} ELSE {})
           \cup (IF FsyncsF(c) THEN {"fsyncF"} ELSE {})
      [] kind = "sync" /\ SyncArm = "C" ->
           {"commit"} \cup (IF FsyncsF(c) THEN {"fsyncF"} ELSE {})
      [] OTHER -> {"syncfs"}

\* The rows the code takes the steps `done` to have made durable: D's on
\* a syncfs, a commit or D's fsync; E's likewise; F's on a syncfs, F's
\* fsync, or a commit, if F's row had no write in it at BeginSync
\* (`fwritten`, the row's bit) or with FlushOnCommit. Known bugs override
\* them (known_bugs/sync_file_row_on_dir_fsync,
\* sync_written_row_on_commit).
CoversD(done) == done \cap {"syncfs", "commit", "fsyncD"} # {}
CoversE(done) == done \cap {"syncfs", "commit", "fsyncE"} # {}
CoversF(r, done) ==
    \/ done \cap {"syncfs", "fsyncF"} # {}
    \/ "commit" \in done /\ CommitCoversF(r.fwritten)

\* Whether a periodic point that takes the steps `steps` has a row to
\* clear: D's or E's (every arm has a step for them); F's row of a
\* mutation, or F's access-time row past the dirtytime expiry, if `steps`
\* cover it; or no row at all (one may run then, as it always could: it
\* changes nothing). A row of F no step covers ("keep" on arm A; on arm C
\* a row with a write in it and no flushoncommit) waits for a client's
\* sync: a point run for it alone would clear nothing. Nor would one for F's
\* row while it is kept, F open for writing or for a dead connection
\* (SyncKeepsWriting), so it drives none, or the disk would be woken every
\* expiry for as long as that lasts (rows F3020, F3061); once it ends (the
\* last writable release, DeadGone) it does. What is written meanwhile the
\* kernel writes back by itself.
\* Models: dcfs/metadata_cache.cc IsKept
DrivesWhileKeptCode == ~(fm.writers > 0 \/ fm.dheld)
DrivesWhileKept == DrivesWhileKeptCode
HasWork(steps) ==
    \/ dbCur.dirty \/ dbCur.edirty \/ dbCur.fDirty = "no"
    \/ /\ (dbCur.fDirty = "mut" /\ DrivesWhileKept) \/ fm.expired
       /\ CoversF([fwritten |-> dbCur.fWritten], steps)

\* Arm "each": the steps of `all`, each a point of its own. F's for a row
\* that a point goes over: not while it is kept for a dead connection, nor
\* an access time's before the dirtytime expiry; an unseen store's row with
\* the rest, though it drives none.
ObjectSteps(all) ==
    {{s} : s \in (all \ {"fsyncF"})
                 \cup {x \in all \cap {"fsyncF"} :
                         DrivesWhileKept /\ (dbCur.fDirty = "atime" => fm.expired)}}
\* The sets of steps a sync point of kind `kind` may take, one per choice
\* for F; a periodic point's only those with a row to clear. So an "aged"
\* point that F's row alone drives fsyncs F: the code runs it because F's
\* change is old.
PointSteps(kind) ==
    LET all == {SyncSteps(kind, c) : c \in FsyncChoices}
    IN IF kind # "sync" THEN all
       ELSE IF SyncArm = "each" THEN ObjectSteps(UNION all)
       ELSE {s \in all : HasWork(s)}

\* The steps that may fail together (each on its own: a failed fsync of D
\* keeps D's mark and no other).
\* F1442: over a stopped backing filesystem every step fails
\* (StopFailsSync, dcfs_steps.tla's BackingStop).
FailOpts(steps) ==
    IF StopFailsSync THEN {steps}
    ELSE IF SyncCanFail THEN SUBSET steps ELSE {{}}

\* What the steps `ok` that succeeded persist (the table above). A failed
\* step persists nothing the model relies on.
\* known_bugs/sync_clears_before_return overrides it with nothing (the
\* steps not yet returned when ClearDirty commits).
StepsPersist(r, ok) ==
    IF ok = {} THEN bSeq
    ELSE IF "syncfs" \in ok THEN SyncBarrier(r)
    ELSE LET all == Reorder = "metaprefix"
             commit == "commit" \in ok
         IN ForceKinds("fsyncD" \in ok \/ commit \/ all,
                       "fsyncE" \in ok \/ commit \/ all,
                       "fsyncF" \in ok \/ (commit /\ CommitPersistsF) \/ all,
                       (IF commit /\ FlushOnCommit THEN Objs ELSE {})
                       \cup (IF "fsyncD" \in ok /\ DirFsyncPersistsFiles
                             THEN NamedObjs ELSE {}))

\* (F1442: `sstop`, whether the steps ran over a stopped backing
\* filesystem, for NoClearWhileStopped.)
\* BeginSync (the guards' clock, in `snap`; D's row in the snapshot
\* of the dirty set is implied: D only becomes dirty through a phase 1,
\* which moves the clock; E's clock, P6-S7, in `snapE`, likewise), then
\* the backing steps (PointSteps; before step 25.28f syncfs(2), every
\* backing write so far durable: SyncBarrier).
S1From(p, r) ==
    /\ \E steps \in PointSteps(r.kind) : \E fail \in FailOpts(steps) :
         /\ bSeq' = StepsPersist(r, steps \ fail)
         /\ Syscall(p, [r EXCEPT !.pc = "S2", !.snap = seq, !.snapE = ge.seq,
                                  !.fsnap = fm.seq,
                                  !.fdirty = dbCur.fDirty # "no",
                                  !.fyoung = fm.young,
                                  !.ddirty = dbCur.dirty,
                                  !.fwritten = dbCur.fWritten,
                                  !.steps = steps, !.fail = fail,
                                  !.sstop = Stopped])
    /\ fm' = IF r.kind = "sync"
             THEN Clocked(fm, IF fm.young THEN "ypoint" ELSE "point")
             ELSE fm
    /\ UNCHANGED bCur /\ UnchangedDB
    /\ UNCHANGED <<seq, inflight, eseq, durableD, ge>>
    /\ UNCHANGED <<servedWrong, stamp>>

\* The steps that count: those that succeeded (a failed step keeps every
\* mark it would have cleared). known_bugs/sync_clears_without_step
\* overrides it.
DoneSteps(r) == r.steps \ r.fail
\* Whether the point takes F's row as covered without a step that persists
\* it: never in the code. known_bugs/sync_aged_clears_young overrides it
\* with a periodic point that found F's change young ("aged" skipped the
\* fsync and trusted the kernel's writeback to come).
SyncTrustsClock(r) == FALSE
\* Whether F's name in D is durable once the steps `done` returned: a step
\* that persists D's entries succeeded, or D's row was not in BeginSync's
\* snapshot (`ddirty`), so D's entry naming F was durable before it. A
\* row of F for a mutation ("mut") may stand for F's create (born dirty,
\* step 23.11), and an fsync of F need not persist D's entry naming F
\* (ForceKinds; ext4 makes no promise of it, and the model takes none of
\* any regime, though btrfs keeps it: btrfs_create_new_inode sets full
\* sync, fs/btrfs/inode.c:6533, so copy_inode_items_to_log,
\* fs/btrfs/tree-log.c:6321, logs F's INODE_REF; Linux v6.18): the row
\* stays "mut" until F's name is durable too, or a power loss could keep
\* the cleared row and lose F (BornDirty).
\* known_bugs/sync_born_row_on_file_fsync overrides it with TRUE.
FNameDurable(r, done) == CoversD(done) \/ ~r.ddirty

\* ClearDirty, at normal durability: D's row goes only if no mutation
\* of D began or ended since BeginSync and none is in flight (CanFill's
\* test, with the snapshot); otherwise its syscall may have come after the
\* syncfs started. Context::dirty.durable is cleared either way.
\* BugSyncIgnoresMutations: the old ClearDirty, which kept only writable
\* opens (finding sync_during_mutation).
\* F's row (step 23.8) is covered on the same terms (it was in BeginSync's
\* snapshot of the dirty set: `fdirty`), whether or not dcfs holds F: its
\* attributes are unknown while it does (dcfs_atime.tla, OpenMark), so a
\* read after the syncfs began leaves nothing recorded behind it, and the
\* last release marks the row again if the reads moved its access time.
\* A row of F open for writing stays whole (ClearDirty keeps every
\* inode of SyncSnapshot::open_for_write): the kernel may have written to
\* F after the syncfs began. The code reads BeginSync's snapshot; the model
\* reads `writers` now, the same rows: a writable open since BeginSync
\* (FOpenW) or a last writable release since (FReleaseFrom) is a guard
\* event of F's, which leaves the row uncovered anyway. Nor while F was
\* open at the crash and the dead connection lives (`dheld`): its holders
\* may write after any syncfs.
SyncKeepsWriting == fm.writers > 0 \/ fm.dheld
\* Context::dirty.durable is cleared at every sync point (step 23.11:
\* known_bugs/borndirty_sync_keeps_durable overrides it with TRUE).
SyncKeepsDurable == FALSE
\* Arm "each" (row F3061) clears one object's row, so the others stay
\* durably dirty: only that object leaves Context::dirty.durable, and only
\* once its row has gone. known_bugs/sync_each_keeps_durable leaves it in.
WholePoint(r) == SyncArm # "each" \/ "syncfs" \in r.steps
StaysDurable(r, cleared) == ~WholePoint(r) /\ ~cleared
\* E's row (P6-S7) goes on E's own guard (ClearDirty's CanFill of each
\* row's id): no mutation of E began or ended since BeginSync (`snapE`)
\* and none is in flight. known_bugs/rename_sync_clears_e overrides it.
SyncClearsE(r) ==
    BugSyncIgnoresMutations \/ (ge.inflight = 0 /\ ge.seq <= r.snapE)
\* D's likewise, on D's guard. known_bugs/sync_straddles_attach
\* overrides it.
SyncClearsD(r) ==
    BugSyncIgnoresMutations \/ (inflight = 0 /\ seq <= r.snap)
\* F's likewise, on F's guard. known_bugs/sync_clears_file_in_flight
\* overrides it.
SyncClearsF(r) == fm.inflight = 0 /\ fm.seq <= r.fsnap
\* Step 25.28f: a row goes only if a step that persists its kind
\* succeeded (DoneSteps, Covers*), and F's "mut" row only once F's name
\* is durable too (FNameDurable); F's written bit goes once its row is no
\* longer a mutation's. A client's FUSE_SYNCFS and FSYNC reply
\* after the cache's durable point (the commit is kSync), as FsyncDurable
\* does; a failed step's sync point replies EIO.
S2(p) ==
    /\ At(p, "S2")
    /\ LET r == ps[p]
           done == DoneSteps(r)
           clear == CoversD(done) /\ SyncClearsD(r)
           clearE == CoversE(done) /\ SyncClearsE(r)
           fd == dbCur.fDirty
           coveredF == /\ CoversF(r, done) \/ SyncTrustsClock(r)
                       /\ r.fdirty /\ SyncClearsF(r)
                       /\ fd = "mut" => FNameDurable(r, done)
           nf == IF ~coveredF \/ SyncKeepsWriting THEN fd ELSE "no"
       IN Commit([dbCur EXCEPT !.dirty = IF clear THEN FALSE ELSE dbCur.dirty,
                               !.edirty = IF clearE THEN FALSE
                                          ELSE dbCur.edirty,
                               !.fDirty = nf,
                               !.fWritten = @ /\ nf \in {"mut", "store"},
                               !.carried =
                                 @ \ ((IF clear THEN {"D"} ELSE {})
                                      \cup (IF clearE THEN {"E"} ELSE {})
                                      \cup (IF nf = "no" THEN {"F"}
                                            ELSE {}))],
                 r.kind \in ClientSyncKinds)
    /\ durableD' = (durableD /\ StaysDurable(ps[p], dbCur.dirty /\ ~dbCur'.dirty))
    /\ fm' = [fm EXCEPT !.durable = /\ @
                                    /\ \/ SyncKeepsDurable
                                       \/ StaysDurable(ps[p], dbCur'.fDirty = "no"),
                        !.expired = @ /\ ~WholePoint(ps[p])
                                      /\ dbCur'.fDirty # "no"]
    /\ ge' = [ge EXCEPT !.durable =
                 @ /\ StaysDurable(ps[p], dbCur.edirty /\ ~dbCur'.edirty)]
    /\ Reply(p, ps[p], Rep(IF ps[p].fail = {} THEN "ok" ELSE "EIO", {}))
    /\ UnchangedBacking /\ UNCHANGED <<seq, inflight, eseq, servedWrong, stamp>>

\* The periodic sync point's durable point of the cache (step 25.28b,
\* DirCacheFS::MakeCacheDurable: an fsync of its WAL): every commit so far
\* is durable. In the code it ends the sync point, after a request's reply
\* and before the next request is read (DirCacheFS::RunDueSyncPoint); here it may run at any moment no request
\* is between two syscalls, which covers that. When it runs, and the bound
\* on what a power loss loses that this gives, is durability.tla's subject.
MakeCacheDurable ==
    /\ mode = "up" /\ running = None
    /\ dbOpts' = {dbCur}
    /\ UNCHANGED <<bCur, bSeq, dbCur, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, fm, stamp, muts, crashes, bStop>>
\* As a step (Next), only where it changes something: one that is enabled and
\* changes nothing hides a deadlock from TLC (row F3084;
\* known_bugs/stuck_request_is_a_deadlock.cfg).
CacheDurable == dbOpts # {dbCur} /\ MakeCacheDurable

(***************************************************************************)
(* The kernel's FSYNC of the file a name of D holds ("fsync") and its      *)
(* FSYNCDIR of D ("fsyncdir") (step 25.28b; DirCacheFS::Fsync, Fsyncdir):  *)
(* the fsync it asked for, passed through (FsyncOnly), then the cache's    *)
(* durable point and the reply. A sync point with no syncfs: the dirty set *)
(* stays. A power loss after the reply may still lose what the backing     *)
(* filesystem's fsync does not make durable (the no_stronger litmus        *)
(* configurations, MClitmus.tla).                                          *)
(***************************************************************************)

\* Whether an FSYNC runs a syncfs as well (before step 25.28b it did:
\* its fsync, then syncfs and the dirty set's clearing). Not the code;
\* known_bugs/sync_by_file_fsync overrides it, with the fsync as the sync
\* point's only barrier (SyncBarrier <- FsyncOnly).
FsyncSyncPoint == FALSE

\* Whether an FSYNC replies without the cache's durable point. Not the
\* code; known_bugs/fsync_skips_durable_point overrides it, and
\* FsyncedCacheDurable catches it.
FsyncSkipsDurablePoint == FALSE

\* The fsync.
FsyncFrom(p, r) ==
    /\ bSeq' = FsyncOnly(r)
    /\ Syscall(p, [r EXCEPT !.pc = "Y_reply"])
    /\ UNCHANGED bCur /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* The cache's durable point (CacheDurable's effect), and the reply. The
\* code skips the WAL's fsync when nothing committed since its last durable
\* point, and dbOpts is {dbCur} already then.
FsyncDurable(p) ==
    /\ At(p, "Y_reply")
    /\ dbOpts' = IF FsyncSkipsDurablePoint THEN dbOpts ELSE {dbCur}
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UNCHANGED <<bCur, bSeq, dbCur>> /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* A write to the file a name of D holds (step 12.8): the kernel's WRITE   *)
(* through the file's writable open, which reaches the backing file by     *)
(* passthrough. It changes only the file's data, which no record of D's   *)
(* covers (the open's phase 1, BeginWriting, and its release are the       *)
(* file's, and files are not modelled: README, "abstractions"); it is      *)
(* here so that the crash regimes have data to reorder against D's         *)
(* entries (the litmus configurations, MClitmus.tla).                      *)
(***************************************************************************)

\* The write: the whole block (one write of new contents). The model
\* writes the file the name holds when the write runs: ENOENT if none
\* (the open by name failed).
WSys(p) ==
    /\ At(p, "W_sys")
    /\ LET o == bCur.names[ps[p].n] IN
       IF o # NoObj
       THEN /\ stamp' = stamp + 1
            /\ MutSyscall(p, [ps[p] EXCEPT !.pc = "W_reply", !.eff = "ok"],
                          [bCur EXCEPT !.data[o] = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "W_reply",
                                             !.eff = "ENOENT"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* The reply: what the write returned.
WReply(p) ==
    /\ At(p, "W_reply")
    /\ Reply(p, ps[p], Rep(ps[p].eff, {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

=============================================================================
