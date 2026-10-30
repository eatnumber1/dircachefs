\* SPDX-License-Identifier: MIT
---------------------------- MODULE CombinedTwoFixes ----------------------------
(***************************************************************************)
(* Scenario 3, two partial fixes: two independent bugs in one test, t1,    *)
(* each introduced by a merge and fixed on a branch of its own. With both  *)
(* landed, `fix1` leaves t1 red (b2 is live) and `fix2` leaves it red (b1  *)
(* is): a gate that wants the test green after each fix refuses both       *)
(* forever. Each fix brings t1's result at its candidate tree and is no    *)
(* worse than main. N = 4 keeps the bound out of it.                       *)
(***************************************************************************)
EXTENDS mergegate_combined

TTests == {"t1"}
TBugs == {"b1", "b2"}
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
=============================================================================
