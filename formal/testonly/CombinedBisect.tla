\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE CombinedBisect -----------------------------
(***************************************************************************)
(* The bisection's bound: three changes of t1, the middle one of which     *)
(* (`q`) breaks it, no evidence. With N = 2 the gate leaves at most two    *)
(* versions unknown, so the bisection over them is one run (CeilLog2(2));  *)
(* with no gate (Gate = "none") the red can come after three unknown       *)
(* versions and the bisection takes two runs: it exceeds its bound.        *)
(***************************************************************************)
EXTENDS mergegate_combined

BTests == {"t1"}
BCases == {"t1a", "t1b"}
BCaseOf == [c \in BCases |-> "t1"]
BBugs == {"b1"}
BBugCase == [b \in BBugs |-> "t1a"]
BMerges == {"p", "q", "s"}
BKind == [m \in BMerges |-> "code"]
BFP == [m \in BMerges |-> {"t1"}]
BIntro == [m \in BMerges |-> IF m = "q" THEN {"b1"} ELSE {}]
BRepair == [m \in BMerges |-> {}]
BBugTest == [b \in BBugs |-> "t1"]
BEvid == [m \in BMerges |-> {}]
BAfter == [m \in BMerges |-> {}]
BGood == {}
BTouch == [m \in BMerges |-> {c \in BCases : BCaseOf[c] \in BFP[m]}]
BRevertOf == [m \in BMerges |-> "none"]
BFwd == {}
=============================================================================
