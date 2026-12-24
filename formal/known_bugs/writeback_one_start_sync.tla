\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE writeback_one_start_sync -----------------------
(***************************************************************************)
(* The plan as first written (2026-12-23): on btrfs a point ends with one  *)
(* START_SYNC and WAIT_SYNC. START_SYNC finds no transaction running while *)
(* the last one commits; if that commit then fails and is taken off the    *)
(* list before START_SYNC looks for it, both answer 0.                     *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a directory changes, a        *)
(* point's START_SYNC passes its test, the commit fails, and both calls    *)
(* answer 0. A START_SYNC begun after them fails. (Put in by Signal =      *)
(* "none".)                                                                *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
