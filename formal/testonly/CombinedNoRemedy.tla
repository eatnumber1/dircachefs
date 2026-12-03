\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE CombinedNoRemedy ------------------------------
(***************************************************************************)
(* Scenario 10, no remedy is admissible, so the red must be escalated:     *)
(* scenario 9, except that the forward fix `f` repairs b1 and breaks the   *)
(* other case of t1, t1b (b2), so it makes a case worse. The revert makes  *)
(* t2 fail again, the forward fix makes t1b fail: both are refused and     *)
(* Escalate is reached. N = 4.                                             *)
(***************************************************************************)
EXTENDS mergegate_combined

WTests == {"t1", "t2"}
WCases == {"t1a", "t1b", "t2a", "t2b"}
WCaseOf == [c \in WCases |-> IF c \in {"t1a", "t1b"} THEN "t1" ELSE "t2"]
WBugs == {"b0", "b1", "b2"}
WBugTest == [b \in WBugs |-> IF b = "b0" THEN "t2" ELSE "t1"]
WBugCase == [b \in WBugs |->
    CASE b = "b0" -> "t2a"
      [] b = "b1" -> "t1a"
      [] OTHER -> "t1b"]
WMerges == {"p", "c", "r", "f"}
WKind == [m \in WMerges |-> "code"]
WFP == [m \in WMerges |->
    CASE m = "p" -> {"t2"}
      [] m = "f" -> {"t1"}
      [] OTHER -> {"t1", "t2"}]
WIntro == [m \in WMerges |->
    CASE m = "p" -> {"b0"}
      [] m = "c" -> {"b1"}
      [] m = "r" -> {"b0"}
      [] m = "f" -> {"b2"}
      [] OTHER -> {}]
WRepair == [m \in WMerges |->
    CASE m = "c" -> {"b0"}
      [] m = "r" -> {"b1"}
      [] m = "f" -> {"b1"}
      [] OTHER -> {}]
WEvid == [m \in WMerges |->
    CASE m \in {"p", "c"} -> {}
      [] m = "f" -> {"t1"}
      [] OTHER -> {"t1", "t2"}]
WAfter == [m \in WMerges |->
    CASE m = "c" -> {"p"}
      [] m \in {"r", "f"} -> {"c"}
      [] OTHER -> {}]
WGood == {}
WTouch == [m \in WMerges |->
    CASE m = "p" -> {"t2a"}
      [] m = "f" -> {"t1a"}
      [] OTHER -> {"t1a", "t2a"}]
WRevertOf == [m \in WMerges |-> IF m = "r" THEN "c" ELSE "none"]
WFwd == {"f"}
\* The test whose red the remedies race for is not escalated.
NoEscalationT1 == "t1" \notin esc
=============================================================================
