\* SPDX-License-Identifier: MIT
------------------------------ MODULE mergegate ------------------------------
(***************************************************************************)
(* The merge gate (tools/agents/merge_lane.py; docs/rules/process/         *)
(* broken-main-blocks-merges.md): a red test on main blocks every merge    *)
(* that can change its outcome, and no other.                              *)
(*                                                                         *)
(* A merge is a step s. It can change a red test t when t is in its        *)
(* affected set, the tests Bazel's rdeps reach from the changed files      *)
(* (Affects[s]), or when it changes a global build input that Bazel's      *)
(* graph does not show (Global[s]: .bazelrc, MODULE.bazel, toolchains,     *)
(* .github/); it is docs-only (Docs[s]) when it changes nothing else, and *)
(* then it always lands. The fix of a red test is exempt from that test:   *)
(* the record names, with each red test, the step that fixes it, and       *)
(* merge_lane lets that step land.                                         *)
(*                                                                         *)
(* The record is merge_lane's file of known-red targets on main. The model *)
(* takes it to be the truth: an operator or CI marks a target red, with    *)
(* the step that fixes it (MarkRed), and clears it once main is green      *)
(* again (ClearRed, after the fix landed). A merge either lands (Land) or  *)
(* is refused (Refuse); the model decides by the record alone, as the tool *)
(* does. "The merge's own affected tests pass" is the orchestrator's, not  *)
(* the tool's, and is not modelled.                                        *)
(*                                                                         *)
(* NoBlockedMerge is the property: a step lands only if no target that is  *)
(* red then and not its own fix is in its affected set (or, for a global   *)
(* change, anywhere), unless it is docs-only. The model computes that from *)
(* the truth (Blocking), the tool's decision from what the tool consults   *)
(* (Decided); the two bugs make the tool consult less.                     *)
(* GateTrace.tla's counterpart, MergeTrace.tla, validates recorded runs.   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Sups,      \* the steps that merge
    Targets,   \* the tests that can be red on main
    Affects,   \* [Sups -> SUBSET Targets]: the tests a merge affects
    Global,    \* [Sups -> BOOLEAN]: the merge changes a global build input
    Docs,      \* [Sups -> BOOLEAN]: the merge changes docs only
    Fixes,     \* [Sups -> Targets \cup {None}]: the target the step fixes
    \* Not the code: the tool checks the merge's own tests, which pass, and
    \* never consults the record of what is red on main.
    BugIgnoreRed,
    \* Not the code: the tool consults the record for the affected set only,
    \* and lets a global-input change through.
    BugIgnoreGlobal

None == "none"

VARIABLES
    red,     \* the targets the record holds
    fixer,   \* [Targets -> Sups \cup {None}]: the step the record names
    landed,  \* the steps that merged
    bad      \* the steps that landed while a target they could change was red

vars == <<red, fixer, landed, bad>>

TypeOK ==
    /\ red \subseteq Targets
    /\ fixer \in [Targets -> Sups \cup {None}]
    /\ landed \subseteq Sups
    /\ bad \subseteq Sups

\* The red targets that block s: the truth.
Blocking(s) ==
    IF Docs[s] THEN {}
    ELSE {t \in red : (t \in Affects[s] \/ Global[s]) /\ fixer[t] # s}

\* What the tool finds in the record.
Decided(s) ==
    IF Docs[s] THEN {}
    ELSE IF BugIgnoreRed THEN {}
    ELSE {t \in red : (t \in Affects[s] \/ (Global[s] /\ ~BugIgnoreGlobal))
                      /\ fixer[t] # s}

Allowed(s) == Decided(s) = {}

Land(s) ==
    /\ s \notin landed
    /\ Allowed(s)
    /\ landed' = landed \cup {s}
    /\ bad' = IF Blocking(s) = {} THEN bad ELSE bad \cup {s}
    /\ UNCHANGED <<red, fixer>>

Refuse(s) ==
    /\ s \notin landed
    /\ ~Allowed(s)
    /\ UNCHANGED vars

\* Main goes red on Fixes[s], and the record names s as its fix. A target is
\* in the record once.
MarkRed(s) ==
    /\ Fixes[s] # None
    /\ s \notin landed
    /\ Fixes[s] \notin red
    /\ red' = red \cup {Fixes[s]}
    /\ fixer' = [fixer EXCEPT ![Fixes[s]] = s]
    /\ UNCHANGED <<landed, bad>>

\* Main is green on the target again, after its fix landed.
ClearRed(s) ==
    /\ Fixes[s] # None
    /\ Fixes[s] \in red
    /\ fixer[Fixes[s]] = s
    /\ s \in landed
    /\ red' = red \ {Fixes[s]}
    /\ fixer' = [fixer EXCEPT ![Fixes[s]] = None]
    /\ UNCHANGED <<landed, bad>>

Step(s) == Land(s) \/ Refuse(s)

Outside(s) == MarkRed(s) \/ ClearRed(s)

Init ==
    /\ red = {}
    /\ fixer = [t \in Targets |-> None]
    /\ landed = {}
    /\ bad = {}

Next == \E s \in Sups : Step(s) \/ Outside(s)

\* Every step has merged. The state repeats, so that TLC's deadlock check
\* finds only a step that can neither merge nor be refused.
Terminating ==
    /\ Sups \subseteq landed
    /\ UNCHANGED vars

Spec == Init /\ [][Next \/ Terminating]_vars

\* The property: no merge lands while a red target it can change is on main.
NoBlockedMerge == bad = {}

\* Every red target has the step that fixes it.
RedHasFixer == \A t \in red : fixer[t] \in Sups

=============================================================================
