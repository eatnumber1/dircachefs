\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE writeback_dir_covers_file ----------------------
(***************************************************************************)
(* The plan as first written (2026-12-23): on xfs a file's row covered by  *)
(* the fsync of a directory changed later, the log being one order. A      *)
(* file's size is logged only at its writeback (xfs_end_ioend), and        *)
(* xfs_dir_fsync forces the log to that directory's own last change.       *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F is opened, stored to and    *)
(* closed, a directory changes, and the directory's fsync returns 0 before *)
(* the kernel has written F's data. (Put in by FileCovered <-              *)
(* CoveredByAnyDir, which takes any directory, changed later or not.)      *)
(***************************************************************************)
EXTENDS writeback

CoveredByAnyDir == op.done \cap {"fsync D", "fsync E", "fsync F"} # {}
=============================================================================
