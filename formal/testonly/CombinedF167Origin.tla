\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE CombinedF167Origin ---------------------------
(***************************************************************************)
(* Scenario 2, the origin of F167 (docs/plan/followups.tsv): "Arose when   *)
(* 25.170 and 25.178 each could affect the other's red tests". The row     *)
(* says no more, so this is the nearest sound reading: two reds, one in    *)
(* each test, and the fix of each affects the other's test, so that each   *)
(* fix's own run shows the other's red. The strict red rule (the merge's   *)
(* own affected tests pass, only the recorded fix is exempt) refuses both. *)
(* N = 4 keeps the bound out of it. `c1` breaks t1 (bug b1), `c2` breaks   *)
(* t2 (b2); `fixA` repairs b1 and `fixB` repairs b2, each changing both    *)
(* tests, with evidence for both. F246 and F247, which an earlier version  *)
(* of this module cited, are two reds of main (the ASan guests, the        *)
(* coverage check) and say nothing of which check refuses which fix.       *)
(***************************************************************************)
EXTENDS mergegate_combined

PTests == {"t1", "t2"}
PCases == {"t1a", "t1b", "t2a", "t2b"}
PCaseOf == [c \in PCases |-> IF c \in {"t1a", "t1b"} THEN "t1" ELSE "t2"]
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
PBugCase == [b \in PBugs |-> IF b = "b1" THEN "t1a" ELSE "t2a"]
PEvid == [m \in PMerges |-> IF m \in {"fixA", "fixB"} THEN {"t1", "t2"} ELSE {}]
PAfter == [m \in PMerges |->
    CASE m = "fixA" -> {"c1"}
      [] m = "fixB" -> {"c2"}
      [] OTHER -> {}]
PGood == {"fixA", "fixB"}
PTouch == [m \in PMerges |->
    CASE m = "c1" -> {"t1a"}
      [] m = "c2" -> {"t2a"}
      [] OTHER -> {"t1a", "t2a"}]
PRevertOf == [m \in PMerges |-> "none"]
PFwd == {}
=============================================================================
