\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE durability -----------------------------
(***************************************************************************)
(* The cache's durability lag (step 25.28b): how old a cache commit a      *)
(* power loss can take away. README.md ("The durability model") explains   *)
(* it; this comment says what is in it.                                    *)
(*                                                                         *)
(* dcfs.tla abstracts the cache database's durability as two kinds of      *)
(* commit (step 12.14, checked against SQLite by sqlite_durability_test):  *)
(* a normal one (synchronous=NORMAL: in the WAL, not fsynced) may be lost  *)
(* to a power loss, a kSync one may not, and neither may any commit before *)
(* a kSync one; a crash leaves the last synced commit or a later one       *)
(* (dcfs.tla's dbOpts). It has no clock, so it cannot say how long a       *)
(* normal commit stays losable. Here the same abstraction gets one: the    *)
(* commits a power loss may lose are those since the last durable point    *)
(* (a kSync commit, an fsync of the WAL), and `oldest` is the age of the   *)
(* first of them, in ticks of a discrete clock.                            *)
(*                                                                         *)
(* What makes them durable besides a kSync commit (a mutation's phase 1)   *)
(* is the cache's durable point (DirCacheFS::MakeCacheDurable). The        *)
(* periodic sync point starts at the first request once Interval ticks     *)
(* have passed since the last one (DirCacheFS::MaybeSyncNow: the backing   *)
(* half), and the request ends with the durable point, after its reply and *)
(* before the next request is served (DirCacheFS::FinishSyncPoint). An     *)
(* FSYNC or FSYNCDIR is a sync point that runs no syncfs: it makes the     *)
(* durable point before its reply (Fsync). There is no timer               *)
(* (docs/style.md, "No timers"): an                                        *)
(* idle daemon runs nothing, so the bound is at requests                   *)
(* (LostWithinInterval, the same bound at every moment, does not hold:     *)
(* limitations/durability_idle.cfg).                                       *)
(* BoundAtRequestEnd: a request that starts while a commit a power loss    *)
(* may lose is an interval old ends with every commit durable.             *)
(* LostOnlySinceSync, the reason: between requests, every commit a power   *)
(* loss may lose came after the last sync point. FsyncedDurable: once an   *)
(* FSYNC has replied, a power loss loses nothing committed before it.      *)
(*                                                                         *)
(* A durable point that fails (an I/O error of the cache disk): Linux      *)
(* reports a writeback error to one fsync and returns 0 to later ones,     *)
(* while the pages may never reach the disk, and SQLite's recovery stops   *)
(* at the first missing WAL frame (README.md, "The durability model"). So  *)
(* no later durable point repairs it: `failed` stays set until the restart *)
(* and every durable point after it leaves `oldest` as it is (Durable).    *)
(* So the connection remembers the failure (`stuck`, sqlite3::Connection's *)
(* wal_->failure, row F1581) and every later durable point fails with it:  *)
(* an FSYNC after it replies EIO, never a durability it cannot give. The   *)
(* failure may also be a kSync commit's (Phase1Fails) or SQLite's own      *)
(* checkpoint after a commit (AutoCheckpointFails), which fsyncs the WAL   *)
(* first: SQLite's hook for it ignores the result (sqlite3WalDefaultHook   *)
(* in main.c, SQLite 3.53.4), so dcfs installs its own, which records      *)
(* it. FsyncedDurable holds whatever failed; the other two hold while no   *)
(* fsync of the WAL has failed in the run. Step 25.28d replaces this with  *)
(* a poison: a failed durable point ends the run with the cache discarded. *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - Commits may happen at any moment, not only inside requests, and in   *)
(*    any number (a request may run for many intervals on a slow backing). *)
(*    That only adds behaviors. Requests do not overlap: dcfs serves one   *)
(*    at a time, and the durable point comes before it serves the next.    *)
(*  - The clock saturates: `since` and `oldest` at Interval stand for      *)
(*    "Interval ticks or more".                                            *)
(*  - SQLite's autocheckpoint (every 1000 pages) may make everything       *)
(*    durable, or fail, at any moment: it only shortens the lag, and its   *)
(*    failure is one more way to fail.                                     *)
(*                                                                         *)
(* The Bug* constants re-introduce the code before this step, or a code    *)
(* change the properties must catch; every real configuration sets them    *)
(* FALSE.                                                                  *)
(***************************************************************************)
EXTENDS Integers

CONSTANTS
    Interval,                     \* opts_.sync_interval, in ticks (>= 1)
    \* Before step 25.28: no sync point makes the cache durable (then: no
    \* sync point checkpoints its WAL); only kSync commits and the
    \* autocheckpoint make a normal commit durable.
    BugNeverCheckpoint,
    \* Step 25.28's: a sync point that clears a dirty set resets the clock
    \* without a durable point (its MaybeCheckpointWal ran only when no sync
    \* point was due, on a clock each sync point reset).
    BugSyncPointSkipsCheckpoint,
    \* Not the code: an FSYNC that replies without the cache's durable point.
    BugFsyncSkipsDurablePoint,
    \* Before row F1581: SQLite's autocheckpoint ran its own hook, which
    \* ignores a failed checkpoint, so its failed fsync of the WAL left the
    \* connection with nothing to report (AutoCheckpointFails).
    BugCheckpointErrorIgnored,
    \* Before row F1581: a durable point's own failed fsync was reported
    \* once, and the next durable point fsynced again and replied OK.
    BugDurablePointErrorForgotten,
    \* Before row F1581: a kSync commit whose fsync of the WAL failed was
    \* rolled back and reported to its mutation, and the next durable point
    \* fsynced again and replied OK (Phase1Fails).
    BugCommitErrorForgotten

ASSUME /\ Interval \in Nat \ {0}
       /\ BugNeverCheckpoint \in BOOLEAN
       /\ BugSyncPointSkipsCheckpoint \in BOOLEAN
       /\ BugFsyncSkipsDurablePoint \in BOOLEAN
       /\ BugCheckpointErrorIgnored \in BOOLEAN
       /\ BugDurablePointErrorForgotten \in BOOLEAN
       /\ BugCommitErrorForgotten \in BOOLEAN

None == -1  \* `oldest` when a power loss can lose nothing

VARIABLES
    since,    \* ticks since the last sync point (DirCacheFS::last_sync_)
    oldest,   \* ticks since the first commit a power loss may lose, or None
    dirty,    \* the dirty set may be non-empty (DirCacheFS::SyncDue)
    busy,     \* a request is being served
    due,      \* its sync point's durable point is due (durable_point_due_)
    failed,   \* an fsync of the WAL failed since the start
    stuck,    \* the connection holds that failure (Connection's wal_)
    owed,     \* the request started with a losable commit an interval old
    ended,    \* the last step ended a request (for BoundAtRequestEnd)
    fsynced   \* an FSYNC replied OK and nothing committed since (history)

vars == <<since, oldest, dirty, busy, due, failed, stuck, owed, ended,
          fsynced>>

Min(a, b) == IF a < b THEN a ELSE b

TypeOK ==
    /\ since \in 0..Interval
    /\ oldest \in {None} \cup 0..Interval
    /\ \A b \in {dirty, busy, due, failed, stuck, owed, ended, fsynced} :
         b \in BOOLEAN

-----------------------------------------------------------------------------
(* Commits. *)

\* A normal commit (a fill, a phase 3, a sync point's ClearDirty): losable
\* until the next durable point, from now if nothing before it is.
NormalCommit(o) == IF o = None THEN 0 ELSE o

\* What a durable point leaves losable: nothing, unless one failed before
\* it in the run.
Durable(o) == IF failed THEN o ELSE None

\* A fill or a mutation's phase 3.
Commit ==
    /\ oldest' = NormalCommit(oldest) /\ fsynced' = FALSE
    /\ UNCHANGED <<since, dirty, busy, due, failed, stuck, owed>>
    /\ ended' = FALSE

\* A mutation's phase 1: a kSync commit, which makes it and every commit
\* before it durable, of a row it marks dirty.
Phase1 ==
    /\ oldest' = Durable(NormalCommit(oldest)) /\ dirty' = TRUE
    /\ fsynced' = FALSE
    /\ UNCHANGED <<since, busy, due, failed, stuck, owed>> /\ ended' = FALSE

\* The same, failing: its COMMIT's fsync of the WAL (walFrames in wal.c,
\* SQLite 3.53.4) gets an I/O error of the cache disk. SQLite rolls it
\* back and the mutation replies EIO; the connection holds the failure
\* (Connection::RunTransaction), unless BugCommitErrorForgotten.
Phase1Fails ==
    /\ failed' = TRUE /\ stuck' = (stuck \/ ~BugCommitErrorForgotten)
    /\ UNCHANGED <<since, oldest, dirty, busy, due, owed, fsynced>>
    /\ ended' = FALSE

\* SQLite's autocheckpoint.
AutoCheckpoint ==
    /\ oldest' = Durable(oldest)
    /\ UNCHANGED <<since, dirty, busy, due, failed, stuck, owed, fsynced>>
    /\ ended' = FALSE

\* The same, failing (its fsync of the WAL, walCheckpoint in wal.c, or of
\* the database file, an I/O error of the cache disk): dcfs's wal hook
\* records it (sqlite3::Connection's CheckpointAfterCommit), unless the
\* hook is SQLite's own, which drops it.
AutoCheckpointFails ==
    /\ failed' = TRUE /\ stuck' = (stuck \/ ~BugCheckpointErrorIgnored)
    /\ UNCHANGED <<since, oldest, dirty, busy, due, owed, fsynced>>
    /\ ended' = FALSE

\* What a durable point that fails leaves the connection holding: the
\* failure (Connection::MakeDurable), which every later one returns.
StuckAfterFailure == stuck \/ ~BugDurablePointErrorForgotten

-----------------------------------------------------------------------------
(* The sync point. SyncNow, inside the request (MaybeSyncNow): the         *)
(* backing half, if the dirty set may be non-empty (syncfs, then           *)
(* ClearDirty, a normal commit), and the durable point left due.           *)
(* FinishSyncPoint, after the reply: the durable point, if anything        *)
(* committed since the last one, makes every commit so far durable, or     *)
(* fails.                                                                  *)

DurablePointDue(wasDirty) ==
    /\ ~BugNeverCheckpoint
    /\ ~(BugSyncPointSkipsCheckpoint /\ wasDirty)

SyncNow ==
    /\ since' = 0 /\ dirty' = FALSE
    /\ oldest' = IF dirty THEN NormalCommit(oldest) ELSE oldest
    /\ fsynced' = (fsynced /\ ~dirty)
    \* (The bugs' sync point, whose request ends with no durable point.)
    /\ due' = DurablePointDue(dirty)

\* A request starts: the periodic sync point first, once Interval ticks
\* have passed since the last (DirCacheFS::MaybeSyncNow).
Start ==
    /\ ~busy /\ busy' = TRUE
    /\ owed' = (oldest >= Interval)
    /\ IF since >= Interval THEN SyncNow
       ELSE UNCHANGED <<since, oldest, dirty, due, fsynced>>
    /\ UNCHANGED <<failed, stuck>> /\ ended' = FALSE

\* An FSYNC or FSYNCDIR (step 25.28b): a sync point that runs no syncfs (the
\* clock and the dirty set stay), with the cache's durable point before its
\* reply.
Fsync ==
    /\ busy /\ ~stuck
    /\ oldest' = IF BugFsyncSkipsDurablePoint THEN oldest ELSE Durable(oldest)
    /\ fsynced' = TRUE
    /\ UNCHANGED <<since, dirty, busy, due, failed, stuck, owed>>
    /\ ended' = FALSE

\* The same, with a durable point that fails (its fsync, or the failure the
\* connection holds): the request replies EIO.
FsyncFails ==
    /\ busy /\ failed' = TRUE /\ stuck' = StuckAfterFailure
    /\ fsynced' = FALSE
    /\ UNCHANGED <<since, oldest, dirty, busy, due, owed>> /\ ended' = FALSE

\* The request ends: its reply, then the durable point if one is due.
Finish ==
    /\ busy /\ busy' = FALSE /\ ~(due /\ stuck)
    /\ oldest' = IF due THEN Durable(oldest) ELSE oldest
    /\ due' = FALSE /\ ended' = TRUE
    /\ UNCHANGED <<since, dirty, failed, stuck, owed, fsynced>>

\* The same, with a durable point that fails.
DurablePointFails ==
    /\ busy /\ due /\ busy' = FALSE
    /\ failed' = TRUE /\ stuck' = StuckAfterFailure
    /\ due' = FALSE /\ ended' = TRUE
    /\ UNCHANGED <<since, oldest, dirty, owed, fsynced>>

-----------------------------------------------------------------------------
(* Time, and a power loss. *)

Tick ==
    /\ since' = Min(since + 1, Interval)
    /\ oldest' = IF oldest = None THEN None ELSE Min(oldest + 1, Interval)
    /\ UNCHANGED <<dirty, busy, due, failed, stuck, owed, fsynced>>
    /\ ended' = FALSE

\* The commits since the last durable point are lost; the next process
\* starts (StartRun's kSync commit; DirCacheFS's clock starts at its
\* construction) with whatever dirty rows recovery kept, and a connection
\* of its own, which holds no failure.
PowerLossAndRestart ==
    /\ since' = 0 /\ oldest' = None /\ dirty' \in BOOLEAN
    /\ busy' = FALSE /\ due' = FALSE /\ failed' = FALSE /\ stuck' = FALSE
    /\ owed' = FALSE /\ ended' = FALSE /\ fsynced' = FALSE

-----------------------------------------------------------------------------

Init ==
    /\ since = 0 /\ oldest = None /\ dirty = FALSE
    /\ busy = FALSE /\ due = FALSE /\ failed = FALSE /\ stuck = FALSE
    /\ owed = FALSE /\ ended = FALSE /\ fsynced = FALSE

Next ==
    \/ Commit \/ Phase1 \/ Phase1Fails \/ AutoCheckpoint
    \/ AutoCheckpointFails
    \/ Start \/ Fsync \/ FsyncFails \/ Finish \/ DurablePointFails
    \/ Tick \/ PowerLossAndRestart

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties. BoundAtRequestEnd and LostOnlySinceSync hold while no WAL   *)
(* fsync has failed in the run (`failed`; see the module comment);         *)
(* FsyncedDurable holds always; the last two are limitations.              *)

\* The bound: a request that starts while a commit a power loss may lose is
\* an interval old ends with every commit durable.
BoundAtRequestEnd == ended /\ owed /\ ~failed => oldest = None

\* Why: between requests, every commit a power loss may lose came after the
\* last sync point.
LostOnlySinceSync == ~busy /\ oldest # None /\ ~failed => oldest <= since

\* An FSYNC's durable point: once it has replied OK, and until the next
\* commit, a power loss loses nothing (the inode rows an NFS client's
\* handles name included). Even after a failed fsync of the WAL, its own
\* or SQLite's checkpoint's (row F1581): the connection holds the failure,
\* so no FSYNC after it replies OK
\* (known_bugs/durability_checkpoint_error_ignored.cfg and
\* durability_durable_point_error_forgotten.cfg expect it violated without).
FsyncedDurable == fsynced => oldest = None

\* The bound without its exception: what a failed durable point costs
\* (limitations/durability_durable_point_fails.cfg expects it violated).
BoundIgnoringFailures == ended /\ owed => oldest = None

\* The bound at every moment, not only at requests: what an idle daemon
\* costs (limitations/durability_idle.cfg expects it violated: a commit,
\* then time passing with no request).
LostWithinInterval == oldest = None \/ oldest < Interval
=============================================================================
