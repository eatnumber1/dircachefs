\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE writeback_lazytime_no_fsync ---------------------
(***************************************************************************)
(* The plan as first written (2026-12-23): on an ext4 lazytime mount too a *)
(* written file gets no fsync of its own, its data waited for and the      *)
(* root's fsync covering it.                                               *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F is overwritten in place,    *)
(* which changes its times in memory alone, and neither call writes them.  *)
(* (Put in by WrittenStep <- WaitsForData.)                                *)
(***************************************************************************)
EXTENDS writeback

WaitsForData == "write F"
=============================================================================
