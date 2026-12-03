\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE CombinedTwoFixes ----------------------------
(***************************************************************************)
(* Scenario 3, two partial fixes: two independent bugs in one test, t1,    *)
(* each introduced by a merge and fixed on a branch of its own. With both  *)
(* landed, `fix1` leaves t1 red (b2 is live) and `fix2` leaves it red (b1  *)
(* is): a gate that wants the test green after each fix refuses both       *)
(* forever. Each fix brings t1's result at its candidate tree and is no    *)
(* worse than main. N = 4 keeps the bound out of it. b1 breaks the case   *)
(* t1a and b2 the case t1b: fix1 turns t1a green, fix2 turns t1b green.    *)
(***************************************************************************)
EXTENDS mergegate_combined

TTests == {"t1"}
TCases == {"t1a", "t1b"}
TCaseOf == [c \in TCases |-> "t1"]
TBugs == {"b1", "b2"}
TBugCase == [b \in TBugs |-> IF b = "b1" THEN "t1a" ELSE "t1b"]
TMerges == {"c1", "c2", "fix1", "fix2"}
TKind == [m \in TMerges |-> "code"]
TFP == [m \in TMerges |-> {"t1"}]
TIntro == [m \in TMerges |->
    CASE m = "c1" -> {"b1"}
      [] m = "c2" -> {"b2"}
      [] OTHER -> {}]
TRepair == [m \in TMerges |->
    CASE m = "fix1" -> {"b1"}
      [] m = "fix2" -> {"b2"}
      [] OTHER -> {}]
TBugTest == [b \in TBugs |-> "t1"]
TEvid == [m \in TMerges |-> IF m \in {"fix1", "fix2"} THEN {"t1"} ELSE {}]
TAfter == [m \in TMerges |->
    CASE m = "fix1" -> {"c1"}
      [] m = "fix2" -> {"c2"}
      [] OTHER -> {}]
TGood == {"fix1", "fix2"}
TTouch == [m \in TMerges |->
    CASE m \in {"c1", "fix1"} -> {"t1a"}
      [] OTHER -> {"t1b"}]
TRevertOf == [m \in TMerges |-> "none"]
TFwd == {}
=============================================================================
