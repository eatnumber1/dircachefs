\* SPDX-License-Identifier: MIT
-------------------- MODULE MC_admission_waiting_set --------------------
(* The waiting set's cell (docs/plan/notes/f1100-waiting-set.md):         *)
(* synthetic points and slots, never production defaults.                 *)
(* Coordinator c1, in no list of the class table (the default class 3,   *)
(* tools/agents/priority_class.py:UNKNOWN_CLASS), owns a turn t1 with a   *)
(* duty claim, a launch l1 and a screen s1; c2 (class 1) owns a launch l2 *)
(* that draws both pools. The turn asks with the drainer's priority 3,    *)
(* the launches and the screen with 1. Pool pA is chained, one slot, a    *)
(* target of 2 under a limit of 3; pB is a pool no chain draws (the       *)
(* screen rule: one job), target and limit 2. Two windows of two ticks:   *)
(* the pace line is 0, 1 and 2 at ticks 0, 1 and 2. No free pool, no     *)
(* queued work and no messages: formal/MC_admission_waiting_set_turns.tla *)
(* has those. CellClaimNone takes the duty away, for the skip control.    *)
EXTENDS admission_waiting_set
CellEntries == {"t1", "l1", "l2", "s1"}
CellPools == {"pA", "pB"}
CellOwner == [e \in CellEntries |-> IF e = "l2" THEN "c2" ELSE "c1"]
CellKind == [e \in CellEntries |->
    CASE e = "t1" -> "turn" [] e = "s1" -> "screen" [] OTHER -> "launch"]
CellClassTable == [c \in {"c2"} |-> 1]
CellPriority == [e \in CellEntries |-> IF e = "t1" THEN 3 ELSE 1]
CellClaim == [e \in CellEntries |-> IF e = "t1" THEN "duty" ELSE "none"]
CellPoolsOf == [e \in CellEntries |->
    CASE e = "l2" -> {"pA", "pB"} [] e = "s1" -> {"pB"} [] OTHER -> {"pA"}]
CellCost == [e \in CellEntries |-> IF e = "l1" THEN 2 ELSE 1]
CellSpend == [e \in CellEntries |-> IF e = "s1" THEN 0 ELSE 1]
CellCap == [p \in CellPools |-> IF p = "pA" THEN 3 ELSE 2]
CellTarget == [p \in CellPools |-> 2]
CellConc == [p \in CellPools |-> IF p = "pA" THEN 1 ELSE 2]
CellChained == [p \in CellPools |-> p = "pA"]
CellFree == [p \in CellPools |-> FALSE]
CellQueued == <<>>
CellSenders == [e \in CellEntries |-> {}]
CellClaimNone == [e \in CellEntries |-> "none"]
(* The properties need one exempt entry in the cell: ServedWhenFits and   *)
(* DutyAdmitted judge after the walk, where a second exempt entry would   *)
(* be excused by a blocker the first one's reservation made hard          *)
(* (admission_waiting_set.tla, the comment above Passes).                 *)
ASSUME OneExemptEntry
=======================================================================
