\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE writeback_dir_failed_forgotten --------------------
(***************************************************************************)
(* Not the plan: a directory's fsync that failed leaves its row as it was, *)
(* for the next point.                                                     *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a rename's block is not       *)
(* written, D's fsync says so, the next one returns 0 and D's row goes.    *)
(* (Put in by MarksDirs <- Off.)                                           *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
