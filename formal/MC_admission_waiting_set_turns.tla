\* SPDX-License-Identifier: MIT
----------------- MODULE MC_admission_waiting_set_turns -----------------
(* The waiting set's cell for a held turn                                 *)
(* (docs/plan/notes/f1100-waiting-set.md): synthetic points and slots,    *)
(* never production defaults. Coordinator c1, in no list of the class     *)
(* table (the default class 3), owns a turn t1 on the chained pool pA     *)
(* and has queued a launch f1 for the free pool pF (a pool with no meter, *)
(* bounded by its one slot). c2 (class 1) owns a launch l2 on pA, and may *)
(* send t1 a deciding message. No claim is exempt. pA has one slot, a     *)
(* target of 2 under a limit of 3, and two windows of two ticks: the pace *)
(* line is 0, 1 and 2. CellClaimOutage gives l2 an outage claim, so       *)
(* that once c2's message gives t1 c2's name, an exempt launch of t1's    *)
(* name may pass it (OwnTurnFirst's exception).                           *)
EXTENDS admission_waiting_set
CellEntries == {"t1", "f1", "l2"}
CellPools == {"pA", "pF"}
CellOwner == [e \in CellEntries |-> IF e = "l2" THEN "c2" ELSE "c1"]
CellKind == [e \in CellEntries |-> IF e = "t1" THEN "turn" ELSE "launch"]
CellClassTable == [c \in {"c2"} |-> 1]
CellPriority == [e \in CellEntries |-> IF e = "t1" THEN 3 ELSE 1]
CellClaim == [e \in CellEntries |-> "none"]
CellClaimOutage == [e \in CellEntries |-> IF e = "l2" THEN "outage"
                                          ELSE "none"]
CellPoolsOf == [e \in CellEntries |-> IF e = "f1" THEN {"pF"} ELSE {"pA"}]
CellCost == [e \in CellEntries |-> 1]
CellSpend == [e \in CellEntries |-> 1]
CellCap == [p \in CellPools |-> 3]
CellTarget == [p \in CellPools |-> 2]
CellConc == [p \in CellPools |-> 1]
CellChained == [p \in CellPools |-> TRUE]
CellFree == [p \in CellPools |-> p = "pF"]
CellQueued == <<"f1">>
CellSenders == [e \in CellEntries |-> IF e = "t1" THEN {"c2"} ELSE {}]
(* The properties need one exempt entry in the cell: ServedWhenFits and   *)
(* DutyAdmitted judge after the walk, where a second exempt entry would   *)
(* be excused by a blocker the first one's reservation made hard          *)
(* (admission_waiting_set.tla, the comment above Passes).                 *)
ASSUME OneExemptEntry
=======================================================================
