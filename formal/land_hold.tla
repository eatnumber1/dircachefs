\* SPDX-License-Identifier: MIT
------------------------------ MODULE land_hold ------------------------------
(***************************************************************************)
(* A land keeps its place against main (tools/agents/land.py; F549).       *)
(*                                                                         *)
(* land gates a branch (presubmit, then the merge gate's check) against   *)
(* the origin/main it was rebased on, then fast-forwards main to it. The   *)
(* gate takes minutes, up to half an hour when the gate is busy, and main  *)
(* moves meanwhile: another land merges, or russ's own work does. A       *)
(* branch whose base is no longer main cannot fast-forward, and today's    *)
(* land refuses it, so the passed gate is thrown away and the foreman      *)
(* rebases by hand and runs land again (Dijkstra's kvm land #2: main moved *)
(* 61 commits in the gap).                                                 *)
(*                                                                         *)
(* The policy that F549 chooses: when main moved and the rebase is clean   *)
(* and the recorded verdicts carry by patch-id (review_verdict --rebased-  *)
(* from), land rebases and gates again, once; otherwise it refuses with a  *)
(* reason. It never loops: a second move after the one pass refuses. The   *)
(* policy "refuse" is today's land.                                        *)
(*                                                                         *)
(* A land is a branch l. Clean[l] says that rebasing it onto the current   *)
(* main has no conflict, Carries[l] that the net diff keeps its patch-id   *)
(* (so that the records carry). main is a counter: each commit is a move.  *)
(*                                                                         *)
(* NoStaleMerge: what merges was gated on the main it merged onto.         *)
(* CarriedOnly and OnePass bound the second pass; RefusedForAReason says   *)
(* that a clean, carried branch is not refused after its first move,       *)
(* which today's land breaks. Termination: every land ends merged or       *)
(* refused. The bugs are in the cfgs of known_bugs/land_hold_*.cfg.        *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS
    Lands,      \* the branches that land
    Clean,      \* [Lands -> BOOLEAN]: the rebase onto the new main is clean
    Carries,    \* [Lands -> BOOLEAN]: the verdicts carry by patch-id
    MaxMoves,   \* how often main moves besides the lands' own merges
    Policy,     \* "refuse" (today's land) or "regate" (F549)
    \* "none", or the code that is not there:
    \*   "noRegate": land rebases, then merges without gating the new base;
    \*   "loop":     land rebases and gates again as often as main moves;
    \*   "uncarried": land rebases although the verdicts do not carry.
    Bug

VARIABLES
    main,      \* main's tip, as a count of commits
    moves,     \* how often main moved on its own
    pc,        \* [Lands -> {"idle", "gating", "gated", "merged", "refused"}]
    base,      \* [Lands -> Nat]: the main the branch is rebased on
    gatedOn,   \* [Lands -> Nat]: the main the gate passed on
    mergedOn,  \* [Lands -> Nat \cup {NoMerge}]: the main it merged onto
    passes     \* [Lands -> Nat]: rebase-and-gate passes after the first

vars == <<main, moves, pc, base, gatedOn, mergedOn, passes>>

NoMerge == 0 - 1

Done(l) == pc[l] \in {"merged", "refused"}

TypeOK ==
    /\ main \in Nat
    /\ moves \in 0..MaxMoves
    /\ pc \in [Lands -> {"idle", "gating", "gated", "merged", "refused"}]
    /\ base \in [Lands -> Nat]
    /\ gatedOn \in [Lands -> Nat]
    /\ mergedOn \in [Lands -> Nat \cup {NoMerge}]
    /\ passes \in [Lands -> Nat]

Init ==
    /\ main = 0
    /\ moves = 0
    /\ pc = [l \in Lands |-> "idle"]
    /\ base = [l \in Lands |-> 0]
    /\ gatedOn = [l \in Lands |-> 0]
    /\ mergedOn = [l \in Lands |-> NoMerge]
    /\ passes = [l \in Lands |-> 0]

\* Another commit reaches main.
Move ==
    /\ moves < MaxMoves
    /\ moves' = moves + 1
    /\ main' = main + 1
    /\ UNCHANGED <<pc, base, gatedOn, mergedOn, passes>>

\* land starts: the branch is a descendant of main (the ancestor step).
Start(l) ==
    /\ pc[l] = "idle"
    /\ pc' = [pc EXCEPT ![l] = "gating"]
    /\ base' = [base EXCEPT ![l] = main]
    /\ UNCHANGED <<main, moves, gatedOn, mergedOn, passes>>

\* The presubmit and the check pass on the base.
Gate(l) ==
    /\ pc[l] = "gating"
    /\ pc' = [pc EXCEPT ![l] = "gated"]
    /\ gatedOn' = [gatedOn EXCEPT ![l] = base[l]]
    /\ UNCHANGED <<main, moves, base, mergedOn, passes>>

\* The merge is a fast-forward: it needs main to be the gated base.
Merge(l) ==
    /\ pc[l] = "gated"
    /\ gatedOn[l] = main
    /\ pc' = [pc EXCEPT ![l] = "merged"]
    /\ mergedOn' = [mergedOn EXCEPT ![l] = main]
    /\ main' = main + 1
    /\ UNCHANGED <<moves, base, gatedOn, passes>>

\* One more pass is allowed: one, or any number in the bug "loop".
MayRegate(l) ==
    /\ \/ passes[l] < 1
       \/ Bug = "loop"
    /\ Clean[l]
    /\ \/ Carries[l]
       \/ Bug = "uncarried"

\* Main moved past the gated base.
Stale(l) ==
    /\ pc[l] = "gated"
    /\ gatedOn[l] # main
    /\ IF Policy = "regate" /\ MayRegate(l)
         THEN IF Bug = "noRegate"
                \* Rebased, and merged on the old gate.
                THEN /\ pc' = [pc EXCEPT ![l] = "merged"]
                     /\ mergedOn' = [mergedOn EXCEPT ![l] = main]
                     /\ main' = main + 1
                     /\ UNCHANGED <<moves, base, gatedOn, passes>>
                \* Rebased onto main; the gate runs again on it.
                ELSE /\ pc' = [pc EXCEPT ![l] = "gating"]
                     /\ base' = [base EXCEPT ![l] = main]
                     /\ passes' = [passes EXCEPT ![l] = passes[l] + 1]
                     /\ UNCHANGED <<main, moves, gatedOn, mergedOn>>
         ELSE /\ pc' = [pc EXCEPT ![l] = "refused"]
              /\ UNCHANGED <<main, moves, base, gatedOn, mergedOn, passes>>

Next ==
    \/ Move
    \/ \E l \in Lands : Start(l) \/ Gate(l) \/ Merge(l) \/ Stale(l)

Spec == Init /\ [][Next]_vars
FairSpec == Spec /\ WF_vars(Next)

\* What merged was gated on the main it merged onto.
NoStaleMerge ==
    \A l \in Lands : pc[l] = "merged" => gatedOn[l] = mergedOn[l]

\* A branch whose rebase was taken carried its verdicts and rebased clean.
CarriedOnly ==
    \A l \in Lands : passes[l] > 0 => Clean[l] /\ Carries[l]

\* One pass, never a loop.
OnePass == \A l \in Lands : passes[l] <= 1

\* A branch is refused only for a reason: it already had its pass, or it
\* does not rebase clean, or its verdicts do not carry.
RefusedForAReason ==
    \A l \in Lands :
        pc[l] = "refused" =>
            \/ passes[l] >= 1
            \/ ~Clean[l]
            \/ ~Carries[l]

Termination == <>(\A l \in Lands : Done(l))
=============================================================================
