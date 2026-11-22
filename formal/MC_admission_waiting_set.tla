\* SPDX-License-Identifier: MIT
-------------------- MODULE MC_admission_waiting_set --------------------
(* The waiting set's cell (docs/plan/notes/f1100-waiting-set.md):         *)
(* synthetic points and slots, never production defaults.                 *)
(* Coordinator c1, in no list of the class table (the default class 3,    *)
(* tools/agents/priority_class.py:UNKNOWN_CLASS), launches a turn t1, a   *)
(* launch l1 and a screen s1; c2 (class 1 in the table) launches l2,      *)
(* which draws both pools. The items: t1 serves iT, the quota-control row *)
(* an open outage covers (so t1 is quota-control work, ranked first and   *)
(* exempt); l1 serves change iL on its path to landing (exempt from the   *)
(* pace line, ranked 3); l2 serves iR (ranked 1), s1 the screen iS        *)
(* (ranked 3). So two exempt entries share pA, and the launcher's class   *)
(* and the item's rank disagree (launcherClass). The turn asks with the   *)
(* drainer's priority 3, the launches and the screen with 1. Pool pA is   *)
(* chained, one slot, a target of 2 under a limit of 3; pB is a pool no   *)
(* chain draws (the screen rule: one job), target and limit 2. Two        *)
(* windows of two ticks: the pace line is 0, 1 and 2 at ticks 0, 1 and 2. *)
(* No free pool, no queued work, no messages, no change of the order and  *)
(* no emergency: formal/MC_admission_waiting_set_turns, _order and        *)
(* _emergency have those. CellCoversNone and CellReviewedNone take the    *)
(* exemptions away, for the controls that need none. CellItemOfShared has *)
(* l1 serve t1's item iT, for the controls whose bug is a launch passing  *)
(* the turn of its own item (OwnTurnFirst).                               *)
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
CellCost == [e \in CellEntries |->
    [p \in CellPools |-> IF e = "l1" THEN 2 ELSE 1]]
CellSpend == [e \in CellEntries |->
    [p \in CellPools |-> IF e = "s1" THEN 0 ELSE 1]]
CellCap == [p \in CellPools |-> IF p = "pA" THEN 3 ELSE 2]
CellTarget == [p \in CellPools |-> 2]
CellConc == [p \in CellPools |-> IF p = "pA" THEN 1 ELSE 2]
CellChained == [p \in CellPools |-> p = "pA"]
CellFree == [p \in CellPools |-> FALSE]
CellQueued == <<>>
CellSenders == [e \in CellEntries |-> {}]
CellItems == {"iT", "iL", "iR", "iS"}
CellItemOf == [e \in CellEntries |->
    CASE e = "t1" -> "iT" [] e = "l1" -> "iL" [] e = "l2" -> "iR"
      [] OTHER -> "iS"]
CellItemOfShared == [CellItemOf EXCEPT !["l1"] = "iT"]
CellBaseRank == [i \in CellItems |-> IF i = "iR" THEN 1 ELSE 3]
CellCovers == {"iT"}
CellUnlocks == [e \in CellEntries |-> {}]
CellReviewed == {"iL"}
CellReviewedNone == {}
CellReviewable == {}
CellCoversNone == {}
CellQuotaControl == {"t1"}
CellReRankable == {}
CellRecurring == {}
CellEmergency == {}
=======================================================================
