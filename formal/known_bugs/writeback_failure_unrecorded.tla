\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE writeback_failure_unrecorded ---------------------
(***************************************************************************)
(* Not the plan: a file's fsync fails, the cache's database refuses the    *)
(* mark of it, and nothing remembers it.                                   *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: the fsync fails, its mark is  *)
(* not committed, and the next fsync returns 0. (Put in by Remembers <-    *)
(* Off.)                                                                   *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
