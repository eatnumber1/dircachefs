\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE writeback_syncfs_clears_dirs ---------------------
(***************************************************************************)
(* Not the plan: on the generic scheme a program's syncfs clears the rows  *)
(* of what changed.                                                        *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: D's block could not be        *)
(* written, and the syncfs, whose descriptor was told before, returns 0.   *)
(* (Put in by SyncfsClearsNone <- Off.)                                    *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
