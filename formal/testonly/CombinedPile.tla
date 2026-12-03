\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE CombinedPile ------------------------------
(***************************************************************************)
(* Scenario 5, merges piled onto a red test (F167's guard "a cap on       *)
(* non-fixing merges"; Main's proposal): `c` breaks t1 (b1) and brings no  *)
(* evidence; `x1` and `x2` change t1 without fixing it and bring t1's      *)
(* result (red before and after, no new failure); `fix` repairs b1. A gate *)
(* that only forbids new reds lets both x land on the red test. N = 4      *)
(* keeps the bound out of it.                                              *)
(***************************************************************************)
EXTENDS mergegate_combined

LTests == {"t1"}
LCases == {"t1a", "t1b"}
LCaseOf == [c \in LCases |-> "t1"]
LBugs == {"b1"}
LMerges == {"c", "x1", "x2", "fix"}
LKind == [m \in LMerges |-> "code"]
LFP == [m \in LMerges |-> {"t1"}]
LIntro == [m \in LMerges |-> IF m = "c" THEN {"b1"} ELSE {}]
LRepair == [m \in LMerges |-> IF m = "fix" THEN {"b1"} ELSE {}]
LBugTest == [b \in LBugs |-> "t1"]
LBugCase == [b \in LBugs |-> "t1a"]
LEvid == [m \in LMerges |-> IF m = "c" THEN {} ELSE {"t1"}]
LAfter == [m \in LMerges |-> IF m = "fix" THEN {"c"} ELSE {}]
LGood == {"x1", "x2", "fix"}
LTouch == [m \in LMerges |-> {"t1a"}]
LRevertOf == [m \in LMerges |-> "none"]
LFwd == {}
=============================================================================
