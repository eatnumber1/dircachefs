\* SPDX-License-Identifier: MIT
------------------ MODULE MC_admission_waiting_set_order ------------------
(* The waiting set's cell for a change of the order (docs/plan/notes/     *)
(* f1100-waiting-set.md, "The order's cell"): synthetic points and slots, *)
(* never production defaults. A stream of better-ranked work x (item iA,  *)
(* ranked 1, asking again each time it is done) and a job y (item iB,     *)
(* ranked 2) share pool pA's one slot, so y may wait for ever behind x    *)
(* until russ or Main puts iB first (ReRank). rr is the order's own job,  *)
(* which only queuedReRank asks for (item iO, unranked: last). pA is      *)
(* chained, a target of 2 under a limit of 3; nothing is spent, so the    *)
(* stream never runs out of room. One window of one tick.                 *)
EXTENDS admission_waiting_set
CellEntries == {"x", "y", "rr"}
CellPools == {"pA"}
CellOwner == [e \in CellEntries |-> "c1"]
CellKind == [e \in CellEntries |-> IF e = "rr" THEN "control" ELSE "launch"]
CellClassTable == [c \in {} |-> 1]
CellPriority == [e \in CellEntries |-> 1]
CellClaim == [e \in CellEntries |-> "none"]
CellPoolsOf == [e \in CellEntries |-> {"pA"}]
CellCost == [e \in CellEntries |->
    [p \in CellPools |-> 1]]
CellSpend == [e \in CellEntries |->
    [p \in CellPools |-> 0]]
CellCap == [p \in CellPools |-> 3]
CellTarget == [p \in CellPools |-> 2]
CellConc == [p \in CellPools |-> 1]
CellChained == [p \in CellPools |-> TRUE]
CellFree == [p \in CellPools |-> FALSE]
CellQueued == <<>>
CellSenders == [e \in CellEntries |-> {}]
CellItems == {"iA", "iB", "iO"}
CellItemOf == [e \in CellEntries |->
    CASE e = "x" -> "iA" [] e = "y" -> "iB" [] OTHER -> "iO"]
CellBaseRank == [i \in CellItems |->
    CASE i = "iA" -> 1 [] i = "iB" -> 2 [] OTHER -> 3]
CellCovers == {}
CellUnlocks == [e \in CellEntries |-> {}]
CellReviewed == {}
CellReviewable == {}
CellQuotaControl == {}
CellReRankable == {"iB"}
CellRecurring == {"x"}
CellEmergency == {}
=======================================================================
