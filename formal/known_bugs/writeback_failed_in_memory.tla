\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE writeback_failed_in_memory ----------------------
(***************************************************************************)
(* Not the plan: that a file's fsync failed is remembered in memory alone. *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: the fsync fails, an orderly   *)
(* stop and a start on the same boot over the same instance carry the row, *)
(* and the next fsync returns 0. (Put in by CarriedRows <- MarkLost.)      *)
(***************************************************************************)
EXTENDS writeback

MarkLost(d) == [d EXCEPT !.need = IF @ = "failed" THEN "written" ELSE @]
=============================================================================
