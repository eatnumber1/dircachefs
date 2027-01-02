\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE kept_read -----------------------------
(***************************************************************************)
(* A reader keeps its read transaction between requests, until a number    *)
(* says that the cache changes. README.md, "The kept read model".          *)
(*                                                                         *)
(* Each reader has a connection of its own to the cache's database, and    *)
(* one connection writes. To begin a read transaction takes two locks of   *)
(* SQLite that all readers share. A kept one takes none, but shows an old  *)
(* state once something was committed. So the writer makes the number odd   *)
(* before its commit can be seen, and even after it. A reader compares it  *)
(* in each request, and keeps nothing while it is odd.                     *)
(*                                                                         *)
(* A kept transaction also holds back the log. SQLite copies the log into  *)
(* the database only up to what each reader's mark allows, and starts it   *)
(* over only if nobody reads from it. So where a commit leaves the log     *)
(* long, the writer visits each reader before the copy and after it, and   *)
(* ends its transaction. It waits for an answer in progress, never for a   *)
(* time.                                                                   *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - A state of the database is the count of the commits in it. A request *)
(*    has two statements, as LOOKUP.                                       *)
(*  - A commit becomes visible in one step, and so does a begin, with the  *)
(*    choice of its mark. SQLite does each in several and tries again      *)
(*    where they meet (wal.c, walTryBeginRead). bedrock proves the header  *)
(*    (bedrock/sqlite_proof/wal_header_proof_test.cc).                     *)
(*  - The steps of memory are in one order.                                *)
(*  - To take a reader's mutex is one step with what follows it, as nobody  *)
(*    else does anything to the reader in between. So a reader waits for    *)
(*    its mutex where it is idle, and what its answer needs is counted from *)
(*    when it has the mutex, which asks for more than from when it waits.   *)
(*  - A mark that nobody holds is 0. SQLite leaves it, but who begins then  *)
(*    moves it to the newest state, and a copy takes it back.               *)
(*  - No other program reads the database. One that does can hold the log  *)
(*    back, here as with one connection.                                   *)
(*  - Slots has two, and SQLite four. The third reader is what makes them  *)
(*    too few.                                                             *)
(***************************************************************************)
EXTENDS Integers, FiniteSets, TLC

CONSTANTS
    Readers,
    Slots,      \* the marks that share the log. 0 reads no log
    LastState,  \* the commits end there
    Limit,      \* from this length on a commit is followed by a copy
    Kinds,      \* "sync": a commit with its own fsync(2), "plain": without
    MaxFails,   \* commits that fail
    MaxFaults,  \* reads that fail
    Answers,    \* FALSE: what answers show is not followed, which changes no
                \* step: for the properties of the number and the log
    Bugs

BugNumberAfterBegin == "number_after_begin" \in Bugs
BugNumberGoesBack == "number_goes_back" \in Bugs
BugNumberLeftOdd == "number_left_odd" \in Bugs
BugRaiseAfterShow == "raise_after_show" \in Bugs
BugKeepsWhileChanging == "keeps_while_changing" \in Bugs
BugShowBeforeSync == "show_before_sync" \in Bugs
BugVisitWithoutMutex == "visit_without_mutex" \in Bugs
BugVisitSkipsBusy == "visit_skips_busy" \in Bugs
BugNoVisit == "no_visit" \in Bugs
BugVisitedOnce == "visited_once" \in Bugs
BugNoVisitAfterCopy == "no_visit_after_copy" \in Bugs
BugFaultKeepsTransaction == "fault_keeps_transaction" \in Bugs
BugFaultWaitsHolding == "fault_waits_holding" \in Bugs

None == -1

VARIABLES
    number,    \* odd: a commit may become visible
    shown,     \* the newest state that a new transaction sees
    synced,    \* the newest state whose log is on the disk
    answered,  \* the newest state whose change was answered
    told,      \* the newest state that an answer has shown
    base,      \* the state at which the log was started over
    copied,    \* the state up to which the database has the log
    mark,      \* of each slot: the state up to which the log is needed
    safe,      \* the state up to which the copy in progress may go
    wpc, wkind, left, fails,
    rpc, tx, slot, of, now, needed, one, two, broken, faults

logs == <<base, copied, mark, safe>>
writers == <<wpc, wkind, left, fails>>
readers == <<rpc, tx, slot, of, now, needed, one, two, broken, faults>>
vars == <<number, shown, synced, answered, told, logs, writers, readers>>

Max(a, b) == IF a > b THEN a ELSE b
Odd(n) == n % 2 = 1
Length == shown - base
Holders(i) == {r \in Readers : slot[r] = i}
OnLog == {r \in Readers : slot[r] \in Slots}

VisitSteps == {"visit1", "visit2", "visit3"}
WriterSteps == {"idle", "written", "synced", "raised", "shown", "copy",
                "copying", "settled"} \cup VisitSteps
Holding == {"begin", "relabel", "first", "second", "reply"}
ReaderSteps == {"idle", "again"} \cup Holding

\* Who answers holds the mutex of its reader.
Held(r) == rpc[r] \in Holding \/ (BugFaultWaitsHolding /\ rpc[r] = "again")

TypeOK ==
    /\ number \in 0..(2 * (LastState + MaxFails))
    /\ shown \in 1..LastState /\ synced \in 1..LastState
    /\ answered \in 1..LastState /\ told \in 1..LastState
    /\ base \in 1..LastState /\ copied \in 1..LastState
    /\ mark \in [Slots -> 0..LastState] /\ safe \in 0..LastState
    /\ wpc \in WriterSteps /\ wkind \in {"sync", "plain"}
    /\ left \in SUBSET Readers /\ fails \in 0..MaxFails
    /\ rpc \in [Readers -> ReaderSteps]
    /\ tx \in [Readers -> 0..LastState]
    /\ slot \in [Readers -> {None, 0} \cup Slots]
    /\ of \in [Readers -> Int] /\ now \in [Readers -> Int]
    /\ needed \in [Readers -> [answered : 0..LastState, told : 0..LastState]]
    /\ one \in [Readers -> 0..LastState] /\ two \in [Readers -> 0..LastState]
    /\ broken \in [Readers -> BOOLEAN] /\ faults \in 0..MaxFaults

Init ==
    /\ number = 0 /\ shown = 1 /\ synced = 1 /\ answered = 1 /\ told = 1
    /\ base = 1 /\ copied = 1 /\ mark = [i \in Slots |-> 0]
    /\ safe = 0
    /\ wpc = "idle" /\ wkind = "plain" /\ left = {} /\ fails = 0
    /\ rpc = [r \in Readers |-> "idle"]
    /\ tx = [r \in Readers |-> 0] /\ slot = [r \in Readers |-> None]
    /\ of = [r \in Readers |-> 0] /\ now = [r \in Readers |-> 0]
    /\ needed = [r \in Readers |-> [answered |-> 0, told |-> 0]]
    /\ one = [r \in Readers |-> 0] /\ two = [r \in Readers |-> 0]
    /\ broken = [r \in Readers |-> FALSE] /\ faults = 0

-----------------------------------------------------------------------------
(* The writer. It has the write lock from Write to its return to "idle".   *)

\* BEGIN and the frames of the log, which nobody sees yet. The log is started
\* over if the database has all of it and nobody reads from it (wal.c,
\* walRestartLog).
Write(kind) ==
    /\ wpc = "idle" /\ shown < LastState
    /\ wpc' = "written" /\ wkind' = kind
    /\ base' = IF copied = shown /\ OnLog = {} THEN shown ELSE base
    /\ UNCHANGED <<number, shown, synced, answered, told, copied, mark, safe,
                   left, fails, readers>>

\* COMMIT's fsync(2) of the log, with synchronous=FULL (bedrock's
\* Durability::kSync). A plain commit has none.
Sync ==
    /\ wpc = "written" /\ wkind = "sync" /\ ~BugShowBeforeSync
    /\ wpc' = "synced" /\ synced' = shown + 1
    /\ UNCHANGED <<number, shown, answered, told, logs, wkind, left, fails,
                   readers>>

MaySeeNext == wpc = "synced" \/ (wpc = "written" /\
                  (wkind = "plain" \/ BugShowBeforeSync))

\* The number may also become odd earlier, which costs only the keeping.
Raise ==
    /\ wpc \in {"written", "synced"} /\ ~BugRaiseAfterShow
    /\ IF MaySeeNext
       THEN wpc' = "raised"
       ELSE wpc' = wpc /\ ~Odd(number)
    /\ number' = IF Odd(number) THEN number ELSE number + 1
    /\ UNCHANGED <<shown, synced, answered, told, logs, wkind, left, fails,
                   readers>>

\* The header of the log's index is written (wal.c, walIndexWriteHdr).
Show ==
    /\ wpc = "raised" \/ (BugRaiseAfterShow /\ MaySeeNext)
    /\ shown' = shown + 1 /\ wpc' = "shown"
    /\ UNCHANGED <<number, synced, answered, told, logs, wkind, left, fails,
                   readers>>

\* The commit fails, or its frames cannot be written or synced. Nobody has
\* seen it.
Fail ==
    /\ wpc \in {"written", "synced", "raised"} /\ fails < MaxFails
    /\ fails' = fails + 1 /\ wpc' = "idle"
    /\ synced' = IF synced > shown THEN shown ELSE synced
    /\ number' = IF Odd(number) /\ ~BugNumberLeftOdd
                 THEN number + 1 ELSE number
    /\ UNCHANGED <<shown, answered, told, logs, wkind, left, readers>>

\* The number becomes even as soon as the commit can be seen. A commit that
\* leaves the log long is the event that ends its growth.
AfterShow ==
    /\ wpc = "shown"
    /\ number' = IF BugRaiseAfterShow THEN number + 2
                 ELSE IF BugNumberGoesBack THEN number - 1 ELSE number + 1
    /\ synced' = IF BugShowBeforeSync /\ wkind = "sync" THEN shown ELSE synced
    /\ IF Length < Limit THEN wpc' = "settled" /\ UNCHANGED left
       ELSE IF BugNoVisit THEN wpc' = "copy" /\ UNCHANGED left
       ELSE wpc' = "visit1" /\ left' = Readers
    /\ UNCHANGED <<shown, answered, told, logs, wkind, fails, readers>>

MarksWithout(r) ==
    [i \in Slots |-> IF Holders(i) \subseteq {r} THEN 0 ELSE mark[i]]

EndTransaction(r) ==
    /\ tx' = [tx EXCEPT ![r] = 0] /\ slot' = [slot EXCEPT ![r] = None]
    /\ of' = [of EXCEPT ![r] = 0] /\ broken' = [broken EXCEPT ![r] = FALSE]
    /\ mark' = MarksWithout(r)

\* A visit takes the reader's mutex, so it waits for an answer in progress. A
\* reader that wakes during the visit waits for the mutex.
Visit(r) ==
    /\ wpc \in VisitSteps /\ r \in left
    /\ ~Held(r) \/ BugVisitWithoutMutex
    /\ EndTransaction(r)
    /\ left' = left \ {r}
    /\ UNCHANGED <<number, shown, synced, answered, told, base, copied,
                   safe, wpc, wkind, fails, rpc, now, needed, one, two, faults>>

\* As the trial of step 8 did: who answers is passed over.
SkipBusy(r) ==
    /\ BugVisitSkipsBusy /\ wpc \in VisitSteps /\ r \in left /\ Held(r)
    /\ left' = left \ {r}
    /\ UNCHANGED <<number, shown, synced, answered, told, logs, wpc, wkind,
                   fails, readers>>

Visited ==
    /\ wpc \in VisitSteps /\ left = {}
    /\ IF wpc = "visit1" /\ ~BugVisitedOnce
       THEN wpc' = "visit2" /\ left' = Readers
       ELSE wpc' = (IF wpc = "visit3" THEN "settled" ELSE "copy") /\ left' = {}
    /\ UNCHANGED <<number, shown, synced, answered, told, logs, wkind, fails,
                   readers>>

\* The log is synced. The marks that somebody holds limit the copy (wal.c,
\* walCheckpoint). Who reads without the log stops it.
Copy ==
    /\ wpc = "copy" /\ wpc' = "copying"
    /\ LET held == {mark[i] : i \in {k \in Slots : Holders(k) # {}}}
       IN safe' = IF Holders(0) # {} THEN copied
                  ELSE CHOOSE m \in held \cup {shown} :
                           \A n \in held \cup {shown} : m <= n
    /\ synced' = shown
    /\ UNCHANGED <<number, shown, answered, told, base, copied, mark, wkind,
                   left, fails, readers>>

\* Until here the readers still use the log for what was copied.
Copied ==
    /\ wpc = "copying"
    /\ copied' = Max(copied, safe) /\ safe' = 0
    /\ IF BugNoVisitAfterCopy \/ BugNoVisit
       THEN wpc' = "settled" /\ UNCHANGED left
       ELSE wpc' = "visit3" /\ left' = Readers
    /\ UNCHANGED <<number, shown, synced, answered, told, base, mark, wkind,
                   fails, readers>>

\* The change is answered, or its request was cancelled and nobody hears.
Return ==
    /\ wpc = "settled" /\ wpc' = "idle"
    /\ answered' \in (IF Answers THEN {answered, shown} ELSE {answered})
    /\ UNCHANGED <<number, shown, synced, told, logs, wkind, left, fails,
                   readers>>

-----------------------------------------------------------------------------
(* A reader.                                                               *)

\* The mutex, and then the number.
Start(r) ==
    /\ rpc[r] = "idle"
    /\ rpc' = [rpc EXCEPT ![r] = "begin"]
    /\ now' = [now EXCEPT ![r] = number]
    /\ needed' = [needed EXCEPT ![r] =
                     IF Answers THEN [answered |-> answered, told |-> told]
                     ELSE @]
    /\ UNCHANGED <<number, shown, synced, answered, told, logs, writers, tx,
                   slot, of, one, two, broken, faults>>

MayKeep(r) == tx[r] # 0 /\ of[r] = now[r]

Keep(r) ==
    /\ rpc[r] = "begin" /\ MayKeep(r)
    /\ rpc' = [rpc EXCEPT ![r] = "first"]
    /\ now' = [now EXCEPT ![r] = 0]
    /\ UNCHANGED <<number, shown, synced, answered, told, logs, writers,
                   tx, slot, of, needed, one, two, broken, faults>>

\* The slot of a new transaction (wal.c, walTryBeginRead): none of the log if
\* the database has it all; else one whose mark is the newest state, or that
\* nobody else holds and whose mark it moves there; else the highest mark.
Choices(r) ==
    LET marks == MarksWithout(r)
        newest == {i \in Slots : marks[i] = shown}
        free == {i \in Slots : marks[i] = 0}
        highest == {i \in Slots : \A j \in Slots : marks[j] <= marks[i]}
    IN IF copied = shown THEN {<<0, marks>>}
       ELSE IF newest # {} THEN {<<i, marks>> : i \in newest}
       ELSE IF free # {}
       THEN {<<i, [marks EXCEPT ![i] = shown]>> : i \in free}
       ELSE {<<i, marks>> : i \in highest}

Begin(r) ==
    /\ rpc[r] = "begin" /\ ~MayKeep(r)
    /\ \E choice \in Choices(r) :
           /\ slot' = [slot EXCEPT ![r] = choice[1]]
           /\ mark' = choice[2]
    /\ tx' = [tx EXCEPT ![r] = shown]
    /\ of' = [of EXCEPT ![r] = now[r]] /\ now' = [now EXCEPT ![r] = 0]
    /\ rpc' = [rpc EXCEPT ![r] =
                  IF BugNumberAfterBegin THEN "relabel" ELSE "first"]
    /\ UNCHANGED <<number, shown, synced, answered, told, base, copied, safe,
                   writers, needed, one, two, broken, faults>>

Relabel(r) ==
    /\ rpc[r] = "relabel"
    /\ rpc' = [rpc EXCEPT ![r] = "first"]
    /\ of' = [of EXCEPT ![r] = number]
    /\ UNCHANGED <<number, shown, synced, answered, told, logs, writers,
                   tx, slot, now, needed, one, two, broken, faults>>

\* A statement outside a transaction has one of its own.
Sees(r) == IF tx[r] = 0 THEN shown ELSE tx[r]

First(r) ==
    /\ rpc[r] = "first" /\ ~broken[r]
    /\ rpc' = [rpc EXCEPT ![r] = "second"]
    /\ one' = [one EXCEPT ![r] = IF Answers THEN Sees(r) ELSE 0]
    /\ UNCHANGED <<number, shown, synced, answered, told, logs, writers,
                   tx, slot, of, now, needed, two, broken, faults>>

Second(r) ==
    /\ rpc[r] = "second" /\ ~broken[r]
    /\ rpc' = [rpc EXCEPT ![r] = "reply"]
    /\ two' = [two EXCEPT ![r] = IF Answers THEN Sees(r) ELSE 0]
    /\ UNCHANGED <<number, shown, synced, answered, told, logs, writers,
                   tx, slot, of, now, needed, one, broken, faults>>

Forget(r) ==
    /\ one' = [one EXCEPT ![r] = 0] /\ two' = [two EXCEPT ![r] = 0]
    /\ now' = [now EXCEPT ![r] = 0]
    /\ needed' = [needed EXCEPT ![r] = [answered |-> 0, told |-> 0]]

Reply(r) ==
    /\ rpc[r] = "reply"
    /\ rpc' = [rpc EXCEPT ![r] = "idle"]
    /\ told' = Max(told, two[r])
    /\ IF Odd(of[r]) /\ ~BugKeepsWhileChanging THEN EndTransaction(r)
       ELSE UNCHANGED <<tx, slot, mark, of, broken>>
    /\ Forget(r)
    /\ UNCHANGED <<number, shown, synced, answered, base, copied, safe,
                   writers, faults>>

\* SQLite returns an error: the disk of the cache, or a header that stays half
\* written (SQLITE_PROTOCOL). It is this answer's alone, or the reader asks once
\* more after the writer, with nothing in its hands. SQLITE_BUSY_SNAPSHOT is an
\* error of a transaction that goes on to write, which no reader's does.
Fault(r) ==
    /\ rpc[r] \in {"begin", "first", "second"}
    /\ faults < MaxFaults
    /\ faults' = faults + 1
    /\ IF BugFaultKeepsTransaction
       THEN /\ broken' = [broken EXCEPT ![r] = TRUE]
            /\ UNCHANGED <<tx, slot, mark, of>>
       ELSE EndTransaction(r)
    /\ \/ /\ rpc' = [rpc EXCEPT ![r] = "idle"]
                /\ Forget(r)
       \/ /\ rpc' = [rpc EXCEPT ![r] = "again"]
          /\ one' = [one EXCEPT ![r] = 0] /\ now' = [now EXCEPT ![r] = 0]
          /\ UNCHANGED <<two, needed>>
    /\ UNCHANGED <<number, shown, synced, answered, told, base, copied, safe,
                   writers>>

Again(r) ==
    /\ rpc[r] = "again" /\ wpc = "idle"
    /\ rpc' = [rpc EXCEPT ![r] = "begin"]
    /\ now' = [now EXCEPT ![r] = number]
    /\ UNCHANGED <<number, shown, synced, answered, told, logs, writers, tx,
                   slot, of, needed, one, two, broken, faults>>

-----------------------------------------------------------------------------
WriterGoesOn ==
    \/ Sync \/ Raise \/ Show \/ AfterShow \/ Visited \/ Copy \/ Copied
    \/ Return

ReaderGoesOn(r) ==
    \/ Keep(r) \/ Begin(r) \/ Relabel(r) \/ First(r)
    \/ Second(r) \/ Reply(r) \/ Again(r)

Next ==
    \/ \E kind \in Kinds : Write(kind)
    \/ WriterGoesOn \/ Fail
    \/ \E r \in Readers : Visit(r) \/ SkipBusy(r) \/ Start(r) \/ ReaderGoesOn(r)
                          \/ Fault(r)

Spec == Init /\ [][Next]_vars

\* Who waits for a mutex that is free again and again gets it at last, as
\* absl::Mutex does it.
FairSpec ==
    /\ Spec /\ WF_vars(WriterGoesOn)
    /\ \A r \in Readers : WF_vars(ReaderGoesOn(r)) /\ SF_vars(Visit(r))

Symmetry == Permutations(Readers) \cup Permutations(Slots)

-----------------------------------------------------------------------------
Replying(r) == rpc[r] = "reply"

\* No answer is from before a change that was answered when it was asked for.
NotBeforeAnswered ==
    \A r \in Readers : Replying(r) => two[r] >= needed[r].answered

\* No answer is from before one that another reader, or the same, had given.
NotBeforeTold ==
    \A r \in Readers : Replying(r) => two[r] >= needed[r].told

\* The statements of one request see one state.
OneState == \A r \in Readers : Replying(r) => one[r] = two[r]

\* What a kSync commit shows is on the disk.
SyncedBeforeShown == wpc = "shown" /\ wkind = "sync" => synced >= shown

\* No commit leaves the number so that nobody keeps anything.
NumberRests == wpc = "idle" => ~Odd(number)

\* The log is never longer than what a copy follows.
LogBounded == Length <= Limit

\* After a copy the next write starts the log over: the database has all of it,
\* and nobody reads from it.
LogStartsOver ==
    wpc = "settled" /\ Length >= Limit => copied = shown /\ OnLog = {}

\* An error leaves nothing behind in the reader that failed.
ReaderUsable ==
    \A r \in Readers : rpc[r] \in {"idle", "again"} => ~broken[r]

\* A reader has nothing in its hands while it waits for the writer.
WriterEnds == wpc # "idle" ~> wpc = "idle"
RequestEnds == \A r \in Readers : rpc[r] # "idle" ~> rpc[r] = "idle"

\* Reached: violated where it happens.
KeepUnreached == \A r \in Readers : ~(rpc[r] = "begin" /\ MayKeep(r))
StartOverUnreached == base = 1
SharedOldMarkUnreached ==
    \A r \in Readers : ~(slot[r] \in Slots /\ mark[slot[r]] < tx[r])
=============================================================================
