\* SPDX-License-Identifier: MIT
------------------------------ MODULE MCmerge_queue ------------------------------
EXTENDS merge_queue
(***************************************************************************)
(* Finite scopes, not deployment limits: three branches with one bad (the *)
(* control), four with two bad (bisection that meets a second failure),    *)
(* and one move of main outside the queue.                                 *)
(***************************************************************************)
ThreeBranches == {"a", "b", "c"}
FourBranches == {"a", "b", "c", "d"}
OneBad == {"b"}
TwoBad == {"b", "d"}
=============================================================================
