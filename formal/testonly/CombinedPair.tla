\* SPDX-License-Identifier: MIT
------------------------------ MODULE CombinedPair ------------------------------
(***************************************************************************)
(* Scenario 2, F246/F247 (docs/plan/followups.tsv; formal/mergegate_owned. *)
(* tla; F167): two reds, one in each test, and the fix of each affects the *)
(* other's test, so that each fix's own run shows the other's red. The     *)
(* rows say that F246's partial repair and F247's fix wait on each other   *)
(* ("25.170 and 25.178 each could affect the other's red tests", F167) and *)
(* do not say which check of the tool refuses each; this is the nearest    *)
(* sound reading: the strict red rule (the merge's own affected tests pass *)
(* and only the recorded fix is exempt). N = 4 keeps the bound out of it.  *)
(* `c1` breaks t1 (bug b1), `c2` breaks t2 (b2); `fixA` repairs b1 and     *)
(* `fixB` repairs b2, each changing both tests, with evidence for both.    *)
(***************************************************************************)
EXTENDS mergegate_combined

PTests == {"t1", "t2"}
PBugs == {"b1", "b2"}
PMerges == {"c1", "c2", "fixA", "fixB"}
PKind == [m \in PMerges |-> "code"]
PFP == [m \in PMerges |->
    CASE m = "c1" -> {"t1"}
      [] m = "c2" -> {"t2"}
      [] OTHER -> {"t1", "t2"}]
PIntro == [m \in PMerges |->
    CASE m = "c1" -> {"b1"}
      [] m = "c2" -> {"b2"}
      [] OTHER -> {}]
PRepair == [m \in PMerges |->
    CASE m = "fixA" -> {"b1"}
      [] m = "fixB" -> {"b2"}
      [] OTHER -> {}]
PBugTest == [b \in PBugs |-> IF b = "b1" THEN "t1" ELSE "t2"]
PEvid == [m \in PMerges |-> IF m \in {"fixA", "fixB"} THEN {"t1", "t2"} ELSE {}]
PAfter == [m \in PMerges |->
    CASE m = "fixA" -> {"c1"}
      [] m = "fixB" -> {"c2"}
      [] OTHER -> {}]
PGood == {"fixA", "fixB"}
=============================================================================
