\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE CombinedRevertWorse ----------------------------
(***************************************************************************)
(* Scenario 9, the revert is inadmissible because the culprit also fixed   *)
(* something: `p` breaks t2 (b0) and `c` fixes it while breaking t1 (b1);  *)
(* neither brings evidence, and the ledger does not yet know t2 red. The   *)
(* culprit of t1's red is c. Its revert `r` brings b0 back (t2 fails       *)
(* again), so the gate refuses it; the forward fix `f` repairs b1 and is   *)
(* admissible, so the red resolves by f alone. N = 4.                      *)
(***************************************************************************)
EXTENDS mergegate_combined

WTests == {"t1", "t2"}
WCases == {"t1a", "t1b", "t2a", "t2b"}
WCaseOf == [c \in WCases |-> IF c \in {"t1a", "t1b"} THEN "t1" ELSE "t2"]
WBugs == {"b0", "b1"}
WBugTest == [b \in WBugs |-> IF b = "b0" THEN "t2" ELSE "t1"]
WBugCase == [b \in WBugs |-> IF b = "b0" THEN "t2a" ELSE "t1a"]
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
