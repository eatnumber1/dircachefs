\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE writeback_syncfs_failure_unmarked ------------------
(***************************************************************************)
(* Not the plan: a program's syncfs that fails leaves the written files'   *)
(* rows as they are, for each file's own fsync to say whose data it was.   *)
(* The syncfs may have used the error up.                                  *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F is opened, stored to and    *)
(* closed, its write fails, a program's syncfs is told, and F's fsync      *)
(* returns 0 and clears its row. (Put in by SyncfsFailureMarks <- Off.)    *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
