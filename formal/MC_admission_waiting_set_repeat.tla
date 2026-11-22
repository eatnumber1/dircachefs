\* SPDX-License-Identifier: MIT
----------------- MODULE MC_admission_waiting_set_repeat -----------------
(* The waiting set's cell for recurring work of one rank                  *)
(* (docs/plan/notes/f1100-waiting-set.md, "Arrivals"): synthetic points   *)
(* and slots, never production defaults. Two streams a and b (items iA    *)
(* and iB, both ranked 1) ask again each time they are done and share     *)
(* pool pA's one slot, so only their arrivals order them, however many    *)
(* times they have asked. pA is free, so no pace line holds either        *)
(* stream: a paced one would wait for ever at the window's first tick     *)
(* while the other cancels and asks again without end, since every        *)
(* request starts a walk and no time passes during one. One window of one *)
(* tick.                                                                  *)
EXTENDS admission_waiting_set
CellEntries == {"a", "b"}
CellPools == {"pA"}
CellOwner == [e \in CellEntries |-> "c1"]
CellKind == [e \in CellEntries |-> "launch"]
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
CellFree == [p \in CellPools |-> TRUE]
CellQueued == <<>>
CellSenders == [e \in CellEntries |-> {}]
CellItems == {"iA", "iB"}
CellItemOf == [e \in CellEntries |-> IF e = "a" THEN "iA" ELSE "iB"]
CellBaseRank == [i \in CellItems |-> 1]
CellCovers == {}
CellUnlocks == [e \in CellEntries |-> {}]
CellReviewed == {}
CellReviewable == {}
CellQuotaControl == {}
CellReRankable == {}
CellRecurring == CellEntries
CellEmergency == {}
=======================================================================
