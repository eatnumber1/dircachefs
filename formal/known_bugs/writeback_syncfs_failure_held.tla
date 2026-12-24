\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE writeback_syncfs_failure_held --------------------
(***************************************************************************)
(* Not the plan: a program's syncfs that fails marks the written files'    *)
(* rows, but not a file whose row a point has cleared while a mapping may  *)
(* still store to it.                                                      *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F's row is cleared with a     *)
(* mapping left, a store's write fails, a syncfs is told of it, the last   *)
(* FORGET makes F's row, and F's fsync returns 0 and clears it. (Put in by *)
(* HeldMarked <- Off.)                                                     *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
