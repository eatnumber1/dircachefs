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
(* is the cache's durable point (MakeCacheDurable). The                    *)
(* periodic sync point begins after the reply of the first request that    *)
(* ends once the kernel's writeback period (vm.dirty_writeback_centisecs,  *)
(* as dcfs last read it) has passed since the last one                     *)
(* (DirCacheFS::RunDueSyncPoint). It syncs one object at a time, requests  *)
(* served between two, and ends with the durable point. It syncs only a    *)
(* dirty row older than the kernel's expiry (vm.dirty_expire_centisecs;    *)
(* PeriodicSync::SyncDue): none is synced before the kernel would write    *)
(* its state back itself (docs/rules/design/dirty-row-no-sooner.md;        *)
(* NoEarlySyncfs). A period of zero turns the kernel's periodic writeback  *)
(* off, and dcfs's periodic sync point with it: then a sync point runs     *)
(* only for a due row, at most once an expiry (NoPeriodicPointAtZero), and *)
(* the bound below has no period to be                                     *)
(* (limitations/durability_zero_period.cfg). An FSYNC or FSYNCDIR is a     *)
(* sync point of one file: it makes the durable point before its reply     *)
(* (Fsync). The sync timer (russ, 2026-12-23: "Yes, I approve that one     *)
(* timer.") is one more way to begin the same point (TimerFires): here it  *)
(* may fire at any moment there are dirty rows, early, late or never, so   *)
(* no property rests on when it does. An idle daemon with no such row runs *)
(* nothing, so the bound is at requests (LostWithinInterval, the same      *)
(* bound at every moment, does not hold: limitations/durability_idle.cfg). *)
(* BoundAtRequestEnd: a request that starts while a commit a power loss    *)
(* may lose is a period old ends with every commit durable, or with a sync *)
(* point under way whose end makes them so. LostOnlySinceSync, the reason: *)
(* between requests, every commit a power loss may lose came after the     *)
(* last sync point began, or it has yet to end. FsyncedDurable: once an    *)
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
(* and ends the run. The cache is left as it is, for the administrator     *)
(* (russ, 2026-12-28): no start takes it before a reboot, after which it   *)
(* is one that a power loss left (PowerLossAndRestart), and a start before *)
(* that is over a fresh one, once the administrator has deleted it         *)
(* (DeleteAndRestart). A durable point may fail only that way, so every    *)
(* property holds with no exception for failures.                          *)
(*                                                                         *)
(* The two settings are the kernel's, and they may change at any moment    *)
(* (an administrator's sysctl write: Change). dcfs reads them at its       *)
(* start and again on its inotify watch's IN_MODIFY (WritebackWatch), which*)
(* it serves between requests (SeeChange); until then a change is queued   *)
(* (`changed`) and dcfs decides on the values it read last. A write        *)
(* through another proc mount raises nothing on that watch (every proc     *)
(* mount makes its own inodes: README.md, "Limitations"): MissedChange,    *)
(* an environment step only limitations/durability_missed_change.cfg       *)
(* allows. dcfs then stays on the old values; a missed increase of the     *)
(* expiry makes it sync sooner than the kernel, which costs spin-ups, not  *)
(* correctness: every safety property holds there too.                     *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - Commits may happen at any moment, not only inside requests, and in   *)
(*    any number (a request may run for many intervals on a slow backing). *)
(*    That only adds behaviors. Requests do not overlap: dcfs serves one   *)
(*    at a time, and between two of a point's steps, not during one.       *)
(*  - The clock saturates: `since`, `oldest` and `age` at MaxAge stand     *)
(*    for "MaxAge ticks or more"; every period and expiry is at most       *)
(*    MaxAge.                                                              *)
(*  - The dirty set's age is its oldest row's (Context::dirty.any_since):  *)
(*    the sync point clears every row it may, and the model none it may    *)
(*    not (dcfs.tla's ClearDirty keeps the rows it must).                  *)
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
    MaxAge,                       \* where the clock saturates (>= 1)
    \* The values vm.dirty_writeback_centisecs may take, in ticks (0: the
    \* kernel's periodic writeback is off).
    Periods,
    \* The values vm.dirty_expire_centisecs may take, in ticks.
    Expiries,
    \* The environment: a change the watch does not see (a write through
    \* another proc mount). FALSE in the real configurations.
    ChangesMissed,
    \* Not the code since row F1062: the periodic sync point's syncfs runs
    \* for any dirty row, of any age (--sync_interval_sec's code).
    BugSyncBeforeExpiry,
    \* Not the code: a period of zero taken as a period, so that every
    \* request runs a sync point.
    BugZeroPeriodEveryRequest,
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
    \* Not the code: a start on the same boot takes the cache that a poisoned
    \* run left, as after a kill of the daemon (RestartOverFailed).
    BugFailureNotRecorded,
    \* Not the code: the start after a poisoned run makes a fresh cache but
    \* does not sync the backing before it caches (the code before review
    \* finding 1 on step 25.28d owed the sync only over an older cache whose
    \* last run was unclean).
    BugDiscardSkipsSync,
    \* Not the code: a fill before the owed sync (InitRoot's root fill, which
    \* ran before SyncIfOwed until the poison's review).
    BugFillBeforeOwedSync

ASSUME /\ MaxAge \in Nat \ {0}
       /\ Periods \subseteq 0..MaxAge /\ Periods # {}
       /\ Expiries \subseteq 0..MaxAge /\ Expiries # {}
       /\ ChangesMissed \in BOOLEAN
       /\ BugSyncBeforeExpiry \in BOOLEAN
       /\ BugZeroPeriodEveryRequest \in BOOLEAN
       /\ BugNeverCheckpoint \in BOOLEAN
       /\ BugSyncPointSkipsCheckpoint \in BOOLEAN
       /\ BugFsyncSkipsDurablePoint \in BOOLEAN
       /\ BugCheckpointErrorIgnored \in BOOLEAN
       /\ BugDurablePointErrorForgotten \in BOOLEAN
       /\ BugCommitErrorForgotten \in BOOLEAN
       /\ BugPoisonedRunGoesOn \in BOOLEAN
       /\ BugFailureNotRecorded \in BOOLEAN
       /\ BugDiscardSkipsSync \in BOOLEAN
       /\ BugFillBeforeOwedSync \in BOOLEAN

None == -1  \* `oldest` when a power loss can lose nothing

VARIABLES
    since,    \* ticks since the last sync point (PeriodicSync::last_sync_)
    oldest,   \* ticks since the first commit a power loss may lose, or None
    dirty,    \* the dirty set may be non-empty (PeriodicSync::SyncDue)
    busy,     \* a request is being served
    due,      \* a sync point is under way: its durable point is to come
    failed,   \* an fsync of the WAL failed since the start
    poisoned, \* the run knows it (Connection's wal_) and ends
    owed,     \* the request started with a losable commit a period old
    ended,    \* the last step ended a request (for BoundAtRequestEnd)
    fsynced,  \* an FSYNC replied OK and nothing committed since (history)
    unsynced, \* the backing holds a change not yet durable on its disk
    owedSync, \* a fresh database's start has not synced the backing yet
    filledUnsynced, \* a fill recorded a backing change no dirty row covers
                    \* (history)
    age,      \* ticks since the dirty set's oldest row (Context::dirty.
              \* any_since); 0 while it is clean
    period,   \* vm.dirty_writeback_centisecs, the kernel's, in ticks
    expiry,   \* vm.dirty_expire_centisecs, the kernel's, in ticks
    seenPeriod, \* the same as dcfs last read them (Context::writeback)
    seenExpiry,
    changed,  \* a change dcfs's watch has queued and dcfs not yet read
    early,    \* a syncfs ran for a row the kernel's expiry had not reached,
              \* with no change queued (history)
    zeroPoint \* a sync point ran with no row due, the kernel's period zero
              \* and no change queued (history)

vars == <<since, oldest, dirty, busy, due, failed, poisoned, owed, ended,
          fsynced, unsynced, owedSync, filledUnsynced, age, period, expiry,
          seenPeriod, seenExpiry, changed, early, zeroPoint>>
\* What only time, the settings and the ghosts of the rule change.
clockVars == <<age, period, expiry, seenPeriod, seenExpiry, changed, early,
               zeroPoint>>

Min(a, b) == IF a < b THEN a ELSE b

TypeOK ==
    /\ since \in 0..MaxAge
    /\ oldest \in {None} \cup 0..MaxAge
    /\ age \in 0..MaxAge
    /\ period \in Periods /\ seenPeriod \in Periods
    /\ expiry \in Expiries /\ seenExpiry \in Expiries
    /\ \A b \in {dirty, busy, due, failed, poisoned, owed, ended, fsynced,
                 unsynced, owedSync, filledUnsynced, changed, early,
                 zeroPoint} :
         b \in BOOLEAN

-----------------------------------------------------------------------------
(* Commits.                                                                *)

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
    /\ UNCHANGED clockVars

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
    /\ UNCHANGED clockVars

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
    /\ UNCHANGED clockVars

\* SQLite's autocheckpoint.
AutoCheckpoint ==
    /\ oldest' = Durable(oldest)
    /\ UNCHANGED <<since, dirty, busy, due, failed, poisoned, owed, fsynced>>
    /\ UNCHANGED <<unsynced, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced
    /\ UNCHANGED clockVars

\* The same, failing (its fsync of the WAL, walCheckpoint in wal.c, or of
\* the database file, an I/O error of the cache disk): dcfs's wal hook
\* records it (CheckpointAfterCommit in bedrock/sqlite.cc), unless the
\* hook is SQLite's own, which drops it.
AutoCheckpointFails ==
    /\ failed' = TRUE /\ poisoned' = (poisoned \/ ~BugCheckpointErrorIgnored)
    /\ UNCHANGED <<since, oldest, dirty, busy, due, owed, fsynced>>
    /\ UNCHANGED <<unsynced, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced
    /\ UNCHANGED clockVars

\* What a durable point that fails leaves the connection holding: the
\* failure (Connection::MakeDurable), which every later one returns.
PoisonedAfterFailure == poisoned \/ ~BugDurablePointErrorForgotten

-----------------------------------------------------------------------------
(* The sync point (DirCacheFS::RunDueSyncPoint; row F3061): decided after a  *)
(* request's reply (Finish), and then done between requests, one object at *)
(* a time (PointStep: its fsync, then its row's clearing, a normal         *)
(* commit). Requests are served between two of them. It ends with the      *)
(* durable point (PointEnds), which, if anything committed since the last  *)
(* one, makes every commit so far durable, or fails (DurablePointFails).   *)

DurablePointDue(wasDirty) ==
    /\ ~BugNeverCheckpoint
    /\ ~(BugSyncPointSkipsCheckpoint /\ wasDirty)

\* PeriodicSync::SyncDue: the dirty set's oldest row is as old as the
\* expiry dcfs last read. (BugSyncBeforeExpiry: any row.)
RowDue == dirty /\ (age >= seenExpiry \/ BugSyncBeforeExpiry)

\* DirCacheFS::RunDueSyncPoint: whether a request's end runs a sync point.
\* A period dcfs read as zero: only for a due row, at most once an expiry.
PointDue ==
    IF seenPeriod > 0 \/ BugZeroPeriodEveryRequest
    THEN since >= seenPeriod
    ELSE RowDue /\ since >= seenExpiry

\* A sync point begins. Which rows are old enough for it is settled here, by
\* the settings dcfs read last: a change it reads while the point runs is
\* for the next.
PointBegins ==
    /\ since' = 0
    \* (The bugs' sync point ends with no durable point.)
    /\ due' = DurablePointDue(RowDue)
    /\ early' = (early \/ (RowDue /\ ~changed /\ age < expiry))
    /\ zeroPoint' = (zeroPoint \/ (period = 0 /\ ~changed
                                   /\ ~(dirty /\ age >= expiry)))

\* One object of it: the rows that stay are of any age up to the oldest's.
PointStep ==
    /\ ~busy /\ due /\ ~poisoned /\ dirty
    /\ dirty' \in BOOLEAN /\ age' \in IF dirty' THEN 0..age ELSE {0}
    /\ unsynced' = (unsynced /\ dirty')
    /\ oldest' = NormalCommit(oldest) /\ fsynced' = FALSE /\ ended' = FALSE
    /\ UNCHANGED <<since, busy, due, failed, poisoned, owed, owedSync,
                   filledUnsynced, period, expiry, seenPeriod, seenExpiry,
                   changed, early, zeroPoint>>

\* A request starts. The bound is the period: `owed`, a request starts while
\* a commit a power loss may lose is a period old; with no period, MaxAge
\* old (no bound holds then: limitations/durability_zero_period.cfg). A
\* poisoned run serves none (SessionLoop::Run returns its failure).
Start ==
    /\ ~busy /\ busy' = TRUE /\ Serving /\ ~owedSync
    /\ owed' = (oldest >= IF seenPeriod > 0 THEN seenPeriod ELSE MaxAge)
    /\ UNCHANGED <<since, oldest, dirty, due, fsynced, unsynced>>
    /\ UNCHANGED <<failed, poisoned, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced
    /\ UNCHANGED clockVars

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
    /\ UNCHANGED clockVars

\* The same, with a durable point that fails (its fsync, or the failure the
\* connection holds): the request replies EIO.
FsyncFails ==
    /\ busy /\ failed' = TRUE /\ poisoned' = PoisonedAfterFailure
    /\ fsynced' = FALSE
    /\ UNCHANGED <<since, oldest, dirty, busy, due, owed, unsynced, owedSync>>
    /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced
    /\ UNCHANGED clockVars

\* The request ends: its reply. If a sync point is due (PointDue) and none is
\* under way, one begins. Not a poisoned run's: its request ends the run
\* (its next start: DeleteAndRestart, PowerLossAndRestart).
Finish ==
    /\ busy /\ Serving /\ busy' = FALSE /\ ended' = TRUE
    /\ IF PointDue /\ ~due THEN PointBegins
       ELSE UNCHANGED <<since, due, early, zeroPoint>>
    /\ UNCHANGED <<oldest, dirty, failed, poisoned, owed, fsynced, unsynced,
                   owedSync, filledUnsynced, age, period, expiry, seenPeriod,
                   seenExpiry, changed>>

\* The sync timer fires (DirCacheFS::OnSyncTimer): between requests, a point
\* begins as at a request's end, whatever the time since the last one. With the
\* kernel's periodic writeback off none is set (as dcfs last read it).
TimerFires ==
    /\ ~busy /\ ~due /\ ~poisoned /\ ~owedSync /\ dirty /\ seenPeriod > 0
    /\ PointBegins /\ ended' = FALSE
    /\ UNCHANGED <<oldest, dirty, busy, failed, poisoned, owed, fsynced,
                   unsynced, owedSync, filledUnsynced, age, period, expiry, seenPeriod,
                   seenExpiry, changed>>

\* The sync point ends with its durable point (`owed`: BoundAtRequestEnd
\* judges it as a request that owes one).
PointEnds ==
    /\ ~busy /\ due /\ ~poisoned
    /\ oldest' = Durable(oldest)
    /\ due' = FALSE /\ ended' = TRUE /\ owed' = TRUE
    /\ UNCHANGED <<since, dirty, busy, failed, poisoned, fsynced>>
    /\ UNCHANGED <<unsynced, owedSync>>
    /\ UNCHANGED filledUnsynced
    /\ UNCHANGED clockVars

\* The same, with a durable point that fails: the run's end (`busy`, so that
\* it serves nothing: SessionLoop::Run returns the failure), unless the run
\* serves on.
DurablePointFails ==
    /\ ~busy /\ due
    /\ failed' = TRUE /\ poisoned' = PoisonedAfterFailure
    /\ busy' = (poisoned' /\ ~BugPoisonedRunGoesOn) /\ ended' = ~busy'
    /\ due' = FALSE /\ owed' = TRUE
    /\ UNCHANGED <<since, oldest, dirty, fsynced, unsynced, owedSync>>
    /\ UNCHANGED filledUnsynced
    /\ UNCHANGED clockVars

\* A new process: its rows' age counts from its start (RecoverDirty), and it
\* reads the settings afresh (main.cc).
Restarted ==
    /\ age' = 0 /\ seenPeriod' = period /\ seenExpiry' = expiry
    /\ changed' = FALSE /\ UNCHANGED <<period, expiry, early, zeroPoint>>

\* A poisoned run ends and leaves its cache (main.cc, RecordIfFailed). On the
\* same boot the next start is over a fresh one, once the administrator has
\* deleted it (cache_failure.h, RefuseFailedCache; the first mount's path):
\* nothing of the old cache is left to lose, and its dirty set went with it.
\* The backing's changes not yet durable stay (a daemon's
\* end is no power loss), so the fresh database owes a sync before it
\* caches anything (migrate.cc, CreateSchema; OwedSync), unless
\* BugDiscardSkipsSync. Enabled from the failure on, though the run ends
\* only once its request has: TLC also explores every step the request may
\* take before.
DeleteAndRestart ==
    /\ poisoned /\ ~BugPoisonedRunGoesOn
    /\ since' = 0 /\ oldest' = None /\ dirty' = FALSE
    /\ busy' = FALSE /\ due' = FALSE /\ failed' = FALSE /\ poisoned' = FALSE
    /\ owed' = FALSE /\ ended' = FALSE /\ fsynced' = FALSE
    /\ owedSync' = ~BugDiscardSkipsSync /\ UNCHANGED unsynced
    /\ UNCHANGED filledUnsynced
    /\ Restarted

\* What the record of the failure keeps from happening: on the same boot a
\* start takes the cache that a poisoned run left. The kernel shows it every
\* commit, and its connection holds no failure, but the gap on the disk stays,
\* and no durable point mends it.
RestartOverFailed ==
    /\ poisoned /\ BugFailureNotRecorded
    /\ since' = 0 /\ poisoned' = FALSE
    /\ busy' = FALSE /\ due' = FALSE
    /\ owed' = FALSE /\ ended' = FALSE /\ fsynced' = FALSE
    /\ UNCHANGED <<oldest, dirty, failed, unsynced, owedSync, filledUnsynced>>
    /\ Restarted

\* The dirty set a start keeps after an orderly stop on the same boot over
\* the same instance of the backing: all of it (backing.cc, StartRun's
\* CarryDirty). known_bugs/durability_carry_drops_dirty overrides it.
CarriedDirty == dirty

\* Such a stop and start (FinishRun, StartRun). Neither syncs the backing
\* (russ, 2026-12-22: "avoiding spinups during shutdown"), so what it holds
\* not yet durable stays so (`unsynced`), and its rows stay dirty, their age
\* counted from the start (Restarted): the next sync point comes at the
\* first request an expiry after the start, or later. The kernel's own
\* writeback, which dcfs's rule only follows, counts on from the change.
\* The stop's checkpoint and the start's kSync commit make every commit
\* durable. (Any other start recovers: PowerLossAndRestart.)
StopAndCarry ==
    /\ ~busy /\ ~failed /\ ~owedSync
    /\ since' = 0 /\ oldest' = None /\ dirty' = CarriedDirty
    /\ due' = FALSE /\ owed' = FALSE /\ ended' = FALSE
    /\ UNCHANGED <<busy, failed, poisoned, fsynced, unsynced, owedSync>>
    /\ UNCHANGED filledUnsynced
    /\ Restarted

\* A fresh database's start syncs the backing (InitRoot, SyncIfOwed) before
\* it caches anything or serves.
OwedSync ==
    /\ owedSync /\ owedSync' = FALSE /\ unsynced' = FALSE
    /\ UNCHANGED <<since, oldest, dirty, busy, due, failed, poisoned, owed>>
    /\ UNCHANGED <<ended, fsynced>>
    /\ UNCHANGED filledUnsynced
    /\ UNCHANGED clockVars

-----------------------------------------------------------------------------
(* Time, and a power loss.                                                 *)

Tick ==
    /\ since' = Min(since + 1, MaxAge)
    /\ oldest' = IF oldest = None THEN None ELSE Min(oldest + 1, MaxAge)
    /\ age' = IF dirty THEN Min(age + 1, MaxAge) ELSE 0
    /\ UNCHANGED <<dirty, busy, due, failed, poisoned, owed, fsynced>>
    /\ UNCHANGED <<unsynced, owedSync>> /\ ended' = FALSE
    /\ UNCHANGED filledUnsynced
    /\ UNCHANGED <<period, expiry, seenPeriod, seenExpiry, changed, early,
                   zeroPoint>>

\* The kernel's settings change: an administrator's write to /proc/sys/vm,
\* which queues an IN_MODIFY on dcfs's watch (Change) or, through another
\* proc mount, does not (MissedChange, ChangesMissed only).
NewSettings ==
    /\ period' \in Periods /\ expiry' \in Expiries
    /\ <<period', expiry'>> # <<period, expiry>>

Change ==
    /\ NewSettings /\ changed' = TRUE
    /\ UNCHANGED <<since, oldest, dirty, busy, due, failed, poisoned, owed,
                   ended, fsynced, unsynced, owedSync, filledUnsynced, age,
                   seenPeriod, seenExpiry, early, zeroPoint>>

MissedChange ==
    /\ ChangesMissed /\ NewSettings
    /\ UNCHANGED <<since, oldest, dirty, busy, due, failed, poisoned, owed,
                   ended, fsynced, unsynced, owedSync, filledUnsynced, age,
                   seenPeriod, seenExpiry, changed, early, zeroPoint>>

\* dcfs serves the queued event between requests (SessionLoop's extras,
\* WritebackWatch::OnChanges): it reads the values again, as they are now.
SeeChange ==
    /\ changed /\ ~busy /\ changed' = FALSE
    /\ seenPeriod' = period /\ seenExpiry' = expiry
    /\ UNCHANGED <<since, oldest, dirty, busy, due, failed, poisoned, owed,
                   ended, fsynced, unsynced, owedSync, filledUnsynced, age,
                   period, expiry, early, zeroPoint>>

\* The commits since the last durable point are lost; the next process
\* starts (StartRun's kSync commit; DirCacheFS's clock starts at its
\* construction) with whatever dirty rows recovery kept, and a connection
\* of its own, which holds no failure. A power loss or a reboot after a
\* poisoned run is one too: SQLite's recovery stops at the
\* gap, which the failure left after the last durable point that
\* succeeded, so it loses only what `oldest` says may be lost. The
\* backing's changes not yet durable are lost too.
PowerLossAndRestart ==
    /\ since' = 0 /\ oldest' = None /\ dirty' \in BOOLEAN
    /\ busy' = FALSE /\ due' = FALSE /\ failed' = FALSE /\ poisoned' = FALSE
    /\ owed' = FALSE /\ ended' = FALSE /\ fsynced' = FALSE
    /\ unsynced' = FALSE /\ owedSync' = FALSE
    /\ UNCHANGED filledUnsynced
    /\ Restarted

-----------------------------------------------------------------------------

\* The first mount: a fresh database, over a backing that may hold changes
\* not yet durable (anything may have made them).
Init ==
    /\ since = 0 /\ oldest = None /\ dirty = FALSE
    /\ busy = FALSE /\ due = FALSE /\ failed = FALSE /\ poisoned = FALSE
    /\ owed = FALSE /\ ended = FALSE /\ fsynced = FALSE
    /\ unsynced \in BOOLEAN /\ owedSync = TRUE /\ filledUnsynced = FALSE
    /\ age = 0 /\ period \in Periods /\ expiry \in Expiries
    /\ seenPeriod = period /\ seenExpiry = expiry /\ changed = FALSE
    /\ early = FALSE /\ zeroPoint = FALSE

Next ==
    \/ Commit \/ Phase1 \/ Phase1Fails \/ AutoCheckpoint
    \/ AutoCheckpointFails
    \/ Start \/ Fsync \/ FsyncFails \/ Finish
    \/ TimerFires \/ PointStep \/ PointEnds \/ DurablePointFails
    \/ DeleteAndRestart \/ RestartOverFailed \/ StopAndCarry \/ OwedSync
    \/ Tick \/ PowerLossAndRestart
    \/ Change \/ MissedChange \/ SeeChange

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties. The first eight hold with no exception: a failed fsync of   *)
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
\* expects it violated without). A stop syncs nothing, so the next start
\* keeps the dirty set (known_bugs/durability_carry_drops_dirty).
UnsyncedIsDirty == unsynced /\ ~owedSync => dirty

\* Every failed fsync of the WAL poisons the run: dcfs knows of each.
FailureKnown == failed => poisoned

\* The bound: a request that starts while a commit a power loss may lose is
\* a period old ends with every commit durable, or with a sync point under
\* way, whose end makes them so (with no period, none:
\* limitations/durability_zero_period.cfg). The point is a number of steps,
\* not of ticks: the loop does one after each request (SessionLoop::Run).
BoundAtRequestEnd == ended /\ owed => oldest = None \/ due

\* Why: between requests, every commit a power loss may lose came after the
\* last sync point began, or that point has yet to end.
LostOnlySinceSync == ~busy /\ oldest # None => oldest <= since \/ due

\* An FSYNC's durable point: once it has replied OK, and until the next
\* commit, a power loss loses nothing (the inode rows an NFS client's
\* handles name included). Even after a failed fsync of the WAL, its own
\* or SQLite's checkpoint's (row F1581): the connection holds the failure,
\* so no FSYNC after it replies OK
\* (known_bugs/durability_checkpoint_error_ignored.cfg and
\* durability_durable_point_error_forgotten.cfg expect it violated without).
FsyncedDurable == fsynced => oldest = None

\* The rule (docs/rules/design/dirty-row-no-sooner.md): a dirty row drives
\* no syncfs before the kernel would write its state back itself, unless a
\* change of the kernel's expiry is queued, not yet read
\* (known_bugs/durability_sync_before_expiry expects it violated with any
\* row driving it; limitations/durability_missed_change.cfg, with a change
\* the watch misses).
NoEarlySyncfs == ~early

\* With the kernel's periodic writeback off, dcfs runs no periodic sync
\* point: one runs only for a row past the kernel's expiry, unless a change
\* is queued (known_bugs/durability_zero_period_every_request expects it
\* violated with zero taken as a period).
NoPeriodicPointAtZero == ~zeroPoint

\* The bound at every moment, not only at requests: what an idle daemon
\* costs (limitations/durability_idle.cfg expects it violated: a commit,
\* then time passing with no request).
LostWithinInterval == oldest = None \/ oldest < MaxAge
=============================================================================
