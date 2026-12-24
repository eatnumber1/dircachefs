\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------- MODULE spinup -------------------------------
(***************************************************************************)
(* Spin-ups of the backing disk: does dcfs keep spun-down disks asleep for *)
(* metadata work (docs/design.md's first goal, and its "One spin-up per    *)
(* directory")? This module puts the backing disk's spindle under dcfs's   *)
(* protocol (MC, as it is) and counts its spin-ups. formal/README.md       *)
(* ("Spin-ups") has the scope, the argument, the configurations and the    *)
(* findings.                                                               *)
(*                                                                         *)
(* The kernel, Linux v6.18: ext4_sync_fs flushes the disk's cache          *)
(* even when nothing is dirty (blkdev_issue_flush); iterate_dir            *)
(* and filemap_read call file_accessed, and atime_needs_update with        *)
(* relatime_need_update decides whether that stamps.                       *)
(***************************************************************************)
EXTENDS MC, disk

CONSTANTS
    AtimeMode,             \* the backing mount's: "noatime", "relatime"
                           \* or "strictatime"
    \* A model constant for a design choice, not a dcfs setting: the start
    \* after an unclean shutdown forgets F's attributes, dirty or not
    \* (ForgetAtimes).
    RecoverForgetsAtimes,
    KernelEvicts,          \* the kernel may drop its caches (Evict)
    CacheWarm,             \* the cache at the start: "cold" (empty),
                           \* "dirattrs" (D's attributes, as its parent's
                           \* listing records them) or "full" (D's
                           \* listing and attributes, and F's)
    KernelWarm             \* the kernel's caches at the start (KItems)

KItems == {"Di", "Dd", "Ci", "Fi", "Fd"}

ASSUME /\ AtimeMode \in {"noatime", "relatime", "strictatime"}
       /\ RecoverForgetsAtimes \in BOOLEAN
       /\ KernelEvicts \in BOOLEAN
       /\ CacheWarm \in {"cold", "dirattrs", "full"}
       /\ KernelWarm \subseteq KItems
       /\ ~Interrupts /\ ENames = {}
       /\ ~WritebackClock

\* (disk.tla: `dev`, `spinups`, and `causes`, here "read" by dcfs,
\* "content": the kernel's read of F's pages, "barrier", "writeback".)
VARIABLES
    kc,         \* the kernel's caches: the KItems it holds
    kdirty,     \* the kernel holds writes of the backing not written back
    fresh,      \* relatime: "D", "F" whose access time needs no update
    owed,       \* "D", "F": the rows the last power loss's recovery left
                \* unknown or dirty
    postReads,  \* ghost: read spin-ups by recovery and by read requests
                \* since the last power loss (at most SatMax)
    lossSeen,   \* a power loss has happened
    closedLate  \* ghost: a program closed F through a dead mount after the
                \* stop had asked whether one has it open (LateCloses)

devVars == <<dev, spinups, causes, kc, kdirty, fresh, owed, postReads,
             lossSeen>>
varsS == <<vars, devVars, closedLate>>

\* To turn a step or a rule off or on from a configuration (FRead <- Off,
\* ...; MC.tla has On).
Off == FALSE

TypeS ==
    /\ dev \in {"spun", "idle"} /\ spinups \in 0..SatMax
    /\ causes \subseteq {"read", "content", "barrier", "writeback"}
    /\ kc \subseteq KItems /\ kdirty \in BOOLEAN
    /\ fresh \subseteq {"D", "F"} /\ owed \subseteq {"D", "F"}
    /\ postReads \in 0..SatMax /\ lossSeen \in BOOLEAN

-----------------------------------------------------------------------------
(* The start. *)

\* The cache database dcfs starts with, for the backing's first state b.
WarmDB(b) ==
    LET d0 == NewDB(b)
    IN CASE CacheWarm = "cold" -> d0
         [] CacheWarm = "dirattrs" ->
              [d0 EXCEPT !.attrValid = TRUE, !.attr = b.ver]
         [] CacheWarm = "full" ->
              [d0 EXCEPT !.dent = [x \in Names |->
                                     IF b.names[x] = NoObj THEN NoRow
                                     ELSE b.names[x]],
                         !.complete = TRUE, !.attrValid = TRUE,
                         !.attr = b.ver,
                         !.fDent = IF b.fn THEN "present" ELSE "absent",
                         !.fValid = b.fn, !.fAttr = IF b.fn THEN b.f ELSE 0]

\* The kernel's caches and the disk at the start: KernelWarm's, idle.
\* MC_spinup_meta.cfg starts from any (KernelStart <- AnyKernel, DevStart
\* <- AnyDev), so that its evictions and idle timeouts have work.
KernelStart == {KernelWarm}
AnyKernel == SUBSET KItems
DevStart == {"idle"}
AnyDev == {"spun", "idle"}

InitS ==
    /\ InitWith(WarmDB)
    /\ dev \in DevStart /\ spinups = 0 /\ causes = {} /\ kc \in KernelStart
    /\ kdirty = FALSE /\ fresh = {} /\ owed = {} /\ postReads = 0
    /\ lossSeen = FALSE /\ closedLate = FALSE

-----------------------------------------------------------------------------
(* Which protocol steps are I/O. *)

\* Slot p's step leaves label x (the step that makes x's syscall), or its
\* request arrives and its first step ends at x.
Leaves(p, x) == ps[p].pc = x /\ ps'[p].pc # x
ArrivesAt(p, x) == ps[p].pc = "idle" /\ ps'[p].pc = x

\* The statx of D that ends a getattr, a readdirplus or a mutation.
DStats == {"GA_stat", "RDP_stat", "C_dstat", "U_dstat", "R_dstat", "A_dstat",
           "FC_dstat"}
\* A syscall naming a child of D (a probe, a mutation, a write's open).
DChildSys == {"RN_probe", "C_probe", "C_sys", "U_sys", "R_sys", "W_sys"}

\* What slot p's step reads of the kernel's caches. The population reads
\* D's blocks and probes every child, F among them. F's create and the
\* lookup of F's name (FLookupFrom: its probe is in the arrival) read D
\* and F's inode. A refresh of F by handle, and F's setattr, read F's
\* inode. A statx through the descriptor dcfs holds (FR_stat, FG_stat)
\* reads nothing: the open file pins the inode.
SlotReads(p) ==
    CASE Leaves(p, "PD_read") -> {"Di", "Dd", "Ci", "Fi"}
      [] \E x \in DChildSys : Leaves(p, x) -> {"Di", "Dd", "Ci"}
      [] Leaves(p, "FC_sys") \/ Leaves(p, "FC_probe")
           \/ ArrivesAt(p, "FL_commit") -> {"Di", "Dd", "Fi"}
      [] Leaves(p, "A_sys") \/ \E x \in DStats : Leaves(p, x) -> {"Di"}
      [] Leaves(p, "FG_rstat") \/ Leaves(p, "FS_pstat")
           \/ Leaves(p, "FS_sys") -> {"Fi"}
      [] OTHER -> {}

\* The start's late close of a read-only hold the crash ended
\* (dcfs_steps.tla, LateClose): its statx by handle reads F's inode.
LateCloseRuns ==
    /\ mode = "recover" /\ mode' = "start"
    /\ dbCur.fRow /\ dbCur.fHeldMark /\ dbCur.fDirty # "mut" /\ bCur.fn
    /\ ~DeadOpen

\* A cold open of F (DirCacheFS::Open with nothing held): its reopen by
\* handle reads F's inode.
ColdOpen == fm.held = 0 /\ fm'.held = 1 /\ fm'.opens = fm.opens + 1

\* The start's reads of the inodes of the rows it recovered, by handle (the
\* probe of the mutated ones, ProbeRecoveredRows, and the re-read of the
\* attributes of the rest, RereadRecovered), as the probe ends (ProbesDone).
\* None of a row it carries (dcfs_steps.tla, CarriedAcross).
ProbeEnds == mode = "probe" /\ mode' = "up"
ProbeReads ==
    IF ~ProbeEnds THEN {}
    ELSE (IF dbCur.dirty /\ "D" \notin dbCur.carried THEN {"Di"} ELSE {})
         \cup (IF /\ dbCur.fRow /\ dbCur.fDirty # "no"
                  /\ "F" \notin dbCur.carried THEN {"Fi"} ELSE {})

\* DirCacheFS::SyncDue: whether the periodic sync point runs. The code also
\* waits for a mutation's row to reach the kernel's expiry
\* (vm.dirty_expire_centisecs, row F1062: durability.tla's RowDue); this
\* model has no clock for it, and the expiry may come at any moment, so a
\* sync point here may run at every moment the code's could.
SyncRuns ==
    \/ dbCur.dirty \/ dbCur.edirty \/ dbCur.fDirty = "mut"
    \/ (dbCur.fDirty = "atime" /\ fm.expired)
SyncArrives(p) == ArrivesAt(p, "S2") /\ ps'[p].kind = "sync"
FsyncArrives(p) == ArrivesAt(p, "Y_reply")
\* (The stop makes no syncfs, nor does the start: russ, 2026-12-22,
\* "avoiding spinups during shutdown".)

\* Whether a read of object x ("D", "F") stamps its access time.
StampsAt(x) ==
    \/ AtimeMode = "strictatime"
    \/ AtimeMode = "relatime" /\ x \notin fresh

\* The requests whose reads after a power loss refill what the recovery
\* forgot (a mutation's reads are its own cost).
ReadKinds == {"lookup", "readdir", "readdirplus", "getattr", "fgetattr"}

\* A step does I/O (`reads` missing the kernel's caches, or `barrier`);
\* if the disk is idle, that is a spin-up, for `cause`. `counted`: a read
\* spin-up that RecoverySpinBound counts after a power loss.
Spin(reads, barrier, cause, counted) ==
    LET io == barrier \/ reads \ kc # {}
    IN /\ kc' = kc \cup reads
       /\ DiskIO(io, cause)
       /\ postReads' = IF /\ io /\ dev = "idle" /\ counted /\ lossSeen
                          /\ cause = "read"
                       THEN Sat(postReads + 1) ELSE postReads

\* The rows reads after a power loss may have to read again: those the
\* crash left dirty, which the recovery must re-check, and those it left
\* unknown (d: the cache as the crash left it; r: as the recovery left
\* it). D's listing counts if the recovery made it unlistable: the model's
\* recovery may forget any of D's dentries, for the child rows it does not
\* model (dcfs_steps.tla, RecoverForgetting), which were dirty.
OwedOf(d, r) ==
    (IF d.dirty \/ ~d.attrValid \/ ~DirListable(r) THEN {"D"} ELSE {})
    \cup (IF d.fRow /\ (d.fDirty # "no" \/ ~d.fValid) THEN {"F"} ELSE {})

\* The device's part of a protocol step (not a crash). A cold open's read
\* of F's inode is for F's contents ("content"), like the kernel's reads.
DevFollows ==
    LET meta == UNION {SlotReads(p) : p \in Procs} \cup ProbeReads
                \cup (IF LateCloseRuns THEN {"Fi"} ELSE {})
        reads == meta \cup (IF ColdOpen THEN {"Fi"} ELSE {})
        syncfs == \E p \in Procs : SyncArrives(p)
        barrier == syncfs \/ \E p \in Procs : FsyncArrives(p)
        stampD == (\E p \in Procs : Leaves(p, "PD_read")) /\ StampsAt("D")
        counted == ProbeEnds \/ LateCloseRuns
                   \/ \E p \in Procs : /\ ps[p].kind \in ReadKinds
                                                  /\ SlotReads(p) # {}
        cause == CASE barrier -> "barrier"
                   [] meta \ kc # {} -> "read"
                   [] OTHER -> "content"
    IN /\ Spin(reads, barrier, cause, counted)
       /\ kdirty' = IF syncfs THEN FALSE
                    ELSE kdirty \/ bCur' # bCur \/ stampD
       \* A change of D's or F's attributes (mtime, ctime) is after their
       \* access times: relatime stamps the next read.
       /\ fresh' = ((fresh \cup (IF stampD THEN {"D"} ELSE {}))
                    \ (IF bCur'.ver # bCur.ver THEN {"D"} ELSE {}))
                   \ (IF bCur'.fs # bCur.fs THEN {"F"} ELSE {})
       /\ owed' = IF mode = "recover" /\ mode' = "start" /\ lossSeen
                  THEN OwedOf(dbCur, dbCur') ELSE owed
       /\ UNCHANGED lossSeen

\* A power loss: the machine reboots.
DevPowerLoss ==
    /\ dev' = "idle" /\ kc' = {} /\ kdirty' = FALSE /\ fresh' = {}
    /\ owed' = {} /\ postReads' = 0 /\ lossSeen' = TRUE
    /\ UNCHANGED <<spinups, causes>>

-----------------------------------------------------------------------------
(* The device's own steps. *)

\* The disk's idle timer runs out.
IdleTimeout ==
    /\ DiskIdles
    /\ UNCHANGED <<vars, kc, kdirty, fresh, owed, postReads, lossSeen>>

\* The kernel drops its caches, between requests; an inode dcfs holds open
\* stays.
Evict ==
    /\ KernelEvicts /\ \A p \in Procs : ps[p].pc = "idle"
    /\ kc' = IF fm.held > 0 THEN kc \cap {"Fi"} ELSE {}
    /\ kc' # kc
    /\ UNCHANGED <<vars, dev, spinups, causes, kdirty, fresh, owed, postReads,
                   lossSeen>>

\* The kernel writes back what is dirty in its memory. (One step for the
\* write and the filesystem's commit, which writeback.tla has apart: here
\* a sync point's syncfs counts as I/O whatever they left, `syncfs` in
\* DevFollows, and the properties ask whether a writeback wakes the disk,
\* not how often.)
KWriteback ==
    /\ kdirty /\ kdirty' = FALSE
    /\ Spin({}, TRUE, "writeback", FALSE)
    /\ UNCHANGED <<vars, fresh, owed, lossSeen>>

\* A read through one of the kernel's open files of F (passthrough; the
\* protocol's FRead, with the mount's access-time policy): its pages, and
\* F's access time stamped in memory if the policy says so.
KRead ==
    /\ mode = "up" /\ running = None /\ fm.opens > 0
    /\ IF StampsAt("F")
       THEN /\ muts < MaxMutations
            /\ BWrite([bCur EXCEPT !.f = stamp])
            /\ stamp' = stamp + 1 /\ muts' = muts + 1
            /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD,
                           ge, fm, running, ps, servedWrong, crashes, bStop>>
            /\ kdirty' = TRUE /\ fresh' = fresh \cup {"F"}
       ELSE UNCHANGED <<vars, kdirty, fresh>>
    /\ Spin({"Fd"}, FALSE, "content", FALSE)
    /\ UNCHANGED <<owed, lossSeen>>

\* A day passes: relatime stamps the next read again.
RelatimeDay ==
    /\ AtimeMode = "relatime" /\ fresh # {} /\ fresh' = {}
    /\ UNCHANGED <<vars, dev, spinups, causes, kc, kdirty, owed, postReads,
                   lossSeen>>

\* Requests the protocol model has no step for, which the code serves from
\* the cache with no backing syscall once the row is cached
\* (dcfs/dir_cache_fs.cc): READLINK replies CachedReadlink's target and
\* stamps only the cache's access time (StampAtime: TouchAtime marks
\* no row dirty, and nothing under noatime); GETXATTR and LISTXATTR reply
\* GetXattr's and ListXattrs's; ACCESS replies EACCES with no
\* syscall (dcfs mounts with default_permissions, so the kernel does not
\* send it). The model has no symlink and no xattr: such a request stands
\* for one of a cached object, D or F. None by default; MC_spinup_meta.cfg
\* puts them in (CachedKinds <- MetaCachedKinds). The step is the code's
\* claim, not a check of it: what this checks is that they interleave with
\* the rest and the device's steps with no I/O. (EACCES is not in Errnos,
\* the errnos the protocol's steps reply, so a configuration with these
\* checks TypeS, not TypeOK.)
CachedKinds == {}
MetaCachedKinds == {"readlink", "getxattr", "listxattr", "access"}
CachedServe(p) ==
    /\ ps[p].pc = "idle" /\ mode = "up" /\ running = None
    /\ dbCur.attrValid \/ dbCur.fValid
    /\ \E k \in CachedKinds :
         ps' = [ps EXCEPT ![p] = RecordReply(ps[p], [kind |-> k],
                                    Rep(IF k = "access" THEN "EACCES"
                                        ELSE "ok", {}))]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, running, servedWrong, fm, stamp, muts, crashes,
                   ge, bStop, devVars>>

-----------------------------------------------------------------------------
(* The specification. *)

\* Whether a mutation may start after a power loss (MC_spinup_recovery.cfg
\* turns it off, MutsAfterLoss <- Off: a mutation's reads are its own
\* cost, not the recovery's).
MutsAfterLoss == TRUE
\* Whether the device is followed before a power loss
\* (MC_spinup_recovery.cfg turns it off, TrackBeforeLoss <- Off: it counts
\* only after the loss, which resets the device, so nothing before it
\* matters; off, the device stays as it started, and its own steps wait
\* for the loss).
TrackBeforeLoss == TRUE
Tracking == TrackBeforeLoss \/ lossSeen

IsCrash == crashes' = crashes + 1
\* Which crash a crash step of Next was, by its effect (dcfs_steps.tla's
\* PowerLoss and DaemonCrash). A power loss whose crash image is the state
\* as it was is both: either reading is a real behaviour.
PowerLossStep == bSeq' = <<bCur'>> /\ dbOpts' = {dbCur'}
DaemonCrashStep ==
    /\ bCur' = bCur /\ bSeq' = bSeq /\ dbCur' = dbCur /\ dbOpts' = dbOpts

\* The stop asks once of each file it holds whether a program has it open
\* (DirCacheFS::Destroy, right before the checkpoint), at some moment of mode
\* "stop_ckpt", and does not wait. A program's close in that mode comes
\* before the question or after it; every later one until the next start,
\* after it. (One waiting in close(2) for its FLUSH lets go of F only once
\* the connection's end has woken it, so it may well be after.) Asked before
\* any such close, the stop ends each hold it can (StopCanEndHold); asked
\* after, it has ended none since. (The protocol model lets the stop miss a
\* hold: a lease or a record that failed. That is not the code's cost here.)
LateCloses ==
    LET closes == fm'.dlive < fm.dlive IN
    /\ closedLate' \in
         IF IsCrash \/ (mode = "recover" /\ mode' = "start") THEN {FALSE}
         ELSE IF closes /\ mode = "stop_ckpt" THEN {TRUE, closedLate}
         ELSE IF closes /\ dbCur.clean /\ mode \in {"down", "recover"} THEN {TRUE}
         ELSE IF closes /\ mode = "stop_flag" THEN {TRUE}
         ELSE {closedLate}
    /\ (mode = "stop_ckpt" /\ mode' = "stop_flag")
         => (~StopCanEndHold \/ closedLate)
    /\ (mode = "stop_ckpt" /\ mode' = mode /\ closedLate)
         => dbCur'.fHeldMark = dbCur.fHeldMark

NextS ==
  /\
    \/ /\ Next /\ ~IsCrash
       /\ \A p \in Procs : SyncArrives(p) => SyncRuns
       /\ MutsAfterLoss \/ ~lossSeen \/ muts' = muts
       /\ IF Tracking THEN DevFollows ELSE UNCHANGED devVars
    \/ /\ Next /\ IsCrash
       /\ \/ PowerLossStep /\ DevPowerLoss
          \/ DaemonCrashStep /\ UNCHANGED devVars
    \/ /\ Tracking
       /\ IdleTimeout \/ Evict \/ KWriteback \/ KRead \/ RelatimeDay
    \/ \E p \in Procs : CachedServe(p)
  /\ LateCloses

SpecS == InitS /\ [][NextS]_varsS

ViewS == <<View, devVars, closedLate>>
\* MC_spinup_meta.cfg's view keeps each slot's last reply (View drops an
\* idle slot's), so that each reply in each state of the kernel's caches
\* and the disk is a state of its own.
ViewReplies == <<View, devVars, closedLate, [q \in Procs |-> ps[q].rep]>>

-----------------------------------------------------------------------------
(* Properties. *)

\* No spin-up at all (MC_spinup_meta.cfg: cached metadata requests).
NoSpinup == spinups = 0
\* No spin-up by the kernel's writeback, nor by a barrier.
NoWritebackSpinup == "writeback" \notin causes
NoBarrierSpinup == "barrier" \notin causes
\* No spin-up but for F's contents (design.md: "A backing disk spins up for
\* file contents"): the access-time design question's comparison.
NoMetaSpinup == causes \subseteq {"content"}
\* Nothing the kernel must write back: no request changed the backing (an
\* access time included).
NothingToWriteBack == ~kdirty
\* At most one spin-up (MC_spinup_dir.cfg: a directory's first listing).
DirSpinOnce == spinups <= 1
\* A start after a clean stop on the same boot and instance reads nothing of
\* the backing: no late close is left for it to make, and it carries every
\* dirty row, so its probe reads none (ProbeReads). But for a file that a
\* program closed after the stop had asked (`closedLate`), whose late close
\* is one read: CleanStartAlwaysReadsNothing, which limitations/
\* spinup_closed_after_the_question shows not to hold.
CleanStartAlwaysReadsNothing ==
    [][mode = "recover" /\ mode' = "start" /\ StartTrusts
       => ~LateCloseRuns /\ DirtyObjects(dbCur') = dbCur'.carried]_varsS
CleanStartReadsNothing ==
    [][mode = "recover" /\ mode' = "start" /\ StartTrusts /\ ~closedLate
       => ~LateCloseRuns /\ DirtyObjects(dbCur') = dbCur'.carried]_varsS
\* And a stop with no program's open left when it asked is clean, a writer's
\* RELEASE never read or not, so that the start after it does trust. Not
\* modelled: a file kept for an earlier run's dead connection that still
\* lives, which the code does not ask about (EndOpensNoProgramHas) and
\* which keeps its stop unclean.
StopWithNoOpenIsClean ==
    [][mode = "stop_flag" /\ mode' = "down" /\ NoOpenFileLeft /\ ~closedLate
       => dbCur'.clean]_varsS
\* After a power loss, the read spin-ups of the recovery's probe and of the
\* reads that refill what it forgot: at most two for D and one for F,
\* counting only the rows the crash left dirty or unknown (`owed`).
RecoverySpinBound ==
    postReads <= (IF "D" \in owed THEN 2 ELSE 0)
                 + (IF "F" \in owed THEN 1 ELSE 0)

\* MC_spinup_meta.cfg's reach witness (MC_spinup_meta_reach.cfg,
\* violated): the disk idle, the kernel's caches empty, one slot's last
\* reply a request the protocol models and the other's one CachedServe
\* serves.
ColdMixUnreached ==
    ~(/\ dev = "idle" /\ kc = {}
      /\ \E q, r \in Procs : /\ ps[q].rep.k \in Requests
                             /\ ps[r].rep.k \in CachedKinds)

-----------------------------------------------------------------------------
(***************************************************************************)
(* The access-time design question (russ: "maybe we should set atime as   *)
(* unknown on a read instead?"; he chose it, 2026-12-19: "Yes"). The code  *)
(* is now that design (dcfs_atime.tla: OpenMark, HeldFill, FillF); what is *)
(* left to choose here is RecoverForgetsAtimes (MC_spinup_choice_*.cfg put *)
(* in RecoverMore <- ForgetAtimes): the start after an unclean shutdown     *)
(* makes F's attributes unknown, whatever its row.                         *)
(***************************************************************************)

ForgetAtimes(d) ==
    IF RecoverForgetsAtimes /\ ~dbCur.clean
    THEN [d EXCEPT !.fValid = FALSE, !.fAttr = 0]
    ELSE d

=============================================================================
