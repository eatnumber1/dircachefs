\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE CombinedCaseFreeze ----------------------------
(***************************************************************************)
(* Scenario 11, the freeze per case: t1 has two cases, `c` breaks t1a      *)
(* (b1) and brings no evidence, and nothing in the scope fixes it. `z`     *)
(* changes only t1b's inputs, brings t1's result and fixes nothing: a      *)
(* merge that touches no failing case. A freeze per test refuses it for    *)
(* ever once t1 is known red; the freeze per case lets it land. N = 4.     *)
(***************************************************************************)
EXTENDS mergegate_combined

ZTests == {"t1"}
ZCases == {"t1a", "t1b"}
ZCaseOf == [c \in ZCases |-> "t1"]
ZBugs == {"b1"}
ZBugCase == [b \in ZBugs |-> "t1a"]
ZMerges == {"c", "z"}
ZKind == [m \in ZMerges |-> "code"]
ZFP == [m \in ZMerges |-> {"t1"}]
ZIntro == [m \in ZMerges |-> IF m = "c" THEN {"b1"} ELSE {}]
ZRepair == [m \in ZMerges |-> {}]
ZBugTest == [b \in ZBugs |-> "t1"]
ZEvid == [m \in ZMerges |-> IF m = "c" THEN {} ELSE {"t1"}]
ZAfter == [m \in ZMerges |-> {}]
ZGood == {"z"}
ZTouch == [m \in ZMerges |-> IF m = "c" THEN {"t1a"} ELSE {"t1b"}]
ZRevertOf == [m \in ZMerges |-> "none"]
ZFwd == {}
=============================================================================
