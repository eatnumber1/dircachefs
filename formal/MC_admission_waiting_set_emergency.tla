\* SPDX-License-Identifier: MIT
---------------- MODULE MC_admission_waiting_set_emergency ----------------
(* The waiting set's cell for the break-glass path (docs/plan/notes/      *)
(* f1100-waiting-set.md, "The emergency's cell"): synthetic points and    *)
(* slots, never production defaults. e1 serves item iE, which an open     *)
(* emergency row covers; w1 is ordinary work (item iW). Both draw pool    *)
(* pA, one slot, a target of 2 under a limit of 3, one window of two      *)
(* ticks. The cell is run with admission stuck (deadlocked: Decide never  *)
(* runs), so only the bypass can start anything.                          *)
EXTENDS admission_waiting_set
CellEntries == {"e1", "w1"}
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
    [p \in CellPools |-> 1]]
CellCap == [p \in CellPools |-> 3]
CellTarget == [p \in CellPools |-> 2]
CellConc == [p \in CellPools |-> 1]
CellChained == [p \in CellPools |-> TRUE]
CellFree == [p \in CellPools |-> FALSE]
CellQueued == <<>>
CellSenders == [e \in CellEntries |-> {}]
CellItems == {"iE", "iW"}
CellItemOf == [e \in CellEntries |-> IF e = "e1" THEN "iE" ELSE "iW"]
CellBaseRank == [i \in CellItems |-> 1]
CellCovers == {"iE"}
CellUnlocks == [e \in CellEntries |-> {}]
CellReviewed == {}
CellReviewable == {}
CellQuotaControl == {}
CellReRankable == {}
CellRecurring == {}
CellEmergency == {"iE"}
=======================================================================
