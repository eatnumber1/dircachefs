\* SPDX-License-Identifier: MIT
----------------- MODULE MC_admission_waiting_set_turns -----------------
(* The waiting set's cell for a held turn                                 *)
(* (docs/plan/notes/f1100-waiting-set.md): synthetic points and slots,    *)
(* never production defaults. Coordinator c1, in no list of the class     *)
(* table (the default class 3), launches a turn t1 on the chained pool pA *)
(* and has queued a launch f1 for the free pool pF (a pool with no meter, *)
(* bounded by its one slot). c2 (class 1) launches l2 on pA. The items:   *)
(* t1 serves iX (ranked 5) and unblocks f1's item iF (ranked 2), so it    *)
(* inherits rank 2 (noInherit); l2 serves iR (ranked 1), and a message    *)
(* about iR may join t1 (keepClass). Nothing is exempt. pA has one slot,  *)
(* a target of 2 under a limit of 3, and two windows of two ticks: the    *)
(* pace line is 0, 1 and 2. iR may reach review once l2 has run           *)
(* (CellReviewable), after which its runs are on its path to landing;     *)
(* CellReviewedR has it there from the start. CellReRankableX: russ or    *)
(* Main puts iX first and takes it back, before or after iR's message.    *)
EXTENDS admission_waiting_set
CellEntries == {"t1", "f1", "l2"}
CellPools == {"pA", "pF"}
CellOwner == [e \in CellEntries |-> IF e = "l2" THEN "c2" ELSE "c1"]
CellKind == [e \in CellEntries |-> IF e = "t1" THEN "turn" ELSE "launch"]
CellClassTable == [c \in {"c2"} |-> 1]
CellPriority == [e \in CellEntries |-> IF e = "t1" THEN 3 ELSE 1]
CellClaim == [e \in CellEntries |-> "none"]
CellPoolsOf == [e \in CellEntries |-> IF e = "f1" THEN {"pF"} ELSE {"pA"}]
CellCost == [e \in CellEntries |->
    [p \in CellPools |-> 1]]
CellSpend == [e \in CellEntries |->
    [p \in CellPools |-> 1]]
CellCap == [p \in CellPools |-> 3]
CellTarget == [p \in CellPools |-> 2]
CellConc == [p \in CellPools |-> 1]
CellChained == [p \in CellPools |-> TRUE]
CellFree == [p \in CellPools |-> p = "pF"]
CellQueued == <<"f1">>
CellSenders == [e \in CellEntries |-> IF e = "t1" THEN {"iR"} ELSE {}]
CellItems == {"iX", "iF", "iR"}
CellItemOf == [e \in CellEntries |->
    CASE e = "t1" -> "iX" [] e = "f1" -> "iF" [] OTHER -> "iR"]
CellBaseRank == [i \in CellItems |->
    CASE i = "iX" -> 5 [] i = "iF" -> 2 [] OTHER -> 1]
CellCovers == {}
CellUnlocks == [e \in CellEntries |-> IF e = "t1" THEN {"iF"} ELSE {}]
CellReviewed == {}
CellReviewedR == {"iR"}
CellReviewable == {"iR"}
CellQuotaControl == {}
CellReRankable == {}
CellReRankableX == {"iX"}
CellRecurring == {}
CellEmergency == {}
=======================================================================
