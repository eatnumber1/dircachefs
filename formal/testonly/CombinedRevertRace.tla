\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE CombinedRevertRace ----------------------------
(***************************************************************************)
(* Scenario 8, a revert and a forward fix race (Main's proposal, russ      *)
(* 2026-10-30): `c` breaks the case t1a (b1) and brings no evidence. When  *)
(* the pipeline names it the culprit, PrepareRevert makes `r`, the revert  *)
(* of c, and tests it on its own tree, and SubmitForwardFix submits `f`.   *)
(* Whichever has admissible evidence first lands and the other is dropped  *)
(* (nothing is left to repair). `re` is the corrected culprit, a new merge *)
(* with its own evidence, which can land once the revert has. N = 4.       *)
(***************************************************************************)
EXTENDS mergegate_combined

VTests == {"t1"}
VCases == {"t1a", "t1b"}
VCaseOf == [c \in VCases |-> "t1"]
VBugs == {"b1"}
VBugCase == [b \in VBugs |-> "t1a"]
VMerges == {"c", "r", "f", "re"}
VKind == [m \in VMerges |-> "code"]
VFP == [m \in VMerges |-> {"t1"}]
VIntro == [m \in VMerges |-> IF m = "c" THEN {"b1"} ELSE {}]
VRepair == [m \in VMerges |-> IF m \in {"r", "f"} THEN {"b1"} ELSE {}]
VBugTest == [b \in VBugs |-> "t1"]
VEvid == [m \in VMerges |-> IF m = "c" THEN {} ELSE {"t1"}]
VAfter == [m \in VMerges |->
    CASE m \in {"r", "f"} -> {"c"}
      [] m = "re" -> {"r"}
      [] OTHER -> {}]
VGood == {}
VTouch == [m \in VMerges |-> {"t1a"}]
VRevertOf == [m \in VMerges |-> IF m = "r" THEN "c" ELSE "none"]
VFwd == {"f"}
\* The test whose red the remedies race for is not escalated.
NoEscalationT1 == "t1" \notin esc
=============================================================================
