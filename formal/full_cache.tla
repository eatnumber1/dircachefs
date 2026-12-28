\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE full_cache -----------------------------
(***************************************************************************)
(* An open for reading that the cache cannot record (row F3122).           *)
(*                                                                         *)
(* The kernel reads a file that dcfs has open with no request to dcfs, and *)
(* the backing moves its access time. So a cold open first records that    *)
(* the file's attributes are not known (its hold: dcfs_atime.tla,          *)
(* OpenMark). With the cache's disk full that record fails. The open is    *)
(* answered all the same:                                                  *)
(*  - In the run, dcfs remembers the file (unrec) and answers for its      *)
(*    attributes from the backing, whatever its row says, until a record   *)
(*    of it succeeds.                                                      *)
(*  - For the next start there is a file beside the database, the mark,    *)
(*    made while there was space. It is removed, and the removal made      *)
(*    durable, before the first such open is answered: that needs no free  *)
(*    block (kernel_facts_full_disk_unlink_test). A start that finds no    *)
(*    mark takes no row for known, and syncs the backing once before it    *)
(*    records anything: reads it knows nothing of may have moved access    *)
(*    times that are not on the disk.                                      *)
(*  - The spell ends by itself: once every such file has its record        *)
(*    durably, and no program of an earlier run may still read, the mark   *)
(*    is made again. A crash between the two leaves no mark, so one start  *)
(*    more forgets what it need not: safe.                                 *)
(*                                                                         *)
(* A module of its own, as nfs_removal.tla is: one file, one row, and the  *)
(* mark, whose steps would multiply with everything in dcfs.tla. The row's *)
(* own protocol is dcfs_atime.tla's, in its least form: a hold with no     *)
(* copy, no writer, and a late close that leaves the row unknown.          *)
(*                                                                         *)
(* Both disks write back on their own at any moment (DiskFlush,            *)
(* SourceFlush), so a power loss leaves the last state written of each.    *)
(* No step waits for a clock. dcfs serves one request at a time; what the  *)
(* disks do, a program's read and a crash come between any two steps.      *)
(***************************************************************************)
EXTENDS Naturals

\* Apalache reads the types ("@type"), TLC does not (README.md, "The proofs by
\* induction").
CONSTANTS
    \* @type: Int;
    MaxReads,      \* bound on the reads that move the access time
    \* @type: Int;
    MaxDowns,      \* bound on crashes, stops and power losses
    \* @type: Int;
    MaxFills,      \* bound on how often the cache's disk fills
    \* @type: Int;
    InitVersion,   \* 0: the cache is one of a version that had no mark
    \* @type: Set(Str);
    Bugs           \* the rules left out: a subset of AllBugs

\* @typeAlias: dbs = {valid: Bool, at: Int, hold: Bool, dirty: Bool,
\*                    owed: Bool, version: Int};
AllBugs == {"no_mark", "mark_not_synced", "row_trusted", "mark_early",
            "record_not_synced",
            "mark_with_dead_reader", "retry_keeps_row", "no_sync_owed",
            "dead_reader_ignored", "version_first"}
ASSUME /\ {MaxReads, MaxDowns, MaxFills} \subseteq Nat
       /\ InitVersion \in {0, 1}
       /\ Bugs \subseteq AllBugs
Bug(b) == b \in Bugs

VARIABLES
    \* @type: {now: Int, disk: Int};
    atime,    \* [now, disk]: the file's access time on the backing, in its
              \* memory and on its disk
    \* @type: {now: $dbs, disk: $dbs};
    db,       \* [now, disk]: the cache database, as the daemon sees it and as
              \* a power loss leaves it; each a Db
    \* @type: {now: Bool, disk: Bool};
    mark,     \* [now, disk]: whether the mark is there
    \* @type: Bool;
    full,     \* the cache's disk has no space
    \* @type: Str;
    mode,     \* "up", "down"; "start": the start has recovered, and brings
              \* the mark in if the cache had none
    \* @type: Str;
    pc,       \* what the daemon is doing between two of its disk's calls:
              \* "idle"; "opening": an open whose record failed; "unlinked":
              \* the mark is removed, not durably; "recorded": the rows are
              \* durable and the mark is to be made; "made": it is made, not
              \* durably
    \* @type: Bool;
    open,     \* a program has the file open through this run
    \* @type: Bool;
    held,     \* dcfs holds the file (also after a last release that could
              \* not be recorded)
    \* @type: Bool;
    unrec,    \* the file's hold is not recorded: its row may say known
    \* @type: Bool;
    dead,     \* a program has it open through an earlier run's dead mount
    \* @type: Bool;
    keep,     \* this start keeps the file unknown until `dead` has ended
    \* @type: {reads: Int, downs: Int, fills: Int};
    count,    \* [reads, downs, fills]: the bounds
    \* @type: Bool;
    lost,     \* ghost: a power loss took a recorded hold, not yet on the
              \* disk, and the backing kept a read's access time
              \* (limitations/atime_power_loss_while_open: today's, not this
              \* module's)
    \* @type: Bool;
    spell,    \* ghost: a mark was removed, or was never made
    \* @type: Bool;
    needless, \* ghost: a start forgot the rows with no such spell before it
    \* @type: Bool;
    late      \* ghost: a hold that its open could not record has its record
              \* since, and that record is not on the disk
vars == <<atime, db, mark, full, mode, pc, open, held, unrec, dead, keep,
          count, lost, spell, needless, late>>

Times == 0..MaxReads
Db == [valid : BOOLEAN,     \* the row says its access time is known
       at : Times,          \* the access time it has
       hold : BOOLEAN,      \* the file's held_inodes row
       dirty : BOOLEAN,     \* its dirty row (atime)
       owed : BOOLEAN,      \* cache_state.sync_owed
       version : {0, 1}]    \* 1: the schema whose caches have a mark
TypeOK ==
    /\ atime \in [now : Times, disk : Times]
    /\ db \in [now : Db, disk : Db]
    /\ mark \in [now : BOOLEAN, disk : BOOLEAN]
    /\ {full, open, held, unrec, dead, keep, lost, spell, needless, late}
         \subseteq BOOLEAN
    /\ mode \in {"up", "down", "start"}
    /\ pc \in {"idle", "opening", "unlinked", "recorded", "made"}
    /\ count \in [reads : 0..MaxReads, downs : 0..MaxDowns,
                  fills : 0..MaxFills]

Init ==
    /\ atime = [now |-> 0, disk |-> 0]
    /\ LET d == [valid |-> TRUE, at |-> 0, hold |-> FALSE, dirty |-> FALSE,
                 owed |-> FALSE, version |-> InitVersion]
       IN db = [now |-> d, disk |-> d]
    /\ mark = [now |-> InitVersion = 1, disk |-> InitVersion = 1]
    /\ full = FALSE
    /\ mode = IF InitVersion = 1 THEN "up" ELSE "down"
    /\ pc = "idle"
    /\ open = FALSE /\ held = FALSE /\ unrec = FALSE
    /\ dead = FALSE /\ keep = FALSE
    /\ count = [reads |-> 0, downs |-> 0, fills |-> 0]
    /\ lost = FALSE /\ spell = FALSE /\ needless = FALSE
    /\ late = FALSE

\* A commit at normal durability, and one that is on the disk at its return.
\* @type: ($dbs) => Bool;
Commit(d) == db' = [db EXCEPT !.now = d]
\* @type: ($dbs) => Bool;
CommitSync(d) == db' = [now |-> d, disk |-> d]
\* On a full disk a write may still find room (the WAL reuses its frames), or
\* not; with space it does.
MayFail == full
Idle == mode = "up" /\ pc = "idle"

-----------------------------------------------------------------------------
(* The disks, and the programs.                                            *)

DiskFlush ==
    /\ db.now # db.disk \/ mark.now # mark.disk
    /\ \/ db' = [db EXCEPT !.disk = db.now] /\ late' = FALSE
          /\ UNCHANGED mark
       \/ mark' = [mark EXCEPT !.disk = mark.now] /\ UNCHANGED <<db, late>>
    /\ UNCHANGED <<atime, full, mode, pc, open, held, unrec, dead, keep, count,
                   lost, spell, needless>>
SourceFlush ==
    /\ atime.now # atime.disk
    /\ atime' = [atime EXCEPT !.disk = atime.now]
    /\ UNCHANGED <<db, mark, full, mode, pc, open, held, unrec, dead, keep,
                   count, lost, spell, needless, late>>
Fill ==
    /\ ~full /\ count.fills < MaxFills
    /\ full' = TRUE /\ count' = [count EXCEPT !.fills = @ + 1]
    /\ UNCHANGED <<atime, db, mark, mode, pc, open, held, unrec, dead, keep,
                   lost, spell, needless, late>>
Free ==
    /\ full /\ full' = FALSE
    /\ UNCHANGED <<atime, db, mark, mode, pc, open, held, unrec, dead, keep,
                   count, lost, spell, needless, late>>
\* A read through this mount or a dead one: no request.
Read ==
    /\ open \/ dead
    /\ count.reads < MaxReads
    /\ atime' = [atime EXCEPT !.now = @ + 1]
    /\ count' = [count EXCEPT !.reads = @ + 1]
    /\ UNCHANGED <<db, mark, full, mode, pc, open, held, unrec, dead, keep,
                   lost, spell, needless, late>>
DeadEnds ==
    /\ dead /\ dead' = FALSE
    /\ UNCHANGED <<atime, db, mark, full, mode, pc, open, held, unrec, keep,
                   count, lost, spell, needless, late>>

-----------------------------------------------------------------------------
(* The open.                                                               *)

Opened(u) == open' = TRUE /\ held' = TRUE /\ unrec' = u
\* @type: ($dbs) => $dbs;
HoldRow(d) == [d EXCEPT !.valid = FALSE, !.hold = TRUE]

OpenRecorded ==
    /\ Idle /\ ~open /\ ~unrec
    /\ Commit(IF held THEN db.now ELSE HoldRow(db.now))
    /\ Opened(FALSE)
    /\ UNCHANGED <<atime, mark, full, mode, pc, dead, keep, count, lost, spell,
                   needless, late>>
\* The record failed. With the mark durably gone already, or its removal left
\* out, the open is answered at once.
OpenUnrecorded ==
    /\ Idle /\ ~open /\ MayFail /\ (held => unrec)
    /\ IF (~mark.now /\ ~mark.disk) \/ Bug("no_mark")
       THEN Opened(TRUE) /\ UNCHANGED pc
       ELSE pc' = "opening" /\ UNCHANGED <<open, held, unrec>>
    /\ UNCHANGED <<atime, db, mark, full, mode, dead, keep, count, lost, spell,
                   needless, late>>
Unlink ==
    /\ mode = "up" /\ pc = "opening"
    /\ mark' = [mark EXCEPT !.now = FALSE] /\ spell' = TRUE
    /\ IF Bug("mark_not_synced")
       THEN pc' = "idle" /\ Opened(TRUE)
       ELSE pc' = "unlinked" /\ UNCHANGED <<open, held, unrec>>
    /\ UNCHANGED <<atime, db, full, mode, dead, keep, count, lost, needless,
                   late>>
UnlinkSynced ==
    /\ mode = "up" /\ pc = "unlinked"
    /\ mark' = [mark EXCEPT !.disk = mark.now]
    /\ pc' = "idle" /\ Opened(TRUE)
    /\ UNCHANGED <<atime, db, full, mode, dead, keep, count, lost, spell,
                   needless, late>>

-----------------------------------------------------------------------------
(* The last release, the retry, a stat's fill, and the sync point.         *)

\* @type: ($dbs) => $dbs;
Known(d) == [d EXCEPT !.valid = TRUE, !.at = atime.now, !.hold = FALSE,
                      !.dirty = TRUE]
\* While a dead connection's readers may move it, its row stays unknown.
\* @type: ($dbs) => $dbs;
Released(d) == IF keep THEN HoldRow([d EXCEPT !.dirty = TRUE]) ELSE Known(d)
Release ==
    /\ Idle /\ open /\ open' = FALSE
    /\ \/ /\ Commit(Released(db.now)) /\ held' = FALSE /\ unrec' = FALSE
          /\ lost' = FALSE /\ late' = (late \/ unrec)
       \* It cannot be recorded: the hold goes on.
       \/ MayFail /\ UNCHANGED <<db, held, unrec, lost, late>>
    /\ UNCHANGED <<atime, mark, full, mode, pc, dead, keep, count, spell,
                   needless>>
\* At a request's end, for a file whose hold is not recorded.
Retry ==
    /\ Idle /\ unrec
    /\ Commit(IF Bug("retry_keeps_row") THEN [db.now EXCEPT !.hold = TRUE]
                                        ELSE HoldRow(db.now))
    /\ unrec' = FALSE /\ late' = TRUE
    /\ UNCHANGED <<atime, mark, full, mode, pc, open, held, dead, keep, count,
                   lost, spell, needless>>
\* A stat of a file that nothing holds and whose row is unknown.
Stat ==
    /\ Idle /\ ~held /\ ~keep /\ ~db.now.valid /\ ~db.now.owed
    /\ Commit([db.now EXCEPT !.valid = TRUE, !.at = atime.now])
    /\ lost' = FALSE
    /\ UNCHANGED <<atime, mark, full, mode, pc, open, held, unrec, dead, keep,
                   count, spell, needless, late>>
\* It syncs the backing, then clears what that covers: the dirty row (not of a
\* file held with no record, Context::unmarked_holds), and the sync a start
\* owes (a dead reader's reads after it are another sync's).
Sync ==
    /\ Idle /\ (db.now.dirty \/ db.now.owed)
    /\ atime' = [atime EXCEPT !.disk = atime.now]
    /\ Commit([db.now EXCEPT !.dirty = @ /\ (unrec \/ keep),
                             !.owed = @ /\ keep])
    /\ UNCHANGED <<mark, full, mode, pc, open, held, unrec, dead, keep, count,
                   lost, spell, needless, late>>

-----------------------------------------------------------------------------
(* The end of the spell.                                                   *)

\* Every hold has its row, made durable by this commit.
SpellOver ==
    /\ Idle /\ ~mark.now /\ db.now.version = 1 /\ ~full
    /\ ~unrec \/ Bug("mark_early")
    /\ ~keep \/ Bug("mark_with_dead_reader")
    /\ IF Bug("mark_early") \/ Bug("record_not_synced")
       THEN UNCHANGED <<db, late>>
       ELSE CommitSync(db.now) /\ late' = FALSE
    /\ pc' = "recorded"
    /\ UNCHANGED <<atime, mark, full, mode, open, held, unrec, dead, keep,
                   count, lost, spell, needless>>
MakeMark ==
    /\ mode = "up" /\ pc = "recorded"
    /\ \/ mark' = [mark EXCEPT !.now = TRUE] /\ pc' = "made"
       \/ MayFail /\ pc' = "idle" /\ UNCHANGED mark
    /\ UNCHANGED <<atime, db, full, mode, open, held, unrec, dead, keep, count,
                   lost, spell, needless, late>>
MarkSynced ==
    /\ mode = "up" /\ pc = "made"
    /\ mark' = [mark EXCEPT !.disk = mark.now]
    /\ pc' = "idle" /\ spell' = FALSE
    /\ UNCHANGED <<atime, db, full, mode, open, held, unrec, dead, keep, count,
                   lost, needless, late>>

-----------------------------------------------------------------------------
(* The daemon's end, a power loss, and the start.                          *)

MemoryGone ==
    /\ pc' = "idle" /\ open' = FALSE /\ held' = FALSE /\ unrec' = FALSE
    /\ keep' = FALSE
\* A crash. (A stop is no more than one: it may record the holds first, the
\* Retry's step, and a cache whose holds are not all recorded is not clean.)
Crash ==
    /\ mode # "down" /\ count.downs < MaxDowns
    /\ mode' = "down" /\ MemoryGone
    /\ dead' = (dead \/ open)
    /\ count' = [count EXCEPT !.downs = @ + 1]
    /\ UNCHANGED <<atime, db, mark, full, lost, spell, needless, late>>
PowerLoss ==
    /\ count.downs < MaxDowns
    /\ mode' = "down" /\ MemoryGone /\ dead' = FALSE
    /\ atime' = [atime EXCEPT !.now = atime.disk]
    /\ db' = [db EXCEPT !.now = db.disk]
    /\ mark' = [mark EXCEPT !.now = mark.disk]
    \* Excused only where today's protocol leaves it: every hold was recorded
    \* at its open, and that record is what was lost.
    /\ lost' = (lost \/ (/\ mark.disk /\ ~unrec /\ ~late
                         /\ db.now # db.disk
                         /\ db.disk.valid /\ ~db.disk.dirty
                         /\ db.disk.at < atime.disk))
    /\ late' = FALSE
    /\ count' = [count EXCEPT !.downs = @ + 1]
    /\ UNCHANGED <<full, spell, needless>>

\* The recovery, one transaction: a dirty row's file is unknown, and so is one
\* that was held (the late close, in its least form). With no mark, in a cache
\* that had one, no row is known, and a sync is owed. On a full disk it may
\* fail: dcfs does not start.
Distrusts == db.now.version = 1 /\ ~mark.now /\ ~Bug("row_trusted")
Start ==
    /\ mode = "down"
    /\ LET forget == db.now.dirty \/ db.now.hold \/ Distrusts
           kept == /\ dead /\ (db.now.hold \/ Distrusts)
                   /\ ~(Bug("dead_reader_ignored") /\ ~db.now.hold)
       IN /\ Commit([db.now EXCEPT
                       !.valid = @ /\ ~forget,
                       !.hold = kept /\ @,
                       !.dirty = @ \/ (db.now.hold /\ ~Distrusts),
                       !.owed = @ \/ (Distrusts /\ ~Bug("no_sync_owed"))])
          /\ keep' = kept
          /\ lost' = (lost /\ ~forget)
    /\ needless' = (needless \/ (Distrusts /\ ~spell))
    /\ mode' = IF db.now.version = 1 THEN "up" ELSE "start"
    /\ UNCHANGED <<atime, mark, full, pc, open, held, unrec, dead, count,
                   spell, late>>
\* The schema step of a cache that never had a mark: the mark, durably, and
\* then the version that says there is one.
Upgrade ==
    /\ mode = "start"
    /\ \/ /\ ~mark.now /\ ~Bug("version_first")
          /\ ~full /\ mark' = [mark EXCEPT !.now = TRUE]
          /\ UNCHANGED <<db, mode, late>>
       \/ /\ mark.now /\ ~mark.disk
          /\ mark' = [mark EXCEPT !.disk = TRUE]
          /\ UNCHANGED <<db, mode, late>>
       \/ /\ (mark.now /\ mark.disk) \/ Bug("version_first")
          /\ CommitSync([db.now EXCEPT !.version = 1])
          /\ mode' = "up" /\ late' = FALSE /\ UNCHANGED mark
    /\ UNCHANGED <<atime, full, pc, open, held, unrec, dead, keep, count, lost,
                   spell, needless>>
\* The last dead connection has gone: its reads may not be on the disk, so the
\* file's row is dirty, and with no mark every file's would be: a sync is owed.
DeadGone ==
    /\ Idle /\ keep /\ ~dead
    /\ keep' = FALSE
    /\ Commit([db.now EXCEPT !.hold = held,
                             !.owed = @ \/ (~mark.now
                                            /\ ~Bug("no_sync_owed")),
                             !.dirty = @ \/ db.now.hold])
    /\ UNCHANGED <<atime, mark, full, mode, pc, open, held, unrec, dead, count,
                   lost, spell, needless, late>>

Next ==
    \/ DiskFlush \/ SourceFlush \/ Fill \/ Free \/ Read \/ DeadEnds
    \/ OpenRecorded \/ OpenUnrecorded \/ Unlink \/ UnlinkSynced
    \/ Release \/ Retry \/ Stat \/ Sync
    \/ SpellOver \/ MakeMark \/ MarkSynced
    \/ Crash \/ PowerLoss \/ Start \/ Upgrade \/ DeadGone
Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* What is asked of it.                                                    *)

\* A stat is answered from the row where the row says it is known, but for a
\* file that dcfs remembers as not recorded (DirCacheFS::FreshAttr; a held
\* file's row says unknown).
FromRow == mode = "up" /\ ~unrec /\ db.now.valid
\* It then says what the backing has.
RowTrue == FromRow /\ ~lost => db.now.at = atime.now
\* A start forgets every row only after a spell: not at each start, and not at
\* the first one of a cache that never had a mark.
NoNeedlessForget == ~needless
\* While a hold is not recorded no mark is on the disk or in its memory, but
\* in the middle of the open.
UnrecordedHasNoMark == unrec => ~mark.now /\ ~mark.disk

\* The spell ends: once the disk has space for good, dcfs stays up and no dead
\* reader is left, the mark is there for good.
Fairness ==
    /\ WF_vars(Retry) /\ WF_vars(SpellOver)
    /\ WF_vars(MakeMark) /\ WF_vars(MarkSynced)
    /\ WF_vars(Unlink) /\ WF_vars(UnlinkSynced) /\ WF_vars(DeadGone)
LiveSpec == Spec /\ Fairness
SpellEnds == <>[](mode = "up" /\ ~full /\ ~dead) => <>[]mark.now

\* Reach witnesses, each expected violated: a read through an open that was
\* not recorded; a start that forgets for it with its reader alive; a mark made
\* again after a spell.
UnrecordedReadUnreached == ~(unrec /\ open /\ atime.now > db.now.at)
ForgetWithReaderUnreached == ~(keep /\ ~mark.now)
MarkAgainUnreached == ~(pc = "made")
=============================================================================
