\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE phase3_refresh_after_end ---------------------
(***************************************************************************)
(* The protocol before row F1513: a mutation's phase 3 commits its names,  *)
(* Ends, and then refreshes D's attributes as an ordinary fill, a second   *)
(* commit (dcfs_ns_mutations.tla's RefreshAfterEnd, which Trace.cfg keeps  *)
(* until the code changes). Put in by overriding RefreshInPhase3 with      *)
(* RefreshAfterEnd from the configuration.                                 *)
(*                                                                         *)
(* Expected: Phase3OneCommit is violated: an unlink's phase 3 commits the  *)
(* name absent and goes on to its refresh, whose fill commits again.       *)
(***************************************************************************)
EXTENDS MC
=============================================================================
