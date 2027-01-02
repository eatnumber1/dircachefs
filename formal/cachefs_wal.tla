\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE cachefs_wal ------------------------------
(***************************************************************************)
(* The cache database's crash contract: SQLite's WAL as dcfs runs it, on   *)
(* the cache filesystem (ext4, xfs or btrfs), and SQLite's recovery at     *)
(* open. It turns dcfs.tla's axiom `dbOpts` (a crash leaves the last       *)
(* synced commit or a later one: dcfs_base.tla's Commit, dcfs_steps.tla's  *)
(* PowerLoss) into a checked statement: each step is an AxiomNext step of  *)
(* (cur, opts, crashes), and each of `opts` is the state of dcfs.tla's     *)
(* dbOpts in some behaviour (SimulatesAxiom); every database a crash can   *)
(* leave is in `opts` (CrashSound); and outside a checkpoint every one in  *)
(* `opts` is one a crash can leave (CrashExact). README.md, "The cache     *)
(* filesystem's WAL", has the argument, the sources and what is left out;  *)
(* SQLite is 3.53.4 (MODULE.bazel), Linux v6.18.                           *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Regime,      \* the cache filesystem: "ext4", "xfs", "btrfs", or one
                 \* outside the README's requirements: "btrfs_nocow" (NOCOW
                 \* files), "ext4_writeback" (data=writeback), "ext4_nojournal"
    \* The mode of dcfs's own checkpoints, the start's (Migrate) and the
    \* shutdown's (Connection::Checkpoint): "TRUNCATE", what dcfs runs, or
    \* "RESTART", which resets the WAL without shrinking it. The
    \* autocheckpoint is PASSIVE either way.
    CheckpointMode,
    DbPages,     \* the database's pages (positive integers)
    Slots,       \* the WAL's frame slots
    MaxCommits,  \* commits in a behavior
    MaxCrashes,  \* power losses in a behavior
    \* A commit may write the very bytes a crash left behind past the
    \* recovered end, at the same slots: a transaction recomputed from the
    \* same recovered database (Migrate's, RecoverDirty's,
    \* ForgetUnnamedRows').
    Repeats,
    \* An fsync of the WAL or of the database file may fail (an I/O error of
    \* the cache disk; "A sync that fails", below).
    SyncFails,
    \* dcfs may end after a failed fsync with no record of it (Killed).
    Kills,
    \* The assumptions the property rests on, each put back by one constant
    \* (known_bugs/cachefs_wal_*.tla); every real configuration sets them
    \* FALSE.
    BugNoCkptAtOpen,     \* the start commits before its checkpoint ends
    BugNoWalSync,        \* a kSync commit returns without an fsync of the WAL
    BugNoChain,          \* recovery checks each frame alone, not the chain
    BugHeaderNotSynced,  \* a restart's header not fsynced before its frames
    BugCkptNoWalSync,    \* a checkpoint copies frames the WAL has not synced
    BugCkptNoDbSync,     \* a checkpoint completes with the database unsynced
    BugRestartKeepsSalt, \* a restart rewrites slot 1 on under the same header
    BugCkptAfterFailure, \* a checkpoint may run after an fsync has failed
    BugWalNotRewritten   \* a start trusts a WAL whose fsync may have failed

ASSUME /\ Regime \in {"ext4", "xfs", "btrfs", "btrfs_nocow",
                       "ext4_writeback", "ext4_nojournal"}
       /\ CheckpointMode \in {"TRUNCATE", "RESTART"}
       /\ DbPages \subseteq Nat \ {0} /\ DbPages # {}
       /\ Slots \in Nat \ {0}
       /\ MaxCommits \in Nat /\ MaxCrashes \in Nat
       /\ \A b \in {Repeats, SyncFails, Kills, BugCkptAfterFailure,
                    BugWalNotRewritten, BugNoCkptAtOpen, BugNoWalSync,
                    BugNoChain,
                    BugHeaderNotSynced, BugCkptNoWalSync, BugCkptNoDbSync,
                    BugRestartKeepsSalt} : b \in BOOLEAN
       \* SyFails says nothing of `unalloc` and `trunc`.
       /\ SyncFails => Regime \notin {"ext4_writeback", "ext4_nojournal"}

(***************************************************************************)
(* The WAL file. A frame is 24 bytes of header and a 4096-byte page        *)
(* (wal.c: WAL_FRAME_HDRSIZE; sqliteLimit.h: SQLITE_DEFAULT_PAGE_SIZE),    *)
(* after a 32-byte file header (WAL_HDRSIZE). Here frame k spans two of    *)
(* the file's pages, k - 1 and k, and page j holds the end of frame j (the *)
(* file header for j = 0) and the start of frame j + 1. In the real file a *)
(* frame spans two or three pages and its header may straddle two, but a   *)
(* page, smaller than a frame, still holds parts of at most two            *)
(* neighbouring frames; README.md ("The bound") says why two parts per     *)
(* frame cover that. A piece is one part, a page `<<end, start>>` the      *)
(* pair. A piece holds what was last written there: nothing (Zero), the    *)
(* file header of a salt generation g (Hdr(g)), or frame i of commit c     *)
(* (<<c, i>>); a value names its bytes (RepeatStep writes a lost commit's  *)
(* values again).                                                          *)
(***************************************************************************)
Zero == <<0, 0>>
Hdr(g) == <<0, g>>
IsFrame(x) == x[1] >= 1
Pages == 0..Slots
\* The database file's page versions: the commit that wrote it (0: the
\* first), or Torn, a page a crash cut in the middle of its write.
Torn == -1
Versions == {Torn} \cup 0..MaxCommits

VARIABLES
    wmem,      \* the WAL file as the kernel holds it: page j's pieces
    wopts,     \* per page, the contents a crash may leave of it: the last
               \* synced one and each written since
    dmem,      \* the database file as the kernel holds it, per page
    dopts,     \* per page, the versions a crash may leave
    info,      \* each frame written: its page, commit mark, salt
               \* generation and the frame its checksum chains from
    gen,       \* the writer's salt generation (0: no WAL header yet)
    nckpt,     \* the header's nCkpt is not 0 (the salts were restarted)
    rgens,     \* the generations a restart made (their nCkpt is not 0)
    mx,        \* the WAL's mxFrame: the last frame of the last commit
    ckptDone,  \* nBackfill = mxFrame > 0: the next commit restarts the WAL
    ckpt,      \* where a checkpoint is: "idle", "walsynced", "backfilled"
    next,      \* the next commit's number
    nextGen,   \* the next fresh salt generation
    cur,       \* the database as SQLite reads it now (dcfs's dbCur)
    opts,      \* the databases dcfs's axiom lets a crash leave (dbOpts)
    crashes,   \* power losses so far
    opening,   \* a power loss, and the next start's checkpoint not done
    failed,    \* an fsync has failed since the last power loss
    stuck,     \* the WAL pages that no fsync writes, as a failed one left
               \* them clean, though they may not be on the disk
    dstuck,    \* the same of the database file's pages
    \* StaleBlocks only (both {} in every other regime):
    unalloc,   \* the WAL pages with no durably allocated block
    pend,      \* the WAL pages written since the WAL's last fsync
    trunc      \* a truncation of the WAL not yet made durable

vars == <<wmem, wopts, dmem, dopts, info, gen, nckpt, rgens, mx, ckptDone,
          ckpt, next, nextGen, cur, opts, crashes, opening, failed, stuck,
          dstuck, unalloc, pend, trunc>>

Max(S) == CHOOSE x \in S : \A y \in S : y <= x

TypeOK ==
    /\ DOMAIN wmem = Pages /\ \A j \in Pages : wmem[j] \in wopts[j]
    /\ DOMAIN dmem = DbPages /\ \A p \in DbPages : dmem[p] \in dopts[p]
    /\ \A p \in DbPages : dopts[p] \subseteq Versions
    /\ cur \in [DbPages -> Versions] /\ cur \in opts
    /\ mx \in 0..Slots /\ ckpt \in {"idle", "walsynced", "backfilled"}
    /\ ckptDone \in BOOLEAN /\ nckpt \in BOOLEAN /\ opening \in BOOLEAN
    /\ next \in 1..MaxCommits + 1 /\ crashes \in 0..MaxCrashes
    /\ unalloc \subseteq Pages /\ pend \subseteq Pages /\ trunc \in BOOLEAN
    /\ failed \in BOOLEAN /\ stuck \subseteq Pages /\ dstuck \subseteq DbPages

(***************************************************************************)
(* Writes and syncs. A write of pieces goes through the page cache one     *)
(* piece at a time, in order, and each page's content after each write is  *)
(* one a crash may leave (writeback may persist any of them). An fsync of  *)
(* the file persists every page (ext4_sync_file, xfs_file_fsync,           *)
(* btrfs_sync_file; SQLite's unixSync calls fsync, os_unix.c full_fsync).  *)
(***************************************************************************)
RECURSIVE Write(_, _, _)
Write(m, o, ops) ==
    IF ops = <<>> THEN [m |-> m, o |-> o]
    ELSE LET i == Head(ops)[1]
             j == i \div 2
             m2 == [m EXCEPT ![j][(i % 2) + 1] = Head(ops)[2]]
         IN Write(m2, [o EXCEPT ![j] = @ \cup {m2[j]}], Tail(ops))

\* s: the pages that an fsync passes over (`stuck`).
Synced(m, o, s) == [j \in Pages |-> IF j \in s THEN o[j] ELSE {m[j]}]

\* ext4 data=writeback and ext4 with no journal: a crash may show stale
\* blocks (Piece, below).
StaleBlocks == Regime \in {"ext4_writeback", "ext4_nojournal"}

\* The state of the WAL file a write or an fsync changes: m and o are wmem
\* and wopts, p, u and t are pend, unalloc and trunc (StaleBlocks, below).
\* An fsync makes durable the block of every page written since the last
\* one, and a truncation since then.
Track(S) == IF StaleBlocks THEN S ELSE {}
WalState ==
    [m |-> wmem, o |-> wopts, p |-> pend, u |-> unalloc, t |-> trunc,
     s |-> stuck]
Wr(st, ops) ==
    LET r == Write(st.m, st.o, ops)
        written == {ops[x][1] \div 2 : x \in DOMAIN ops}
    IN [m |-> r.m, o |-> r.o, u |-> st.u, t |-> st.t,
        p |-> Track(st.p \cup written), s |-> st.s \ written]
Sy(st) == [m |-> st.m, o |-> Synced(st.m, st.o, st.s), p |-> {},
           u |-> st.u \ st.p, t |-> FALSE, s |-> st.s]

(***************************************************************************)
(* A sync that fails. The disk may have any of the pages, or none of them. *)
(* Linux tells one fsync of it, and leaves the pages clean                 *)
(* (ext4_finish_bio, fs/ext4/page-io.c), so a later fsync writes only      *)
(* those that were written again, and returns 0. dcfs knows of each such   *)
(* failure (durability.tla's FailureKnown): it makes no kSync commit after *)
(* it and no durable point, and no start takes the cache before a reboot.  *)
(* A NORMAL commit may still come: of the same request, or of the stop.    *)
(***************************************************************************)
SyFails(st) ==
    [st EXCEPT !.s = @ \cup {j \in Pages : st.o[j] # {st.m[j]}}]

\* Slot k's frame as the writer holds it (its start and end are equal).
SlotFrame(k) == wmem[k - 1][2]

RECURSIVE AsSeq(_)
AsSeq(S) == IF S = {} THEN <<>>
            ELSE LET x == CHOOSE x \in S : \A y \in S : x <= y
                 IN <<x>> \o AsSeq(S \ {x})

\* Whether a commit may run: no power loss since the start's checkpoint
\* (OpenRestart, below), or, in known_bugs/cachefs_wal_no_ckpt_at_open,
\* not waited for.
Started == ~opening \/ BugNoCkptAtOpen

(***************************************************************************)
(* A commit (sqlite3WalFrames -> walFrames, SQLite 3.53.4), writing the    *)
(* pages W in page order (one frame each, the last with the commit mark).  *)
(* If the last checkpoint copied the whole WAL (ckptDone) the WAL restarts *)
(* (walRestartLog, walRestartHdr: salt-1 + 1, a new generation, frames     *)
(* from slot 1 again). The first frame of a WAL writes the file header and *)
(* fsyncs it (syncHeader, at the checkpoint's sync flags, so also at       *)
(* synchronous=NORMAL: wal.h CKPT_SYNC_FLAGS, pager.c                      *)
(* sqlite3PagerSetFlags), with new random salts when nCkpt is 0 and the    *)
(* same ones otherwise. A kSync commit (synchronous=FULL,                  *)
(* Connection::Transaction) fsyncs the WAL after its frames               *)
(* (WAL_SYNC_FLAGS is 0 at NORMAL); with SQLITE_POWERSAFE_OVERWRITE        *)
(* (sqliteInt.h, 1) it pads nothing (sqlite3WalOpen: padToSectorBoundary). *)
(*                                                                         *)
(* `fails` is the fsync that fails: "none", that of the "header", after    *)
(* which walFrames writes no frame, or that of the "frames". SQLite then   *)
(* takes the transaction back (sqlite3WalUndo), but not the restart of the *)
(* WAL, nor what it wrote: a crash may leave this commit.                  *)
(***************************************************************************)
CommitStep(W, sync, fails) ==
    LET c == next
        restart == ckptDone
        mx1 == IF restart THEN 0 ELSE mx
        hdrW == mx1 = 0
        fresh == IF restart THEN ~BugRestartKeepsSalt
                 ELSE hdrW /\ ~(gen # 0 /\ nckpt)
        g == IF fresh THEN nextGen ELSE gen
        pgs == AsSeq(W)
        n == Len(pgs)
        h == IF hdrW THEN Wr(WalState, <<<<0, Hdr(g)>>>>) ELSE WalState
        h2 == IF fails = "header" THEN SyFails(h)
              ELSE IF hdrW /\ ~BugHeaderNotSynced THEN Sy(h) ELSE h
        \* The checksum chain starts at the header (walDecodeFrame).
        first == IF mx1 = 0 THEN Hdr(g) ELSE h2.m[mx1][1]
        id(i) == <<c, i>>
        \* Frame i's start (piece 2k - 1), then its end (piece 2k), k its
        \* slot (walWriteOneFrame: the frame header, then the page).
        ops == [x \in 1..2 * n |->
                  LET i == (x + 1) \div 2
                      k == mx1 + i
                  IN IF x % 2 = 1 THEN <<2 * k - 1, id(i)>>
                     ELSE <<2 * k, id(i)>>]
        f == IF fails = "header" THEN h2 ELSE Wr(h2, ops)
        f2 == IF fails = "frames" THEN SyFails(f)
              ELSE IF sync /\ ~BugNoWalSync THEN Sy(f) ELSE f
        new == [p \in DbPages |-> IF p \in W THEN c ELSE cur[p]]
        ids == IF fails = "header" THEN {} ELSE {id(i) : i \in 1..n}
    IN /\ ckpt = "idle" /\ Started /\ c <= MaxCommits /\ mx1 + n <= Slots
       /\ sync => ~failed
       /\ fails # "none" => SyncFails
       /\ fails = "header" => hdrW
       /\ fails = "frames" => sync
       /\ failed' = (failed \/ fails # "none") /\ stuck' = f2.s
       /\ UNCHANGED dstuck
       /\ wmem' = f2.m /\ wopts' = f2.o /\ pend' = f2.p /\ unalloc' = f2.u
       /\ trunc' = f2.t
       /\ info' = [x \in DOMAIN info \cup ids |->
                     IF x \in DOMAIN info THEN info[x]
                     ELSE [pg |-> pgs[x[2]], mark |-> x[2] = n, gen |-> g,
                           prev |-> IF x[2] = 1 THEN first
                                    ELSE id(x[2] - 1)]]
       /\ gen' = g
       /\ nextGen' = IF fresh THEN nextGen + 1 ELSE nextGen
       /\ nckpt' = IF restart THEN TRUE ELSE IF fresh THEN FALSE ELSE nckpt
       /\ rgens' = IF restart THEN rgens \cup {g} ELSE rgens
       /\ ckptDone' = FALSE
       \* Also for one that wrote no frame: MaxCommits bounds the salts.
       /\ next' = c + 1
       /\ IF fails = "none"
          \* dcfs_base.tla's Commit(new, sync).
          THEN /\ mx' = mx1 + n /\ cur' = new
               /\ opts' = IF sync THEN {new} ELSE opts \cup {new}
          ELSE /\ mx' = mx1 /\ cur' = cur
               /\ opts' = IF fails = "frames" THEN opts \cup {new} ELSE opts
       /\ UNCHANGED <<dmem, dopts, ckpt, crashes, opening>>

(***************************************************************************)
(* A commit that writes, at the same slots, the same bytes as commit c1, a *)
(* commit a crash lost: it chains from the frame c1 chained from, under    *)
(* the same salts (recovery keeps them, walIndexRecover; walFrames writes  *)
(* at mxFrame + 1). Its frames are c1's, so the frames c1 was followed by  *)
(* chain from it again. Each page image is the whole page, so its version  *)
(* is c1's. It takes no new commit number, so MaxCommits does not bound   *)
(* it; the slots and MaxCrashes do.                                       *)
(***************************************************************************)
RepeatStep(c1, sync) ==
    LET n == Cardinality({x \in DOMAIN info : x[1] = c1})
        id(i) == <<c1, i>>
        chainEnd == IF mx = 0 THEN Hdr(gen) ELSE wmem[mx][1]
        h2 == IF mx = 0 /\ ~BugHeaderNotSynced THEN Sy(WalState)
              ELSE WalState
        ops == [x \in 1..2 * n |->
                  LET i == (x + 1) \div 2
                      k == mx + i
                  IN IF x % 2 = 1 THEN <<2 * k - 1, id(i)>>
                     ELSE <<2 * k, id(i)>>]
        f == Wr(h2, ops)
        f2 == IF sync /\ ~BugNoWalSync THEN Sy(f) ELSE f
        pgs == {info[id(i)].pg : i \in 1..n}
        new == [p \in DbPages |-> IF p \in pgs THEN c1 ELSE cur[p]]
    IN /\ Repeats /\ Started /\ (sync => ~failed)
       /\ ckpt = "idle" /\ ~ckptDone
       /\ gen # 0 /\ (mx > 0 \/ nckpt)
       /\ <<c1, 1>> \in DOMAIN info
       /\ info[<<c1, 1>>].gen = gen /\ info[<<c1, 1>>].prev = chainEnd
       /\ mx + n <= Slots
       /\ wmem' = f2.m /\ wopts' = f2.o /\ pend' = f2.p /\ unalloc' = f2.u
       /\ trunc' = f2.t /\ stuck' = f2.s
       /\ mx' = mx + n
       /\ cur' = new /\ opts' = IF sync THEN {new} ELSE opts \cup {new}
       /\ UNCHANGED <<dmem, dopts, info, gen, nckpt, rgens, ckptDone, ckpt,
                      next, nextGen, crashes, opening, failed, dstuck>>

\* The cache's durable point (Connection::MakeDurable: an fsync of the WAL;
\* dcfs.tla's CacheDurable and FsyncDurable).
DurablePoint ==
    /\ ckpt = "idle" /\ ~failed
    /\ wopts' = Sy(WalState).o /\ opts' = {cur}
    /\ pend' = {} /\ unalloc' = unalloc \ pend /\ trunc' = FALSE
    /\ UNCHANGED <<wmem, dmem, dopts, info, gen, nckpt, rgens, mx, ckptDone,
                   ckpt, next, nextGen, cur, crashes, opening, failed, stuck,
                   dstuck>>

\* Whether a checkpoint may begin. One after a failed fsync would take the
\* WAL for durable, whose fsync then returns 0 whatever the disk has.
MayCheckpoint == ckpt = "idle" /\ (~failed \/ BugCkptAfterFailure)

\* The fsync of the WAL fails, a durable point's or a checkpoint's (which
\* then stops: walCheckpoint).
WalSyncFails ==
    /\ SyncFails /\ ckpt = "idle" /\ ~failed
    /\ failed' = TRUE /\ stuck' = SyFails(WalState).s /\ UNCHANGED dstuck
    /\ UNCHANGED <<wmem, wopts, dmem, dopts, info, gen, nckpt, rgens, mx,
                   ckptDone, ckpt, next, nextGen, cur, opts, crashes, opening,
                   unalloc, pend, trunc>>

(***************************************************************************)
(* A checkpoint (walCheckpoint): an fsync of the WAL, the copy of each     *)
(* page's last frame into the database file, and, the whole WAL copied,    *)
(* an fsync of the database file, after which the next commit restarts the *)
(* WAL. dcfs runs SQLite's autocheckpoint (every 1000 pages: sqliteLimit.h *)
(* SQLITE_DEFAULT_WAL_AUTOCHECKPOINT) and a TRUNCATE one at each start,    *)
(* before its first commit (Migrate); SQLite makes one when the last        *)
(* connection closes. Here one may start whenever the WAL has frames to    *)
(* copy: when it runs decides nothing a crash leaves. Its end is           *)
(* a durable point, as dcfs.tla's are at each of those checkpoints: the    *)
(* autocheckpoint's at any commit (dcfs_base.tla's CommitAfter), the       *)
(* start's at Recover; the close's comes after StopFlag's synced commit.   *)
(***************************************************************************)
CkptSyncWal ==
    /\ MayCheckpoint /\ mx > 0 /\ ~ckptDone /\ ckpt' = "walsynced"
    /\ IF BugCkptNoWalSync THEN UNCHANGED <<wopts, pend, unalloc, trunc>>
       ELSE /\ wopts' = Sy(WalState).o /\ trunc' = FALSE
            /\ pend' = {} /\ unalloc' = unalloc \ pend
    /\ UNCHANGED <<wmem, dmem, dopts, info, gen, nckpt, rgens, mx, ckptDone,
                   next, nextGen, cur, opts, crashes, opening, failed, stuck,
                   dstuck>>

\* A page written over in place may be cut by a crash: on ext4 and xfs, and
\* on btrfs for a NOCOW file (written in place, with no data checksum);
\* btrfs writes a copy-on-write page elsewhere and switches to it whole.
Tears == Regime # "btrfs"
TearsDb == IF Tears THEN {Torn} ELSE {}

(***************************************************************************)
(* Stale blocks. On ext4 data=writeback and with no journal a              *)
(* block's allocation and the file's size can be durable before its        *)
(* data. A page in `unalloc` has no durable block; if it was written       *)
(* since the WAL's last fsync (`pend`), a crash may leave each of its      *)
(* pieces as zeros or as any frame or header ever written, of any          *)
(* generation, at any slot (Zero stands for every other byte pattern).     *)
(* A truncation not yet durable (`trunc`) is WalImages's, below.           *)
(* README.md, "Stale blocks", cites ext4 and argues that this is a         *)
(* superset across any number of crashes.                                  *)
(***************************************************************************)
StaleValues == DOMAIN info \cup {Hdr(g) : g \in 1..nextGen - 1}
Piece(j, h) ==
    {x[h] : x \in wopts[j]}
    \cup (IF j \in unalloc \cap pend THEN StaleValues \cup {Zero} ELSE {})

CkptBackfill ==
    /\ ckpt = "walsynced" /\ ckpt' = "backfilled"
    /\ LET ks(p) == {k \in 1..mx : info[SlotFrame(k)].pg = p}
           v(p) == IF ks(p) = {} THEN dmem[p] ELSE SlotFrame(Max(ks(p)))[1]
       IN /\ dmem' = [p \in DbPages |-> v(p)]
          /\ dopts' = [p \in DbPages |->
                         IF v(p) = dmem[p] THEN dopts[p]
                         ELSE dopts[p] \cup {v(p)} \cup TearsDb]
          /\ dstuck' = {p \in dstuck : ks(p) = {}}
    /\ UNCHANGED <<wmem, wopts, info, gen, nckpt, rgens, mx, ckptDone, next,
                   nextGen, cur, opts, crashes, opening, failed, stuck,
                   unalloc, pend, trunc>>

\* The fsync of the database file fails: nBackfill stays (walCheckpoint), so
\* recovery still reads the whole WAL, which is durable, and a checkpoint of a
\* later start writes each of these pages again.
DbSyncFails ==
    /\ SyncFails /\ ckpt = "backfilled" /\ ckpt' = "idle" /\ failed' = TRUE
    /\ dstuck' = dstuck \cup {p \in DbPages : dopts[p] # {dmem[p]}}
    /\ UNCHANGED <<wmem, wopts, dmem, dopts, info, gen, nckpt, rgens, mx,
                   ckptDone, next, nextGen, cur, opts, crashes, opening,
                   stuck, unalloc, pend, trunc>>

Truncates == CheckpointMode = "TRUNCATE"

CkptSyncDb ==
    /\ ckpt = "backfilled" /\ ckpt' = "idle" /\ ckptDone' = TRUE
    /\ dopts' = IF BugCkptNoDbSync THEN dopts
                ELSE [p \in DbPages |->
                         IF p \in dstuck THEN dopts[p] ELSE {dmem[p]}]
    /\ opts' = {cur} /\ opening' = FALSE
    \* The TRUNCATE checkpoint (the start's and the shutdown's) frees every
    \* block of the WAL (walCheckpoint: sqlite3OsTruncate to 0 bytes); the
    \* autocheckpoint (PASSIVE) frees none. Under TRUNCATE every one is
    \* taken to, which only adds outcomes (StaleBlocks). RESTART frees
    \* none: walCheckpoint only waits for the readers, and the next commit
    \* restarts the WAL over its old blocks, in place (walRestartLog).
    /\ IF Truncates THEN unalloc' = Track(Pages) /\ trunc' = StaleBlocks
       ELSE UNCHANGED <<unalloc, trunc>>
    /\ UNCHANGED <<wmem, wopts, dmem, info, gen, nckpt, rgens, mx, next,
                   nextGen, cur, crashes, pend, failed, stuck, dstuck>>

(***************************************************************************)
(* The start's checkpoint (Migrate), before the first commit after a power *)
(* loss, with no frame to copy. A RESTART one does nothing then:           *)
(* walCheckpoint calls walRestartHdr only for TRUNCATE, and the next       *)
(* commit's walRestartLog restarts only when nBackfill > 0. So that commit *)
(* writes the header recovery read, with its salts again if its nCkpt is   *)
(* not 0 (walFrames), as CommitStep does with ckptDone FALSE.              *)
(***************************************************************************)
OpenNoop ==
    /\ ~Truncates /\ opening /\ MayCheckpoint /\ mx = 0
    /\ opening' = FALSE
    /\ UNCHANGED <<wmem, wopts, dmem, dopts, info, gen, nckpt, rgens, mx,
                   ckptDone, ckpt, next, nextGen, cur, opts, crashes, failed,
                   stuck, dstuck, unalloc, pend, trunc>>

(***************************************************************************)
(* The start's checkpoint (Migrate): a TRUNCATE one, before the first      *)
(* commit after a power loss. With frames to copy it is the steps          *)
(* above. With none (recovery kept no frame) walCheckpoint still restarts  *)
(* the header in memory (walRestartHdr: salt-1 plus one, a random salt-2)  *)
(* and truncates the file, and the next commit writes that header: this    *)
(* step, after which CommitStep restarts. Either way every frame the first *)
(* commit writes is of a new generation, so no frame a crash lost chains   *)
(* from it, and no commit can repeat a lost one's bytes: RepeatStep needs  *)
(* the lost commit's generation. The truncation is not synced; it frees    *)
(* the WAL's blocks (StaleBlocks: `unalloc`, `trunc`), and is otherwise    *)
(* not modelled: a WAL that keeps its old frames holds only frames of an   *)
(* older generation, which recovery rejects past the new header, and       *)
(* before that header is written the old frames hold what the database     *)
(* file already does.                                                      *)
(***************************************************************************)
OpenRestart ==
    /\ Truncates /\ opening /\ MayCheckpoint /\ mx = 0
    /\ ckptDone' = TRUE /\ opening' = FALSE
    /\ unalloc' = Track(Pages) /\ trunc' = StaleBlocks
    /\ UNCHANGED <<wmem, wopts, dmem, dopts, info, gen, nckpt, rgens, mx,
                   ckpt, next, nextGen, cur, opts, crashes, pend, failed,
                   stuck, dstuck>>

(***************************************************************************)
(* A crash, and SQLite's recovery (walIndexRecover). A crash leaves each   *)
(* page one of its `wopts`: on ext4 and xfs, which write a page over in    *)
(* place, each of its two pieces independently (the disk keeps no write    *)
(* whole beyond a sector); on btrfs one of the page's contents whole.      *)
(* Recovery reads the header, then frames from slot 1 while each is valid  *)
(* (walDecodeFrame: its salt is the header's, and its checksum, a chain    *)
(* over the header and every frame before it, matches), and keeps the     *)
(* frames up to the last valid commit frame. A frame whose two pieces      *)
(* differ is cut, so its checksum fails.                                   *)
(***************************************************************************)
PageChoices(j) ==
    IF ~Tears THEN wopts[j]
    ELSE {<<a, b>> : a \in Piece(j, 1), b \in Piece(j, 2)}

\* w[j + 1] is page j.
RECURSIVE WalImagesFrom(_)
WalImagesFrom(j) ==
    IF j > Slots THEN {<<>>}
    ELSE {<<x>> \o r : x \in PageChoices(j), r \in WalImagesFrom(j + 1)}

\* A truncation not yet durable: the old inode may still point at a block
\* the truncation freed and another file has since written (ext4 reuses a
\* freed data block before the truncation commits in data=writeback, and
\* with no journal writes the inode and the bitmap apart), so any page of
\* the old WAL may read as other bytes (README.md, "Stale blocks").
RECURSIVE FreedFrom(_)
FreedFrom(j) ==
    IF j > Slots THEN {<<>>}
    ELSE {<<x>> \o r : x \in PageChoices(j) \cup {<<Zero, Zero>>},
                        r \in FreedFrom(j + 1)}
WalImages == IF trunc THEN FreedFrom(0) ELSE WalImagesFrom(0)
DbImages ==
    {d \in [DbPages -> Versions] : \A p \in DbPages : d[p] \in dopts[p]}

FrameAt(w, k) == IF w[k][2] = w[k + 1][1] THEN w[k][2] ELSE Zero

Valid(w, k, g, prev) ==
    LET x == FrameAt(w, k)
    IN /\ IsFrame(x) /\ info[x].gen = g
       /\ (BugNoChain \/ info[x].prev = prev)

\* The last commit frame of the valid frames from slot k on.
RECURSIVE ScanFrom(_, _, _, _, _)
ScanFrom(w, g, k, prev, last) ==
    IF k > Slots THEN last
    ELSE IF ~Valid(w, k, g, prev) THEN last
    ELSE ScanFrom(w, g, k + 1, FrameAt(w, k),
                  IF info[FrameAt(w, k)].mark THEN k ELSE last)

\* What SQLite opens: the database file, each page with a frame among the
\* kept ones read from its last such frame.
Recover(w, d) ==
    LET h == w[1][1]
        hv == h # Zero
        m == IF hv THEN ScanFrom(w, h[2], 1, h, 0) ELSE 0
        ks(p) == {k \in 1..m : info[FrameAt(w, k)].pg = p}
        ver(p) == IF ks(p) = {} THEN d[p] ELSE FrameAt(w, Max(ks(p)))[1]
    IN [gen |-> IF hv THEN h[2] ELSE 0, mx |-> m,
        img |-> [p \in DbPages |-> ver(p)]]

CrashOutcomes == {Recover(w, d).img : w \in WalImages, d \in DbImages}

\* The next process opens what recovery found; the image it opened is now
\* what both files hold (nBackfill is 0 after recovery, walIndexRecover).
Crash ==
    /\ crashes < MaxCrashes
    /\ \E w \in WalImages, d \in DbImages :
         LET r == Recover(w, d)
         IN /\ wmem' = [j \in Pages |-> w[j + 1]]
            /\ wopts' = [j \in Pages |-> {w[j + 1]}]
            /\ dmem' = d /\ dopts' = [p \in DbPages |-> {d[p]}]
            /\ gen' = r.gen /\ mx' = r.mx /\ nckpt' = (r.gen \in rgens)
            /\ ckptDone' = FALSE /\ ckpt' = "idle"
            \* dcfs_steps.tla's PowerLoss.
            /\ cur' = r.img /\ opts' = {r.img}
            /\ crashes' = crashes + 1 /\ opening' = TRUE
            /\ failed' = FALSE /\ stuck' = {} /\ dstuck' = {}
            \* What the next start reads is on disk; a page read as zeros
            \* may have no block.
            /\ pend' = {} /\ trunc' = FALSE
            /\ unalloc' = Track({j \in Pages : w[j + 1] = <<Zero, Zero>>})
    /\ UNCHANGED <<info, rgens, next, nextGen>>

\* The run ends after the failure, and no start takes its cache.
Stopped == failed /\ UNCHANGED vars

(***************************************************************************)
(* dcfs ends after a failed fsync with no record of it: it is killed at    *)
(* once, or the fsync was that of SQLite's own checkpoint at the close,    *)
(* which drops the error (sqlite3WalClose). The next start, on the same    *)
(* boot, reads of each page that no fsync wrote what the kernel still has, *)
(* or, if the kernel dropped the page, what the disk has. No fsync tells   *)
(* it of the failure, as one was told already (errseq_sample,              *)
(* lib/errseq.c). So before SQLite it writes the WAL's own bytes over the  *)
(* WAL: then the next fsync writes each page. A crash halfway leaves what  *)
(* one before it may.                                                      *)
(***************************************************************************)
RECURSIVE ReadBackFrom(_)
ReadBackFrom(j) ==
    IF j > Slots THEN {<<>>}
    ELSE {<<x>> \o r : x \in IF j \in stuck THEN PageChoices(j) \cup {wmem[j]}
                             ELSE {wmem[j]},
                       r \in ReadBackFrom(j + 1)}

\* The database file needs no such write: recovery sets nBackfill to 0, so the
\* checkpoint writes every page whose fsync failed.
Killed ==
    /\ Kills /\ failed
    /\ \E w \in ReadBackFrom(0), d \in DbImages :
         LET r == Recover(w, d)
         IN /\ \A p \in DbPages \ dstuck : d[p] = dmem[p]
            /\ wmem' = [j \in Pages |-> w[j + 1]]
            /\ wopts' = [j \in Pages |->
                           IF w[j + 1] = wmem[j] THEN wopts[j] ELSE {w[j + 1]}]
            /\ dmem' = d
            /\ dopts' = [p \in DbPages |->
                           IF d[p] = dmem[p] THEN dopts[p] ELSE {d[p]}]
            /\ gen' = r.gen /\ mx' = r.mx /\ nckpt' = (r.gen \in rgens)
            /\ cur' = r.img
    /\ ckptDone' = FALSE /\ ckpt' = "idle" /\ opening' = TRUE
    /\ failed' = FALSE
    /\ stuck' = IF BugWalNotRewritten THEN stuck ELSE {}
    /\ UNCHANGED <<info, rgens, next, nextGen, opts, crashes, dstuck, unalloc,
                   pend, trunc>>

-----------------------------------------------------------------------------

Init ==
    /\ wmem = [j \in Pages |-> <<Zero, Zero>>]
    /\ wopts = [j \in Pages |-> {<<Zero, Zero>>}]
    /\ dmem = [p \in DbPages |-> 0] /\ dopts = [p \in DbPages |-> {0}]
    /\ info = [x \in {} |-> 0]
    /\ gen = 0 /\ nckpt = FALSE /\ rgens = {} /\ mx = 0
    /\ ckptDone = FALSE /\ ckpt = "idle"
    /\ next = 1 /\ nextGen = 1
    /\ cur = [p \in DbPages |-> 0] /\ opts = {[p \in DbPages |-> 0]}
    /\ crashes = 0 /\ opening = FALSE /\ failed = FALSE /\ stuck = {}
    /\ dstuck = {}
    /\ unalloc = Track(Pages) /\ pend = {} /\ trunc = FALSE

Next ==
    \/ \E W \in SUBSET DbPages \ {{}}, sync \in BOOLEAN,
          fails \in {"none", "header", "frames"} : CommitStep(W, sync, fails)
    \/ \E c1 \in 1..MaxCommits, sync \in BOOLEAN : RepeatStep(c1, sync)
    \/ DurablePoint \/ WalSyncFails \/ DbSyncFails
    \/ CkptSyncWal \/ CkptBackfill \/ CkptSyncDb \/ OpenRestart \/ OpenNoop
    \/ Crash \/ Stopped \/ Killed

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties. *)

\* Every database a crash may leave is one dcfs's axiom allows: the last
\* synced commit or a later one, never a torn or partial commit.
CrashSound == CrashOutcomes \subseteq opts

\* And the axiom is no looser than that: outside a checkpoint (whose WAL
\* fsync makes every commit durable before its end says so), every
\* database it allows is one a crash may leave. After a failed fsync `opts`
\* may keep more: no durable point empties it, and a header of new salts ends
\* the commit that failed.
CrashExact == ckpt = "idle" /\ ~failed => opts \subseteq CrashOutcomes

\* The simulation: each step changes (cur, opts, crashes) as one of
\* dcfs.tla's steps changes (dbCur, dbOpts, crashes): a commit
\* (dcfs_base.tla's Commit), a durable point (CacheDurable, FsyncDurable)
\* or a power loss (dcfs_steps.tla's PowerLoss, whose database
\* is one of dbOpts). Or it is a commit that fails, which the process does not
\* read but a power loss may leave: for dcfs.tla the power loss comes to a
\* state of the commit that succeeded (CommitChangesNoBacking; README.md). So
\* is the last: a start on the same boot that reads it (Killed).
AxiomNext ==
    \/ /\ crashes' = crashes
       /\ \E sync \in BOOLEAN :
            opts' = IF sync THEN {cur'} ELSE opts \cup {cur'}
    \/ crashes' = crashes /\ cur' = cur /\ opts' = {cur}
    \/ /\ crashes' = crashes /\ cur' = cur /\ failed'
       /\ \E new \in opts' : opts' = opts \cup {new}
    \/ crashes' = crashes + 1 /\ cur' \in opts /\ opts' = {cur'}
    \/ crashes' = crashes /\ cur' \in opts /\ opts' = opts /\ failed

SimulatesAxiom == [][AxiomNext]_<<cur, opts, crashes>>

\* Reach witness (MC_cachefs_wal_stale_regrown.cfg, expected violated): a
\* piece may read stale content, neither zeros nor any content written there
\* since the last sync, although its page held no zeros: a WAL page grown
\* over again after a truncation freed its block.
StaleOverOldContentUnreached ==
    \A j \in Pages, h \in 1..2 :
        LET base == {x[h] : x \in wopts[j]}
        IN Zero \notin base => Piece(j, h) \subseteq base \cup {Zero}

\* Reach witness (MC_cachefs_wal_freed.cfg, expected violated): a crash
\* before a truncation is durable may leave the old WAL with freed blocks.
FreedUnreached == ~(trunc /\ WalImages # WalImagesFrom(0))
=============================================================================
