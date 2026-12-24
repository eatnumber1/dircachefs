\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE writeback_range_error_dropped --------------------
(***************************************************************************)
(* Not the plan: on btrfs a written file's data is written by              *)
(* sync_file_range before its fsync, through one descriptor, and an error  *)
(* of the first call is only logged. It has used up the descriptor's       *)
(* error, so the fsync answers 0.                                          *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F is opened, stored to and    *)
(* closed, its write fails, sync_file_range tells and is not heard, and    *)
(* the fsync and the commit clear the row with F's size lost. (Put in by   *)
(* RangeErrorCounts <- Off, with FileSteps <- RangeFirst;                  *)
(* MC_writeback_btrfs_range.cfg is the same with the error counted.)       *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
