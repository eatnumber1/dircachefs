\* SPDX-License-Identifier: MIT
---------------------------- MODULE atime_matrix ----------------------------
(***************************************************************************)
(* The access-time designs, against the backing mount's options (step     *)
(* 25.28g, part B; russ, 2026-11-16: "Is there a way to get TLC to        *)
(* explore the design options? ... there's a finite number of "things"    *)
(* that can vary here"). No design is chosen here: each configuration is  *)
(* one design in one environment, and formal/README.md ("The access-time  *)
(* matrix") tables what TLC says of each.                                 *)
(*                                                                         *)
(* One backing object X (a file, or a directory: Init chooses), its       *)
(* inode in the kernel, the backing disk, and X's row in dcfs's cache     *)
(* (on the SSD: its commits and fsyncs are no I/O of the backing disk's). *)
(* Access times are the access's number: the k-th access is at time k,    *)
(* and 0 is X's atime at the start, which the cache and the disk agree    *)
(* on. spinup.tla puts the same disk under the whole protocol; this       *)
(* module abstracts the protocol to the row of X, so that every design    *)
(* fits in a small configuration.                                          *)
(*                                                                         *)
(* The kernel (Linux 6.18; formal/README.md has the readings):             *)
(*  - A read of a file through passthrough stamps the backing inode       *)
(*    unless the backing file has O_NOATIME: fuse_passthrough_open passes *)
(*    the application's f_flags to backing_file_open, and filemap_read    *)
(*    calls file_accessed on that file, which skips on O_NOATIME. dcfs's  *)
(*    own O_NOATIME on the file it registers does not reach it            *)
(*    (fuse_backing_open keeps only the file and its credentials).        *)
(*    atime_needs_update then skips under S_NOATIME (FS_NOATIME_FL,       *)
(*    ext4_set_inode_flags), MNT_NOATIME, nodiratime on a directory, and  *)
(*    relatime_need_update saying no: under relatime a stamp is made only *)
(*    if the atime is not after mtime and ctime, or a day old (`fresh`).  *)
(*  - A stamp dirties the inode: under lazytime only I_DIRTY_TIME         *)
(*    (generic_update_time), written at the dirtytime expiry              *)
(*    (dirtytime_expire_interval, 12 h), at a syncfs, at fsync, or when   *)
(*    the inode's last reference goes (iput marks it dirty, so the        *)
(*    flusher writes it); without lazytime, or on btrfs, whose            *)
(*    btrfs_update_time has no lazytime branch, the inode is logged and   *)
(*    the next commit writes it (`kd`).                                   *)
(*  - utimensat and futimens (vfs_utimes, notify_change) set ctime to now *)
(*    and dirty the inode fully, lazytime or not (ext4_setattr,           *)
(*    xfs_setattr_nonsize, btrfs_setattr): the next syncfs writes it.     *)
(*  - Reaching an inode by handle (open_by_handle_at) reads the disk      *)
(*    unless the inode is cached (`ic`; __ext4_iget's iget_locked,        *)
(*    xfs_iget, btrfs_iget_locked); an fstat of a held file reads nothing *)
(*    (generic_fillattr).                                                 *)
(*  - syncfs on ext4 flushes the disk's cache even when nothing is dirty  *)
(*    (ext4_sync_fs, blkdev_issue_flush); on xfs (xfs_log_force on an     *)
(*    idle log) and btrfs (btrfs_attach_transaction_barrier finds no      *)
(*    transaction) a clean syncfs does no I/O.                            *)
(*  - Nothing tells dcfs when an inode was written back: statx reports no *)
(*    writeback state (cp_statx), and only fsync and syncfs force it.     *)
(*    So "waiting for the kernel's writeback" and then reading the atime  *)
(*    is no design: dcfs cannot observe the moment; it is not a constant. *)
(*                                                                         *)
(* dcfs's periodic sync point runs when DirCacheFS::SyncDue says: a       *)
(* mutation's dirty row, or an atime row (a mark or a pending atime)      *)
(* that has waited ExpiryTicks sync periods (the code's dirtytime         *)
(* expiry). Its order, for the "dcfs" writers: (1) the cache's durable    *)
(* point; (2) utimensat of the pending atime, on the held file or by      *)
(* handle; (3) the backing's syncfs; (4) ClearDirty; (5) the cache's      *)
(* durable point. A marked row is stat'ed instead at (2), unless the      *)
(* application holds the file open (the row stays marked).                *)
(*                                                                         *)
(* The properties, each recorded when found violated (Observe) and the    *)
(* ones a configuration expects to hold checked as invariants:            *)
(*  - CleanNotBehind: while no application holds X, a row that is known  *)
(*    and not marked is never behind the backing's atime (fold1's         *)
(*    FileExactStrict, with no exception after a crash).                  *)
(*  - CrashSafe: whatever a power loss may leave of the cache, recovery   *)
(*    makes a row that is not behind the disk's (checked in every state). *)
(*  - NoAtimeOnlySpinup: no spin-up for atimes at all (only a mutation,   *)
(*    a content read or a recovery may spin the disk up); and             *)
(*    NoAtimeSpinupBeforeExpiry, the same but for the dirtytime expiry's  *)
(*    (the kernel's, or a sync point that runs only for an expired atime  *)
(*    row).                                                               *)
(*  - AtimeEventuallyKnown: once the application has closed X and dcfs   *)
(*    has no atime work left (no mark, no pending atime), the row knows   *)
(*    X's atime (not unknown, not behind), with no getattr to stat it.    *)
(*    Since only an access, a getattr or dcfs's own work changes the row  *)
(*    or the backing's atime, this state predicate is the liveness        *)
(*    property under fairness of dcfs's steps: a row it finds unknown or  *)
(*    behind stays so until the application asks.                         *)
(*  - BackingAgrees: in that state, the backing has the atime dcfs serves. *)
(*  - KernelFlagsKept: dcfs never stamps where the kernel would not       *)
(*    (FS_NOATIME_FL, which dcfs does not read).                          *)
(*  - NoBackwardAtime: no utimensat moves the backing's atime back.       *)
(* Counters (worst case per configuration, over a run of MaxAccess        *)
(* accesses, one mutation and one power loss): cache fsyncs for atimes,   *)
(* spin-ups for atimes, fds dcfs holds, and sync periods a pending or     *)
(* marked atime waits.                                                    *)
(***************************************************************************)
EXTENDS Integers, TLC

CONSTANTS
    \* The design. Each is a model constant for a design choice, not a dcfs
    \* setting: dcfs is knobless, and may only decide from what it observes
    \* (the mount's options).
    \*
    \* Who writes the backing's atime. "kernel": the kernel stamps it on a
    \* passthrough read (today's code). "dcfs": dcfs opens its backing
    \* files O_NOATIME, computes the atime by the mount's rules, and applies
    \* it at the sync point; reads stay passthrough, so the kernel still
    \* stamps (fuse_passthrough_open: the backing file has the
    \* application's flags). "dcfs-direct": as "dcfs", but dcfs serves
    \* reads through its own O_NOATIME file, with no passthrough, so the
    \* kernel never stamps (a combination nobody proposed).
    Writer,
    \* What a read-only open records when the mount's rules say the access
    \* may change the atime: "none", "mark" (an atime-only dirty row:
    \* today's code) or "unknown" (the row's atime unknown). The "dcfs"
    \* writers record the computed atime as a pending row: "mark".
    OpenRecord,
    \* "normal": committed at the cache's normal durability; "sync":
    \* committed kSync (one cache fsync) before the open replies.
    OpenDur,
    \* Where a row's atime comes from once the open is over: "none" (only a
    \* sync point's stat of a marked row), "fstat-release" (an fstat of
    \* the held file at release: no I/O) or "computed" (the "dcfs"
    \* writers').
    Source,
    \* After an unclean shutdown: "trust" the rows (a marked one is probed),
    \* or "forget" every atime (unknown).
    RecAtime,
    \* The environment cell: the backing mount's atime mode ("noatime",
    \* "relatime", "strictatime"), its filesystem ("ext4", "xfs",
    \* "btrfs") and lazytime (TRUE, FALSE).
    Mode, Regime, Lazy,
    \* "any": no clock, every interleaving. "0", "90", "delayed": the
    \* sync point's phase against the kernel's writeback (PhaseOf).
    Phase,
    \* TRUE: the policy run (B6): the design is PolicyOf(the environment
    \* dcfs has noticed), and the mount may be remounted.
    Policy,
    \* Each counter's worst case the configuration expects (Bounded).
    MaxFsyncs, MaxSpins, MaxWaits, MaxHeld

MaxAccess == 2
ExpiryTicks == 2
SatMax == 6
Sat(n) == IF n >= SatMax THEN SatMax ELSE n

\* The row's unknown atime and its absent pending atime. Integers, below
\* every time: TLC cannot compare a string with an integer, and every
\* comparison of times first rules these out.
U == -1
N == -1
Times == 0..MaxAccess

Writers == {"kernel", "dcfs", "dcfs-direct"}
Records == {"none", "mark", "unknown"}
Durs == {"normal", "sync"}
Sources == {"none", "fstat-release", "computed"}
Recoveries == {"trust", "forget"}
Modes == {"noatime", "relatime", "strictatime"}
Regimes == {"ext4", "xfs", "btrfs"}
Phases == {"any", "0", "90", "delayed"}

DesignOf(w, r, d, s, a) ==
    [writer |-> w, record |-> r, dur |-> d, source |-> s, recovery |-> a]
TheDesign == DesignOf(Writer, OpenRecord, OpenDur, Source, RecAtime)

\* The combinations that make sense, each with its reason.
Sensible(x) ==
    /\ x.writer \in Writers /\ x.record \in Records /\ x.dur \in Durs
    /\ x.source \in Sources /\ x.recovery \in Recoveries
    \* dcfs computes the atime exactly when it writes it: an fstat would
    \* read back its own stamp, and the kernel's writer has nothing to
    \* compute from.
    /\ (x.writer # "kernel") = (x.source = "computed")
    \* The "dcfs" writers' pending atime is their record, and it is written
    \* to the cache before the backing (the sync point's step 1): the cache
    \* is never behind, so forgetting after a crash only costs reads.
    /\ x.writer # "kernel" => x.record = "mark" /\ x.recovery = "trust"
    \* Nothing recorded, nothing to make durable.
    /\ x.record = "none" => x.dur = "normal"

ASSUME /\ Sensible(TheDesign)
       /\ Mode \in Modes /\ Regime \in Regimes /\ Lazy \in BOOLEAN
       /\ Phase \in Phases /\ Policy \in BOOLEAN
       /\ \A c \in {MaxFsyncs, MaxSpins, MaxWaits, MaxHeld} : c \in 0..SatMax

\* The policy run's design for the environment dcfs has noticed; a policy
\* configuration replaces it (PolicyOf <- ...).
PolicyOf(e) == TheDesign
Envs == [mode : Modes, lazy : BOOLEAN]
\* The policy the policy runs check (B6): in each cell, the design with the
\* fewest violations at the lowest counters (formal/README.md, "The
\* access-time matrix"). Under noatime every design that trusts its rows
\* ties, at no cost; the code's is the one with the most kinds of row (a
\* mark), so the switch away from it is checked with the most to read
\* back. Elsewhere, "dcfs-direct" at normal durability. No design is
\* chosen by this: it is the check of a switch between the cells' best.
AtimePolicy(e) ==
    IF e.mode = "noatime"
    THEN DesignOf("kernel", "mark", "normal", "fstat-release", "trust")
    ELSE DesignOf("dcfs-direct", "mark", "normal", "computed", "trust")
ASSUME Policy => \A e \in Envs : Sensible(PolicyOf(e))

\* What the designs do right, each replaced by a known bug's configuration
\* (known_bugs/atime_matrix_*.tla, "<- Off"):
\* the sync point makes the cache's rows durable (its steps 1 and 5)
\* around applying their pending atimes to the backing,
SyncDurable == TRUE
\* the "dcfs" writers' record sets the row's atime as well as its pending
\* one,
RecordsRow == TRUE
\* the sync point applies a pending atime to the backing,
SyncApplies == TRUE
\* it keeps a held file's mark (the kernel may stamp it again),
SyncKeepsHeldMark == TRUE
\* "dcfs-direct" opens its own file O_NOATIME,
DirectNoatime == TRUE
\* and dcfs computes no atime under a noatime mount.
HonoursNoatime == TRUE

VARIABLES
    fine,     \* the environment inside the cell, chosen in Init: X is a
              \* directory (dir), the mount has nodiratime, X has
              \* FS_NOATIME_FL (flag), the application opens X O_NOATIME
    env,      \* the mount's options now: [mode, lazy]
    seen,     \* the mount's options as dcfs last noticed them
    now,      \* the accesses so far (the time of the last one)
    ba,       \* the backing's atime in memory (what a stat returns)
    bd,       \* the backing's atime on its disk
    kd,       \* X's inode in the kernel: "clean", "time" (I_DIRTY_TIME)
              \* or "full" (logged, or dirty for the flusher)
    fresh,    \* relatime: the backing's atime is after mtime and ctime
              \* and younger than a day, so no stamp is due
    cfresh,   \* the same, as dcfs's row knows it
    ic,       \* X's inode is in the kernel's inode cache
    held,     \* the application has X open (dcfs holds its backing fd)
    pt,       \* that open is passthrough
    ca, mk, pd,     \* X's row: its atime (or U), its atime mark, and its
                    \* pending atime (or N)
    dca, dmk, dpd,  \* the row as the cache's last durable point left it
    mut,      \* a mutation's dirty row (the sync point is due)
    mutDone,  \* the one mutation has happened
    crashed,  \* the one power loss has happened
    dev,      \* the backing disk: "spun" or "idle"
    waits,    \* sync periods the atime row has waited (ghost, and SyncDue)
    fs,       \* ghost: the cache's fsyncs for atimes
    nspins,   \* ghost: spin-ups for atimes, not at a dirtytime expiry
    xspins,   \* ghost: spin-ups for atimes at a dirtytime expiry
    odd,      \* ghost: "flag" (dcfs stamped X under FS_NOATIME_FL),
              \* "backward" (a utimensat moved the atime back)
    clk,      \* the phase configurations' clock (quarters of a period)
    remounted \* the policy run's one remount has happened

vars == <<fine, env, seen, now, ba, bd, kd, fresh, cfresh, ic, held, pt, ca,
          mk, pd, dca, dmk, dpd, mut, mutDone, crashed, dev, waits, fs, nspins,
          xspins, odd, clk, remounted>>

Des == IF Policy THEN PolicyOf(seen) ELSE TheDesign

FineEnvs ==
    {f \in [dir : BOOLEAN, nodiratime : BOOLEAN, flag : BOOLEAN,
            appNoatime : BOOLEAN] :
       \* nodiratime is only a directory's, O_NOATIME only a file's open
       /\ f.dir \/ ~f.nodiratime
       /\ ~f.dir \/ ~f.appNoatime}

TypeOK ==
    /\ fine \in FineEnvs /\ env \in Envs /\ seen \in Envs
    /\ now \in Times /\ ba \in Times /\ bd \in Times
    /\ kd \in {"clean", "time", "full"}
    /\ fresh \in BOOLEAN /\ cfresh \in BOOLEAN /\ ic \in BOOLEAN
    /\ held \in 0..1 /\ pt \in BOOLEAN
    /\ ca \in Times \cup {U} /\ mk \in BOOLEAN /\ pd \in Times \cup {N}
    /\ dca \in Times \cup {U} /\ dmk \in BOOLEAN /\ dpd \in Times \cup {N}
    /\ mut \in BOOLEAN /\ mutDone \in BOOLEAN /\ crashed \in BOOLEAN
    /\ dev \in {"spun", "idle"}
    /\ waits \in 0..ExpiryTicks
    /\ fs \in 0..SatMax /\ nspins \in 0..SatMax /\ xspins \in 0..SatMax
    /\ odd \subseteq {"flag", "backward"}
    /\ clk \in 0..3 /\ remounted \in BOOLEAN

Init ==
    /\ fine \in FineEnvs
    /\ env = [mode |-> Mode, lazy |-> Lazy] /\ seen = env
    /\ now = 0 /\ ba = 0 /\ bd = 0 /\ kd = "clean"
    /\ fresh \in BOOLEAN /\ cfresh = fresh /\ ic \in BOOLEAN
    /\ held = 0 /\ pt = FALSE
    /\ ca = 0 /\ mk = FALSE /\ pd = N /\ dca = 0 /\ dmk = FALSE /\ dpd = N
    /\ mut = FALSE /\ mutDone = FALSE /\ crashed = FALSE
    /\ dev = "idle" /\ waits = 0 /\ fs = 0 /\ nspins = 0 /\ xspins = 0
    /\ odd = {} /\ clk = 0 /\ remounted = FALSE

-----------------------------------------------------------------------------
(* The rules. *)

\* The kernel stamps the backing on a read through a passthrough file
\* (atime_needs_update, relatime_need_update); X is a file.
KStamps(isPt) ==
    /\ isPt /\ env.mode # "noatime" /\ ~fine.flag /\ ~fine.appNoatime
    /\ env.mode = "strictatime" \/ ~fresh

\* dcfs's reading of the mount's rules: what it sees of the mount (seen),
\* the application's O_NOATIME (FUSE_OPEN's flags carry it:
\* fuse_send_open), nodiratime; not FS_NOATIME_FL, which it does not read.
MayStamp ==
    /\ seen.mode # "noatime" \/ ~HonoursNoatime
    /\ ~fine.appNoatime
    /\ ~(fine.dir /\ fine.nodiratime)
\* The stamp dcfs computes, by its row's atime and ctime (cfresh).
DStamps == MayStamp /\ (seen.mode = "strictatime" \/ ~cfresh)

\* The inode's dirt after a stamp: lazytime keeps it I_DIRTY_TIME, but not
\* on btrfs, and not on an inode already logged.
StampDirt ==
    IF env.lazy /\ Regime # "btrfs" /\ kd # "full" THEN "time" ELSE "full"

\* The kernel stamps the backing at time t, or not.
KernelStamp(stamp, t) ==
    IF stamp
    THEN /\ ba' = t /\ fresh' = TRUE /\ kd' = StampDirt
    ELSE UNCHANGED <<ba, fresh, kd>>

\* The cache's durable point (one fsync).
Durable(c, m, p) == dca' = c /\ dmk' = m /\ dpd' = p

\* The disk does `io`; from idle, that is a spin-up, counted as the atimes'
\* (`atime`), at an expiry (`expiry`) or not.
Disk(io, atime, expiry) ==
    /\ dev' = IF io THEN "spun" ELSE dev
    /\ nspins' = IF io /\ dev = "idle" /\ atime /\ ~expiry
                 THEN Sat(nspins + 1) ELSE nspins
    /\ xspins' = IF io /\ dev = "idle" /\ atime /\ expiry
                 THEN Sat(xspins + 1) ELSE xspins

\* dcfs records an access at time t: `sees` is whether dcfs serves it,
\* `opens` whether it is a file's open (the kernel writer's record). Returns
\* nothing: it is the row's part of a step.
DcfsRecords(t, sees, opens) ==
    LET d == Des
        kRecord == opens /\ d.writer = "kernel" /\ d.record # "none"
                   /\ MayStamp
        dRecord == sees /\ d.writer # "kernel" /\ DStamps
        \* the kernel writer's listing of a directory from the cache: the
        \* cache's own access time (DirCacheFS::StampAtime,
        \* cache::TouchAtime), with no row marked and no backing write
        touch == sees /\ ~opens /\ d.writer = "kernel" /\ fine.dir
                 /\ DStamps /\ ca # U
        c2 == CASE kRecord /\ d.record = "unknown" -> U
                [] (dRecord /\ RecordsRow) \/ touch -> t
                [] OTHER -> ca
        m2 == mk \/ (kRecord /\ d.record = "mark")
        p2 == IF dRecord THEN t ELSE pd
        sync == (kRecord \/ dRecord) /\ d.dur = "sync"
    IN /\ ca' = c2 /\ mk' = m2 /\ pd' = p2
       /\ cfresh' = (cfresh \/ dRecord \/ touch)
       /\ IF sync THEN Durable(c2, m2, p2) /\ fs' = Sat(fs + 1)
          ELSE UNCHANGED <<dca, dmk, dpd, fs>>
       /\ odd' = IF (dRecord \/ touch) /\ fine.flag THEN odd \cup {"flag"}
                 ELSE odd

-----------------------------------------------------------------------------
(* The application's steps. *)

\* The application opens the file X and reads it: the open reaches X's
\* inode (a read if it is not cached, the content's own I/O), then the
\* read stamps the backing if the kernel does.
OpenRead ==
    LET t == now + 1
        isPt == Des.writer # "dcfs-direct"
    IN /\ ~fine.dir /\ held = 0 /\ now < MaxAccess
       /\ now' = t /\ held' = 1 /\ pt' = isPt /\ ic' = TRUE
       /\ KernelStamp(KStamps(isPt \/ ~DirectNoatime), t)
       /\ DcfsRecords(t, TRUE, TRUE)
       /\ Disk(~ic, FALSE, FALSE)
       /\ UNCHANGED <<fine, env, seen, bd, mut, mutDone, crashed, waits, clk,
                      remounted>>

\* Another read of the open file: dcfs sees it only if it serves it.
ReadMore ==
    LET t == now + 1
    IN /\ held = 1 /\ now < MaxAccess
       /\ now' = t
       /\ KernelStamp(KStamps(pt \/ ~DirectNoatime), t)
       /\ DcfsRecords(t, ~pt, FALSE)
       /\ UNCHANGED <<fine, env, seen, bd, ic, held, pt, mut, mutDone, crashed,
                      dev, waits, nspins, xspins, clk, remounted>>

\* A listing of the directory X, from the cache (the population is
\* spinup.tla's): no backing access, so the kernel stamps nothing.
Readdir ==
    LET t == now + 1
    IN /\ fine.dir /\ now < MaxAccess
       /\ now' = t
       /\ DcfsRecords(t, TRUE, FALSE)
       /\ UNCHANGED <<fine, env, seen, ba, bd, kd, fresh, ic, held, pt, mut,
                      mutDone, crashed, dev, waits, nspins, xspins, clk,
                      remounted>>

\* The application closes X: with "fstat-release", dcfs records the held
\* file's fstat (no I/O) and clears the mark.
Release ==
    /\ held = 1 /\ held' = 0 /\ pt' = FALSE
    /\ IF Des.source = "fstat-release"
       THEN ca' = ba /\ mk' = FALSE
       ELSE UNCHANGED <<ca, mk>>
    /\ UNCHANGED <<fine, env, seen, now, ba, bd, kd, fresh, cfresh, ic, pd, dca,
                   dmk, dpd, mut, mutDone, crashed, dev, waits, fs, nspins,
                   xspins, odd, clk, remounted>>

\* A getattr of X: a row whose atime is unknown or marked is stat'ed, on
\* the held file (no I/O) or by handle (a read if the inode is not
\* cached; the access is cached metadata, so a spin-up is the atimes').
\* A held file's mark stays, and its unknown atime stays unknown (the reply
\* is the fstat's): the kernel may stamp it again.
Getattr ==
    LET io == held = 0 /\ ~ic
    IN /\ ca = U \/ mk
       /\ ca' = IF ca = U /\ held = 1 THEN U ELSE ba
       /\ mk' = (mk /\ held = 1) /\ ic' = TRUE
       /\ <<ca', mk', ic'>> # <<ca, mk, ic>>
       /\ Disk(io, TRUE, FALSE)
       /\ UNCHANGED <<fine, env, seen, now, ba, bd, kd, fresh, cfresh, held,
                      pt, pd, dca, dmk, dpd, mut, mutDone, crashed, waits, fs,
                      odd, clk, remounted>>

\* A mutation elsewhere (write-through: its own I/O, its dirty row durable
\* before it).
Mutation ==
    /\ ~mutDone /\ mutDone' = TRUE /\ mut' = TRUE /\ dev' = "spun"
    /\ UNCHANGED <<fine, env, seen, now, ba, bd, kd, fresh, cfresh, ic, held,
                   pt, ca, mk, pd, dca, dmk, dpd, crashed, waits, fs, nspins,
                   xspins, odd, clk, remounted>>

-----------------------------------------------------------------------------
(* dcfs's sync point. *)

\* The phase configurations' quarter at which the sync point runs: with
\* the kernel's writeback at quarter 0, "0" runs it in the same quarter,
\* "90" one quarter later, "delayed" three quarters later (just before the
\* next writeback).
PhaseOf == CASE Phase = "0" -> 0 [] Phase = "90" -> 1 [] OTHER -> 3
SyncAtClock == Phase = "any" \/ clk = PhaseOf
WritebackAtClock == Phase = "any" \/ clk = 0

\* The sync point; `byMut`: a mutation made it due, so its barrier is the
\* mutation's, not the atimes'.
SyncPoint(byMut) ==
    LET apply == pd # N
        applied == apply /\ SyncApplies
        stat == mk /\ held = 0
        reach == apply \/ stat
        readIO == reach /\ held = 0 /\ ~ic
        ba2 == IF applied THEN pd ELSE ba
        kd2 == IF applied THEN "full" ELSE kd
        barrier == byMut \/ Regime = "ext4" \/ kd2 # "clean"
    IN /\ ba' = ba2 /\ bd' = ba2 /\ kd' = "clean"
       /\ fresh' = (fresh /\ ~apply) /\ cfresh' = (cfresh /\ ~apply)
       /\ ic' = (ic \/ reach)
       /\ ca' = IF stat THEN ba2 ELSE ca
       /\ mk' = (mk /\ ~stat /\ SyncKeepsHeldMark) /\ pd' = N /\ mut' = FALSE
       /\ IF SyncDurable THEN Durable(ca', mk', N)
          ELSE UNCHANGED <<dca, dmk, dpd>>
       /\ waits' = 0
       \* the durable point after ClearDirty, and the "dcfs" writers'
       \* write-ahead one (1)
       /\ fs' = CASE byMut -> fs
                  [] Des.writer = "kernel" -> Sat(fs + 1)
                  [] OTHER -> Sat(fs + 2)
       /\ odd' = IF applied /\ pd < ba THEN odd \cup {"backward"} ELSE odd
       /\ Disk(readIO \/ barrier, ~byMut, ~byMut)
       /\ IF Phase # "any" /\ apply /\ TLCGet(20) = 0
          THEN TLCSet(20, 1) /\ PrintT(<<"reached", "applied", Phase>>)
          ELSE TRUE

\* The periods an atime row has waited, counted when the timer fires
\* (register 13, as Observe's counters): the sync point that handles the
\* row resets `waits`, so no state holds the count it reached.
RecordWaits(w) ==
    /\ Assert(w <= MaxWaits, <<"max", "waits", w>>)
    /\ IF w <= TLCGet(13) THEN TRUE
       ELSE TLCSet(13, w) /\ PrintT(<<"max", "waits", w>>)

\* The sync timer: the sync point runs if SyncDue; otherwise an atime row
\* waits one more period.
Tick ==
    LET pending == mk \/ pd # N
        w == IF pending THEN waits + 1 ELSE 0
        due == mut \/ (pending /\ w >= ExpiryTicks)
    IN /\ SyncAtClock
       /\ RecordWaits(w)
       /\ IF due THEN SyncPoint(mut)
          ELSE /\ waits' = w /\ w # waits
               /\ UNCHANGED <<ba, bd, kd, fresh, cfresh, ic, ca, mk, pd, dca,
                              dmk, dpd, mut, dev, fs, nspins, xspins, odd>>
       /\ UNCHANGED <<fine, env, seen, now, held, pt, mutDone, crashed, clk,
                      remounted>>

\* The cache's own durable point (a checkpoint of its normal-durability
\* commits).
CacheFlush ==
    /\ <<dca, dmk, dpd>> # <<ca, mk, pd>>
    /\ Durable(ca, mk, pd)
    /\ UNCHANGED <<fine, env, seen, now, ba, bd, kd, fresh, cfresh, ic, held,
                   pt, ca, mk, pd, mut, mutDone, crashed, dev, waits, fs,
                   nspins, xspins, odd, clk, remounted>>

-----------------------------------------------------------------------------
(* The kernel's and the disk's steps. *)

\* The journal's commit or the flusher writes X's logged inode.
KernelWriteback ==
    /\ kd = "full" /\ WritebackAtClock
    /\ kd' = "clean" /\ bd' = ba
    /\ Disk(TRUE, TRUE, FALSE)
    /\ UNCHANGED <<fine, env, seen, now, ba, fresh, cfresh, ic, held, pt, ca,
                   mk, pd, dca, dmk, dpd, mut, mutDone, crashed, waits, fs,
                   odd, clk, remounted>>

\* The dirtytime expiry writes X's I_DIRTY_TIME inode.
KernelExpiry ==
    /\ kd = "time"
    /\ kd' = "clean" /\ bd' = ba
    /\ Disk(TRUE, TRUE, TRUE)
    /\ UNCHANGED <<fine, env, seen, now, ba, fresh, cfresh, ic, held, pt, ca,
                   mk, pd, dca, dmk, dpd, mut, mutDone, crashed, waits, fs,
                   odd, clk, remounted>>

\* The kernel drops X's inode, unless it is held or logged; the last
\* reference of an I_DIRTY_TIME inode dirties it fully (iput) first.
Evict ==
    /\ held = 0 /\ ic /\ kd # "full"
    /\ IF kd = "time" THEN kd' = "full" /\ UNCHANGED ic
       ELSE ic' = FALSE /\ UNCHANGED kd
    /\ UNCHANGED <<fine, env, seen, now, ba, bd, fresh, cfresh, held, pt, ca,
                   mk, pd, dca, dmk, dpd, mut, mutDone, crashed, dev, waits, fs,
                   nspins, xspins, odd, clk, remounted>>

IdleTimeout ==
    /\ dev = "spun" /\ dev' = "idle"
    /\ UNCHANGED <<fine, env, seen, now, ba, bd, kd, fresh, cfresh, ic, held,
                   pt, ca, mk, pd, dca, dmk, dpd, mut, mutDone, crashed, waits,
                   fs, nspins, xspins, odd, clk, remounted>>

\* A day passes: relatime's next access stamps again.
Day ==
    /\ env.mode = "relatime" \/ seen.mode = "relatime"
    /\ fresh \/ cfresh
    /\ fresh' = FALSE /\ cfresh' = FALSE
    /\ UNCHANGED <<fine, env, seen, now, ba, bd, kd, ic, held, pt, ca, mk, pd,
                   dca, dmk, dpd, mut, mutDone, crashed, dev, waits, fs, nspins,
                   xspins, odd, clk, remounted>>

\* The phase configurations' clock.
Advance ==
    /\ Phase # "any" /\ clk' = (clk + 1) % 4
    /\ UNCHANGED <<fine, env, seen, now, ba, bd, kd, fresh, cfresh, ic, held,
                   pt, ca, mk, pd, dca, dmk, dpd, mut, mutDone, crashed, dev,
                   waits, fs, nspins, xspins, odd, remounted>>

-----------------------------------------------------------------------------
(* A power loss and the recovery after it. *)

\* What a power loss may leave of the row: the durable point's, or every
\* commit (normal durability may have reached the SSD).
Images == {<<dca, dmk, dpd>>, <<ca, mk, pd>>}

\* The recovery of an image: "forget" makes the atime unknown; "trust"
\* probes a marked row by handle (it reads the disk: the inode cache is
\* empty) and re-applies a pending atime (idempotent) before recovery's
\* own syncfs. Recovery's I/O is recovery's, not the atimes' (spinup.tla
\* bounds it). A daemon crash with the machine up is not modelled: it
\* loses no commit (the cache's file survives it) and the backing's inode
\* stays in memory, so the rows are those of a clean start.
Recovered(img) ==
    LET c == img[1]
        m == img[2]
        p == img[3]
        b == IF p # N THEN p ELSE bd
    IN [ca |-> CASE Des.recovery = "forget" -> U
                 [] m -> bd
                 [] OTHER -> c,
        ba |-> b,
        back |-> p # N /\ p < bd,
        io |-> (m /\ Des.recovery = "trust") \/ p # N]

PowerLoss ==
    /\ ~crashed /\ crashed' = TRUE
    /\ \E img \in Images :
         LET r == Recovered(img)
         IN /\ ca' = r.ca /\ Durable(r.ca, FALSE, N)
            /\ ba' = r.ba /\ bd' = r.ba /\ ic' = r.io
            /\ dev' = IF r.io THEN "spun" ELSE "idle"
            /\ odd' = IF r.back THEN odd \cup {"backward"} ELSE odd
    /\ mk' = FALSE /\ pd' = N /\ kd' = "clean"
    /\ fresh' = FALSE /\ cfresh' = FALSE
    /\ held' = 0 /\ pt' = FALSE /\ waits' = 0
    /\ UNCHANGED <<fine, env, seen, now, mut, mutDone, fs, nspins, xspins,
                   clk, remounted>>

-----------------------------------------------------------------------------
(* The policy run: the mount is remounted with other options once, and   *)
(* dcfs notices it later.                                                 *)

Remount ==
    /\ Policy /\ ~remounted /\ remounted' = TRUE
    /\ \E e \in Envs \ {env} : env' = e
    /\ UNCHANGED <<fine, seen, now, ba, bd, kd, fresh, cfresh, ic, held, pt,
                   ca, mk, pd, dca, dmk, dpd, mut, mutDone, crashed, dev, waits,
                   fs, nspins, xspins, odd, clk>>

Notice ==
    /\ seen # env /\ seen' = env
    /\ UNCHANGED <<fine, env, now, ba, bd, kd, fresh, cfresh, ic, held, pt,
                   ca, mk, pd, dca, dmk, dpd, mut, mutDone, crashed, dev, waits,
                   fs, nspins, xspins, odd, clk, remounted>>

-----------------------------------------------------------------------------

Next ==
    \/ OpenRead \/ ReadMore \/ Readdir \/ Release \/ Getattr \/ Mutation
    \/ Tick \/ CacheFlush
    \/ KernelWriteback \/ KernelExpiry \/ Evict \/ IdleTimeout \/ Day
    \/ Advance \/ PowerLoss \/ Remount \/ Notice

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties. *)

Settled == held = 0 /\ ~mk /\ pd = N

CleanNotBehind == (held = 0 /\ ca # U /\ ~mk) => ca >= ba
CrashSafe ==
    \A img \in Images :
        LET r == Recovered(img) IN r.ca # U => r.ca >= r.ba
NoAtimeOnlySpinup == nspins + xspins = 0
NoAtimeSpinupBeforeExpiry == nspins = 0
AtimeEventuallyKnown == Settled => ca # U /\ ca >= ba
BackingAgrees == Settled => ca = ba
KernelFlagsKept == "flag" \notin odd
NoBackwardAtime == "backward" \notin odd

\* MC_atime_matrix_dir_touch.cfg's reach witness: the kernel writer never
\* stamps a directory's row (expected violated: a listing does).
DirAtimeUnstamped == fine.dir /\ Des.writer = "kernel" => ca <= 0

\* The counters' bounds (the configuration's expected worst cases; the
\* waits' is Tick's Assert).
FsyncsBounded == fs <= MaxFsyncs
SpinsBounded == Sat(nspins + xspins) <= MaxSpins
HeldBounded == held <= MaxHeld

\* The properties Observe records, by register.
PropNames ==
    <<"CleanNotBehind", "CrashSafe", "NoAtimeOnlySpinup",
      "NoAtimeSpinupBeforeExpiry", "AtimeEventuallyKnown", "BackingAgrees",
      "KernelFlagsKept", "NoBackwardAtime">>
PropHolds(i) ==
    CASE i = 1 -> CleanNotBehind
      [] i = 2 -> CrashSafe
      [] i = 3 -> NoAtimeOnlySpinup
      [] i = 4 -> NoAtimeSpinupBeforeExpiry
      [] i = 5 -> AtimeEventuallyKnown
      [] i = 6 -> BackingAgrees
      [] i = 7 -> KernelFlagsKept
      [] i = 8 -> NoBackwardAtime

\* The counters Observe records the maximum of, by register (11, 12 and
\* 14; 13 is RecordWaits').
CounterNames == <<"fsyncs", "spins", "waits", "held">>
CounterValue(i) ==
    CASE i = 1 -> fs
      [] i = 2 -> Sat(nspins + xspins)
      [] i = 4 -> held

ASSUME \A i \in 1..20 : TLCSet(i, 0)

\* Always true: prints each property the first time a state violates it,
\* and each counter's maximum as it grows (tlc_test's expect_output
\* checks the lines; the configuration's invariants check the properties
\* it expects to hold and the bounds). TLCGet and TLCSet registers are a
\* worker's own: the configurations run one worker.
Observe ==
    /\ \A i \in 1..8 :
         IF PropHolds(i) \/ TLCGet(i) = 1 THEN TRUE
         ELSE TLCSet(i, 1) /\ PrintT(<<"violated", PropNames[i]>>)
    /\ \A i \in {1, 2, 4} :
         IF CounterValue(i) <= TLCGet(10 + i) THEN TRUE
         ELSE /\ TLCSet(10 + i, CounterValue(i))
              /\ PrintT(<<"max", CounterNames[i], CounterValue(i)>>)

=============================================================================
