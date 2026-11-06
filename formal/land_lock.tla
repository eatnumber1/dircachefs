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
(* The design: a claim file per land in a directory of the main            *)
(* repository. A land takes the next ticket from a counter (a file         *)
(* created exclusively under the next number), and may proceed when no     *)
(* live claim has a lower ticket. A claim whose process is dead is         *)
(* ignored by the others and removed. Scope says how much of the land the  *)
(* claim covers:                                                           *)
(*   "345": from the presubmit (step 3) through the merge (step 5). The    *)
(*          land rebases onto main when it enters, so it gates on the main *)
(*          it merges onto;                                                *)
(*   "45":  the check and the merge only (steps 4-5). The presubmit runs  *)
(*          unqueued on the base the land started with, and a land that    *)
(*          enters the queue behind another's merge finds its gate stale.  *)
(*                                                                         *)
(* A land is a branch l. Move is a commit that reaches main outside the    *)
(* lands (docs, russ): a land that finds main moved gates again, whatever  *)
(* the scope; that is F549's regate, and not a loss to a race. A loss to   *)
(* a race is a stale gate whose base was left by another land's merge.     *)
(*                                                                         *)
(* The actions stand for: Start = run_ancestor, taking a ticket in the     *)
(* scope "345"; Enter = the wait that ends when the claim is the lowest   *)
(* live one; Gate = run_presubmit and run_check; Merge =                   *)
(* merge_lane.fast_forward; Stale = the refusal of the fast-forward that   *)
(* F549/F584 turn into a regate; Die = a killed land (a claim stays).     *)
(*                                                                         *)
(* MutualExclusion: at most one live land holds the queue. Fifo: the      *)
(* holder has the lowest live ticket. NoRaceLoss: no land's gate went      *)
(* stale because another land merged. Termination: every land ends        *)
(* merged or dead (a dead holder must not block the queue). The bugs are  *)
(* in the cfgs of known_bugs/land_lock_*.cfg.                              *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS
    Lands,       \* the branches that land
    MaxMoves,    \* how often main moves besides the lands' own merges
    MaxDeaths,   \* how many lands are killed
    Scope,       \* "345" or "45"
    \* "none", or the code that is not there:
    \*   "noLock":    a land enters whatever the queue holds;
    \*   "lifo":      the newest claim enters, not the oldest;
    \*   "neverDead": a dead land's claim blocks the queue for good.
    Bug

VARIABLES
    main,        \* main's tip, as a count of commits
    moves,       \* how often main moved on its own
    landMerges,  \* how many lands merged
    deaths,      \* how many lands were killed
    pc,          \* [Lands -> {"idle", "queued", "gating", "gated", "merged", "dead"}]
    ticket,      \* [Lands -> Nat]: the claim's ticket, 0 without a claim
    next,        \* the next ticket
    base,        \* [Lands -> Nat]: the main the branch is based on
    baseMerges,  \* [Lands -> Nat]: landMerges when the base was taken
    gatedOn,     \* [Lands -> Nat]: the main the gate passed on
    raced        \* [Lands -> BOOLEAN]: a gate went stale for another land's merge

vars == <<main, moves, landMerges, deaths, pc, ticket, next, base, baseMerges,
          gatedOn, raced>>

Done(l) == pc[l] \in {"merged", "dead"}

Live(m) == pc[m] # "dead"

\* The land holds the queue: it is the one that gates and merges.
Holds(l) == ticket[l] > 0 /\ pc[l] \in {"gating", "gated"}

\* No other claim stands in front of l.
Lowest(l) ==
    \A m \in Lands \ {l} :
        \/ ticket[m] = 0
        \/ (Live(m) \/ Bug = "neverDead") => ticket[m] > ticket[l]

Newest(l) ==
    /\ \A m \in Lands \ {l} : ~Holds(m) \/ ~Live(m)
    /\ \A m \in Lands \ {l} : ticket[m] = 0 \/ ~Live(m) \/ ticket[m] < ticket[l]

CanEnter(l) ==
    CASE Bug = "noLock" -> TRUE
      [] Bug = "lifo" -> Newest(l)
      [] OTHER -> Lowest(l)

TypeOK ==
    /\ main \in Nat
    /\ moves \in 0..MaxMoves
    /\ landMerges \in Nat
    /\ deaths \in 0..MaxDeaths
    /\ pc \in [Lands -> {"idle", "queued", "gating", "gated", "merged", "dead"}]
    /\ ticket \in [Lands -> Nat]
    /\ next \in Nat
    /\ base \in [Lands -> Nat]
    /\ baseMerges \in [Lands -> Nat]
    /\ gatedOn \in [Lands -> Nat]
    /\ raced \in [Lands -> BOOLEAN]

Init ==
    /\ main = 0
    /\ moves = 0
    /\ landMerges = 0
    /\ deaths = 0
    /\ pc = [l \in Lands |-> "idle"]
    /\ ticket = [l \in Lands |-> 0]
    /\ next = 1
    /\ base = [l \in Lands |-> 0]
    /\ baseMerges = [l \in Lands |-> 0]
    /\ gatedOn = [l \in Lands |-> 0]
    /\ raced = [l \in Lands |-> FALSE]

\* Another commit reaches main.
Move ==
    /\ moves < MaxMoves
    /\ moves' = moves + 1
    /\ main' = main + 1
    /\ UNCHANGED <<landMerges, deaths, pc, ticket, next, base, baseMerges,
                   gatedOn, raced>>

\* land starts. In "345" it takes a ticket and waits; in "45" it gates on
\* the main it finds, with no claim.
Start(l) ==
    /\ pc[l] = "idle"
    /\ IF Scope = "345"
         THEN /\ pc' = [pc EXCEPT ![l] = "queued"]
              /\ ticket' = [ticket EXCEPT ![l] = next]
              /\ next' = next + 1
              /\ UNCHANGED <<base, baseMerges>>
         ELSE /\ pc' = [pc EXCEPT ![l] = "gating"]
              /\ base' = [base EXCEPT ![l] = main]
              /\ baseMerges' = [baseMerges EXCEPT ![l] = landMerges]
              /\ UNCHANGED <<ticket, next>>
    /\ UNCHANGED <<main, moves, landMerges, deaths, gatedOn, raced>>

\* The claim is the first in the queue: in "345" the land rebases onto main
\* and gates; in "45" it holds the queue for the check and the merge.
Enter(l) ==
    /\ pc[l] = "queued"
    /\ CanEnter(l)
    /\ IF Scope = "345"
         THEN /\ pc' = [pc EXCEPT ![l] = "gating"]
              /\ base' = [base EXCEPT ![l] = main]
              /\ baseMerges' = [baseMerges EXCEPT ![l] = landMerges]
              /\ UNCHANGED gatedOn
         ELSE /\ pc' = [pc EXCEPT ![l] = "gated"]
              /\ UNCHANGED <<base, baseMerges, gatedOn>>
    /\ UNCHANGED <<main, moves, landMerges, deaths, ticket, next, raced>>

\* The presubmit and the check pass on the base. In "45" the presubmit has
\* run without the queue, and the land takes a ticket for the check.
Gate(l) ==
    /\ pc[l] = "gating"
    /\ IF Scope = "345"
         THEN /\ pc' = [pc EXCEPT ![l] = "gated"]
              /\ UNCHANGED <<ticket, next>>
         ELSE /\ pc' = [pc EXCEPT ![l] = "queued"]
              /\ ticket' = [ticket EXCEPT ![l] = next]
              /\ next' = next + 1
    /\ gatedOn' = [gatedOn EXCEPT ![l] = base[l]]
    /\ UNCHANGED <<main, moves, landMerges, deaths, base, baseMerges, raced>>

\* The merge is a fast-forward: it needs main to be the gated base. The
\* claim ends with it.
Merge(l) ==
    /\ pc[l] = "gated"
    /\ gatedOn[l] = main
    /\ pc' = [pc EXCEPT ![l] = "merged"]
    /\ ticket' = [ticket EXCEPT ![l] = 0]
    /\ main' = main + 1
    /\ landMerges' = landMerges + 1
    /\ UNCHANGED <<moves, deaths, next, base, baseMerges, gatedOn, raced>>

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
    /\ UNCHANGED <<main, moves, landMerges, deaths, next, gatedOn>>

\* A land is killed; its claim stays until someone removes it.
Die(l) ==
    /\ ~Done(l)
    /\ deaths < MaxDeaths
    /\ deaths' = deaths + 1
    /\ pc' = [pc EXCEPT ![l] = "dead"]
    /\ UNCHANGED <<main, moves, landMerges, ticket, next, base, baseMerges,
                   gatedOn, raced>>

Next ==
    \/ Move
    \/ \E l \in Lands : Start(l) \/ Enter(l) \/ Gate(l) \/ Merge(l)
                        \/ Stale(l) \/ Die(l)

Spec == Init /\ [][Next]_vars
\* Weak fairness per land, for its own steps (not Die). Move is bounded.
FairSpec == Spec /\ \A l \in Lands :
    WF_vars(Start(l) \/ Enter(l) \/ Gate(l) \/ Merge(l) \/ Stale(l))

\* At most one live land holds the queue.
MutualExclusion == Cardinality({l \in Lands : Holds(l) /\ Live(l)}) <= 1

\* The holder has the lowest live ticket: first come, first served.
Fifo ==
    \A l \in Lands : Holds(l) =>
        \A m \in Lands \ {l} : ticket[m] = 0 \/ ~Live(m) \/ ticket[m] > ticket[l]

\* What merged was gated on the main it merged onto.
NoStaleMerge ==
    \A l \in Lands : pc[l] = "merged" => gatedOn[l] = base[l]

\* No gate was lost to another land's merge.
NoRaceLoss == \A l \in Lands : ~raced[l]

\* Witnesses, expected violated: a land merges after waiting behind another
\* (the queue passes work on), and a land enters behind a dead holder.
ReachTwoMerges == landMerges < 2
ReachTakeover ==
    ~\E l \in Lands : Holds(l) /\ \E m \in Lands \ {l} : pc[m] = "dead" /\ ticket[m] > 0

Termination == <>(\A l \in Lands : Done(l))
=============================================================================
