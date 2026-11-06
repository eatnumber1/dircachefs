\* SPDX-License-Identifier: MIT
------------------------------ MODULE land_lock ------------------------------
(***************************************************************************)
(* Lands queue for main (tools/agents/land.py; F587).                      *)
(*                                                                         *)
(* Several lands run at once, each gating a branch against the main it was *)
(* based on and then fast-forwarding main to it. The presubmit takes ten   *)
(* minutes and more; the land that merges first moves main under every     *)
(* other gated land, which then gates again or is refused. Backus's F579   *)
(* lost three such races and Lamport queues lands by hand (2026-11-06).    *)
(* F549's regate shortens a loss, it does not prevent one.                 *)
(*                                                                         *)
(* THE DESIGN the model stands for (formal/README-land-lock.md):           *)
(*  - a directory under main's .git holds one claim file per land, named   *)
(*    by its ticket (compared as a number), and a file `seq` with the next *)
(*    ticket;                                                              *)
(*  - a land takes its ticket in one critical section under a flock of     *)
(*    `seq.lock` (the section of tools/agents/foreman_session.py, modeled  *)
(*    in formal/foreman_inbox.tla, extracted from queue() into a shared    *)
(*    function that takes the open locked descriptor and leaves it open;   *)
(*    `seq` holds the NEXT ticket): it opens an O_TMPFILE and locks it,    *)
(*    reads `seq`, writes `seq + 1` to a temporary file and renames it     *)
(*    over `seq` (never in place), links the file in as `<ticket>` (the    *)
(*    claim appears whole, already locked; an existing name, EEXIST,       *)
(*    refuses: pc "refused", which the control never reaches) and only    *)
(*    then releases `seq.lock`. An unreadable `seq` refuses. The number    *)
(*    comes from `seq`, never from the files present, so a number is never *)
(*    reused. A land killed inside the section holds no lock; it leaves no *)
(*    claim before the link, a gap in the numbers after the write, and a   *)
(*    whole dead claim after the link and before the close. The steps are  *)
(*    Lock (with the read), WriteSeq, Link; the bugs are "linkBeforeWrite" *)
(*    (link, then write `seq`: a kill between leaves a dead claim k with   *)
(*    seq = k and every later land refuses, NoRefusal),                    *)
(*    "inPlaceSeq" (truncate, then write), "linkAfterUnlock" (release,     *)
(*    then link), "lockAfterLink" (link, then lock the file) and "reuse"   *)
(*    (a number derived from the files, picked and then created);          *)
(*  - a claim is LIVE while a process holds its flock: the land, and after *)
(*    step 5 starts, the merge_lane child that inherits the file          *)
(*    descriptor. The kernel drops the lock when the last holder dies.    *)
(*    A claim whose flock can be taken is dead: whoever takes it unlinks  *)
(*    it (Reap), and two reapers are harmless (unlink of a missing file). *)
(*    No liveness comes from a pid, a pid file or a start time;            *)
(*  - a land proceeds when no live claim has a lower ticket. It waits with *)
(*    a blocking flock on the next lower live claim, which the kernel      *)
(*    wakes on release or death, so there is no polling and no lost       *)
(*    wake-up (the bug "edgeWake" waits on an event instead);              *)
(*  - the claim is removed after merge_lane has exited (Release) by the    *)
(*    land. When the land was killed, merge_lane knows no claims: the exit *)
(*    of the child drops the lock, the claim is dead and a waiter reaps    *)
(*    it (Reap).                                                           *)
(*                                                                         *)
(* Scope says how much of the land the claim covers:                       *)
(*   "345": from the presubmit (step 3) through the merge (step 5). The    *)
(*          land rebases onto main when it enters, so it gates on the main *)
(*          it merges onto;                                                *)
(*   "45":  the check and the merge only (steps 4-5). The presubmit runs  *)
(*          unqueued on the base the land started with, and a land that    *)
(*          enters the queue behind another's merge finds its gate stale.  *)
(*                                                                         *)
(* A land is a branch l. Move is a commit that reaches main outside the    *)
(* lands: russ's own commits, a direct merge_lane run, or a land still    *)
(* running the land.py of before the queue. A land that finds main moved   *)
(* gates again, whatever the scope (F549's regate, F584); that is not a    *)
(* loss to a race. A loss to a race is a stale gate whose base was left by *)
(* another land's merge.                                                   *)
(*                                                                         *)
(* The actions stand for: Lock, WriteSeq, Link = the ticket section (after *)
(* land.py's hand_over returns, which runs after step 1 in every process;  *)
(* an execvp would close a lock taken earlier); Enter = the                *)
(* wait that ends when the claim is the lowest live one; Gate =            *)
(* run_presubmit and run_check; BeginMerge = merge_lane starts as a child  *)
(* of the land (it starts when main is the gated base); FinishMerge = it   *)
(* moves main by `git merge --ff-only` and exits, MergeRefused if main     *)
(* moved since it started (a live land goes back to gated and regates,    *)
(* which today's land.py does not do, lines 512-515; a refused merge of a   *)
(* killed land ends with the child, its claim dead); Release = the claim   *)
(* is unlinked; Stale = the                                                *)
(* refusal of step 4 or 5 that F549/F584 turn into a regate; Fail = a red  *)
(* presubmit, a conflict or uncarried verdicts: the                        *)
(* land removes its own claim and ends (not in the fairness set: a stuck   *)
(* land is not made to fail); Die = a killed land (its claim               *)
(* stays, its flock is gone unless the merge child holds it); Reap = a     *)
(* waiter unlinks a dead claim.                                            *)
(*                                                                         *)
(* NeverReused: no number is linked twice. MutualExclusion: at most one   *)
(* process group holds the queue. Fifo: the                                *)
(* holder has the lowest live ticket. NoStaleMerge: what merged was gated  *)
(* on the main it merged onto; it comes from merge_lane's fast-forward     *)
(* check, not from the lock (the bug noFFCheck). NoRaceLoss: no gate went  *)
(* stale because another land merged. Termination: every land ends merged *)
(* and released, failed or dead. It assumes no live holder hangs: land.py  *)
(* has no timeout, and the way out is that someone kills the land (Die),   *)
(* which the claim list shows; and it assumes at most MaxMoves outside     *)
(* moves, which bound the regates. The bugs are in the cfgs of             *)
(* known_bugs/land_lock_*.cfg.                                             *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS
    Lands,       \* the branches that land
    MaxMoves,    \* how often main moves besides the lands' own merges
    MaxDeaths,   \* how many lands are killed
    MaxFails,    \* how many lands end by a failure of their own
    Scope,       \* "345" or "45"
    \* "none", or the code that is not there:
    \*   "noLock":      a land enters whatever the queue holds;
    \*   "lifo":        the newest claim enters, not the oldest;
    \*   "neverDead":   a dead land's claim blocks the queue for good;
    \*   "reuse":       the ticket is the highest file plus one, picked and
    \*                  then created in two steps, so a number comes back;
    \*   "pidLiveness": the claim is live while the land's process is, so a
    \*                  killed land's merge child holds nothing;
    \*   "releaseEarly": the claim goes when merge_lane starts, not when it
    \*                  has exited;
    \*   "edgeWake":    a waiter sleeps until an event of a release, and a
    \*                  release between its look and its sleep is lost;
    \*   "noFFCheck":   merge_lane merges without the fast-forward check;
    \*   "inPlaceSeq":  `seq` is truncated and then written in place, so a
    \*                  land killed between leaves it empty and the numbers
    \*                  start again;
    \*   "linkAfterUnlock": the claim is linked after seq.lock is released;
    \*   "lockAfterLink":  the claim is linked, then locked, so it looks dead
    \*                  for a moment.
    Bug

VARIABLES
    main,        \* main's tip, as a count of commits
    moves,       \* how often main moved on its own
    landMerges,  \* how many lands merged
    deaths,      \* how many lands were killed
    fails,       \* how many lands failed
    pc,          \* [Lands -> {"idle", "picked", "queued", "gating", "gated",
                 \*            "merging", "merged", "failed", "dead"}]
    ticket,      \* [Lands -> Nat]: the claim's number, 0 without a claim
    next,        \* the contents of `seq`: the next ticket
    pick,        \* [Lands -> Nat]: the number a land picked (bug "reuse")
    base,        \* [Lands -> Nat]: the main the branch is based on
    baseMerges,  \* [Lands -> Nat]: landMerges when the base was taken
    gatedOn,     \* [Lands -> Nat]: the main the gate passed on
    raced,       \* [Lands -> BOOLEAN]: a gate went stale for another's merge
    killed,      \* [Lands -> BOOLEAN]: the land's process was killed
    mergedOn,    \* [Lands -> Nat]: the main the fast-forward moved (0 before)
    waited,      \* [Lands -> BOOLEAN]: the land queued behind a holder
    wake,        \* [Lands -> {"awake", "looked", "asleep"}] (bug "edgeWake")
    hist         \* [set |-> numbers linked so far, bad |-> linked twice]

vars == <<main, moves, landMerges, deaths, fails, pc, ticket, next, pick, base,
          baseMerges, gatedOn, raced, killed, mergedOn, waited, wake, hist>>

Pcs == {"idle", "picked", "sec1", "sec1t", "sec1l", "sec2", "sec3", "linked",
        "queued", "refused", "gating", "gated", "merging", "merged", "failed",
        "dead"}

\* The land holds seq.lock (the ticket section, before the unlock).
InSection(l) == pc[l] \in {"sec1", "sec1t", "sec1l", "sec2"}
SectionHeld == \E m \in Lands : InSection(m)

\* The land has ended; a dead land's claim may still stand.
Done(l) ==
    \/ pc[l] \in {"failed", "refused", "dead"}
    \/ pc[l] = "merged" /\ (ticket[l] = 0 \/ killed[l])

\* The claim is live: a process holds its flock. A land killed during step 5
\* still has its merge child holding it, unless liveness comes from the pid.
LiveClaim(m) ==
    /\ ticket[m] > 0
    /\ IF Bug = "neverDead" THEN TRUE
       ELSE IF Bug = "pidLiveness" THEN ~killed[m]
       ELSE /\ pc[m] # "dead"
            \* the child of a killed land has exited
            /\ ~(pc[m] = "merged" /\ killed[m])
            \* the claim is linked and not yet locked (bug "lockAfterLink")
            /\ ~(pc[m] = "linked")

\* The land holds the queue: it gates, or merge_lane runs for it.
Holds(l) ==
    /\ ticket[l] > 0
    /\ pc[l] \in {"gating", "gated", "merging", "merged"}
    \* a killed land's child has exited
    /\ ~(pc[l] = "merged" /\ killed[l])

\* No live claim stands in front of l.
Lowest(l) == \A m \in Lands \ {l} : ~LiveClaim(m) \/ ticket[m] > ticket[l]

Newest(l) ==
    /\ \A m \in Lands \ {l} : ~Holds(m) \/ pc[m] = "dead"
    /\ \A m \in Lands \ {l} : ~LiveClaim(m) \/ ticket[m] < ticket[l]

CanEnter(l) ==
    CASE Bug = "noLock" -> TRUE
      [] Bug = "lifo" -> Newest(l)
      [] OTHER -> Lowest(l)

\* The most recent number among the claim files present (0 if none).
Highest == LET present == {ticket[m] : m \in Lands}
           IN CHOOSE n \in present : \A k \in present : k <= n

TypeOK ==
    /\ main \in Nat
    /\ moves \in 0..MaxMoves
    /\ landMerges \in Nat
    /\ deaths \in 0..MaxDeaths
    /\ fails \in 0..MaxFails
    /\ pc \in [Lands -> Pcs]
    /\ ticket \in [Lands -> Nat]
    /\ next \in Nat
    /\ pick \in [Lands -> Nat]
    /\ base \in [Lands -> Nat]
    /\ baseMerges \in [Lands -> Nat]
    /\ gatedOn \in [Lands -> Nat]
    /\ raced \in [Lands -> BOOLEAN]
    /\ killed \in [Lands -> BOOLEAN]
    /\ mergedOn \in [Lands -> Nat]
    /\ waited \in [Lands -> BOOLEAN]
    /\ wake \in [Lands -> {"awake", "looked", "asleep"}]
    /\ hist.set \subseteq Nat /\ hist.bad \in BOOLEAN

Init ==
    /\ main = 0
    /\ moves = 0
    /\ landMerges = 0
    /\ deaths = 0
    /\ fails = 0
    /\ pc = [l \in Lands |-> "idle"]
    /\ ticket = [l \in Lands |-> 0]
    /\ next = 1
    /\ pick = [l \in Lands |-> 0]
    /\ base = [l \in Lands |-> 0]
    /\ baseMerges = [l \in Lands |-> 0]
    /\ gatedOn = [l \in Lands |-> 0]
    /\ raced = [l \in Lands |-> FALSE]
    /\ killed = [l \in Lands |-> FALSE]
    /\ mergedOn = [l \in Lands |-> 0]
    /\ waited = [l \in Lands |-> FALSE]
    /\ wake = [l \in Lands |-> "awake"]
    /\ hist = [set |-> {}, bad |-> FALSE]

\* Another commit reaches main.
Move ==
    /\ moves < MaxMoves
    /\ moves' = moves + 1
    /\ main' = main + 1
    /\ UNCHANGED <<hist, landMerges, deaths, fails, pc, ticket, next, pick,
                   base, baseMerges, gatedOn, raced, killed, mergedOn, waited,
                   wake>>

\* Release wakes the waiters that sleep on an event (bug "edgeWake").
WakeAll ==
    wake' = [m \in Lands |-> IF wake[m] = "asleep" THEN "awake" ELSE wake[m]]

\* A number is linked; hist remembers it (NeverReused).
Record(n) ==
    hist' = [set |-> hist.set \cup {n}, bad |-> hist.bad \/ n \in hist.set]

\* A land that takes a claim: the ticket section (in "345"), or the end of
\* the unqueued presubmit (in "45", see Gate).
TakeTicket(l) ==
    /\ ticket' = [ticket EXCEPT ![l] = next]
    /\ next' = next + 1
    /\ waited' = [waited EXCEPT ![l] = \E m \in Lands \ {l} : Holds(m)]
    /\ Record(next)

\* land starts. In "345" it takes a ticket and waits; in "45" it gates on
\* the main it finds, with no claim.
Start(l) ==
    /\ pc[l] = "idle"
    /\ Scope = "45"
    /\ pc' = [pc EXCEPT ![l] = "gating"]
    /\ base' = [base EXCEPT ![l] = main]
    /\ baseMerges' = [baseMerges EXCEPT ![l] = landMerges]
    /\ UNCHANGED <<hist, ticket, next, waited, main, moves, landMerges,
                   deaths, fails, pick, gatedOn, raced, killed, wake,
                   mergedOn>>

\* The ticket section of Scope "345", in steps. Lock: seq.lock is taken (one
\* holder; the kernel drops it if the holder dies) and `seq` is read.
Lock(l) ==
    /\ pc[l] = "idle"
    /\ Scope = "345"
    /\ Bug # "reuse"
    /\ ~SectionHeld
    /\ pc' = [pc EXCEPT ![l] = "sec1"]
    /\ pick' = [pick EXCEPT ![l] = next]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, ticket, next,
                   base, baseMerges, gatedOn, raced, killed, mergedOn, waited,
                   wake>>

\* Bug "inPlaceSeq": `seq` is truncated first; read as empty it counts from 1.
Truncate(l) ==
    /\ Bug = "inPlaceSeq"
    /\ pc[l] = "sec1"
    /\ pc' = [pc EXCEPT ![l] = "sec1t"]
    /\ next' = 1
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, ticket, pick,
                   base, baseMerges, gatedOn, raced, killed, mergedOn, waited,
                   wake>>

\* `seq + 1` is written: a temporary file renamed over `seq`, one step (in the
\* bug, the write that follows the truncate).
WriteSeq(l) ==
    /\ \/ pc[l] = "sec1" /\ Bug \notin {"inPlaceSeq", "linkBeforeWrite"}
       \/ pc[l] = "sec1t"
       \/ pc[l] = "sec1l"
    /\ pc' = [pc EXCEPT ![l] = IF pc[l] = "sec1l" THEN "queued" ELSE "sec2"]
    /\ next' = pick[l] + 1
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, ticket, pick,
                   base, baseMerges, gatedOn, raced, killed, mergedOn, waited,
                   wake>>

\* The claim is linked under the number read, and seq.lock released. EEXIST
\* refuses: the land fails. Bug "linkAfterUnlock": the lock goes first (sec3
\* then links). Bug "lockAfterLink": the claim is linked but not yet locked.
Link(l) ==
    /\ \/ pc[l] = "sec2" /\ Bug # "linkAfterUnlock"
       \/ pc[l] = "sec3"
    /\ IF \E m \in Lands : ticket[m] = pick[l]
         THEN /\ pc' = [pc EXCEPT ![l] = "refused"]
              /\ UNCHANGED <<hist, ticket, waited>>
         ELSE /\ pc' = [pc EXCEPT ![l] = IF Bug = "lockAfterLink"
                                           THEN "linked" ELSE "queued"]
              /\ ticket' = [ticket EXCEPT ![l] = pick[l]]
              /\ waited' = [waited EXCEPT ![l] =
                                \E m \in Lands \ {l} : Holds(m)]
              /\ Record(pick[l])
    /\ UNCHANGED <<main, moves, landMerges, deaths, fails, next, pick, base,
                   baseMerges, gatedOn, raced, killed, mergedOn, wake>>

\* Bug "linkBeforeWrite": the claim is linked before `seq` is written (WriteSeq
\* follows from sec1l). A kill in between leaves a dead claim k with seq = k;
\* every later land reads k and refuses on EEXIST.
LinkEarly(l) ==
    /\ Bug = "linkBeforeWrite"
    /\ pc[l] = "sec1"
    /\ IF \E m \in Lands : ticket[m] = pick[l]
         THEN /\ pc' = [pc EXCEPT ![l] = "refused"]
              /\ UNCHANGED <<hist, ticket, waited>>
         ELSE /\ pc' = [pc EXCEPT ![l] = "sec1l"]
              /\ ticket' = [ticket EXCEPT ![l] = pick[l]]
              /\ waited' = [waited EXCEPT ![l] =
                                \E m \in Lands \ {l} : Holds(m)]
              /\ Record(pick[l])
    /\ UNCHANGED <<main, moves, landMerges, deaths, fails, next, pick, base,
                   baseMerges, gatedOn, raced, killed, mergedOn, wake>>

\* Bug "linkAfterUnlock": seq.lock goes before the link.
Unlock(l) ==
    /\ Bug = "linkAfterUnlock"
    /\ pc[l] = "sec2"
    /\ pc' = [pc EXCEPT ![l] = "sec3"]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, ticket, next,
                   pick, base, baseMerges, gatedOn, raced, killed, mergedOn,
                   waited, wake>>

\* Bug "lockAfterLink": the claim is locked after it was linked.
LockLate(l) ==
    /\ pc[l] = "linked"
    /\ pc' = [pc EXCEPT ![l] = "queued"]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, ticket, next,
                   pick, base, baseMerges, gatedOn, raced, killed, mergedOn,
                   waited, wake>>

\* Bug "reuse": the land reads the directory and picks the highest number
\* plus one; the claim is created later, and fails if the number is taken.
StartPick(l) ==
    /\ Bug = "reuse"
    /\ Scope = "345"
    /\ pc[l] = "idle"
    /\ pc' = [pc EXCEPT ![l] = "picked"]
    /\ pick' = [pick EXCEPT ![l] = Highest + 1]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, ticket, next,
                   base, baseMerges, gatedOn, raced, killed, mergedOn, waited,
                   wake>>

StartCreate(l) ==
    /\ Bug = "reuse"
    /\ pc[l] = "picked"
    /\ IF \E m \in Lands : ticket[m] = pick[l]
         THEN /\ pc' = [pc EXCEPT ![l] = "idle"]
              /\ UNCHANGED <<hist, ticket, waited>>
         ELSE /\ pc' = [pc EXCEPT ![l] = "queued"]
              /\ ticket' = [ticket EXCEPT ![l] = pick[l]]
              /\ waited' = [waited EXCEPT ![l] =
                                \E m \in Lands \ {l} : Holds(m)]
              /\ Record(pick[l])
    /\ UNCHANGED <<main, moves, landMerges, deaths, fails, next, pick,
                   base, baseMerges, gatedOn, raced, killed, mergedOn, wake>>

\* The claim is the first in the queue: in "345" the land rebases onto main
\* and gates; in "45" it holds the queue for the check and the merge. With
\* the bug "edgeWake" the land must also have been woken.
Enter(l) ==
    /\ pc[l] = "queued"
    /\ CanEnter(l)
    /\ Bug = "edgeWake" => wake[l] = "awake"
    /\ IF Scope = "345"
         THEN /\ pc' = [pc EXCEPT ![l] = "gating"]
              /\ base' = [base EXCEPT ![l] = main]
              /\ baseMerges' = [baseMerges EXCEPT ![l] = landMerges]
              /\ UNCHANGED gatedOn
         ELSE /\ pc' = [pc EXCEPT ![l] = "gated"]
              /\ UNCHANGED <<hist, base, baseMerges, gatedOn>>
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, ticket, next,
                   pick, raced, killed, mergedOn, waited, wake>>

\* Bug "edgeWake": the land looks at the queue and sees a live claim in
\* front, then goes to sleep until an event of a release. The look and the
\* sleep are two steps.
Look(l) ==
    /\ Bug = "edgeWake"
    /\ pc[l] = "queued"
    /\ wake[l] = "awake"
    /\ ~Lowest(l)
    /\ wake' = [wake EXCEPT ![l] = "looked"]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, pc, ticket,
                   next, pick, base, baseMerges, gatedOn, raced, killed,
                   mergedOn, waited>>

Sleep(l) ==
    /\ Bug = "edgeWake"
    /\ wake[l] = "looked"
    /\ wake' = [wake EXCEPT ![l] = "asleep"]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, pc, ticket,
                   next, pick, base, baseMerges, gatedOn, raced, killed,
                   mergedOn, waited>>

\* The presubmit and the check pass on the base. In "45" the presubmit has
\* run without the queue, and the land takes a ticket for the check.
Gate(l) ==
    /\ pc[l] = "gating"
    /\ IF Scope = "345"
         THEN /\ pc' = [pc EXCEPT ![l] = "gated"]
              /\ UNCHANGED <<hist, ticket, next, waited>>
         ELSE /\ pc' = [pc EXCEPT ![l] = "queued"]
              /\ TakeTicket(l)
    /\ gatedOn' = [gatedOn EXCEPT ![l] = base[l]]
    /\ UNCHANGED <<main, moves, landMerges, deaths, fails, pick, base,
                   baseMerges, raced, killed, wake, mergedOn>>

\* merge_lane starts. It fast-forwards main only if main is the gated base
\* (merge_lane's own check; absent in the bug "noFFCheck"). It runs as a
\* child of the land and inherits the claim's lock. Released early, the
\* claim goes now (bug "releaseEarly").
BeginMerge(l) ==
    /\ pc[l] = "gated"
    /\ Bug = "noFFCheck" \/ gatedOn[l] = main
    /\ pc' = [pc EXCEPT ![l] = "merging"]
    /\ ticket' = [ticket EXCEPT ![l] =
                    IF Bug = "releaseEarly" THEN 0 ELSE ticket[l]]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, next, pick,
                   base, baseMerges, gatedOn, raced, killed, mergedOn, waited,
                   wake>>

\* merge_lane exits after it moved main. Whether the land is alive or was
\* killed meanwhile, the child runs to its end.
FinishMerge(l) ==
    /\ pc[l] = "merging"
    /\ Bug = "noFFCheck" \/ gatedOn[l] = main
    /\ pc' = [pc EXCEPT ![l] = "merged"]
    /\ mergedOn' = [mergedOn EXCEPT ![l] = main]
    /\ main' = main + 1
    /\ landMerges' = landMerges + 1
    /\ UNCHANGED <<hist, moves, deaths, fails, ticket, next, pick, base,
                   baseMerges, gatedOn, raced, killed, waited, wake>>

\* merge_lane's `git merge --ff-only` refuses: main moved since the gate. A
\* live land goes back to its gated state and rebases again (Stale): that is a
\* choice the code must make, since today land.py fails on a refusal
\* (land.py:512-515) and does not regate. A killed land's child exits and
\* its claim is dead.
MergeRefused(l) ==
    /\ pc[l] = "merging"
    /\ Bug # "noFFCheck"
    /\ gatedOn[l] # main
    /\ pc' = [pc EXCEPT ![l] = IF killed[l] THEN "dead" ELSE "gated"]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, ticket, next,
                   pick, base, baseMerges, gatedOn, raced, killed, mergedOn,
                   waited, wake>>

\* The claim is unlinked once merge_lane has exited, by the land. A killed
\* land's claim is dead once the child exited and is reaped (Reap).
Release(l) ==
    /\ pc[l] = "merged"
    /\ ~killed[l]
    /\ ticket[l] > 0
    /\ ticket' = [ticket EXCEPT ![l] = 0]
    /\ WakeAll
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, pc, next,
                   pick, base, baseMerges, gatedOn, raced, killed, mergedOn,
                   waited>>

\* Main moved past the gated base: the land rebases onto it and gates again
\* (F549, F584). In "345" it keeps its claim; in "45" it leaves the queue,
\* since the presubmit runs outside it. The pass is lost to a race when
\* another land merged since the base was taken.
Stale(l) ==
    /\ pc[l] = "gated"
    /\ gatedOn[l] # main
    /\ pc' = [pc EXCEPT ![l] = "gating"]
    /\ base' = [base EXCEPT ![l] = main]
    /\ baseMerges' = [baseMerges EXCEPT ![l] = landMerges]
    /\ raced' = [raced EXCEPT ![l] = raced[l] \/ baseMerges[l] # landMerges]
    /\ ticket' = [ticket EXCEPT ![l] = IF Scope = "345" THEN ticket[l] ELSE 0]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, next, pick,
                   gatedOn, killed, mergedOn, waited, wake>>

\* A live land ends by a failure of its own (a red presubmit, a conflict,
\* verdicts that do not carry): it unlinks its claim.
Fail(l) ==
    /\ pc[l] \in {"queued", "gating", "gated"}
    /\ fails < MaxFails
    /\ fails' = fails + 1
    /\ pc' = [pc EXCEPT ![l] = "failed"]
    /\ ticket' = [ticket EXCEPT ![l] = 0]
    /\ WakeAll
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, next, pick, base,
                   baseMerges, gatedOn, raced, killed, mergedOn, waited>>

\* A land is killed. Before merge_lane starts its claim stays and its flock
\* is gone. While merge_lane runs, the child goes on and keeps the lock until
\* it exits (only the land's process died, which the flag records).
\* A land cannot die in "merged" before its Release in a way that matters: it
\* would be Release plus Reap. Killed in the ticket section it holds no lock
\* and no claim, or in the bug a claim not yet locked, and `seq` is as the
\* last step left it.
Die(l) ==
    /\ pc[l] \in {"idle", "picked", "sec1", "sec1t", "sec1l", "sec2", "sec3",
                  "linked", "queued", "gating", "gated", "merging"}
    /\ deaths < MaxDeaths
    /\ deaths' = deaths + 1
    /\ killed' = [killed EXCEPT ![l] = TRUE]
    /\ pc' = [pc EXCEPT ![l] = IF pc[l] = "merging" THEN "merging" ELSE "dead"]
    /\ UNCHANGED <<hist, main, moves, landMerges, fails, ticket, next, pick,
                   base, baseMerges, gatedOn, raced, mergedOn, waited, wake>>

\* A waiter takes the flock of a dead claim and unlinks it.
Reap(m) ==
    /\ Bug # "neverDead"
    /\ \/ pc[m] = "dead"
       \/ pc[m] = "merged" /\ killed[m]
    /\ ticket[m] > 0
    /\ ticket' = [ticket EXCEPT ![m] = 0]
    /\ UNCHANGED <<hist, main, moves, landMerges, deaths, fails, pc, next,
                   pick, base, baseMerges, gatedOn, raced, killed, mergedOn,
                   waited, wake>>

Steps(l) ==
    Start(l) \/ Lock(l) \/ Truncate(l) \/ WriteSeq(l) \/ Link(l) \/ Unlock(l)
    \/ LinkEarly(l)
    \/ LockLate(l) \/ StartPick(l) \/ StartCreate(l) \/ Enter(l) \/ Look(l)
    \/ Sleep(l) \/ Gate(l) \/ BeginMerge(l) \/ FinishMerge(l)
    \/ MergeRefused(l) \/ Release(l)
    \/ Stale(l)

Next ==
    \/ Move
    \/ \E l \in Lands : Steps(l) \/ Fail(l) \/ Die(l) \/ Reap(l)

Spec == Init /\ [][Next]_vars
\* Weak fairness per land, for its own steps (not Fail, Die or Reap: a stuck
\* land is not made to fail). Move is bounded.
FairSpec == Spec /\ \A l \in Lands : WF_vars(Steps(l))

\* At most one process group holds the queue.
MutualExclusion == Cardinality({l \in Lands : Holds(l)}) <= 1

\* The holder has the lowest live ticket: first come, first served.
Fifo ==
    \A l \in Lands : Holds(l) =>
        \A m \in Lands \ {l} : ~LiveClaim(m) \/ ticket[m] > ticket[l]

\* A number is linked once.
NeverReused == ~hist.bad

\* No land is refused (EEXIST, an unreadable seq): in the design the section
\* never meets one. A refusal ends the land, which Termination counts as done,
\* so a queue wedged by refusals is seen only here.
NoRefusal == \A l \in Lands : pc[l] # "refused"

\* What merged was gated on the main it merged onto. This is merge_lane's
\* fast-forward check at work, not the lock's.
NoStaleMerge ==
    \A l \in Lands : pc[l] = "merged" => gatedOn[l] = mergedOn[l]

\* No gate was lost to another land's merge.
NoRaceLoss == \A l \in Lands : ~raced[l]

\* Witnesses, expected violated: a land merges after waiting behind another
\* (the queue passes work on), and a land holds the queue while a dead land's
\* claim of a lower ticket stands (it was taken over).
ReachWaitedMerge == ~\E l \in Lands : pc[l] = "merged" /\ waited[l]
ReachTakeover ==
    ~\E l \in Lands : Holds(l) /\ \E m \in Lands :
        pc[m] = "dead" /\ ticket[m] > 0 /\ ticket[m] < ticket[l]

Termination == <>(\A l \in Lands : Done(l))
=============================================================================
