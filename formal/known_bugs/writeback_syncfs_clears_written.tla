\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE writeback_syncfs_clears_written -------------------
(***************************************************************************)
(* Not the plan: a program's sync, one syncfs, clears the rows of written  *)
(* files too.                                                              *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F's data is not written; the  *)
(* syncfs waits for no error of a file's (or another one has told it       *)
(* already) and returns 0. (Put in by SyncfsLeavesWritten <-               *)
(* SyncfsClears.)                                                          *)
(***************************************************************************)
EXTENDS writeback

SyncfsClears == FALSE
=============================================================================
