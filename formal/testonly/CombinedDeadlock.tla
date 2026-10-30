\* SPDX-License-Identifier: MIT
---------------------------- MODULE CombinedDeadlock ----------------------------
(***************************************************************************)
(* Scenario 1, the 2026-10-29 deadlock (docs/plan/notes/test-regime-       *)
(* 2026-10-29.md, "Why"): main is red on t1 and the merge that fixes it    *)
(* is refused by the bound, because the count credits a pass only at a     *)
(* commit on main and a red main has none. `c` introduces the bug, no      *)
(* evidence (its lane ran no large test); `x` is a second change of t1;    *)
(* `fix` repairs the bug and brings t1's result at its own candidate tree; *)
(* `rec` is a ledger commit. With N = 2, c and x leave the count at the    *)
(* bound. Good: the fix and the record.                                    *)
(***************************************************************************)
EXTENDS mergegate_combined

DTests == {"t1"}
DBugs == {"b1"}
DMerges == {"c", "x", "fix", "rec"}
DKind == [m \in DMerges |-> IF m = "rec" THEN "record" ELSE "code"]
DFP == [m \in DMerges |-> IF m = "rec" THEN {} ELSE {"t1"}]
DIntro == [m \in DMerges |-> IF m = "c" THEN {"b1"} ELSE {}]
DRepair == [m \in DMerges |-> IF m = "fix" THEN {"b1"} ELSE {}]
DBugTest == [b \in DBugs |-> "t1"]
DEvid == [m \in DMerges |-> IF m = "fix" THEN {"t1"} ELSE {}]
DAfter == [m \in DMerges |-> IF m = "fix" THEN {"c"} ELSE {}]
DGood == {"fix", "rec"}
=============================================================================
