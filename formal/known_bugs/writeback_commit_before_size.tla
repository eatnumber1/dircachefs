\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE writeback_commit_before_size ---------------------
(***************************************************************************)
(* The plan as first written (2026-12-23): on btrfs a written file's data  *)
(* is waited for (sync_file_range) before START_SYNC, instead of an fsync  *)
(* of it. The pages' writeback ends before the file's size has joined a    *)
(* transaction (end_bbio_data_write queues it).                            *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F is opened, stored to and    *)
(* closed, its data waited for, and the commit started before the size is  *)
(* in it. (Put in by WrittenStep <- WaitsForData.                          *)
(* writeback_commit_before_size_ext4.cfg is ext4's plan, right as it is,   *)
(* if its sizes came as late: SizeLate.)                                   *)
(***************************************************************************)
EXTENDS writeback

WaitsForData == "write F"
=============================================================================
