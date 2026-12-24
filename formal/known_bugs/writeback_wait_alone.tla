\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE writeback_wait_alone -------------------------
(***************************************************************************)
(* Not the plan: on btrfs WAIT_SYNC's answer alone is looked at. It        *)
(* returns 0 for a transaction already behind the last one committed,      *)
(* whatever became of the filesystem.                                      *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a directory changes, its      *)
(* commit fails, START_SYNC's error is ignored and WAIT_SYNC returns 0.    *)
(* (Put in by StartTells <- StartIgnored, with no signal read after it.)   *)
(***************************************************************************)
EXTENDS writeback

StartIgnored == FALSE
=============================================================================
