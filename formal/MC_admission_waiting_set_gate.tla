\* SPDX-License-Identifier: MIT
------------------- MODULE MC_admission_waiting_set_gate -------------------
(* The waiting set's cells for the code's class gate on the pace line     *)
(* (F1213; docs/plan/notes/f1100-waiting-set.md, "The code's class        *)
(* gate"): synthetic points and slots, never production defaults. p1      *)
(* serves iP (rank 1), which nothing exempts; e1 and e2 serve changes i1  *)
(* and i2 (rank 2), on their paths to landing, so their claims are        *)
(* deciding; c1 is of class 1 and c2 of class 2; one window of two ticks. *)
(* The four one-pool cells share one shape: pool pX is chained, three     *)
(* slots, a target of 2 under a limit of 3. p1 costs 2, so the pace line  *)
(* holds it at both ticks; e1 and e2 cost 1, so at tick 1, with nothing   *)
(* charged, the line alone would let them in: only p1's hold on the walk  *)
(* (pblk) keeps one the gate fails waiting. Each of the four picks the    *)
(* kinds, the launchers, whether pX is the API credit and which entries   *)
(* name no coordinator. The two-pool and outage cells also pick their own *)
(* pools, draws, costs, limits, chains, Covers and UnlocksOf from the     *)
(* values below (CellPoolsTwo and after, CellCoversOutage,                *)
(* CellUnlocksOutage).                                                    *)
EXTENDS admission_waiting_set
CellEntries == {"p1", "e1", "e2"}
CellPools == {"pX"}
CellClassTable == [c \in {"c1", "c2"} |-> IF c = "c1" THEN 1 ELSE 2]
Of(a, b, c) == [e \in CellEntries |->
    CASE e = "p1" -> a [] e = "e1" -> b [] OTHER -> c]
(* Off the credit: e1 a turn of class 2, held; e2 a launch of class 2,    *)
(* passed.                                                                *)
CellKindWeek == Of("launch", "turn", "launch")
CellOwnerWeek == Of("c1", "c2", "c2")
(* Off the credit: e1 a turn of class 1 and e2 a turn of no class, both   *)
(* passed.                                                                *)
CellKindWeekClasses == Of("launch", "turn", "turn")
CellOwnerWeekClasses == Of("c2", "c1", "c3")
(* On the credit: e1 a launch of class 2, held; e2 a turn of class 1,     *)
(* passed.                                                                *)
CellKindCredit == Of("launch", "launch", "turn")
CellOwnerCredit == Of("c1", "c2", "c1")
(* On the credit: e1 a turn of class 2, held; e2 a launch of no class,    *)
(* passed.                                                                *)
CellKindCreditClassless == Of("launch", "turn", "launch")
CellOwnerCreditClassless == Of("c1", "c2", "c3")
(* Two pools: pW, chained, off the credit, and pC, the API credit, which  *)
(* no chain draws. p1 draws pW; e1, a launch of class 2, draws both; e2,  *)
(* a turn of class 2, draws pW. The gate passes e1 on pW and fails it on  *)
(* pC, where nothing holds it.                                            *)
CellPoolsTwo == {"pW", "pC"}
CellKindTwo == Of("launch", "launch", "turn")
CellOwnerTwo == Of("c1", "c2", "c2")
CellPoolsOfTwo == Of({"pW"}, {"pW", "pC"}, {"pW"})
CellCostTwo == [e \in CellEntries |->
    [p \in CellPoolsTwo |-> IF e = "p1" THEN 2 ELSE 1]]
CellCapTwo == [p \in CellPoolsTwo |-> 3]
CellTargetTwo == [p \in CellPoolsTwo |-> 2]
CellConcTwo == [p \in CellPoolsTwo |-> 3]
CellChainedTwo == [p \in CellPoolsTwo |-> p = "pW"]
CellFreeTwo == [p \in CellPoolsTwo |-> FALSE]
CellCreditTwo == {"pC"}
(* An outage on the credit: an open outage covers i1. p1, a turn that     *)
(* dispatches workers for i1 (UnlocksOf), ranks with it but is not        *)
(* exempt; e1, a turn of class 2 that serves i1, is the outage's, which   *)
(* the gate would fail as a deciding claim; e2, a turn of class 1, is     *)
(* deciding and passed.                                                   *)
CellKindOutage == Of("turn", "turn", "turn")
CellOwnerOutage == Of("c1", "c2", "c1")
CellCoversOutage == {"i1"}
CellUnlocksOutage == Of({"i1"}, {}, {})
CellCredit == {"pX"}
CellE2 == {"e2"}
CellCodeGate == "code"
CellTurnsPassed == "turnsPassed"
CellWeekGate == "week"
CellPriority == [e \in CellEntries |-> 1]
CellClaim == [e \in CellEntries |-> "none"]
CellPoolsOf == [e \in CellEntries |-> {"pX"}]
CellCost == [e \in CellEntries |->
    [p \in CellPools |-> IF e = "p1" THEN 2 ELSE 1]]
CellSpend == CellCost
CellCap == [p \in CellPools |-> 3]
CellTarget == [p \in CellPools |-> 2]
CellConc == [p \in CellPools |-> 3]
CellChained == [p \in CellPools |-> TRUE]
CellFree == [p \in CellPools |-> FALSE]
CellQueued == <<>>
CellSenders == [e \in CellEntries |-> {}]
CellItems == {"iP", "i1", "i2"}
CellItemOf == Of("iP", "i1", "i2")
CellBaseRank == [i \in CellItems |-> IF i = "iP" THEN 1 ELSE 2]
CellCovers == {}
CellUnlocks == [e \in CellEntries |-> {}]
CellReviewed == {"i1", "i2"}
CellReviewable == {}
CellQuotaControl == {}
CellReRankable == {}
CellRecurring == {}
CellEmergency == {}
=======================================================================
