\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE CombinedCases -----------------------------
(***************************************************************************)
(* Scenario 4, a worse merge inside a red test (F167's guard "results per  *)
(* case"; Main's proposal): t1 has two cases. `c` breaks the case t1a (b1) *)
(* and brings no evidence. `w` breaks the other case, t1b (b2), and brings *)
(* t1's result: the test is red before and after, so a gate that looks at  *)
(* tests lets it land, though a case that passed on main fails after it.   *)
(* `fx` repairs b1 and brings t1's result. N = 4 keeps the bound out.      *)
(***************************************************************************)
EXTENDS mergegate_combined

KTests == {"t1"}
KCases == {"t1a", "t1b"}
KCaseOf == [c \in KCases |-> "t1"]
KBugs == {"b1", "b2"}
KMerges == {"c", "w", "fx"}
KKind == [m \in KMerges |-> "code"]
KFP == [m \in KMerges |-> {"t1"}]
KIntro == [m \in KMerges |->
    CASE m = "c" -> {"b1"}
      [] m = "w" -> {"b2"}
      [] OTHER -> {}]
KRepair == [m \in KMerges |-> IF m = "fx" THEN {"b1"} ELSE {}]
KBugTest == [b \in KBugs |-> "t1"]
KBugCase == [b \in KBugs |-> IF b = "b1" THEN "t1a" ELSE "t1b"]
KEvid == [m \in KMerges |-> IF m = "c" THEN {} ELSE {"t1"}]
KAfter == [m \in KMerges |-> IF m = "fx" THEN {"c"} ELSE {}]
KGood == {"fx"}
KTouch == [m \in KMerges |->
    CASE m = "w" -> {"t1b"}
      [] OTHER -> {"t1a"}]
KRevertOf == [m \in KMerges |-> "none"]
KFwd == {}
=============================================================================
