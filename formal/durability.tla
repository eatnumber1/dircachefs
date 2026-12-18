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
(* no later durable point repairs it (`failed`: every durable point after  *)
(* it leaves `oldest` as it is, Durable). The failure may also be a kSync  *)
(* commit's (Phase1Fails) or SQLite's own checkpoint after a commit        *)
(* (AutoCheckpointFails), which fsyncs the WAL first: SQLite's hook for it *)
(* ignores the result (sqlite3WalDefaultHook in main.c, SQLite 3.53.4), so *)
(* dcfs installs its own, which records it (row F1581). Step 25.28d: the   *)
(* first failure poisons the run (`poisoned`, sqlite3::Connection's        *)
(* wal_->failure). A poisoned run serves no other request, makes no kSync  *)
(* commit and replies OK to no FSYNC: the request it failed in replies EIO *)
(* and ends the run, whose cache is renamed aside (DiscardAndRestart), and *)
(* the next start makes a fresh one. A durable point may fail only that    *)
(* way, so every property holds with no exception for failures.            *)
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
    BugCommitErrorForgotten,
    \* Before step 25.28d (row F1581's code): the connection holds the
    \* failure, but the run goes on serving requests, whose kSync commits
    \* fsync again and succeed.
    BugPoisonedRunGoesOn,
    \* Not the code: the start after a poisoned run makes a fresh cache but
    \* does not sync the backing before it caches (the code before review
    \* finding 1 on step 25.28d owed the sync only over an older cache whose
    \* last run was unclean).
    BugDiscardSkipsSync,
    \* Not the code: a fill before the owed sync (InitRoot's root fill, which
    \* ran before SyncIfOwed until the poison's review).
    BugFillBeforeOwedSync

ASSUME /\ Interval \in Nat \ {0}
       /\ BugNeverCheckpoint \in BOOLEAN
       /\ BugSyncPointSkipsCheckpoint \in BOOLEAN
       /\ BugFsyncSkipsDurablePoint \in BOOLEAN
       /\ BugCheckpointErrorIgnored \in BOOLEAN
       /\ BugDurablePointErrorForgotten \in BOOLEAN
       /\ BugCommitErrorForgotten \in BOOLEAN
       /\ BugPoisonedRunGoesOn \in BOOLEAN
       /\ BugDiscardSkipsSync \in BOOLEAN
       /\ BugFillBeforeOwedSync \in BOOLEAN

None == -1  \* `oldest` when a power loss can lose nothing

VARIABLES
    since,    \* ticks since the last sync point (DirCacheFS::last_sync_)
    oldest,   \* ticks since the first commit a power loss may lose, or None
    dirty,    \* the dirty set may be non-empty (DirCacheFS::SyncDue)
    busy,     \* a request is being served
    due,      \* its sync point's durable point is due (durable_point_due_)
    failed,   \* an fsync of the WAL failed since the start
    poisoned, \* the run knows it (Connection's wal_) and ends
    owed,     \* the request started with a losable commit an interval old
    ended,    \* the last step ended a request (for BoundAtRequestEnd)
    fsynced,  \* an FSYNC replied OK and nothing committed since (history)
    unsynced, \* the backing holds a change not yet durable on its disk
    owedSync, \* a fresh database's start has not synced the backing yet
    filledUnsynced \* a fill recorded a backing change no dirty row covers
                   \* (history)

vars == <<since, oldest, dirty, busy, due, failed, poisoned, owed, ended,
          fsynced, unsynced, owedSync, filledUnsynced>>

Min(a, b) == IF a < b THEN a ELSE b

TypeOK ==
    /\ since \in 0..Interval
    /\ oldest \in {None} \cup 0..Interval
    /\ \A b \in {dirty, busy, due, failed, poisoned, owed, ended, fsynced,
                 unsynced, owedSync, filledUnsynced} :
         b \in BOOLEAN

-----------------------------------------------------------------------------
(* Commits. *)

\* A normal commit (a fill, a phase 3, a sync point's ClearDirty): losable
\* until the next durable point, from now if nothing before it is.
NormalCommit(o) == IF o = None THEN 0 ELSE o

\* What a durable point leaves losable: nothing, unless one failed before
\* it in the run.
Durable(o) == IF failed THEN o ELSE None

\* A fill or a mutation's phase 3. Not before a fresh database's owed sync
\* (InitRoot's fill of the root comes after it).
Commit ==
    /\ ~owedSync \/ BugFillBeforeOwedSync
    /\ oldest' = NormalCommit(oldest) /\ fsynced' = FALSE
    /\ filledUnsynced' = (filledUnsynced \/ (unsynced /\ ~dirty))
    /\ UNCHANGED <<since, dirty, busy, due, failed, poisoned, owed>>
    /\ UNCHANGED <<unsynced, owedSync>> /\ ended' = FALSE

\* Whether the run serves on: not once it is poisoned (step 25.28d), unless
\* BugPoisonedRunGoesOn.
Serving == ~poisoned \/ BugPoisonedRunGoesOn

\* A mutation's phase 1: a kSync commit, which makes it and every commit
\* before it durable, of a row it marks dirty. A poisoned connection
\* refuses it with its failure, before it writes (Connection::Transaction):
\* the mutation replies EIO and touches nothing, a step that changes none of
\* these variables. Its backing syscall follows, a change the backing holds
\* in its page cache until its writeback or a syncfs.
Phase1 ==
    /\ Serving /\ ~owedSync
    /\ oldest' = Durable(NormalCommit(oldest)) /\ dirty' = TRUE
    /\ fsynced' = FALSE /\ unsynced' = TRUE
    /\ UNCHANGED <<since, busy, due, failed, poisoned, owed, owedSync>>
    /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced

\* The same, failing: its COMMIT's fsync of the WAL (walFrames in wal.c,
\* SQLite 3.53.4) gets an I/O error of the cache disk. SQLite rolls it
\* back and the mutation replies EIO; the connection holds the failure
\* (Connection::RunTransaction), unless BugCommitErrorForgotten.
Phase1Fails ==
    /\ Serving /\ ~owedSync
    /\ failed' = TRUE /\ poisoned' = (poisoned \/ ~BugCommitErrorForgotten)
    /\ UNCHANGED <<since, oldest, dirty, busy, due, owed, fsynced>>
    /\ UNCHANGED <<unsynced, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced

\* SQLite's autocheckpoint.
AutoCheckpoint ==
    /\ oldest' = Durable(oldest)
    /\ UNCHANGED <<since, dirty, busy, due, failed, poisoned, owed, fsynced>>
    /\ UNCHANGED <<unsynced, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced

\* The same, failing (its fsync of the WAL, walCheckpoint in wal.c, or of
\* the database file, an I/O error of the cache disk): dcfs's wal hook
\* records it (CheckpointAfterCommit in dcfs/sqlite.cc), unless the
\* hook is SQLite's own, which drops it.
AutoCheckpointFails ==
    /\ failed' = TRUE /\ poisoned' = (poisoned \/ ~BugCheckpointErrorIgnored)
    /\ UNCHANGED <<since, oldest, dirty, busy, due, owed, fsynced>>
    /\ UNCHANGED <<unsynced, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced

\* What a durable point that fails leaves the connection holding: the
\* failure (Connection::MakeDurable), which every later one returns.
PoisonedAfterFailure == poisoned \/ ~BugDurablePointErrorForgotten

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

\* Its syncfs (only with a dirty set: SyncDue) makes the backing durable.
SyncNow ==
    /\ since' = 0 /\ dirty' = FALSE
    /\ unsynced' = IF dirty THEN FALSE ELSE unsynced
    /\ oldest' = IF dirty THEN NormalCommit(oldest) ELSE oldest
    /\ fsynced' = (fsynced /\ ~dirty)
    \* (The bugs' sync point, whose request ends with no durable point.)
    /\ due' = DurablePointDue(dirty)

\* A request starts: the periodic sync point first, once Interval ticks
\* have passed since the last (DirCacheFS::MaybeSyncNow). A poisoned run
\* serves none (SessionLoop::Run returns its failure).
Start ==
    /\ ~busy /\ busy' = TRUE /\ Serving /\ ~owedSync
    /\ owed' = (oldest >= Interval)
    /\ IF since >= Interval THEN SyncNow
       ELSE UNCHANGED <<since, oldest, dirty, due, fsynced, unsynced>>
    /\ UNCHANGED <<failed, poisoned, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced

\* An FSYNC or FSYNCDIR (step 25.28b): a sync point that runs no syncfs (the
\* clock and the dirty set stay), with the cache's durable point before its
\* reply.
Fsync ==
    /\ busy /\ ~poisoned
    /\ oldest' = IF BugFsyncSkipsDurablePoint THEN oldest ELSE Durable(oldest)
    /\ fsynced' = TRUE
    /\ UNCHANGED <<since, dirty, busy, due, failed, poisoned, owed>>
    /\ UNCHANGED <<unsynced, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced

\* The same, with a durable point that fails (its fsync, or the failure the
\* connection holds): the request replies EIO.
FsyncFails ==
    /\ busy /\ failed' = TRUE /\ poisoned' = PoisonedAfterFailure
    /\ fsynced' = FALSE
    /\ UNCHANGED <<since, oldest, dirty, busy, due, owed, unsynced, owedSync>>
    /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced

\* The request ends: its reply, then the durable point if one is due. Not
\* a poisoned run's: its request ends the run (DiscardAndRestart).
Finish ==
    /\ busy /\ busy' = FALSE /\ ~(due /\ poisoned) /\ Serving
    /\ oldest' = IF due THEN Durable(oldest) ELSE oldest
    /\ due' = FALSE /\ ended' = TRUE
    /\ UNCHANGED <<since, dirty, failed, poisoned, owed, fsynced>>
    /\ UNCHANGED <<unsynced, owedSync>>
    /\ UNCHANGED filledUnsynced

\* The same, with a durable point that fails. The poisoned run's request
\* has replied, but its end is the run's (busy stays: SessionLoop::Run
\* returns the failure before it serves anything else); the request of a
\* run that serves on ends here.
DurablePointFails ==
    /\ busy /\ due
    /\ failed' = TRUE /\ poisoned' = PoisonedAfterFailure
    /\ busy' = (poisoned' /\ ~BugPoisonedRunGoesOn) /\ ended' = ~busy'
    /\ due' = FALSE
    /\ UNCHANGED <<since, oldest, dirty, owed, fsynced, unsynced, owedSync>>
    /\ UNCHANGED filledUnsynced

\* Step 25.28d: a poisoned run ends with its cache renamed aside (main.cc,
\* DiscardIfPoisoned), and the next start makes a fresh one (the first
\* mount's path): nothing of the old cache is left to lose, and its dirty
\* set went with it. The backing's changes not yet durable stay (a daemon's
\* end is no power loss), so the fresh database owes a sync before it
\* caches anything (migrate.cc, CreateSchema; OwedSync), unless
\* BugDiscardSkipsSync. Enabled from the failure on, though the run ends
\* only once its request has: TLC also explores every step the request may
\* take before.
DiscardAndRestart ==
    /\ poisoned /\ ~BugPoisonedRunGoesOn
    /\ since' = 0 /\ oldest' = None /\ dirty' = FALSE
    /\ busy' = FALSE /\ due' = FALSE /\ failed' = FALSE /\ poisoned' = FALSE
    /\ owed' = FALSE /\ ended' = FALSE /\ fsynced' = FALSE
    /\ owedSync' = ~BugDiscardSkipsSync /\ UNCHANGED unsynced
    /\ UNCHANGED filledUnsynced

\* A fresh database's start syncs the backing (InitRoot, SyncIfOwed) before
\* it caches anything or serves.
OwedSync ==
    /\ owedSync /\ owedSync' = FALSE /\ unsynced' = FALSE
    /\ UNCHANGED <<since, oldest, dirty, busy, due, failed, poisoned, owed>>
    /\ UNCHANGED <<ended, fsynced>>
    /\ UNCHANGED filledUnsynced

-----------------------------------------------------------------------------
(* Time, and a power loss. *)

Tick ==
    /\ since' = Min(since + 1, Interval)
    /\ oldest' = IF oldest = None THEN None ELSE Min(oldest + 1, Interval)
    /\ UNCHANGED <<dirty, busy, due, failed, poisoned, owed, fsynced>>
    /\ UNCHANGED <<unsynced, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced

\* The commits since the last durable point are lost; the next process
\* starts (StartRun's kSync commit; DirCacheFS's clock starts at its
\* construction) with whatever dirty rows recovery kept, and a connection
\* of its own, which holds no failure. A power loss of a poisoned run before
\* its cache is renamed aside is one too: SQLite's recovery stops at the
\* gap, which the failure left after the last durable point that
\* succeeded, so it loses only what `oldest` says may be lost. The
\* backing's changes not yet durable are lost too.
PowerLossAndRestart ==
    /\ since' = 0 /\ oldest' = None /\ dirty' \in BOOLEAN
    /\ busy' = FALSE /\ due' = FALSE /\ failed' = FALSE /\ poisoned' = FALSE
    /\ owed' = FALSE /\ ended' = FALSE /\ fsynced' = FALSE
    /\ unsynced' = FALSE /\ owedSync' = FALSE
    /\ UNCHANGED filledUnsynced

-----------------------------------------------------------------------------

\* The first mount: a fresh database, over a backing that may hold changes
\* not yet durable (anything may have made them).
Init ==
    /\ since = 0 /\ oldest = None /\ dirty = FALSE
    /\ busy = FALSE /\ due = FALSE /\ failed = FALSE /\ poisoned = FALSE
    /\ owed = FALSE /\ ended = FALSE /\ fsynced = FALSE
    /\ unsynced \in BOOLEAN /\ owedSync = TRUE /\ filledUnsynced = FALSE

Next ==
    \/ Commit \/ Phase1 \/ Phase1Fails \/ AutoCheckpoint
    \/ AutoCheckpointFails
    \/ Start \/ Fsync \/ FsyncFails \/ Finish \/ DurablePointFails
    \/ DiscardAndRestart \/ OwedSync
    \/ Tick \/ PowerLossAndRestart

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties. The first six hold with no exception: a failed fsync of    *)
(* the WAL ends the run (step 25.28d). The last is a limitation.           *)

\* No fill records a backing change that is not yet durable and that no
\* dirty row covers: after a power loss the cache would name a state the
\* backing lost (known_bugs/durability_fill_before_owed_sync expects it
\* violated without the owed sync's gate).
NoFillOfUnsynced == ~filledUnsynced

\* Once a start may cache, every change the backing holds not yet durably
\* is covered by a dirty row: a cached row read from it cannot outlive it
\* across a power loss unmarked. A fresh database has no dirty set, so its
\* start syncs the backing first (known_bugs/durability_discard_skips_sync
\* expects it violated without).
UnsyncedIsDirty == unsynced /\ ~owedSync => dirty

\* Every failed fsync of the WAL poisons the run: dcfs knows of each.
FailureKnown == failed => poisoned

\* The bound: a request that starts while a commit a power loss may lose is
\* an interval old ends with every commit durable.
BoundAtRequestEnd == ended /\ owed => oldest = None

\* Why: between requests, every commit a power loss may lose came after the
\* last sync point.
LostOnlySinceSync == ~busy /\ oldest # None => oldest <= since

\* An FSYNC's durable point: once it has replied OK, and until the next
\* commit, a power loss loses nothing (the inode rows an NFS client's
\* handles name included). Even after a failed fsync of the WAL, its own
\* or SQLite's checkpoint's (row F1581): the connection holds the failure,
\* so no FSYNC after it replies OK
\* (known_bugs/durability_checkpoint_error_ignored.cfg and
\* durability_durable_point_error_forgotten.cfg expect it violated without).
FsyncedDurable == fsynced => oldest = None

\* The bound at every moment, not only at requests: what an idle daemon
\* costs (limitations/durability_idle.cfg expects it violated: a commit,
\* then time passing with no request).
LostWithinInterval == oldest = None \/ oldest < Interval
=============================================================================
