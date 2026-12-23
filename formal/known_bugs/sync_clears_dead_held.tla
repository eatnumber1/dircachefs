\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE sync_clears_dead_held -----------------------
(***************************************************************************)
(* Not the code: a sync point clears F's row while this run keeps F for a  *)
(* dead connection (SyncKeepsWriting without `dheld`).                     *)
(*                                                                         *)
(* Put in by SyncKeepsWriting <- SyncKeepsWritersOnly. Expected:         *)
(* ClearedMeansSynced is violated: the sync point clears the row while a  *)
(* dead writer's write is not synced. (A client's syncfs: the row drives  *)
(* no point of dcfs's own, DrivesWhileKept.)                              *)
(***************************************************************************)
EXTENDS MC

SyncKeepsWritersOnly == fm.writers > 0
=============================================================================
