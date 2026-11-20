\* SPDX-License-Identifier: MIT
------------------------------ MODULE merge_queue ------------------------------
(***************************************************************************)
(* A merge queue that tests queued branches together (F1080; the design,  *)
(* its mapping to tools/agents/land.py and what is left out are in         *)
(* formal/README-merge_queue.md). It is written before the code.           *)
(*                                                                         *)
(* Today a land runs its presubmit outside the lock and regates under it   *)
(* when main moved, so main moving forces a rebase and a rerun per branch. *)
(* In the queue, branches                                                  *)
(* that passed review wait in order. The queue tests a BATCH, the head k   *)
(* branches merged onto the current main as one tree, and when it passes  *)
(* it lands the whole batch by fast-forwarding main to exactly the tested  *)
(* tree: no rebase after the test. A failing batch of more than one is     *)
(* split (the head half is tested next); a failing batch of one is the     *)
(* failing branch, which goes back to its author (ejected). Anyone else    *)
(* moving main (Move: russ's own commits, a direct merge_lane run) leaves  *)
(* the test in flight on a main that is gone: its tree is no longer main's *)
(* child, and the batch is tested again on the new main (Invalidate, or    *)
(* Apply when the result comes first), never landed.                       *)
(*                                                                         *)
(* A test is a run (StartTest) of the tree base \o batch; its run goes on  *)
(* when the queue stops waiting for it (a bazel test is not killed), and   *)
(* its result arrives later (Finish) and is applied or dropped (Apply). A  *)
(* run is named by its batch and its base, so two runs of one batch on one *)
(* base are one record: after a Restart the old run answers the new test   *)
(* of the same batch on the same main, which is safe (same tree). Runs     *)
(* may overlap in time: a dropped run goes on beside a new test.           *)
(* A tree passes when it holds no bad branch (Bad): a bad branch fails     *)
(* every test it is part of, and nothing else fails.                       *)
(*                                                                         *)
(* The actions stand for the queue runner to be built in land.py          *)
(* (formal/README-merge_queue.md, "From the model to land.py"): Enqueue = *)
(* a branch whose review passed joins the queue; StartTest = the runner    *)
(* merges the head batch onto main's tip in a scratch checkout and starts  *)
(* the presubmit on it; Finish = the presubmit's exit status; Apply = the  *)
(* runner reads it: on a pass `git merge --ff-only` to the tested commit,  *)
(* on a failure the split or the ejection; Invalidate = the runner's fetch *)
(* sees main moved and stops waiting for the run; Move = a commit that     *)
(* reaches main outside the queue.                                         *)
(*                                                                         *)
(* LandsTested: the queue only moves main to a tree that passed a test, by *)
(* fast-forward from exactly the main it was tested on (a Move is not the  *)
(* queue's). BadNeverLands:                                                *)
(* no bad branch is on main. NoStaleApply: no test result is applied to a *)
(* main other than the one it was tested on. GoodLands, BadEjected: under *)
(* weak fairness of the queue's steps (Move is bounded and not fair) every *)
(* good branch lands and every bad one is ejected.                         *)
(*                                                                         *)
(* Bug says which code is not there (each fails one property; the cfgs of  *)
(* known_bugs/merge_queue_*.cfg, control MC_merge_queue.cfg):              *)
(*   "noRetest":   the queue does not notice main moved; a pass of a test  *)
(*                 on the old main lands by rebasing the batch onto the    *)
(*                 new one, a rebase after the test with no regate         *)
(*                 (LandsTested);                                          *)
(*   "stalePass":  a result is matched to the test in flight by its batch  *)
(*                 alone, so the pass of a run on an older main lands the  *)
(*                 retest of that batch on the new main (NoStaleApply);    *)
(*   "ejectBatch": a failing batch goes back to its authors whole, with no *)
(*                 split (GoodLands);                                      *)
(*   "noSplit":    a failing batch is tested again whole, so a bad branch  *)
(*                 in a batch of two or more is never found (BadEjected);  *)
(*   "halfLandsWhole": after a split, the pass of the head half lands the  *)
(*                 whole batch from before the split (BadNeverLands).      *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Branches,   \* the branches that pass review and join the queue
    Bad,        \* the branches that fail every test they are part of
    BatchSize,  \* the most branches one test holds
    MaxMoves,   \* how often main moves outside the queue
    Bug         \* "none", "noRetest", "stalePass", "ejectBatch", "noSplit",
                \* "halfLandsWhole"

\* The commit a move outside the queue puts on main.
Outside == "outside"

ASSUME Bad \subseteq Branches
ASSUME Outside \notin Branches
ASSUME BatchSize \in Nat \ {0}
ASSUME MaxMoves \in Nat
ASSUME Bug \in {"none", "noRetest", "stalePass", "ejectBatch", "noSplit",
                 "halfLandsWhole"}

VARIABLES
    main,       \* main's history: the landed branches and outside commits
    moves,      \* how often main moved outside the queue
    st,         \* st[b]: "new", "waiting", "testing", "landed", "ejected"
    queue,      \* the waiting and testing branches, in order; the batch is
                \* its head
    limit,      \* the most branches the next test holds (halved by a split)
    cur,        \* the test in flight: [batch, base], or NoTest
    runs,       \* the runs not yet applied: [batch, base, state], state
                \* "running", "pass" or "fail"
    passed,     \* ghost: the [base, tree] pairs a run passed on
    untested,   \* ghost: main became a tree not tested on the main it left
    stale,      \* ghost: a result was applied to a main it was not run on
    batchLand,  \* ghost witness: a batch of two or more landed
    retestLand, \* ghost witness: a batch landed after a move dropped its test
    splitLand,  \* ghost witness: a batch landed after a split
    dropped,    \* ghost: the batches whose test a move of main dropped
    restarts    \* how often the runner was killed and started again

vars == <<main, moves, st, queue, limit, cur, runs, passed, untested, stale,
          batchLand, retestLand, splitLand, dropped, restarts>>

NoTest == [batch |-> <<>>, base |-> <<>>]
Testing == cur # NoTest

States == {"new", "waiting", "testing", "landed", "ejected"}

Elems(s) == {s[i] : i \in 1..Len(s)}

\* The tree a run tests: the batch merged onto the base, one branch after
\* another.
Tree(r) == r.base \o r.batch

Passes(r) == Elems(Tree(r)) \cap Bad = {}

Min(a, b) == IF a < b THEN a ELSE b

\* The commits a history can hold, for TypeOK.
Commits == Branches \cup {Outside}

TypeOK ==
    /\ main \in Seq(Commits)
    /\ moves \in 0..MaxMoves
    /\ st \in [Branches -> States]
    /\ queue \in Seq(Branches)
    /\ limit \in 1..BatchSize
    /\ cur.batch \in Seq(Branches) /\ cur.base \in Seq(Commits)
    /\ \A r \in runs : r.state \in {"running", "pass", "fail"}
    /\ untested \in BOOLEAN /\ stale \in BOOLEAN
    /\ batchLand \in BOOLEAN /\ retestLand \in BOOLEAN
    /\ splitLand \in BOOLEAN /\ \A d \in dropped : d \in Seq(Branches)
    /\ restarts \in 0..1

Init ==
    /\ main = <<>>
    /\ moves = 0
    /\ st = [b \in Branches |-> "new"]
    /\ queue = <<>>
    /\ limit = BatchSize
    /\ cur = NoTest
    /\ runs = {}
    /\ passed = {}
    /\ untested = FALSE
    /\ stale = FALSE
    /\ batchLand = FALSE
    /\ retestLand = FALSE
    /\ splitLand = FALSE
    /\ dropped = {}
    /\ restarts = 0

Ghosts == <<passed, untested, stale, batchLand, retestLand, splitLand,
            dropped, restarts>>

\* A commit reaches main outside the queue.
Move ==
    /\ moves < MaxMoves
    /\ moves' = moves + 1
    /\ main' = Append(main, Outside)
    /\ UNCHANGED <<st, queue, limit, cur, runs>>
    /\ UNCHANGED Ghosts

\* A branch whose review passed joins the end of the queue.
Enqueue(b) ==
    /\ st[b] = "new"
    /\ st' = [st EXCEPT ![b] = "waiting"]
    /\ queue' = Append(queue, b)
    /\ UNCHANGED <<main, moves, limit, cur, runs>>
    /\ UNCHANGED Ghosts

\* The head batch, merged onto main's tip as one tree, starts its run.
StartTest ==
    /\ ~Testing
    /\ queue # <<>>
    /\ LET k == Min(limit, Len(queue))
           batch == SubSeq(queue, 1, k)
       IN /\ cur' = [batch |-> batch, base |-> main]
          /\ runs' = runs \cup {[batch |-> batch, base |-> main,
                                 state |-> "running"]}
          /\ st' = [b \in Branches |->
                      IF b \in Elems(batch) THEN "testing" ELSE st[b]]
    /\ UNCHANGED <<main, moves, queue, limit>>
    /\ UNCHANGED Ghosts

\* The batch goes back to waiting at the head of the queue, untested.
Requeue ==
    st' = [b \in Branches |->
             IF b \in Elems(cur.batch) THEN "waiting" ELSE st[b]]

\* A run ends: it passes when its tree holds no bad branch.
Finish(r) ==
    /\ r \in runs
    /\ r.state = "running"
    /\ runs' = (runs \ {r}) \cup
               {[r EXCEPT !.state = IF Passes(r) THEN "pass" ELSE "fail"]}
    /\ passed' = IF Passes(r)
                   THEN passed \cup {[base |-> r.base, tree |-> Tree(r)]}
                   ELSE passed
    /\ UNCHANGED <<main, moves, st, queue, limit, cur, untested, stale,
                   batchLand, retestLand, splitLand, dropped, restarts>>

\* Main moved under the test in flight: its tree is no longer main's child.
\* The queue stops waiting for the run (which goes on) and the batch is
\* tested again on the new main. Absent in the bug "noRetest".
Invalidate ==
    /\ Bug # "noRetest"
    /\ Testing
    /\ cur.base # main
    /\ cur' = NoTest
    /\ Requeue
    /\ dropped' = dropped \cup {cur.batch}
    /\ UNCHANGED <<main, moves, queue, limit, runs, passed, untested, stale,
                   batchLand, retestLand, splitLand, restarts>>

\* The result is the current test's: the same batch on the same base. Bug
\* "stalePass" compares the batch alone.
Matches(r) ==
    /\ Testing
    /\ r.batch = cur.batch
    /\ Bug = "stalePass" \/ r.base = cur.base

\* A pass lands the batch. In the design main is the tested base (Apply's
\* guard), and the fast-forward makes main exactly the tested tree. In the
\* bug "noRetest" the batch is rebased onto whatever main is.
Land(r) ==
    LET whole == Bug = "halfLandsWhole" /\ limit < BatchSize
        landed == IF whole THEN SubSeq(queue, 1, Min(BatchSize, Len(queue)))
                  ELSE cur.batch
        k == Len(landed)
        to == IF Bug = "noRetest" THEN main \o landed
              ELSE cur.base \o landed
    IN /\ main' = to
       /\ st' = [b \in Branches |->
                   IF b \in Elems(landed) THEN "landed" ELSE st[b]]
       /\ queue' = SubSeq(queue, k + 1, Len(queue))
       /\ limit' = BatchSize
       /\ untested' = (untested \/ [base |-> main, tree |-> to] \notin passed)
       /\ batchLand' = (batchLand \/ k >= 2)
       /\ retestLand' = (retestLand \/ cur.batch \in dropped)
       /\ splitLand' = (splitLand \/ limit < BatchSize)

\* A failure. A batch of one is the failing branch: it goes back to its
\* author. A larger one is split: the head half is tested next.
Reject(r) ==
    LET k == Len(cur.batch)
        ejectAll == Bug = "ejectBatch" \/ k = 1
    IN /\ IF ejectAll
            THEN /\ st' = [b \in Branches |->
                             IF b \in Elems(cur.batch) THEN "ejected"
                             ELSE st[b]]
                 /\ queue' = SubSeq(queue, k + 1, Len(queue))
                 /\ limit' = BatchSize
            ELSE /\ Requeue
                 /\ UNCHANGED queue
                 /\ limit' = IF Bug = "noSplit" THEN limit
                             ELSE (k + 1) \div 2
       /\ UNCHANGED <<main, untested, batchLand, retestLand, splitLand>>

\* A result that has arrived is read. The current test's result on the main
\* it ran on is applied; the current test's result on a main that has moved
\* drops the test (as Invalidate), and the batch is tested again; any other
\* result (a run whose test was dropped) is thrown away.
Apply(r) ==
    /\ r \in runs
    /\ r.state # "running"
    /\ runs' = runs \ {r}
    /\ IF Matches(r) /\ (cur.base = main \/ Bug = "noRetest")
         THEN /\ cur' = NoTest
              /\ stale' = (stale \/ r.base # main)
              /\ IF r.state = "pass" THEN Land(r) ELSE Reject(r)
              /\ UNCHANGED <<moves, passed, dropped, restarts>>
         ELSE IF Matches(r)
         THEN /\ cur' = NoTest
              /\ Requeue
              /\ dropped' = dropped \cup {cur.batch}
              /\ UNCHANGED <<main, moves, queue, limit, passed, untested,
                             stale, batchLand, retestLand, splitLand,
                             restarts>>
         ELSE /\ UNCHANGED <<main, moves, st, queue, limit, cur>>
              /\ UNCHANGED Ghosts

\* The runner is killed and starts again: the test in flight is forgotten and
\* its batch waits again; the runs stay (a bazel test is not killed). The
\* restarted runner may test the same batch on the same main, whose run is
\* then the old one: the same tree, so the same result, and a set holds one
\* record for two identical runs (Matches takes the old result for the new
\* test, which is safe because batch and base are the same). One restart
\* is the scope, as one move is: an unbounded loop of restarts is a runner
\* that never gets to finish a test.
Restart ==
    /\ Testing
    /\ restarts < 1
    /\ restarts' = restarts + 1
    /\ cur' = NoTest
    /\ Requeue
    /\ UNCHANGED <<main, moves, queue, limit, runs, passed, untested, stale,
                   batchLand, retestLand, splitLand, dropped>>

Next ==
    \/ Move
    \/ \E b \in Branches : Enqueue(b)
    \/ StartTest
    \/ Invalidate
    \/ Restart
    \/ \E r \in runs : Finish(r) \/ Apply(r)

Spec == Init /\ [][Next]_vars

\* Weak fairness of the queue's steps; Move is bounded and not fair.
FairSpec ==
    /\ Spec
    /\ \A b \in Branches : WF_vars(Enqueue(b))
    /\ WF_vars(StartTest)
    /\ WF_vars(Invalidate)
    /\ WF_vars(\E r \in runs : Finish(r))
    /\ WF_vars(\E r \in runs : Apply(r))

\* The queue only moves main to a tree that passed a test, by fast-forward
\* from exactly the main it was tested on.
LandsTested == ~untested

\* No branch is on main twice.
NoRepeat == \A i, j \in 1..Len(main) :
    (main[i] = main[j] /\ main[i] # Outside) => i = j

\* No bad branch is on main.
BadNeverLands == Elems(main) \cap Bad = {}

\* No result is applied to a main other than the one it was tested on.
NoStaleApply == ~stale

\* Every good branch lands; every bad branch goes back to its author.
GoodLands == \A b \in Branches \ Bad : <>(st[b] = "landed")
BadEjected == \A b \in Bad : <>(st[b] = "ejected")

\* Witnesses, expected violated: a batch of two or more lands; a batch lands
\* after a move of main dropped a test; a batch lands after a split.
ReachBatchLand == ~batchLand
ReachRetestLand == ~retestLand
ReachSplitLand == ~splitLand
=============================================================================
