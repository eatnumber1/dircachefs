\* SPDX-License-Identifier: MIT
----------------------------- MODULE mergebound -----------------------------
(***************************************************************************)
(* The bound on unverified merges (formal/README-mergebound.md).           *)
(* Code merges land on main faster than the large tier verifies them, so a *)
(* red large-tier result can come after many merges. tools/agents/         *)
(* merge_lane.py counts the code merges since the last main commit the     *)
(* large tier passed at, and refuses a code merge once the count has       *)
(* reached N.                                                              *)
(*                                                                         *)
(* h is main's history, one entry per merge: "code" or "doc" (a merge that *)
(* changes only documents). ver is how many of h's merges the last         *)
(* large-tier pass covers: a pass at the main commit of merge i verifies   *)
(* merges 1 to i. A doc merge is never counted.                            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets
CONSTANTS
    N,        \* the bound
    MaxCode,  \* code merges the lanes want to land (a finite scope)
    MaxDoc,   \* doc merges the lanes want to land (a finite scope)
    Bug,      \* "none", "nobound" (no refusal) or "skip" (CI skips the tier)
    Manual    \* the operator records a manual large-tier run
VARIABLES h, ver, codeLeft, docLeft
vars == <<h, ver, codeLeft, docLeft>>

Unverified == Cardinality({i \in (ver + 1)..Len(h) : h[i] = "code"})

Init == /\ h = <<>> /\ ver = 0 /\ codeLeft = MaxCode /\ docLeft = MaxDoc

\* merge_lane lands a code merge only below the bound.
MergeCode ==
    /\ codeLeft > 0 /\ (Bug = "nobound" \/ Unverified < N)
    /\ h' = Append(h, "code") /\ codeLeft' = codeLeft - 1
    /\ UNCHANGED <<ver, docLeft>>
\* A doc merge needs nothing: it is not counted and not refused.
MergeDoc ==
    /\ docLeft > 0
    /\ h' = Append(h, "doc") /\ docLeft' = docLeft - 1
    /\ UNCHANGED <<ver, codeLeft>>
\* merge_lane refuses a code merge at the bound; main does not change.
Refuse ==
    /\ Bug # "nobound" /\ codeLeft > 0 /\ Unverified >= N
    /\ UNCHANGED vars
\* The large tier passed at the main commit of merge i. With Bug "skip" CI
\* silently skips the tier (its job is "skipped", not "success"): no pass.
Pass(i) ==
    /\ Bug # "skip" /\ i \in (ver + 1)..Len(h)
    /\ ver' = i /\ UNCHANGED <<h, codeLeft, docLeft>>
\* The operator ran the large tier by hand at main's head and recorded it.
ManualPass ==
    /\ Manual /\ ver < Len(h)
    /\ ver' = Len(h) /\ UNCHANGED <<h, codeLeft, docLeft>>
Done == codeLeft = 0 /\ docLeft = 0 /\ UNCHANGED vars

Next == MergeCode \/ MergeDoc \/ Refuse \/ (\E i \in 1..(MaxCode + MaxDoc) : Pass(i))
        \/ ManualPass \/ Done
Spec == Init /\ [][Next]_vars
FairSpec == Spec /\ WF_vars(MergeCode) /\ WF_vars(MergeDoc)
            /\ WF_vars(\E i \in 1..(MaxCode + MaxDoc) : Pass(i)) /\ WF_vars(ManualPass)

TypeOK ==
    /\ h \in Seq({"code", "doc"}) /\ ver \in 0..Len(h)
    /\ codeLeft \in 0..MaxCode /\ docLeft \in 0..MaxDoc

\* No more than N code merges are ever unverified.
Bounded == Unverified <= N

\* A code merge happens only while fewer than N are unverified.
CodeMergeBelowBound == [][MergeCode => Unverified < N]_vars
\* A pass only moves the verified point forward.
VerifiedMonotone == [][ver' >= ver]_vars
\* A doc merge leaves the count as it was.
DocUncounted == [][MergeDoc => Unverified' = Unverified]_vars

\* Every code merge a lane wants lands.
EveryCodeMergeLands == <>(codeLeft = 0)
=============================================================================
