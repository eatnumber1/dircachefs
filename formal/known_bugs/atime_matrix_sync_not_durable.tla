\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE atime_matrix_sync_not_durable -------------------
(***************************************************************************)
(* Not the code (step 25.28g): a sync point that applies the "dcfs"       *)
(* writers' pending atimes to the backing without the cache's durable      *)
(* points around it (atime_matrix.tla's steps 1 and 5).                    *)
(*                                                                         *)
(* Put in by SyncDurable <- Off, "dcfs-direct" at normal durability under  *)
(* strictatime on ext4. Expected:                                          *)
(*  - CrashSafe is violated (atime_matrix_sync_not_durable.cfg): a power   *)
(*    loss leaves the row as it was before the read, behind the backing's  *)
(*    applied atime;                                                       *)
(*  - NoBackwardAtime is violated                                          *)
(*    (atime_matrix_sync_not_durable_backward.cfg): the recovery           *)
(*    re-applies an older pending atime that was durable, over the newer   *)
(*    one the sync point applied.                                          *)
(***************************************************************************)
EXTENDS atime_matrix

Off == FALSE
=============================================================================
