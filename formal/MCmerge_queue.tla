\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE MCmerge_queue ------------------------------
EXTENDS merge_queue
(***************************************************************************)
(* Finite scopes, each the least that supports its witness, not deployment *)
(* limits: three branches with one bad and batches of three (a batch of    *)
(* two good and a bad to split on); four with two bad and batches of four  *)
(* (a split that meets a second bad branch in the other half); one move of *)
(* main outside the queue (the retest witness needs one; a second leaves   *)
(* two stale runs beside the current and is not checked); one restart of   *)
(* the runner (unbounded, a runner that never finishes a test breaks       *)
(* liveness: TLC finds the loop).                                          *)
(***************************************************************************)
ThreeBranches == {"a", "b", "c"}
FourBranches == {"a", "b", "c", "d"}
OneBad == {"b"}
TwoBad == {"b", "d"}
=============================================================================
