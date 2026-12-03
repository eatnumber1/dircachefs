\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
(* Both are fixed per land here; in the code the patch-id keeps context    *)
(* lines (review_verdict.patch_id), so the same clean rebase carries or    *)
(* not by which commits main gained near the hunks, and the verdicts are   *)
(* judged again at merge time. Three lands cover both values; a gate that *)
(* fails is a refusal with no pass and is not modelled.                    *)
(*                                                                         *)
(* The actions stand for: Start = land.py run_ancestor (it fetches, once); *)
(* Gate = run_presubmit and run_check; Merge = merge_lane.fast_forward,    *)
(* which refuses a branch whose base is not main (the incident: main had  *)
(* moved 61 commits, and the refusal came from there, not from the        *)
(* ancestor step: land did not fetch after step 1); Stale = that refusal  *)
(* or, where the move changed a gate source, check_gate_source's "is not  *)
(* main's". The regate must therefore fetch and move <lane>.gate again. In *)
(* the code only run_merge's ancestor test starts the regate: a move after *)
(* its fetch, during step 5, is refused without a pass: not modelled.     *)
(*                                                                         *)
(* NoStaleMerge: what merges was gated on the main it merged onto.         *)
(* CarriedOnly and OnePass bound the second pass; RefusedForAReason says   *)
(* that a clean, carried branch is not refused after its first move,       *)
(* which today's land breaks. Termination: every land ends merged or       *)
(* refused. The bugs are in the cfgs of known_bugs/land_hold_*.cfg.        *)
(***************************************************************************)
EXTENDS Integers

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
    passes,    \* [Lands -> Nat]: rebase-and-gate passes after the first
    reason     \* [Lands -> Reasons]: why a land was refused

Reasons == {"none", "conflict", "uncarried", "movedAgain"}

vars == <<main, moves, pc, base, gatedOn, mergedOn, passes, reason>>

NoMerge == -1

Done(l) == pc[l] \in {"merged", "refused"}

TypeOK ==
    /\ main \in Nat
    /\ moves \in 0..MaxMoves
    /\ pc \in [Lands -> {"idle", "gating", "gated", "merged", "refused"}]
    /\ base \in [Lands -> Nat]
    /\ gatedOn \in [Lands -> Nat]
    /\ mergedOn \in [Lands -> Nat \cup {NoMerge}]
    /\ passes \in [Lands -> Nat]
    /\ reason \in [Lands -> Reasons]

Init ==
    /\ main = 0
    /\ moves = 0
    /\ pc = [l \in Lands |-> "idle"]
    /\ base = [l \in Lands |-> 0]
    /\ gatedOn = [l \in Lands |-> 0]
    /\ mergedOn = [l \in Lands |-> NoMerge]
    /\ passes = [l \in Lands |-> 0]
    /\ reason = [l \in Lands |-> "none"]

\* Another commit reaches main.
Move ==
    /\ moves < MaxMoves
    /\ moves' = moves + 1
    /\ main' = main + 1
    /\ UNCHANGED <<pc, base, gatedOn, mergedOn, passes, reason>>

\* land starts: the branch is a descendant of main (the ancestor step).
Start(l) ==
    /\ pc[l] = "idle"
    /\ pc' = [pc EXCEPT ![l] = "gating"]
    /\ base' = [base EXCEPT ![l] = main]
    /\ UNCHANGED <<main, moves, gatedOn, mergedOn, passes, reason>>

\* The presubmit and the check pass on the base.
Gate(l) ==
    /\ pc[l] = "gating"
    /\ pc' = [pc EXCEPT ![l] = "gated"]
    /\ gatedOn' = [gatedOn EXCEPT ![l] = base[l]]
    /\ UNCHANGED <<main, moves, base, mergedOn, passes, reason>>

\* The merge is a fast-forward: it needs main to be the gated base.
Merge(l) ==
    /\ pc[l] = "gated"
    /\ gatedOn[l] = main
    /\ pc' = [pc EXCEPT ![l] = "merged"]
    /\ mergedOn' = [mergedOn EXCEPT ![l] = main]
    /\ main' = main + 1
    /\ UNCHANGED <<moves, base, gatedOn, passes, reason>>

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
                     /\ UNCHANGED <<moves, base, gatedOn, passes, reason>>
                \* Rebased onto main; the gate runs again on it.
                ELSE /\ pc' = [pc EXCEPT ![l] = "gating"]
                     /\ base' = [base EXCEPT ![l] = main]
                     /\ passes' = [passes EXCEPT ![l] = passes[l] + 1]
                     /\ UNCHANGED <<main, moves, gatedOn, mergedOn, reason>>
         ELSE /\ pc' = [pc EXCEPT ![l] = "refused"]
              /\ reason' = [reason EXCEPT ![l] =
                    IF ~Clean[l] THEN "conflict"
                    ELSE IF ~Carries[l] THEN "uncarried"
                    ELSE "movedAgain"]
              /\ UNCHANGED <<main, moves, base, gatedOn, mergedOn, passes>>

Next ==
    \/ Move
    \/ \E l \in Lands : Start(l) \/ Gate(l) \/ Merge(l) \/ Stale(l)

Spec == Init /\ [][Next]_vars
\* Weak fairness per land. Move is bounded, so the state graph is finite and
\* acyclic: Termination follows from the bounds, and "never a loop" rests on
\* OnePass alone (the bug loop fails that, not Termination).
FairSpec == Spec /\ \A l \in Lands :
    WF_vars(Start(l) \/ Gate(l) \/ Merge(l) \/ Stale(l))

\* What merged was gated on the main it merged onto.
NoStaleMerge ==
    \A l \in Lands : pc[l] = "merged" => gatedOn[l] = mergedOn[l]

\* A branch whose rebase was taken carried its verdicts and rebased clean.
CarriedOnly ==
    \A l \in Lands : passes[l] > 0 => Clean[l] /\ Carries[l]

\* One pass, never a loop.
OnePass == \A l \in Lands : passes[l] <= 1

\* A branch is refused only for a reason, and the reason holds: a conflict,
\* verdicts that do not carry, or main moved again after the one pass (so the
\* gated base is behind main). The reason is computed the same under both
\* policies, so only a refusal the policy had no reason for fails: today's
\* land (Policy = "refuse") says "movedAgain" for a carried land after no
\* pass at all, which fails the passes >= 1 test.
RefusedForAReason ==
    \A l \in Lands :
        pc[l] = "refused" =>
            \/ reason[l] = "conflict" /\ ~Clean[l]
            \/ reason[l] = "uncarried" /\ Clean[l] /\ ~Carries[l]
            \/ reason[l] = "movedAgain" /\ passes[l] >= 1
                /\ gatedOn[l] < main

\* Witness, expected violated: a regated land reaches "merged" after its one
\* pass. Without it a regate that always refused after the pass would satisfy
\* every check (the foreman_inbox and flight_recorder reach witnesses).
ReachRegatedMerge == ~\E l \in Lands : pc[l] = "merged" /\ passes[l] = 1

Termination == <>(\A l \in Lands : Done(l))
=============================================================================
