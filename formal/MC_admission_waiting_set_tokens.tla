\* SPDX-License-Identifier: MIT
---------------- MODULE MC_admission_waiting_set_tokens ----------------
(* A small token cell instead of multiplying the four-entry design cell.  *)
(* Synthetic points: a small run spends one point, making a two-point     *)
(* launch hopeless on a target of two. Tokens can make it fit again in    *)
(* the same window. Two pools also exercise resetting only one reading.   *)
(* Two tokens let both pools reset, exposing a missing event, without     *)
(* assuming that any token comes. No messages or changes of work rank.    *)
EXTENDS admission_waiting_set
CellEntries == {"small", "large"}
CellPools == {"pA", "pB"}
CellOwner == [e \in CellEntries |-> "c1"]
CellKind == [e \in CellEntries |-> "launch"]
CellClassTable == [c \in {"c1"} |-> 3]
CellPriority == [e \in CellEntries |-> 1]
CellClaim == [e \in CellEntries |-> "none"]
CellPoolsOf == [e \in CellEntries |-> CellPools]
CellCost == [e \in CellEntries |->
    [p \in CellPools |-> IF e = "large" THEN 2 ELSE 1]]
CellSpend == [e \in CellEntries |->
    [p \in CellPools |-> 1]]
(* Each entry draws both pools, as a job of two models is one entry that  *)
(* draws both models' pools (docs/plan/notes/f1100-waiting-set.md, "The   *)
(* model", paragraph "A job of two models"). Its cost differs by pool:    *)
(* the large launch costs three points on pA and one on pB. While the     *)
(* small run's charge is held on pA, the large launch does not fit there  *)
(* (1 + 3 is past the cap of 3), so a model that charged every pool one   *)
(* cost, the cheapest, would let it in. That is the known bug onePrice,   *)
(* and its cell shows NoOverAdmission catching it. At two points on pA    *)
(* the large launch would fit (1 + 2), and the bug would go unseen.       *)
CellCostByPool == [e \in CellEntries |->
    [p \in CellPools |-> IF e = "large" /\ p = "pA" THEN 3 ELSE 1]]
CellCap == [p \in CellPools |-> 3]
CellTarget == [p \in CellPools |-> 2]
CellConc == [p \in CellPools |-> 1]
CellChained == [p \in CellPools |-> TRUE]
CellFree == [p \in CellPools |-> FALSE]
CellQueued == <<>>
CellSenders == [e \in CellEntries |-> {}]
CellItems == {"i1"}
CellItemOf == [e \in CellEntries |-> "i1"]
CellBaseRank == [i \in CellItems |-> 3]
CellCovers == {}
CellUnlocks == [e \in CellEntries |-> {}]
CellReviewed == {}
CellReviewable == {}
CellQuotaControl == {}
CellReRankable == {}
CellRecurring == {}
CellEmergency == {}
=======================================================================
