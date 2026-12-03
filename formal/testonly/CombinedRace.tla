\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE CombinedRace ------------------------------
(***************************************************************************)
(* Scenario 6, the candidate-tree race: the lane ran `fix` on `c` + `fix`, *)
(* its base, and main moved before the fast-forward (as it did all day on  *)
(* 2026-10-29: other merges and ledger commits landing between the lane's  *)
(* run and the merge). `c` breaks t1 (b1), `w` breaks it again (b2), both  *)
(* without evidence; `fix` repairs b1 and brings t1's result, which is     *)
(* green on its base and red on the tree main is by then (b2 is live).     *)
(* `rec` is a ledger commit, which moves main and changes no fingerprint.  *)
(* Run with MainMoves. N = 4 keeps the bound out of it.                    *)
(***************************************************************************)
EXTENDS mergegate_combined

RTests == {"t1"}
RCases == {"t1a", "t1b"}
RCaseOf == [c \in RCases |-> "t1"]
RBugs == {"b1", "b2"}
RMerges == {"c", "w", "fix", "rec"}
RKind == [m \in RMerges |-> IF m = "rec" THEN "record" ELSE "code"]
RFP == [m \in RMerges |-> IF m = "rec" THEN {} ELSE {"t1"}]
RIntro == [m \in RMerges |->
    CASE m = "c" -> {"b1"}
      [] m = "w" -> {"b2"}
      [] OTHER -> {}]
RRepair == [m \in RMerges |-> IF m = "fix" THEN {"b1"} ELSE {}]
RBugTest == [b \in RBugs |-> "t1"]
RBugCase == [b \in RBugs |-> IF b = "b1" THEN "t1a" ELSE "t1b"]
REvid == [m \in RMerges |-> IF m = "fix" THEN {"t1"} ELSE {}]
RAfter == [m \in RMerges |-> IF m = "fix" THEN {"c"} ELSE {}]
RGood == {"fix", "rec"}
RTouch == [m \in RMerges |->
    CASE m = "w" -> {"t1b"}
      [] m = "rec" -> {}
      [] OTHER -> {"t1a"}]
RRevertOf == [m \in RMerges |-> "none"]
RFwd == {}
=============================================================================
