\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE writeback_fsync_trusted -----------------------
(***************************************************************************)
(* Not the plan: on btrfs a written file's row goes when its own fsync has *)
(* returned 0 after the point's commit. An fsync tells of a failed         *)
(* filesystem once at most.                                                *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F is stored to, the commit's  *)
(* START_SYNC finds the last one committing, which then fails, both calls  *)
(* answer 0, and so does F's fsync. (Put in by FsyncClears <- On.)         *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
