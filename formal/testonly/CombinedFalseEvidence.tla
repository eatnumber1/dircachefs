\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE CombinedFalseEvidence -------------------------
(***************************************************************************)
(* Scenario 7, false evidence: `b` breaks t1 (b1) and brings t1's result,  *)
(* which honestly shows t1 red, so every gate that reads the evidence      *)
(* refuses it. `g` and `h` are good changes of t1 with their results. A    *)
(* false result (BadShapes: a flaky pass, a run before a rebase, a listing *)
(* of nothing, cached results, a run killed before its marker) lets `b`    *)
(* land. N = 2 stands for 16.                                              *)
(***************************************************************************)
EXTENDS mergegate_combined

ETests == {"t1"}
ECases == {"t1a", "t1b"}
ECaseOf == [c \in ECases |-> "t1"]
EBugs == {"b1"}
EMerges == {"b", "g", "h"}
EKind == [m \in EMerges |-> "code"]
EFP == [m \in EMerges |-> {"t1"}]
EIntro == [m \in EMerges |-> IF m = "b" THEN {"b1"} ELSE {}]
ERepair == [m \in EMerges |-> {}]
EBugTest == [b \in EBugs |-> "t1"]
EBugCase == [b \in EBugs |-> "t1a"]
EEvid == [m \in EMerges |-> {"t1"}]
EAfter == [m \in EMerges |-> {}]
EGood == {"g", "h"}
ETouch == [m \in EMerges |-> {"t1a"}]
ERevertOf == [m \in EMerges |-> "none"]
EFwd == {}
=============================================================================
