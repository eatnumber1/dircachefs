\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
(* .github/); Docs[s] records whether it changes docs only. The fix of a   *)
(* red test is exempt from that test: the record names, with each red      *)
(* test, the step that fixes it, and merge_lane lets that step land.       *)
(*                                                                         *)
(* The record is merge_lane's file of known-red targets on main. The model *)
(* takes it to be the truth: an operator or CI marks a target red, with    *)
(* the step that fixes it (MarkRed). Legacy ClearRed blindly removes the  *)
(* record: the operator asserts main is green; a landed fix is not proof. *)
(* The owned-red extension guards clearing with observed/current green. A *)
(* merge either lands (Land) or is refused (Refuse); the model decides by  *)
(* the record alone, as the tool does. "The merge's own affected tests     *)
(* pass" is the orchestrator's, not the tool's, and is not modelled.       *)
(*                                                                         *)
(* NoBlockedMerge is the property: a step lands only if no target that is  *)
(* red then and not its own fix is in its affected set (or, for a global   *)
(* change, anywhere). The model computes that from the truth (Blocking),   *)
(* the tool's decision from what the tool consults (Decided); the bugs     *)
(* make the tool consult less. GateTrace.tla's counterpart,                *)
(* MergeTrace.tla, validates recorded runs.                                *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Sups,      \* the steps that merge
    Targets,   \* the tests that can be red on main
    Affects,   \* [Sups -> SUBSET Targets]: the tests a merge affects
    Global,    \* [Sups -> BOOLEAN]: the merge changes a global build input
    Docs,      \* [Sups -> BOOLEAN]: the merge changes docs only
    Fixes,     \* [Sups -> SUBSET Targets]: the targets the step fixes
    \* Not the code: the tool checks the merge's own tests, which pass, and
    \* never consults the record of what is red on main.
    BugIgnoreRed,
    \* Not the code: the tool consults the record for the affected set only,
    \* and lets a global-input change through.
    BugIgnoreGlobal,
    \* Not the code: the tool exempts docs-only merges from blocking targets.
    BugExemptDocs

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
    {t \in red : (t \in Affects[s] \/ Global[s]) /\ fixer[t] # s}

\* What the tool finds in the record.
Decided(s) ==
    IF BugExemptDocs /\ Docs[s] THEN {}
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

\* Main goes red on a target s fixes, and the record names s as its fix. A
\* target is in the record once.
MarkRed(s) ==
    /\ s \notin landed
    /\ \E t \in Fixes[s] \ red :
        /\ red' = red \cup {t}
        /\ fixer' = [fixer EXCEPT ![t] = s]
    /\ UNCHANGED <<landed, bad>>

\* Legacy record removal: the operator asserts green; no evidence is checked.
ClearRed(s) ==
    /\ \E t \in Fixes[s] \cap red :
        /\ fixer[t] = s
        /\ red' = red \ {t}
        /\ fixer' = [fixer EXCEPT ![t] = None]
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
