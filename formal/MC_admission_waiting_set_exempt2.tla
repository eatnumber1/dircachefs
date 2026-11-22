\* SPDX-License-Identifier: MIT
----------------- MODULE MC_admission_waiting_set_exempt2 -----------------
(* The waiting set's cell for two exempt entries on one pool              *)
(* (docs/plan/notes/f1100-waiting-set.md, "More than one exempt entry"):  *)
(* synthetic points and slots, never production defaults. x1 serves iX,   *)
(* which an open outage covers (rank 0); x2 serves change iY, on its path *)
(* to landing (rank 2); p1 serves iP (rank 1), which nothing exempts.     *)
(* Pool pA is chained, two slots, a target of 2 under a limit of 3; one   *)
(* window of two ticks, so at tick 0 the pace line holds p1. With every   *)
(* cost 1 both exempt entries fit beside each other; with CellCostTwo     *)
(* only one of them fits, so their order decides which.                   *)
EXTENDS admission_waiting_set
CellEntries == {"p1", "x1", "x2"}
CellPools == {"pA"}
CellOwner == [e \in CellEntries |-> "c1"]
CellKind == [e \in CellEntries |-> "launch"]
CellClassTable == [c \in {} |-> 1]
CellPriority == [e \in CellEntries |-> 1]
CellClaim == [e \in CellEntries |-> "none"]
CellPoolsOf == [e \in CellEntries |-> {"pA"}]
CellCost == [e \in CellEntries |->
    [p \in CellPools |-> 1]]
CellCostTwo == [e \in CellEntries |->
    [p \in CellPools |-> 2]]
CellSpend == [e \in CellEntries |->
    [p \in CellPools |-> 1]]
CellCap == [p \in CellPools |-> 3]
CellTarget == [p \in CellPools |-> 2]
CellConc == [p \in CellPools |-> 2]
CellChained == [p \in CellPools |-> TRUE]
CellFree == [p \in CellPools |-> FALSE]
CellQueued == <<>>
CellSenders == [e \in CellEntries |-> {}]
CellItems == {"iP", "iX", "iY"}
CellItemOf == [e \in CellEntries |->
    CASE e = "p1" -> "iP" [] e = "x1" -> "iX" [] OTHER -> "iY"]
CellBaseRank == [i \in CellItems |->
    CASE i = "iP" -> 1 [] i = "iY" -> 2 [] OTHER -> 3]
CellCovers == {"iX"}
CellUnlocks == [e \in CellEntries |-> {}]
CellReviewed == {"iY"}
CellReviewable == {}
CellQuotaControl == {}
CellReRankable == {}
CellRecurring == {}
CellEmergency == {}
=======================================================================
