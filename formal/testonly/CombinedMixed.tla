\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE CombinedMixed -----------------------------
(***************************************************************************)
(* The mixed scenario: every kind of merge together, two large tests, and  *)
(* N = 2 standing for 16. `c` breaks t1 (bug b1) and brings no evidence;   *)
(* `x` changes both tests, no evidence; `y` changes t2 and brings its      *)
(* result; `f` repairs b1 and brings t1's result. Records are in           *)
(* scenario 1. The safety properties (S1, S2, the bisection bound, the     *)
(* culprit), L2 and the pipeline's progress hold for every gate here; L1   *)
(* and the fix landing are the gates' difference.                          *)
(***************************************************************************)
EXTENDS mergegate_combined

XTests == {"t1", "t2"}
XCases == {"t1a", "t1b", "t2a", "t2b"}
XCaseOf == [c \in XCases |-> IF c \in {"t1a", "t1b"} THEN "t1" ELSE "t2"]
XBugs == {"b1"}
XBugCase == [b \in XBugs |-> "t1a"]
XMerges == {"c", "x", "y", "f"}
XKind == [m \in XMerges |-> "code"]
XFP == [m \in XMerges |->
    CASE m = "c" -> {"t1"}
      [] m = "x" -> {"t1", "t2"}
      [] m = "y" -> {"t2"}
      [] OTHER -> {"t1"}]
XIntro == [m \in XMerges |-> IF m = "c" THEN {"b1"} ELSE {}]
XRepair == [m \in XMerges |-> IF m = "f" THEN {"b1"} ELSE {}]
XBugTest == [b \in XBugs |-> "t1"]
XEvid == [m \in XMerges |->
    CASE m = "y" -> {"t2"}
      [] m = "f" -> {"t1"}
      [] OTHER -> {}]
XAfter == [m \in XMerges |-> IF m = "f" THEN {"c"} ELSE {}]
XGood == {"y", "f"}
XTouch == [m \in XMerges |-> {c \in XCases : XCaseOf[c] \in XFP[m]}]
XRevertOf == [m \in XMerges |-> "none"]
XFwd == {}
=============================================================================
