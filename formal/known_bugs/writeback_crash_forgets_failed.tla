\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE writeback_crash_forgets_failed --------------------
(***************************************************************************)
(* Not the plan: a start after the daemon died takes a written row for one *)
(* whose fsync is still to come.                                           *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: the fsync fails, the daemon   *)
(* dies before it has marked the row, and the next run's fsync returns 0.  *)
(* (Put in by DoubtsWritten <- NoDoubt.)                                   *)
(***************************************************************************)
EXTENDS writeback

NoDoubt == FALSE
=============================================================================
