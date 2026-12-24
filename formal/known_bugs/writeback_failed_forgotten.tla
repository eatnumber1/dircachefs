\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE writeback_failed_forgotten ----------------------
(***************************************************************************)
(* Not the plan: a file's fsync that failed leaves its row as it was, for  *)
(* the next point.                                                         *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F's data is not written, its  *)
(* fsync says so, the next one returns 0 and its row goes, though its new  *)
(* size is on no disk. (Put in by MarksFailed <- NoMark.)                  *)
(***************************************************************************)
EXTENDS writeback

NoMark == FALSE
=============================================================================
