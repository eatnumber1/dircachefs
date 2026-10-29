\* SPDX-License-Identifier: MIT
------------------------- MODULE MClaneRootfs -------------------------
EXTENDS lane_rootfs_sweep_lock

(***************************************************************************)
(* Literal labels for the four-actor empty-cache safety budget. They remove *)
(* allocation-label permutations, not interleavings or lifetime conflicts.  *)
(***************************************************************************)
BoundLocks == [k \in Keys |-> IF k = "a" THEN 11 ELSE 12]
BoundActorKeys == [a \in Actors |->
    IF a \in Sweepers THEN {"b"} ELSE {"a"}]
BoundTreeSupply == [a \in Actors |->
    CASE a = "l1" -> {1} [] a = "l2" -> {2}
      [] a = "s1" -> {3} [] OTHER -> {4}]
=============================================================================
