\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE writeback_range_error_dropped --------------------
(***************************************************************************)
(* Not the plan: on btrfs an error of the sync_file_range that writes a    *)
(* written file's data is only logged. It has used up the file's error, so *)
(* the fsync after it answers 0.                                           *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F is opened, stored to and    *)
(* closed, its write fails, sync_file_range tells and is not heard, and    *)
(* the commit, the fsync and the last START_SYNC clear the row with F's    *)
(* size lost. (Put in by RangeErrorCounts <- Off;                          *)
(* MC_writeback_btrfs_data_error.cfg is the same with the error counted.)  *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
