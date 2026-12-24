\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE writeback_dir_crash_forgets_failed ------------------
(***************************************************************************)
(* Not the plan: a start after a crash of the daemon trusts the rows of    *)
(* directories.                                                            *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: the daemon dies between D's   *)
(* error and the mark, and the next fsync returns 0. (Put in by DoubtsDirs *)
(* <- Off.)                                                                *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
