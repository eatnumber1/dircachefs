\* SPDX-License-Identifier: MIT
------------------------------- MODULE spinup -------------------------------
(***************************************************************************)
(* Spin-ups of the backing disk (step 25.28g). docs/design.md's first goal *)
(* is to "keep spun-down disks asleep for metadata work", and "One        *)
(* spin-up per directory" says when a disk spins up for a directory. This *)
(* module puts the backing disk's spindle under dcfs's protocol (MC, as   *)
(* it is) and counts its spin-ups.                                         *)
(*                                                                         *)
(* The device (`dev`) is spun or idle. It idles by a timer of its own     *)
(* (IdleTimeout) at any moment between two steps: each step's I/O is one  *)
(* burst, done when the step is. Any I/O while it is idle spins it up     *)
(* (`spinups`, a ghost, with the cause in `causes`). I/O is:              *)
(*                                                                         *)
(*  - a read that misses the kernel's caches (`kc`: D's inode "Di", D's    *)
(*    blocks "Dd", the inodes of D's named children "Ci", F's inode "Fi"  *)
(*    and F's pages "Fd"). A backing syscall of dcfs's reads what         *)
(*    SlotReads says; the kernel's own read of F through passthrough      *)
(*    (KRead) reads "Fd". A hit is no I/O. The kernel may drop its caches *)
(*    between requests (Evict), but not F's inode while dcfs holds F open. *)
(*  - a barrier: the syncfs of a sync point (backing::SyncBacking: a      *)
(*    periodic one, and the clean shutdown's), and the fsync of FSYNC and *)
(*    FSYNCDIR. ext4's syncfs flushes the disk's cache even when nothing   *)
(*    is dirty (ext4's ext4_sync_fs, Linux 6.18: needs_barrier            *)
(*    once jbd2_trans_will_send_data_barrier finds the transaction        *)
(*    committed, then blkdev_issue_flush). Whether a flush wakes a disk in *)
(*    standby is the disk's choice; it counts here.                       *)
(*  - the kernel's writeback of what is dirty in its memory (`kdirty`: a  *)
(*    write of a syscall's, or an access time a read stamped): KWriteback, *)
(*    which stands for the flusher threads, the dirtytime expiry and the   *)
(*    journal's periodic commit alike. Step 25.28f's clock                 *)
(*    (dcfs_sync.tla's KernelWriteback, off here: ~WritebackClock) is the  *)
(*    kernel's writeback of F alone, by its own test (fm.young); the two   *)
(*    are not merged.                                                      *)
(*                                                                         *)
(* The cache database is on the SSD: its commits and fsyncs are no I/O of *)
(* the backing disk's. A power loss reboots the machine: the kernel's     *)
(* caches are empty, nothing is dirty, and the disk is idle.              *)
(*                                                                         *)
(* Access times (AtimeMode, the backing mount's): a read of F's pages     *)
(* stamps F's (KRead: the protocol's FRead, which this module turns off, *)
(* with the policy), and a population's getdents64 stamps D's            *)
(* (iterate_dir calls file_accessed, Linux 6.18). Whether a stamp is made *)
(* is the kernel's atime_needs_update's: never under                     *)
(* noatime, always under strictatime, and under relatime only if the     *)
(* access time is not after the modification or change time, or a day    *)
(* old (relatime_need_update; `fresh` holds the objects whose access time *)
(* is after both and younger than a day: RelatimeDay is the day passing). *)
(* A stamp is a write of the inode, so a writeback follows.               *)
(*                                                                         *)
(* The code's periodic sync point runs only when DirCacheFS::SyncDue      *)
(* says (a mutation's dirty row, or an atime-only row past the dirtytime  *)
(* expiry); the protocol model lets a sync point run on any row (it then  *)
(* changes nothing), so here a sync point arrives only when SyncRuns.     *)
(*                                                                         *)
(* Properties (each with its configurations: formal/README.md, "Spin-ups") *)
(*  - NoSpinup: no spin-up at all (3a: cached metadata requests, noatime). *)
(*  - NoWritebackSpinup: no spin-up by the kernel's writeback (3b's       *)
(*    witness: a read from the page cache under atime or relatime).        *)
(*  - DirSpinOnce: at most one spin-up (3c: a directory's first listing). *)
(*  - RecoverySpinBound: after a power loss, the read spin-ups of the     *)
(*    recovery's probe and of the reads that refill what it forgot are at *)
(*    most two for D and one for F, counting only the rows the crash left *)
(*    dirty (which the recovery must re-check) or unknown (3d).           *)
(*  - NoBarrierSpinup, NothingToWriteBack: no spin-up by a barrier; no    *)
(*    write of the backing's waiting in the kernel.                       *)
(*  - NoMetaSpinup: no spin-up but by the kernel's reads of F's pages     *)
(*    (item 4's comparison of the access-time designs).                   *)
(***************************************************************************)
EXTENDS MC

CONSTANTS
    AtimeMode,             \* the backing mount's: "noatime", "relatime"
                           \* or "strictatime"
    \* A model constant for a design choice, not a dcfs setting (step
    \* 25.28g's question for russ): a read-only open makes F's attributes
    \* unknown instead of marking its row dirty, atime only (SpinOpenMark).
    AtimeUnknownOnRead,
    \* Likewise a design choice, not a dcfs setting: the start after an
    \* unclean shutdown forgets F's attributes, dirty or not (ForgetAtimes).
    RecoverForgetsAtimes,
    KernelEvicts,          \* the kernel may drop its caches (Evict)
    CacheWarm,             \* the cache at the start: "cold" (empty),
                           \* "dirattrs" (D's attributes, as its parent's
                           \* listing records them) or "full" (D's
                           \* listing and attributes, and F's)
    KernelWarm             \* the kernel's caches at the start (KItems)

KItems == {"Di", "Dd", "Ci", "Fi", "Fd"}

ASSUME /\ AtimeMode \in {"noatime", "relatime", "strictatime"}
       /\ AtimeUnknownOnRead \in BOOLEAN /\ RecoverForgetsAtimes \in BOOLEAN
       /\ KernelEvicts \in BOOLEAN
       /\ CacheWarm \in {"cold", "dirattrs", "full"}
       /\ KernelWarm \subseteq KItems
       /\ ~Interrupts /\ ENames = {}
       /\ ~WritebackClock

VARIABLES
    dev,        \* the backing disk: "spun" or "idle"
    spinups,    \* ghost: spin-ups so far (at most SatMax)
    causes,     \* ghost: what spun it up ("read" by dcfs, "content": the
                \* kernel's read of F's pages, "barrier", "writeback")
    kc,         \* the kernel's caches: the KItems it holds
    kdirty,     \* the kernel holds writes of the backing not written back
    fresh,      \* relatime: "D", "F" whose access time needs no update
    owed,       \* "D", "F": the rows the last power loss's recovery left
                \* unknown or dirty
    postReads,  \* ghost: read spin-ups by recovery and by read requests
                \* since the last power loss (at most SatMax)
    lossSeen    \* a power loss has happened

devVars == <<dev, spinups, causes, kc, kdirty, fresh, owed, postReads,
             lossSeen>>
varsS == <<vars, devVars>>

SatMax == 4
Sat(n) == IF n >= SatMax THEN SatMax ELSE n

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

\* The kernel's caches and the disk at the start: KernelWarm's, idle. 3a's
\* configuration starts from any (KernelStart <- AnyKernel, DevStart <-
\* AnyDev), so that its evictions and idle timeouts have work.
KernelStart == {KernelWarm}
AnyKernel == SUBSET KItems
DevStart == {"idle"}
AnyDev == {"spun", "idle"}

InitS ==
    /\ InitWith(WarmDB)
    /\ dev \in DevStart /\ spinups = 0 /\ causes = {} /\ kc \in KernelStart
    /\ kdirty = FALSE /\ fresh = {} /\ owed = {} /\ postReads = 0
    /\ lossSeen = FALSE

-----------------------------------------------------------------------------
(* Which protocol steps are I/O. *)

\* Slot p's step leaves label x (the step that makes x's syscall), or its
\* request arrives and its first step ends at x.
Leaves(p, x) == ps[p].pc = x /\ ps'[p].pc # x
ArrivesAt(p, x) == ps[p].pc = "idle" /\ ps'[p].pc = x

\* The statx of D that ends a getattr, a readdirplus or a mutation.
DStats == {"GA_stat", "RDP_stat", "C_stat", "U_stat", "R_stat", "A_stat"}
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
      [] Leaves(p, "FG_rstat") \/ Leaves(p, "FS_stat")
           \/ Leaves(p, "FS_sys") -> {"Fi"}
      [] OTHER -> {}

\* A cold open of F (DirCacheFS::Open with nothing held): its reopen by
\* handle reads F's inode.
ColdOpen == fm.held = 0 /\ fm'.held = 1 /\ fm'.opens = fm.opens + 1

\* The start's probe of the recovered rows (backing::ProbeRecoveredRows,
\* by handle: the dirty rows' inodes), as it ends (ProbesDone).
ProbeEnds == mode = "probe" /\ mode' = "up"
ProbeReads ==
    IF ~ProbeEnds THEN {}
    ELSE (IF dbCur.dirty THEN {"Di"} ELSE {})
         \cup (IF dbCur.fRow /\ dbCur.fDirty # "no" THEN {"Fi"} ELSE {})

\* DirCacheFS::SyncDue: whether the periodic sync point runs.
SyncRuns ==
    \/ dbCur.dirty \/ dbCur.edirty \/ dbCur.fDirty = "mut"
    \/ (dbCur.fDirty = "atime" /\ fm.expired)
SyncArrives(p) == ArrivesAt(p, "S2") /\ ps'[p].kind = "sync"
FsyncArrives(p) == ArrivesAt(p, "Y_reply")
\* backing::FinishRun's syncfs: with or without anything dirty.
StopSyncs == mode = "stop_sync" /\ mode' = "stop_clear"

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
       /\ dev' = IF io THEN "spun" ELSE dev
       /\ IF io /\ dev = "idle"
          THEN /\ spinups' = Sat(spinups + 1)
               /\ causes' = causes \cup {cause}
               /\ postReads' = IF counted /\ lossSeen /\ cause = "read"
                               THEN Sat(postReads + 1) ELSE postReads
          ELSE UNCHANGED <<spinups, causes, postReads>>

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
        reads == meta \cup (IF ColdOpen THEN {"Fi"} ELSE {})
        syncfs == StopSyncs \/ \E p \in Procs : SyncArrives(p)
        barrier == syncfs \/ \E p \in Procs : FsyncArrives(p)
        stampD == (\E p \in Procs : Leaves(p, "PD_read")) /\ StampsAt("D")
        counted == ProbeEnds \/ \E p \in Procs : /\ ps[p].kind \in ReadKinds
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
    /\ dev = "spun" /\ dev' = "idle"
    /\ UNCHANGED <<vars, spinups, causes, kc, kdirty, fresh, owed, postReads,
                   lossSeen>>

\* The kernel drops its caches, between requests; an inode dcfs holds open
\* stays.
Evict ==
    /\ KernelEvicts /\ \A p \in Procs : ps[p].pc = "idle"
    /\ kc' = IF fm.held > 0 THEN kc \cap {"Fi"} ELSE {}
    /\ kc' # kc
    /\ UNCHANGED <<vars, dev, spinups, causes, kdirty, fresh, owed, postReads,
                   lossSeen>>

\* The kernel writes back what is dirty in its memory.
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
                           ge, fm, running, ps, servedWrong, crashes>>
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
\* (dcfs/dir_cache_fs.cc): READLINK replies cache::Readlink's target and
\* stamps only the cache's access time (StampAtime: cache::TouchAtime marks
\* no row dirty, and nothing under noatime); GETXATTR and LISTXATTR reply
\* cache::GetXattr's and cache::ListXattrs's; ACCESS replies EACCES with no
\* syscall (dcfs mounts with default_permissions, so the kernel does not
\* send it). The model has no symlink and no xattr: such a request stands
\* for one of a cached object, D or F. None by default; 3a's configuration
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
                   ge, devVars>>

-----------------------------------------------------------------------------
(* The specification. *)

\* Whether a mutation may start after a power loss (3d's configuration
\* turns it off, MutsAfterLoss <- Off: a mutation's reads are its own
\* cost, not the recovery's).
MutsAfterLoss == TRUE
\* Whether the device is followed before a power loss (3d's configuration
\* turns it off, TrackBeforeLoss <- Off: it counts only after the loss,
\* which resets the device, so nothing before it matters; off, the device
\* stays as it started, and its own steps wait for the loss).
TrackBeforeLoss == TRUE
Tracking == TrackBeforeLoss \/ lossSeen

IsCrash == crashes' = crashes + 1
\* Which crash a crash step of Next was, by its effect (dcfs_steps.tla's
\* PowerLoss and DaemonCrash). A power loss whose crash image is the state
\* as it was is both: either reading is a real behaviour.
PowerLossStep == bSeq' = <<bCur'>> /\ dbOpts' = {dbCur'}
DaemonCrashStep ==
    /\ bCur' = bCur /\ bSeq' = bSeq /\ dbCur' = dbCur /\ dbOpts' = dbOpts

NextS ==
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

SpecS == InitS /\ [][NextS]_varsS

ViewS == <<View, devVars>>
\* 3a's view keeps each slot's last reply (View drops an idle slot's), so
\* that each reply in each state of the kernel's caches and the disk is a
\* state of its own.
ViewReplies == <<View, devVars, [q \in Procs |-> ps[q].rep]>>

-----------------------------------------------------------------------------
(* Properties. *)

NoSpinup == spinups = 0
NoWritebackSpinup == "writeback" \notin causes
NoBarrierSpinup == "barrier" \notin causes
\* No spin-up but for F's contents (design.md: "A backing disk spins up for
\* file contents"): item 4's comparison of the two designs.
NoMetaSpinup == causes \subseteq {"content"}
\* Nothing the kernel must write back: no request changed the backing (an
\* access time included).
NothingToWriteBack == ~kdirty
DirSpinOnce == spinups <= 1
RecoverySpinBound ==
    postReads <= (IF "D" \in owed THEN 2 ELSE 0)
                 + (IF "F" \in owed THEN 1 ELSE 0)

\* 3a's reach witness (MC_spinup_meta_reach.cfg, violated): the disk idle,
\* the kernel's caches empty, one slot's last reply a request the protocol
\* models and the other's one CachedServe serves.
ColdMixUnreached ==
    ~(/\ dev = "idle" /\ kc = {}
      /\ \E q, r \in Procs : /\ ps[q].rep.k \in Requests
                             /\ ps[r].rep.k \in CachedKinds)

-----------------------------------------------------------------------------
(* The access-time design question (step 25.28g, item 4; russ: "maybe we  *)
(* should set atime as unknown on a read instead?"). Each configuration    *)
(* puts in OpenMark <- SpinOpenMark, HeldFillMark <- SpinHeldFillMark,     *)
(* FillF <- SpinFillF and RecoverMore <- ForgetAtimes; the constants      *)
(* choose.                                                                 *)
(*                                                                         *)
(* AtimeUnknownOnRead: a cold read-only open makes F's attributes unknown  *)
(* (touching its guard, so that no fill in flight records what it read    *)
(* before), and marks nothing dirty; while F is open nothing records its  *)
(* attributes (a held statx answers the getattr); the last release's held *)
(* fill records them, clean. RecoverForgetsAtimes: the start after an     *)
(* unclean shutdown makes F's attributes unknown, whatever its row.       *)
(***************************************************************************)

OpenMarkUnknown ==
    /\ Commit([dbCur EXCEPT !.fValid = FALSE, !.fAttr = 0], FALSE)
    /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1, !.seq = @ + 1]
SpinOpenMark ==
    IF AtimeUnknownOnRead THEN OpenMarkUnknown ELSE OpenMarkCode

HeldFillMarkUnknown(r, ok) ==
    LET last == fm.held - r.frel = 0
    IN /\ Commit([dbCur EXCEPT !.fValid = last /\ ok,
                               !.fAttr = IF last /\ ok THEN r.rdVer ELSE 0],
                 FALSE)
       /\ fm' = [fm EXCEPT !.held = @ - r.frel, !.seq = @ + 1,
                           !.lost = IF last /\ ok THEN FALSE ELSE @]
SpinHeldFillMark(r, ok) ==
    IF AtimeUnknownOnRead THEN HeldFillMarkUnknown(r, ok)
    ELSE HeldFillMarkCode(r, ok)

SpinFillF(r) ==
    IF AtimeUnknownOnRead /\ fm.held > 0
    THEN UnchangedDB /\ UNCHANGED fm
    ELSE FillFCode(r)

ForgetAtimes(d) ==
    IF RecoverForgetsAtimes /\ ~dbCur.clean
    THEN [d EXCEPT !.fValid = FALSE, !.fAttr = 0]
    ELSE d

=============================================================================
